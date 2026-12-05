#include "running_agents.hpp"

#include "activity_history.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <map>
#include <set>
#include <string_view>

namespace hypelimits {
namespace {

constexpr std::chrono::hours kHotHorizon{24};
constexpr std::size_t kOwnerChunk = 256 * 1024;
constexpr std::size_t kLongestOwnerLine = 64 * 1024 * 1024;

// depth is how many folders below the root the deepest agent file sits, so the walk never lists deeper.
struct AgentRoot {
    std::string_view provider;
    std::array<std::string_view, 4> path;
    int depth;
    std::array<std::string_view, 4> skip;
};

constexpr AgentRoot kRoots[] = {
    // projects/<project>/<session>.jsonl and projects/<project>/<session>/subagents/<agent>.jsonl
    {"anthropic", {".claude", "projects"}, 4, {"tool-results"}},
    // sessions/<year>/<month>/<day>/rollout-*.jsonl; a subagent has its own rollout.
    {"openai", {".codex", "sessions"}, 4, {}},
    // sessions/<folder>/<session>/updates.jsonl
    {"xai", {".grok", "sessions"}, 3, {}},
    // sessions/<folder>/session_<id>/agents/<main or agent-N>/wire.jsonl
    {"moonshot", {".kimi-code", "sessions"}, 5, {"logs", "notify", "file-history"}},
    // brain/<conversation>/.system_generated/logs/transcript.jsonl
    {"antigravity", {".gemini", "antigravity-cli", "brain"}, 4, {"scratch", ".user_uploaded", "messages", "chunks"}},
    // unified/<session>/CURRENT, replaced on every snapshot
    {"mistral", {".vibe", "logs", "session", "unified"}, 2, {}},
};

std::string pathKey(const std::filesystem::path& path) {
    const auto normal = path.lexically_normal().generic_u8string();
    return std::string(normal.begin(), normal.end());
}

std::string fileName(const std::filesystem::path& path) {
    const auto name = path.filename().generic_u8string();
    return std::string(name.begin(), name.end());
}

TimePoint systemTime(std::filesystem::file_time_type time) {
    return std::chrono::time_point_cast<TimePoint::duration>(std::chrono::clock_cast<std::chrono::system_clock>(time));
}

// The agent a file at this depth stands for, or empty when the file is not an agent transcript.
std::string agentKey(const AgentRoot& root, const std::filesystem::path& file, std::string_view name, int depth) {
    const auto provider = root.provider;
    if (provider == "anthropic") return name.ends_with(".jsonl") ? pathKey(file) : std::string{};
    if (provider == "openai") return name.starts_with("rollout-") && name.ends_with(".jsonl") ? pathKey(file) : std::string{};
    if (provider == "xai") return depth == 3 && name == "updates.jsonl" ? pathKey(file) : std::string{};
    if (provider == "moonshot") return name == "wire.jsonl" ? pathKey(file) : std::string{};
    if (provider == "antigravity") {
        return depth == 4 && name == "transcript.jsonl" && fileName(file.parent_path()) == "logs" ? pathKey(file) : std::string{};
    }
    if (provider == "mistral") return depth == 2 && name == "CURRENT" ? pathKey(file.parent_path()) : std::string{};
    return {};
}

struct Walk {
    AgentScanState& state;
    const AgentRoot& root;
    TimePoint now;
    bool full;
    std::vector<std::string> folders;

    void markHot(TimePoint modified) {
        for (const auto& folder : folders) {
            auto& at = state.hotFolders[folder];
            at = std::max(at, modified);
        }
    }

