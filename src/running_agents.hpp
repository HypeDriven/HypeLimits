#pragma once

#include "model.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace hypelimits {

// An agent counts as running while its transcript was written within this window.
inline constexpr std::chrono::minutes kRunningAgentWindow{10};

// One CLI agent: a main session or a subagent. Path is a filesystem path, never log text.
struct AgentFile {
    std::string providerId;
    // The agent's transcript, or for Mistral Vibe its session folder.
    std::string path;
    TimePoint modified{};
};

// The latest organizations a Claude transcript named, read up to offset, which ends on a whole line.
struct ClaudeTranscriptOwner {
    std::uint64_t offset{0};
    std::string credential;
    std::string owner;
};

// A running process that may be an agent CLI. Source names where it runs ("windows" or a WSL distro), so pids
// from different systems never meet. Start tells a reused pid apart.
struct AgentProcess {
    std::string source;
    std::uint64_t pid{0};
    std::uint64_t parentPid{0};
    std::uint64_t start{0};
    std::vector<std::string> args;
    // CLAUDE_CONFIG_DIR for Claude or CODEX_HOME for Codex, as this app opens it, when the process sets one.
    std::filesystem::path configDir;
    // The process could not be opened, so neither its command line nor its transcripts can be read.
    bool unreadable{false};
};

// Agents seen only as processes: ones that write no transcript, or whose transcripts this app cannot read. Agents
// one parent ran are one group, so a script that calls the CLI once per turn counts as one agent, not one per call.
struct ProcessAgentGroup {
    std::string providerId;
    int count{0};
    TimePoint seen{};
};

// A transcript folder named by a running agent's CLAUDE_CONFIG_DIR or CODEX_HOME.
struct ExtraAgentRoot {
    std::string providerId;
    std::filesystem::path folder;
    TimePoint seen{};
};

// Folders that held an agent written within the last day, so a light scan lists only those, plus every folder
// whose own time shows a new entry within the window. Paths are filesystem paths, never log text or credentials.
struct AgentScanState {
    std::unordered_map<std::string, TimePoint> hotFolders;
    std::unordered_map<std::string, AgentFile> recent;
    // What each running Claude transcript has said so far about who it runs on.
    std::unordered_map<std::string, ClaudeTranscriptOwner> claudeOwners;
    // Keyed by provider id and "<source>:<parent pid>".
    std::map<std::string, ProcessAgentGroup> processAgents;
    // Keyed by folder path; dropped a day after the last process that named it.
    std::map<std::string, ExtraAgentRoot> extraRoots;
};

// "anthropic" for a Claude Code process, "openai" for a Codex one, else empty. Looks at the program, or the script
// a node, bun, or deno program runs, never at later arguments, so a command that only mentions a CLI is not one.
[[nodiscard]] std::string_view agentProcessProvider(std::span<const std::string> args);
// Whether the process writes a transcript: not with Claude's --no-session-persistence or Codex's --ephemeral.
[[nodiscard]] bool agentProcessPersists(std::string_view providerId, std::span<const std::string> args);

// Records one listing of running processes. An agent process run by another agent process of the same CLI is its
// wrapper's child and is skipped. Agents that write no transcript, or could not be opened, are counted by process;
// a config folder an agent names is added to the transcript scan.
void recordAgentProcesses(AgentScanState& state, std::span<const AgentProcess> processes, TimePoint now);

// What each process already listed turned out to be, so a later listing reads only new processes.
struct LinuxProcessCache {
    struct Entry {
        std::string modified;
        bool settled{false};
        bool agent{false};
        AgentProcess process;
    };
    std::unordered_map<std::uint64_t, Entry> entries;
};

// A Linux system whose processes this app can read, such as a WSL distro.
struct LinuxProcessSource {
    std::string name;
    // The system's "/" as this app opens it.
    std::filesystem::path root;
    // HOME values whose processes count; another user's agents are left out.
    std::vector<std::string> homes;
};

// Lists the Claude Code and Codex processes under root/proc whose HOME is one of the source's homes. Reads a
// process's command line once; reads its stat and environment only when it is an agent CLI.
[[nodiscard]] std::vector<AgentProcess> listLinuxAgentProcesses(LinuxProcessCache& cache, const LinuxProcessSource& source);

struct RunningAgentCount {
    std::string providerId;
    // A Claude organization id, or "local" for an agent that belongs to no one login.
    std::string accountId;
    int count{0};
};

// Lists Claude Code, Codex, Grok, Kimi Code, Antigravity, and Mistral Vibe agent transcripts under each home.
// A full scan lists every session folder and starts the state over. A light scan lists only the hot folders and
// folders whose own modified time falls within the window. Reads only the lines a running Claude transcript gained
// since the last scan, for its organization. Also lists the extra roots running agents named. Returns false when no
// home could be listed.
bool scanAgentFiles(AgentScanState& state, std::span<const std::filesystem::path> homes, TimePoint now, bool full);

// Agents written within the window, counted per provider and, for Claude, per organization: the latest credential
// organization the transcript names, else its latest session owner. A Claude transcript that names neither takes its
// session's when the session names exactly one. Process agents seen within the window count as local.
[[nodiscard]] std::vector<RunningAgentCount> runningAgentCounts(const AgentScanState& state, TimePoint now);

// How far back the agents graph reaches.
inline constexpr std::chrono::hours kAgentHistorySpan{24};
// Scans further apart than this mean the app was not watching, so the graph leaves a gap rather than guess.
inline constexpr std::chrono::minutes kAgentHistoryGap{5};

// One stretch of scans that all saw the same counts. Keys are "<provider id>/<account slot>"; an account with no
// running agent is left out. Holds no paths, log text, account names, or credentials.
struct AgentHistorySegment {
    TimePoint start{};
    TimePoint end{};
    std::map<std::string, int> counts;
};

// A point of a step line: the count holds from here to the next point.
struct AgentStep {
    TimePoint at{};
    int count{0};
};

class AgentHistory {
public:
    // Records one scan's counts. Returns true when it started a new segment rather than extending the last one.
    // A scan older than the latest recorded one is ignored.
    bool record(TimePoint at, std::map<std::string, int> counts);
    // Drops what ended before the graph's span, and anything recorded after now, which a clock change can leave.
    void prune(TimePoint now);
    [[nodiscard]] const std::vector<AgentHistorySegment>& segments() const { return segments_; }
    // Every account that had a running agent in a segment that ends at or after from.
    [[nodiscard]] std::vector<std::string> accounts(TimePoint from) const;
    // The step line for one account, or for the total of every account when key is empty, clipped to [from, to].
    // Each run ends with a point that closes its last step; a new run starts after a gap in the scans.
    [[nodiscard]] std::vector<std::vector<AgentStep>> runs(std::string_view key, TimePoint from, TimePoint to) const;

    friend std::string serializeAgentHistory(const AgentHistory& history);
    friend AgentHistory parseAgentHistory(std::string_view text);

private:
    std::vector<AgentHistorySegment> segments_;
};

[[nodiscard]] std::string serializeAgentHistory(const AgentHistory& history);
// Malformed text gives an empty history.
[[nodiscard]] AgentHistory parseAgentHistory(std::string_view text);

} // namespace hypelimits