    void visit(const std::filesystem::path& folder, int depth) {
        std::error_code error;
        std::filesystem::directory_iterator it(folder, std::filesystem::directory_options::skip_permission_denied, error);
        if (error) return;
        const std::filesystem::directory_iterator end;
        for (; it != end; it.increment(error)) {
            if (error) return;
            const auto& entry = *it;
            std::error_code entryError;
            if (entry.is_symlink(entryError) || entryError) continue;
            const auto name = fileName(entry.path());
            const int childDepth = depth + 1;
            if (entry.is_directory(entryError) && !entryError) {
                if (childDepth >= root.depth || std::ranges::find(root.skip, std::string_view{name}) != root.skip.end()) continue;
                auto key = pathKey(entry.path());
                bool descend = full || state.hotFolders.contains(key);
                if (!descend) {
                    const auto written = entry.last_write_time(entryError);
                    descend = !entryError && systemTime(written) >= now - kRunningAgentWindow;
                }
                if (!descend) continue;
                folders.push_back(std::move(key));
                visit(entry.path(), childDepth);
                folders.pop_back();
                continue;
            }
            entryError.clear();
            if (!entry.is_regular_file(entryError) || entryError) continue;
            auto key = agentKey(root, entry.path(), name, childDepth);
            if (key.empty()) continue;
            const auto written = entry.last_write_time(entryError);
            if (entryError) continue;
            const auto modified = systemTime(written);
            if (modified < now - kHotHorizon) continue;
            markHot(modified);
            // A main Claude transcript keeps its subagents in a folder named after it.
            if (root.provider == "anthropic") {
                auto& at = state.hotFolders[pathKey(entry.path().parent_path() / entry.path().stem())];
                at = std::max(at, modified);
            }
            auto& recent = state.recent[key];
            if (recent.path.empty() || modified > recent.modified) {
                recent = AgentFile{std::string(root.provider), std::move(key), modified};
            }
        }
    }
};

// Reads the whole lines a Claude transcript gained since owner.offset. A transcript that shrank was replaced, so it is
// read again from the start.
void readClaudeOwner(const std::string& path, ClaudeTranscriptOwner& owner) {
    std::ifstream input(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary | std::ios::ate);
    if (!input) return;
    const auto size = static_cast<std::uint64_t>(input.tellg());
    if (size < owner.offset) owner = {};
    input.seekg(static_cast<std::streamoff>(owner.offset));
    std::string chunk(kOwnerChunk, '\0');
    std::string partial;
    while (input) {
        input.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        const auto got = static_cast<std::size_t>(input.gcount());
        if (got == 0) break;
        partial.append(chunk.data(), got);
        std::size_t from = 0;
        for (auto newline = partial.find('\n'); newline != std::string::npos; newline = partial.find('\n', from)) {
            const std::string_view line{partial.data() + from, newline - from};
            if (auto credential = claudeCredentialOrganization(line); !credential.empty()) {
                owner.credential = std::move(credential);
            } else if (auto named = claudeTranscriptOrganization(line); !named.empty()) {
                owner.owner = std::move(named);
            }
            owner.offset += newline + 1 - from;
            from = newline + 1;
        }
        partial.erase(0, from);
        // A line longer than any record that names an organization is skipped rather than held.
        if (partial.size() > kLongestOwnerLine) {
            owner.offset += partial.size();
            partial.clear();
        }
    }
}

std::string claudeOrganization(const ClaudeTranscriptOwner& owner) {
    if (!owner.credential.empty()) return owner.credential;
    return owner.owner;
}

} // namespace

bool scanAgentFiles(AgentScanState& state, std::span<const std::filesystem::path> homes, TimePoint now, bool full) {
    if (full) {
        state.hotFolders.clear();
        state.recent.clear();
    }
    bool any = false;
    // A config folder a process names may be a default one, which is listed once.
    std::set<std::string> walked;
    for (const auto& home : homes) {
        std::error_code error;
        if (!std::filesystem::is_directory(home, error) || error) continue;
        any = true;
        for (const auto& root : kRoots) {
            auto folder = home;
            for (const auto part : root.path) {
                if (!part.empty()) folder /= std::filesystem::path(std::u8string(part.begin(), part.end()));
            }
            if (!walked.insert(pathKey(folder)).second) continue;
            Walk walk{state, root, now, full, {}};
            walk.visit(folder, 0);
        }
    }
    std::erase_if(state.extraRoots, [&](const auto& extra) { return extra.second.seen < now - kHotHorizon; });
    for (const auto& [key, extra] : state.extraRoots) {
        const auto root = std::ranges::find(kRoots, std::string_view{extra.providerId}, &AgentRoot::provider);
        if (root == std::end(kRoots) || !walked.insert(key).second) continue;
        Walk walk{state, *root, now, full, {}};
        walk.visit(extra.folder, 0);
    }
    std::erase_if(state.hotFolders, [&](const auto& folder) { return folder.second < now - kHotHorizon; });
    std::erase_if(state.recent, [&](const auto& file) { return file.second.modified < now - kHotHorizon; });
    // Kept for a day, so a session that pauses and resumes is not read again from the start.
    std::erase_if(state.claudeOwners, [&](const auto& file) { return !state.recent.contains(file.first); });
    for (const auto& [path, file] : state.recent) {
        if (file.providerId != "anthropic" || file.modified < now - kRunningAgentWindow) continue;
        readClaudeOwner(path, state.claudeOwners[path]);
    }
    return any;
}

namespace {

std::string lowerAscii(std::string_view text) {
    std::string out(text);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return out;
}

// The program a command-line argument names, lowercased, without its folder or a launcher's file extension.
std::string programName(std::string_view arg) {
    if (const auto slash = arg.find_last_of("/\\"); slash != std::string_view::npos) arg.remove_prefix(slash + 1);
    auto name = lowerAscii(arg);
    for (const std::string_view suffix : {".exe", ".cmd", ".bat", ".ps1", ".js", ".mjs", ".cjs"}) {
        if (name.ends_with(suffix)) {
            name.resize(name.size() - suffix.size());
            break;
        }
    }
    return name;
}

std::string_view providerForProgram(std::string_view arg) {
    const auto name = programName(arg);
    if (name == "claude") return "anthropic";
    if (name == "codex") return "openai";
    auto path = lowerAscii(arg);
    std::ranges::replace(path, '\\', '/');
    if (path.contains("/@anthropic-ai/claude-code/")) return "anthropic";
    if (path.contains("/@openai/codex/")) return "openai";
    return {};
}

std::string processKey(std::string_view source, std::uint64_t pid) {
    return std::string(source) + ":" + std::to_string(pid);
}

bool readSmallFile(const std::filesystem::path& path, std::string& text) {
    // Process files report a size of zero, so they are read to their end.
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    text.clear();
    std::array<char, 16 * 1024> buffer{};
    while (input && text.size() < 1024 * 1024) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        text.append(buffer.data(), static_cast<std::size_t>(input.gcount()));
    }
    return true;
}

std::vector<std::string> splitNul(std::string_view text) {
    std::vector<std::string> parts;
    while (!text.empty()) {
        const auto end = text.find('\0');
        parts.emplace_back(text.substr(0, end));
        if (end == std::string_view::npos) break;
        text.remove_prefix(end + 1);
    }
    return parts;
}

// The parent pid and start time from /proc/<pid>/stat; the command name in parentheses may hold spaces.
bool parseProcStat(std::string_view stat, std::uint64_t& parent, std::uint64_t& start) {
    const auto close = stat.rfind(')');
    if (close == std::string_view::npos) return false;
    stat.remove_prefix(close + 1);
    std::vector<std::string_view> fields;
    while (!stat.empty()) {
        const auto begin = stat.find_first_not_of(' ');
        if (begin == std::string_view::npos) break;
        stat.remove_prefix(begin);
        const auto end = stat.find(' ');
        fields.push_back(stat.substr(0, end));
        if (end == std::string_view::npos) break;
        stat.remove_prefix(end);
    }
    // Fields after the name start at the state, field 3; the parent is field 4 and the start time field 22.
    if (fields.size() < 20) return false;
    const auto number = [](std::string_view text, std::uint64_t& value) {
        const auto [ptr, error] = std::from_chars(text.data(), text.data() + text.size(), value);
        return error == std::errc{} && ptr == text.data() + text.size();
    };
    return number(fields[1], parent) && number(fields[19], start);
}

} // namespace

std::string_view agentProcessProvider(std::span<const std::string> args) {
    if (args.empty()) return {};
    if (const auto provider = providerForProgram(args[0]); !provider.empty()) return provider;
    const auto runtime = programName(args[0]);
    if (runtime != "node" && runtime != "bun" && runtime != "deno") return {};
    for (const auto& arg : args.subspan(1)) {
        if (arg.starts_with('-') || (runtime == "deno" && arg == "run")) continue;
        return providerForProgram(arg);
    }
    return {};
}

bool agentProcessPersists(std::string_view providerId, std::span<const std::string> args) {
    const std::string_view flag = providerId == "anthropic" ? "--no-session-persistence"
                                  : providerId == "openai"  ? "--ephemeral"
                                                            : "";
    if (flag.empty()) return true;
    // Arguments after "--" are prompt text.
    for (const auto& arg : args) {
        if (arg == "--") break;
        if (arg == flag) return false;
    }
    return true;
}

void recordAgentProcesses(AgentScanState& state, std::span<const AgentProcess> processes, TimePoint now) {
    std::unordered_map<std::string, std::string_view> providers;
    for (const auto& process : processes) {
        const auto provider = agentProcessProvider(process.args);
        if (!provider.empty()) providers[processKey(process.source, process.pid)] = provider;
    }
    std::map<std::string, ProcessAgentGroup> live;
    for (const auto& process : processes) {
        const auto found = providers.find(processKey(process.source, process.pid));
        if (found == providers.end()) continue;
        const auto provider = found->second;
        const auto parent = providers.find(processKey(process.source, process.parentPid));
        if (process.parentPid != 0 && parent != providers.end() && parent->second == provider) continue;
        if (!process.configDir.empty() && !process.unreadable) {
            auto folder = process.configDir / (provider == "anthropic" ? "projects" : "sessions");
            state.extraRoots[pathKey(folder)] = ExtraAgentRoot{std::string(provider), std::move(folder), now};
        }
        if (!process.unreadable && agentProcessPersists(provider, process.args)) continue;
        auto& group = live[std::string(provider) + "\n" + processKey(process.source, process.parentPid)];
        group.providerId = provider;
        ++group.count;
        group.seen = now;
    }
    for (auto& [key, group] : live) state.processAgents[key] = std::move(group);
    std::erase_if(state.processAgents, [&](const auto& group) { return group.second.seen < now - kRunningAgentWindow; });
}

std::vector<AgentProcess> listLinuxAgentProcesses(LinuxProcessCache& cache, const LinuxProcessSource& source) {
    std::vector<AgentProcess> result;
    std::set<std::uint64_t> present;
    std::error_code error;
    std::filesystem::directory_iterator it(source.root / "proc", error);
    if (error) return result;
    const std::filesystem::directory_iterator end;
    for (; it != end; it.increment(error)) {
        if (error) break;
        const auto& entry = *it;
        const auto name = fileName(entry.path());
        std::uint64_t pid = 0;
        const auto [ptr, parsed] = std::from_chars(name.data(), name.data() + name.size(), pid);
        if (parsed != std::errc{} || ptr != name.data() + name.size()) continue;
        std::error_code entryError;
        const auto written = entry.last_write_time(entryError);
        const auto modified = entryError ? std::string{} : std::to_string(written.time_since_epoch().count());
        present.insert(pid);
        auto& cached = cache.entries[pid];
        // A process seen once is read again on the next listing, in case it was a fork that had not yet run its CLI.
        const bool fresh = cached.modified.empty() || cached.modified != modified;
        if (fresh || !cached.settled) {
            const bool settled = !fresh;
            cached = {};
            cached.modified = modified;
            cached.settled = settled;
            std::string text;
            if (!readSmallFile(entry.path() / "cmdline", text)) continue;
            auto args = splitNul(text);
            const auto provider = agentProcessProvider(args);
            std::string environment;
            AgentProcess process{source.name, pid, 0, 0, std::move(args), {}, false};
            if (provider.empty() || !readSmallFile(entry.path() / "stat", text) ||
                !parseProcStat(text, process.parentPid, process.start) || !readSmallFile(entry.path() / "environ", environment)) {
                continue;
            }
            bool mine = false;
            const std::string_view configVariable = provider == "anthropic" ? "CLAUDE_CONFIG_DIR=" : "CODEX_HOME=";
            for (const auto& variable : splitNul(environment)) {
                if (variable.starts_with("HOME=")) {
                    mine = std::ranges::find(source.homes, std::string_view{variable}.substr(5)) != source.homes.end();
                } else if (variable.starts_with(configVariable) && variable.size() > configVariable.size() + 1 &&
                           variable[configVariable.size()] == '/') {
                    const auto value = std::string_view{variable}.substr(configVariable.size() + 1);
                    process.configDir = source.root / std::filesystem::path(std::u8string(value.begin(), value.end()));
                }
            }
            if (!mine) continue;
            cached.agent = true;
            cached.process = std::move(process);
        }
        if (cached.agent) result.push_back(cached.process);
    }
    std::erase_if(cache.entries, [&](const auto& cached) { return !present.contains(cached.first); });
    return result;
}

std::vector<RunningAgentCount> runningAgentCounts(const AgentScanState& state, TimePoint now) {
    const std::string local{kLocalSessionAccount};
    std::unordered_map<std::string, std::set<std::string>> sessionOrganizations;
    for (const auto& [path, owner] : state.claudeOwners) {
        const auto organization = claudeOrganization(owner);
        if (organization.empty()) continue;
        const auto session = claudeTranscriptSession(path);
        if (!session.empty()) sessionOrganizations[session].insert(organization);
    }
    std::map<std::pair<std::string, std::string>, int> counts;
    for (const auto& [path, file] : state.recent) {
        if (file.modified < now - kRunningAgentWindow) continue;
        std::string account = local;
        if (file.providerId == "anthropic") {
            const auto named = state.claudeOwners.find(path);
            const auto organization = named != state.claudeOwners.end() ? claudeOrganization(named->second) : std::string{};
            if (!organization.empty()) {
                account = organization;
            } else if (const auto session = sessionOrganizations.find(claudeTranscriptSession(path));
                       session != sessionOrganizations.end() && session->second.size() == 1) {
                account = *session->second.begin();
            }
        }
        ++counts[{file.providerId, std::move(account)}];
    }
    for (const auto& [key, group] : state.processAgents) {
        if (group.seen >= now - kRunningAgentWindow) counts[{group.providerId, local}] += group.count;
    }
    std::vector<RunningAgentCount> result;
    result.reserve(counts.size());
    for (const auto& [key, count] : counts) result.push_back(RunningAgentCount{key.first, key.second, count});
    return result;
}

namespace {

int countFor(const AgentHistorySegment& segment, std::string_view key) {
    if (key.empty()) {
        int total = 0;
        for (const auto& [account, count] : segment.counts) total += count;
        return total;
    }
    const auto found = segment.counts.find(std::string(key));
    return found == segment.counts.end() ? 0 : found->second;
}

bool validAgentKey(std::string_view key) {
    const auto slash = key.find('/');
    if (slash == 0 || slash == std::string_view::npos || slash + 1 == key.size()) return false;
    for (std::size_t i = 0; i < key.size(); ++i) {
        const char ch = key[i];
        if (i == slash) continue;
        const bool digit = ch >= '0' && ch <= '9';
        if (i > slash ? !digit : !(digit || (ch >= 'a' && ch <= 'z') || ch == '-' || ch == '_')) return false;
    }
    return true;
}

template <typename Number>
bool parseNumber(std::string_view text, Number& value) {
    const auto* end = text.data() + text.size();
    const auto [ptr, error] = std::from_chars(text.data(), end, value);
    return error == std::errc{} && ptr == end;
}

} // namespace

bool AgentHistory::record(TimePoint at, std::map<std::string, int> counts) {
    std::erase_if(counts, [](const auto& entry) { return entry.second <= 0; });
    if (!segments_.empty()) {
        auto& last = segments_.back();
        if (at < last.end) return false;
        if (last.counts == counts && at - last.end <= kAgentHistoryGap) {
            last.end = at;
            return false;
        }
    }
    segments_.push_back({at, at, std::move(counts)});
    return true;
}

void AgentHistory::prune(TimePoint now) {
    std::erase_if(segments_, [now](const AgentHistorySegment& segment) {
        return segment.end < now - kAgentHistorySpan || segment.start > now;
    });
}

std::vector<std::string> AgentHistory::accounts(TimePoint from) const {
    std::set<std::string> keys;
    for (const auto& segment : segments_) {
        if (segment.end < from) continue;
        for (const auto& [key, count] : segment.counts) keys.insert(key);
    }
    return {keys.begin(), keys.end()};
}

std::vector<std::vector<AgentStep>> AgentHistory::runs(std::string_view key, TimePoint from, TimePoint to) const {
    std::vector<std::vector<AgentStep>> result;
    std::vector<AgentStep> run;
    TimePoint heldUntil{};
    int held = 0;
    const auto close = [&] {
        if (run.empty()) return;
        run.push_back({std::min(heldUntil, to), held});
        if (run.back().at > run.front().at) result.push_back(std::move(run));
        run.clear();
    };
    for (const auto& segment : segments_) {
        if (segment.end < from) continue;
        if (segment.start > to) break;
        if (!run.empty() && segment.start - heldUntil > kAgentHistoryGap) close();
        held = countFor(segment, key);
        // A step changes where the new count was first seen; until then the earlier count held.
        run.push_back({std::max(segment.start, from), held});
        heldUntil = segment.end;
    }
    close();
    return result;
}

std::string serializeAgentHistory(const AgentHistory& history) {
    std::string text = "HLAH1\n";
    for (const auto& segment : history.segments_) {
        const auto start = std::chrono::duration_cast<std::chrono::seconds>(segment.start.time_since_epoch()).count();
        const auto end = std::chrono::duration_cast<std::chrono::seconds>(segment.end.time_since_epoch()).count();
        text += std::to_string(start) + ' ' + std::to_string(end);
        for (const auto& [key, count] : segment.counts) {
            if (!validAgentKey(key) || count <= 0) continue;
            text += ' ' + key + '=' + std::to_string(count);
        }
        text += '\n';
    }
    return text;
}

AgentHistory parseAgentHistory(std::string_view text) {
    AgentHistory history;
    std::size_t position = 0;
    const auto nextLine = [&](std::string_view& line) {
        if (position >= text.size()) return false;
        const auto end = text.find('\n', position);
        line = text.substr(position, end == std::string_view::npos ? std::string_view::npos : end - position);
        position = end == std::string_view::npos ? text.size() : end + 1;
        return true;
    };
    std::string_view line;
    if (!nextLine(line) || line != "HLAH1") return {};
    while (nextLine(line)) {
        if (line.empty()) continue;
        std::vector<std::string_view> fields;
        for (std::size_t at = 0; at <= line.size();) {
            const auto space = line.find(' ', at);
            fields.push_back(line.substr(at, space == std::string_view::npos ? std::string_view::npos : space - at));
            if (space == std::string_view::npos) break;
            at = space + 1;
        }
        std::int64_t start = 0;
        std::int64_t end = 0;
        if (fields.size() < 2 || !parseNumber(fields[0], start) || !parseNumber(fields[1], end) || end < start) return {};
        AgentHistorySegment segment;
        segment.start = TimePoint{std::chrono::seconds{start}};
        segment.end = TimePoint{std::chrono::seconds{end}};
        if (!history.segments_.empty() && segment.start < history.segments_.back().end) return {};
        for (std::size_t i = 2; i < fields.size(); ++i) {
            const auto equals = fields[i].find('=');
            int count = 0;
            if (equals == std::string_view::npos || !validAgentKey(fields[i].substr(0, equals))
                || !parseNumber(fields[i].substr(equals + 1), count) || count <= 0) {
                return {};
            }
            segment.counts[std::string(fields[i].substr(0, equals))] = count;
        }
        history.segments_.push_back(std::move(segment));
    }
    return history;
}

} // namespace hypelimits
