#include "token_sync.hpp"

#include "provider_parsing.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <ctime>
#include <format>
#include <string>
#include <utility>

namespace hypelimits {
namespace {

std::string escapeJson(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (const unsigned char ch : value) {
        if (ch == '"' || ch == '\\') {
            out.push_back('\\');
            out.push_back(static_cast<char>(ch));
        } else if (ch == '\n') {
            out += "\\n";
        } else {
            out.push_back(static_cast<char>(ch));
        }
    }
    return out;
}

std::string base64UrlDecode(std::string_view in) {
    std::string out;
    unsigned int buffer = 0;
    int bits = 0;
    for (const char ch : in) {
        int value = -1;
        if (ch >= 'A' && ch <= 'Z') value = ch - 'A';
        else if (ch >= 'a' && ch <= 'z') value = ch - 'a' + 26;
        else if (ch >= '0' && ch <= '9') value = ch - '0' + 52;
        else if (ch == '-' || ch == '+') value = 62;
        else if (ch == '_' || ch == '/') value = 63;
        else if (ch == '=') break;
        else return {};
        buffer = (buffer << 6) | static_cast<unsigned int>(value);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((buffer >> bits) & 0xFF));
        }
    }
    return out;
}

std::size_t skipJsonString(std::string_view json, std::size_t quote) {
    std::size_t i = quote + 1;
    while (i < json.size()) {
        if (json[i] == '\\') {
            i += 2;
            continue;
        }
        if (json[i] == '"') return i + 1;
        ++i;
    }
    return json.size();
}

std::optional<std::size_t> matchingBrace(std::string_view json, std::size_t open) {
    int depth = 0;
    for (std::size_t i = open; i < json.size();) {
        if (json[i] == '"') {
            i = skipJsonString(json, i);
            continue;
        }
        if (json[i] == '{') ++depth;
        else if (json[i] == '}') {
            --depth;
            if (depth == 0) return i;
        }
        ++i;
    }
    return std::nullopt;
}

std::size_t skipWs(std::string_view json, std::size_t i) {
    while (i < json.size() && (json[i] == ' ' || json[i] == '\t' || json[i] == '\r' || json[i] == '\n')) ++i;
    return i;
}

bool looksLikeObject(std::string_view json) {
    const auto i = skipWs(json, 0);
    return i < json.size() && json[i] == '{';
}

std::optional<std::size_t> findDepth1Key(std::string_view json, std::size_t open, std::size_t close, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    int depth = 0;
    for (std::size_t i = open + 1; i < close;) {
        if (json[i] == '"') {
            if (depth == 0 && json.substr(i, needle.size()) == needle) {
                const auto after = skipWs(json, i + needle.size());
                if (after < close && json[after] == ':') return i;
            }
            i = skipJsonString(json, i);
            continue;
        }
        if (json[i] == '{' || json[i] == '[') ++depth;
        else if (json[i] == '}' || json[i] == ']') --depth;
        ++i;
    }
    return std::nullopt;
}

std::size_t valueEnd(std::string_view json, std::size_t valueStart, std::size_t close) {
    std::size_t i = skipWs(json, valueStart);
    if (i >= close) return close;
    if (json[i] == '"') return skipJsonString(json, i);
    if (json[i] == '{') return matchingBrace(json, i).value_or(close) + 1;
    if (json[i] == '[') {
        int depth = 0;
        for (; i < close; ++i) {
            if (json[i] == '"') {
                i = skipJsonString(json, i) - 1;
                continue;
            }
            if (json[i] == '[') ++depth;
            else if (json[i] == ']') {
                --depth;
                if (depth == 0) return i + 1;
            }
        }
        return close;
    }
    while (i < close && json[i] != ',' && json[i] != '}' && json[i] != ']') ++i;
    return i;
}

std::string setObjectField(std::string json, std::size_t open, std::string_view key, std::string_view renderedValue) {
    const auto close = matchingBrace(json, open);
    if (!close) return json;
    if (const auto keyAt = findDepth1Key(json, open, *close, key)) {
        const auto colon = json.find(':', *keyAt + key.size() + 2);
        if (colon == std::string::npos || colon > *close) return json;
        const auto start = skipWs(json, colon + 1);
        const auto end = valueEnd(json, start, *close);
        json.replace(start, end - start, renderedValue);
        return json;
    }
    std::size_t insertAt = *close;
    bool empty = true;
    for (std::size_t i = open + 1; i < *close; ++i) {
        if (!std::isspace(static_cast<unsigned char>(json[i]))) {
            empty = false;
            break;
        }
    }
    const std::string insertion = std::string(empty ? "" : ",") + "\"" + std::string(key) + "\":" + std::string(renderedValue);
    json.insert(insertAt, insertion);
    return json;
}

std::string setStringField(std::string json, std::size_t open, std::string_view key, std::string_view value) {
    return setObjectField(std::move(json), open, key, "\"" + escapeJson(value) + "\"");
}

std::optional<std::pair<std::size_t, std::size_t>> nestedObject(std::string_view json, std::size_t parentOpen, std::string_view key) {
    const auto parentClose = matchingBrace(json, parentOpen);
    if (!parentClose) return std::nullopt;
    const auto keyAt = findDepth1Key(json, parentOpen, *parentClose, key);
    if (!keyAt) return std::nullopt;
    const auto colon = json.find(':', *keyAt + key.size() + 2);
    if (colon == std::string::npos) return std::nullopt;
    const auto open = skipWs(json, colon + 1);
    if (open >= json.size() || json[open] != '{') return std::nullopt;
    const auto close = matchingBrace(json, open);
    if (!close) return std::nullopt;
    return std::pair{open, *close};
}

// Grok CLI 1.0.9x keeps each sign-in as {"<issuer>::<client id>": {"key": ..., "refresh_token": ..., "expires_at": "<RFC 3339>"}}.
// Older builds (and HypeLimits) wrote access_token/refresh_token at the root. Prefers the auth.x.ai entry.
std::optional<std::pair<std::size_t, std::size_t>> grokLoginEntry(std::string_view json, std::size_t root) {
    const auto rootClose = matchingBrace(json, root);
    if (!rootClose) return std::nullopt;
    std::optional<std::pair<std::size_t, std::size_t>> found;
    int depth = 0;
    for (std::size_t i = root + 1; i < *rootClose;) {
        if (json[i] == '"') {
            const auto keyEnd = skipJsonString(json, i);
            if (depth == 0) {
                const auto name = json.substr(i + 1, keyEnd - i - 2);
                const auto colon = skipWs(json, keyEnd);
                if (colon < *rootClose && json[colon] == ':') {
                    const auto open = skipWs(json, colon + 1);
                    if (open < *rootClose && json[open] == '{') {
                        const auto close = matchingBrace(json, open);
                        if (!close) return found;
                        if (findDepth1Key(json, open, *close, "key") && name.find("::") != std::string_view::npos) {
                            if (name.starts_with("https://auth.x.ai::")) return std::pair{open, *close};
                            if (!found) found = std::pair{open, *close};
                        }
                        i = *close + 1;
                        continue;
                    }
                }
            }
            i = keyEnd;
            continue;
        }
        if (json[i] == '{' || json[i] == '[') ++depth;
        else if (json[i] == '}' || json[i] == ']') --depth;
        ++i;
    }
    return found;
}

std::optional<std::int64_t> timestampMs(std::string_view json, std::string_view key, std::size_t start) {
    const auto text = jsonString(json, key, start);
    if (!text) return std::nullopt;
    const auto at = parseTimestamp(*text);
    if (!at) return std::nullopt;
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(at->time_since_epoch()).count();
    // parseTimestamp keeps whole seconds; keep the milliseconds so a written-back value reads back unchanged.
    if (const auto t = text->find('T'); t != std::string::npos) {
        if (const auto dot = text->find('.', t); dot != std::string::npos) {
            int fraction = 0;
            int digits = 0;
            for (std::size_t i = dot + 1; i < text->size() && digits < 3 && std::isdigit(static_cast<unsigned char>((*text)[i])); ++i, ++digits) {
                fraction = fraction * 10 + ((*text)[i] - '0');
            }
            for (; digits < 3; ++digits) fraction *= 10;
            ms += fraction;
        }
    }
    return ms;
}

std::string rfc3339Ms(std::int64_t ms) {
    const std::time_t seconds = static_cast<std::time_t>(ms / 1000);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &seconds);
#else
    gmtime_r(&seconds, &utc);
#endif
    char rendered[32]{};
    std::strftime(rendered, sizeof(rendered), "%Y-%m-%dT%H:%M:%S", &utc);
    return std::format("{}.{:03}Z", rendered, static_cast<int>(((ms % 1000) + 1000) % 1000));
}

std::string ensureNestedObject(std::string json, std::size_t parentOpen, std::string_view key) {
    if (nestedObject(json, parentOpen, key)) return json;
    return setObjectField(std::move(json), parentOpen, key, "{}");
}

std::string accountNameInObject(std::string_view json, std::size_t open, std::size_t close) {
    for (const auto key : {"preferred_username", "username", "email", "email_address", "emailAddress",
                           "display_name", "displayName", "full_name", "name"}) {
        const auto at = findDepth1Key(json, open, close, key);
        if (!at) continue;
        const auto colon = json.find(':', *at + std::string_view(key).size() + 2);
        if (colon == std::string_view::npos) continue;
        const auto start = skipWs(json, colon + 1);
        if (start >= close || json[start] != '"') continue;
        const auto end = skipJsonString(json, start);
        if (end > close || json[end - 1] != '"') continue;
        std::string name;
        bool valid = true;
        auto hexUnit = [&](std::size_t& i) -> std::optional<unsigned int> {
            if (i + 4 >= end - 1) return std::nullopt;
            unsigned int value = 0;
            for (int digit = 0; digit < 4; ++digit) {
                const char ch = json[++i];
                value <<= 4;
                if (ch >= '0' && ch <= '9') value += ch - '0';
                else if (ch >= 'a' && ch <= 'f') value += ch - 'a' + 10;
                else if (ch >= 'A' && ch <= 'F') value += ch - 'A' + 10;
                else return std::nullopt;
            }
            return value;
        };
        for (auto i = start + 1; i + 1 < end; ++i) {
            unsigned int ch = static_cast<unsigned char>(json[i]);
            if (ch == '\\') {
                ch = static_cast<unsigned char>(json[++i]);
                if (ch == 'u') {
                    auto unit = hexUnit(i);
                    if (!unit) { valid = false; break; }
                    ch = *unit;
                    if (ch >= 0xd800 && ch <= 0xdbff) {
                        if (i + 2 >= end - 1 || json[i + 1] != '\\' || json[i + 2] != 'u') { valid = false; break; }
                        i += 2;
                        unit = hexUnit(i);
                        if (!unit || *unit < 0xdc00 || *unit > 0xdfff) { valid = false; break; }
                        ch = 0x10000 + ((ch - 0xd800) << 10) + (*unit - 0xdc00);
                    } else if (ch >= 0xdc00 && ch <= 0xdfff) { valid = false; break; }
                    if (ch >= 0x10000) name.push_back(static_cast<char>(0xf0 | (ch >> 18)));
                    if (ch >= 0x800) name.push_back(static_cast<char>((ch >= 0x10000 ? 0x80 : 0xe0) | ((ch >> 12) & 0x3f)));
                    if (ch >= 0x80) name.push_back(static_cast<char>((ch >= 0x800 ? 0x80 : 0xc0) | ((ch >> 6) & 0x3f)));
                    if (ch >= 0x80) { name.push_back(static_cast<char>(0x80 | (ch & 0x3f))); continue; }
                } else if (ch == 'n' || ch == 'r' || ch == 't' || ch == 'b' || ch == 'f') ch = ' ';
                else if (ch != '"' && ch != '\\' && ch != '/') { valid = false; break; }
            }
            name.push_back(ch < 0x20 || ch == 0x7f ? ' ' : static_cast<char>(ch));
        }
        const auto first = name.find_first_not_of(' ');
        if (valid && first != std::string::npos) return name.substr(first, name.find_last_not_of(' ') - first + 1);
    }
    return {};
}

std::optional<std::int64_t> parseExpiryMs(std::string_view json, std::size_t start) {
    for (const char* key : {"expiresAt", "expires_at", "expiry_date", "expires"}) {
        if (const auto value = jsonNumber(json, key, start)) {
            const auto n = static_cast<std::int64_t>(*value);
            if (n > 10'000'000'000LL) return n;
            if (n > 1'000'000'000LL) return n * 1000;
            return n;
        }
    }
    return std::nullopt;
}

TokenRecord parseFromObject(std::string_view json, std::size_t start) {
    TokenRecord record;
    record.idToken = jsonString(json, "id_token", start).value_or("");
    record.accessToken = jsonString(json, "accessToken", start).value_or(jsonString(json, "access_token", start).value_or(jsonString(json, "token", start).value_or(jsonString(json, "api_key", start).value_or(std::string{}))));
    record.refreshToken = jsonString(json, "refreshToken", start).value_or(jsonString(json, "refresh_token", start).value_or(std::string{}));
    record.accountId = jsonString(json, "account_id", start).value_or(jsonString(json, "chatgpt_account_id", start).value_or(std::string{}));
    record.teamId = jsonString(json, "team_id", start).value_or(jsonString(json, "teamId", start).value_or(std::string{}));
    record.expiresAtMs = parseExpiryMs(json, start);
    if (!record.expiresAtMs) {
        if (const auto expiry = jsonString(json, "expiry", start)) {
            if (const auto at = parseTimestamp(*expiry)) {
                record.expiresAtMs = std::chrono::duration_cast<std::chrono::milliseconds>(at->time_since_epoch()).count();
            }
        }
    }
    if (const auto last = jsonString(json, "last_refresh", start)) {
        if (const auto at = parseTimestamp(*last)) {
            record.observedAtMs = std::chrono::duration_cast<std::chrono::milliseconds>(at->time_since_epoch()).count();
        }
    } else if (const auto n = jsonNumber(json, "last_refresh", start)) {
        auto ms = static_cast<std::int64_t>(*n);
        if (ms > 0 && ms < 10'000'000'000LL) ms *= 1000;
        if (ms > 0) record.observedAtMs = ms;
    }
    return record;
}

std::string emptySkeleton(CliCredentialFormat format) {
    switch (format) {
    case CliCredentialFormat::ClaudeOauth: return "{\"claudeAiOauth\":{}}";
    case CliCredentialFormat::CodexTokens: return "{\"tokens\":{}}";
    case CliCredentialFormat::GrokAuth:
    case CliCredentialFormat::GeminiOauth:
    case CliCredentialFormat::KimiCredentials: return "{}";
    case CliCredentialFormat::VibeEnv: return "MISTRAL_API_KEY=\n";
    }
    return "{}";
}

std::string_view trimEnv(std::string_view value) {
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r')) value.remove_suffix(1);
    return value;
}

TokenRecord parseVibeEnv(std::string_view text) {
    TokenRecord record;
    std::size_t lineStart = 0;
    while (lineStart <= text.size()) {
        const auto end = text.find('\n', lineStart);
        auto line = trimEnv(text.substr(lineStart, end == std::string_view::npos ? std::string_view::npos : end - lineStart));
        lineStart = end == std::string_view::npos ? text.size() + 1 : end + 1;
        if (line.starts_with("export ")) line = trimEnv(line.substr(7));
        if (line.empty() || line.front() == '#') continue;
        const auto eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        const auto key = trimEnv(line.substr(0, eq));
        if (key != "MISTRAL_API_KEY") continue;
        auto value = trimEnv(line.substr(eq + 1));
        if (!value.empty() && (value.front() == '"' || value.front() == '\'')) {
            const char quote = value.front();
            if (const auto close = value.find(quote, 1); close != std::string_view::npos) value = value.substr(1, close - 1);
        } else if (const auto comment = value.find('#'); comment != std::string_view::npos) {
            value = trimEnv(value.substr(0, comment));
        }
        if (!value.empty()) record.accessToken = std::string(value);
    }
    return record;
}

std::string mergeVibeEnv(std::string_view existing, std::string_view token) {
    if (token.empty()) return std::string(existing);
    const bool quote = token.find_first_of(" #\t") != std::string_view::npos;
    const std::string rendered = quote ? "\"" + std::string(token) + "\"" : std::string(token);
    std::string out;
    bool replaced = false;
    std::size_t i = 0;
    while (i < existing.size()) {
        const auto end = existing.find('\n', i);
        const auto line = existing.substr(i, end == std::string_view::npos ? std::string_view::npos : end - i);
        const bool cr = !line.empty() && line.back() == '\r';
        const auto body = cr ? line.substr(0, line.size() - 1) : line;
        auto trimmed = body;
        while (!trimmed.empty() && (trimmed.front() == ' ' || trimmed.front() == '\t')) trimmed.remove_prefix(1);
        auto keyView = trimmed;
        const bool hasExport = keyView.starts_with("export ");
        if (hasExport) {
            keyView.remove_prefix(7);
            while (!keyView.empty() && (keyView.front() == ' ' || keyView.front() == '\t')) keyView.remove_prefix(1);
        }
        const auto eq = keyView.find('=');
        auto key = eq == std::string_view::npos ? std::string_view{} : keyView.substr(0, eq);
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.remove_suffix(1);
        if (key == "MISTRAL_API_KEY") {
            out.append(body.substr(0, body.size() - trimmed.size()));
            if (hasExport) out += "export ";
            out += "MISTRAL_API_KEY=";
            out += rendered;
            if (cr) out.push_back('\r');
            replaced = true;
        } else {
            out.append(line);
        }
        if (end == std::string_view::npos) break;
        out.push_back('\n');
        i = end + 1;
    }
    if (!replaced) {
        if (!out.empty() && out.back() != '\n') out.push_back('\n');
        out += "MISTRAL_API_KEY=";
        out += rendered;
        out.push_back('\n');
    }
    return out;
}

} // namespace

bool shouldBackgroundSyncProvider(bool enabled, bool allowOfficialCliImport) {
    return enabled && allowOfficialCliImport;
}

bool sameCredentialAccount(const TokenRecord& left, const TokenRecord& right) {
    if (!left.accountId.empty() && !right.accountId.empty()) return left.accountId == right.accountId;
    return (!left.refreshToken.empty() && left.refreshToken == right.refreshToken) ||
        (!left.accessToken.empty() && left.accessToken == right.accessToken);
}

bool cliLoginMayRecoverSlot(std::string_view slotIdentity, std::string_view loginIdentity, bool managed,
                            bool selectedSlot, bool ownedByOtherSlot) {
    if (!slotIdentity.empty()) return slotIdentity == loginIdentity;
    if (!managed) return true;
    return selectedSlot && !ownedByOtherSlot;
}

bool tokenChainContains(std::string_view chain, std::string_view fingerprint) {
    if (fingerprint.empty()) return false;
    while (!chain.empty()) {
        const auto comma = chain.find(',');
        if (chain.substr(0, comma) == fingerprint) return true;
        if (comma == std::string_view::npos) break;
        chain.remove_prefix(comma + 1);
    }
    return false;
}

std::string appendTokenFingerprint(std::string_view chain, std::string_view fingerprint, std::size_t limit) {
    if (fingerprint.empty() || fingerprint.find(',') != std::string_view::npos || tokenChainContains(chain, fingerprint)) {
        return std::string(chain);
    }
    std::string out(chain);
    if (!out.empty()) out.push_back(',');
    out += fingerprint;
    // Oldest entries go first: a CLI file that far behind is no longer recognizably this account's.
    for (auto count = static_cast<std::size_t>(std::ranges::count(out, ',')) + 1; count > limit; --count) {
        out.erase(0, out.find(',') + 1);
    }
    return out;
}

CliTargetAction selectedCliTargetAction(const TokenRecord& file, const TokenRecord& selected,
                                        bool fileHoldsEarlierToken, std::int64_t nowMs) {
    if (selected.accessToken.empty() || selected.refreshToken.empty()) return CliTargetAction::Keep;
    if (file.accessToken == selected.accessToken && file.refreshToken == selected.refreshToken) return CliTargetAction::Keep;
    if (fileHoldsEarlierToken || file.refreshToken == selected.refreshToken) return CliTargetAction::Write;
    if (file.accessToken.empty() || file.refreshToken.empty()) return CliTargetAction::Keep;
    return pickLatestValidToken(selected, file, nowMs) == TokenPick::Right ? CliTargetAction::AdoptIfSameAccount
                                                                         : CliTargetAction::Keep;
}

bool tokenRecordUsable(const TokenRecord& record, std::int64_t nowMs) {
    if (record.accessToken.empty() && record.refreshToken.empty()) return false;
    if (record.expiresAtMs && *record.expiresAtMs <= nowMs && record.refreshToken.empty()) return false;
    return true;
}

TokenPick pickLatestValidToken(const TokenRecord& left, const TokenRecord& right, std::int64_t nowMs) {
    const bool leftOk = tokenRecordUsable(left, nowMs);
    const bool rightOk = tokenRecordUsable(right, nowMs);
    if (!leftOk && !rightOk) return TokenPick::Tie;
    if (leftOk && !rightOk) return TokenPick::Left;
    if (!leftOk && rightOk) return TokenPick::Right;
    if (left.accessToken == right.accessToken && left.refreshToken == right.refreshToken) return TokenPick::Tie;
    if (left.observedAtMs && right.observedAtMs && *left.observedAtMs != *right.observedAtMs) {
        return *left.observedAtMs > *right.observedAtMs ? TokenPick::Left : TokenPick::Right;
    }
    if (left.expiresAtMs && right.expiresAtMs && *left.expiresAtMs != *right.expiresAtMs) {
        return *left.expiresAtMs > *right.expiresAtMs ? TokenPick::Left : TokenPick::Right;
    }
    if (left.observedAtMs && !right.observedAtMs) return TokenPick::Left;
    if (!left.observedAtMs && right.observedAtMs) return TokenPick::Right;
    if (!left.refreshToken.empty() && right.refreshToken.empty()) return TokenPick::Left;
    if (left.refreshToken.empty() && !right.refreshToken.empty()) return TokenPick::Right;
    return TokenPick::Tie;
}

std::size_t pickLatestValidTokenIndex(std::span<const TokenRecord> records, std::int64_t nowMs) {
    if (records.empty()) return 0;
    std::size_t best = 0;
    for (std::size_t i = 1; i < records.size(); ++i) {
        if (pickLatestValidToken(records[best], records[i], nowMs) == TokenPick::Right) best = i;
    }
    return best;
}

std::vector<std::string> cliHomeRelativePaths(std::string_view providerId) {
    if (providerId == "anthropic") return {".claude/.credentials.json"};
    if (providerId == "openai") return {".codex/auth.json"};
    if (providerId == "xai") return {".grok/auth.json"};
    if (providerId == "antigravity") {
        // agy stores the live login separately from the Gemini CLI oauth_creds.json file.
        return {".gemini/antigravity-cli/antigravity-oauth-token", ".gemini/oauth_creds.json",
                ".antigravity/oauth.json", ".antigravity/oauth_creds.json"};
    }
    if (providerId == "moonshot") {
        return {".kimi-code/credentials/kimi-code.json", ".kimi/credentials/kimi-code.json", ".kimi/credentials.json"};
    }
    if (providerId == "mistral") return {".vibe/.env"};
    return {};
}

std::string wslUserSettingKey(std::string_view distro, std::string_view user) {
    return std::format("WslUser.{}/{}", distro, user);
}

std::optional<CliCredentialFormat> cliFormatForProvider(std::string_view providerId) {
    if (providerId == "anthropic") return CliCredentialFormat::ClaudeOauth;
    if (providerId == "openai") return CliCredentialFormat::CodexTokens;
    if (providerId == "xai") return CliCredentialFormat::GrokAuth;
    if (providerId == "antigravity") return CliCredentialFormat::GeminiOauth;
    if (providerId == "moonshot") return CliCredentialFormat::KimiCredentials;
    if (providerId == "mistral") return CliCredentialFormat::VibeEnv;
    return std::nullopt;
}

TokenRecord parseCliTokenRecord(CliCredentialFormat format, std::string_view json) {
    if (format == CliCredentialFormat::VibeEnv) return parseVibeEnv(json);
    if (!looksLikeObject(json)) return {};
    const auto root = skipWs(json, 0);
    if (format == CliCredentialFormat::ClaudeOauth) {
        if (const auto nested = nestedObject(json, root, "claudeAiOauth")) {
            return parseFromObject(json, nested->first);
        }
    }
    if (format == CliCredentialFormat::GeminiOauth) {
        if (const auto nested = nestedObject(json, root, "token")) return parseFromObject(json, nested->first);
    }
    if (format == CliCredentialFormat::CodexTokens) {
        if (auto apiKey = jsonString(json, "OPENAI_API_KEY", root); apiKey && !apiKey->empty()) {
            TokenRecord key;
            key.accessToken = *apiKey;
            return key;
        }
        TokenRecord record;
        if (const auto nested = nestedObject(json, root, "tokens")) {
            record = parseFromObject(json, nested->first);
        } else {
            record = parseFromObject(json, root);
        }
        if (auto account = jsonString(json, "account_id", root)) record.accountId = *account;
        if (const auto last = jsonString(json, "last_refresh", root)) {
            if (const auto at = parseTimestamp(*last)) {
                record.observedAtMs = std::chrono::duration_cast<std::chrono::milliseconds>(at->time_since_epoch()).count();
            }
        }
        return record;
    }
    if (format == CliCredentialFormat::GrokAuth) {
        if (const auto entry = grokLoginEntry(json, root)) {
            const auto object = json.substr(entry->first, entry->second - entry->first + 1);
            TokenRecord record;
            record.accessToken = jsonString(object, "key", 0).value_or("");
            record.refreshToken = jsonString(object, "refresh_token", 0).value_or("");
            record.teamId = jsonString(object, "team_id", 0).value_or("");
            record.expiresAtMs = timestampMs(object, "expires_at", 0);
            if (!record.expiresAtMs) record.expiresAtMs = parseExpiryMs(object, 0);
            // create_time is when the CLI signed in or last refreshed, so it orders this login against others.
            record.observedAtMs = timestampMs(object, "create_time", 0);
            return record;
        }
    }
    return parseFromObject(json, root);
}

std::string chatgptAccountIdFromJwt(std::string_view token) {
    const auto first = token.find('.');
    if (first == std::string_view::npos) return {};
    const auto second = token.find('.', first + 1);
    if (second == std::string_view::npos) return {};
    const auto payload = base64UrlDecode(token.substr(first + 1, second - first - 1));
    return jsonString(payload, "chatgpt_account_id").value_or(std::string{});
}

std::string accountNameFromJson(std::string_view json) {
    const auto root = skipWs(json, 0);
    if (root >= json.size() || json[root] != '{') return {};
    const auto close = matchingBrace(json, root);
    if (!close) return {};
    if (auto name = accountNameInObject(json, root, *close); !name.empty()) return name;
    // Restrict nested searches to user objects; organization names must never label a login.
    for (const auto key : {"account", "user", "profile", "oauthAccount", "https://api.openai.com/profile"}) {
        if (const auto object = nestedObject(json, root, key)) {
            if (auto name = accountNameInObject(json, object->first, object->second); !name.empty()) return name;
        }
    }
    return {};
}

std::string accountNameFromJwt(std::string_view token) {
    const auto first = token.find('.');
    if (first == std::string_view::npos) return {};
    const auto second = token.find('.', first + 1);
    if (second == std::string_view::npos) return {};
    return accountNameFromJson(base64UrlDecode(token.substr(first + 1, second - first - 1)));
}

namespace {

bool googleOauthChar(unsigned char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '-' || ch == '_';
}

} // namespace

void scanAntigravityBinary(std::string_view bytes, AntigravityBinaryScan& found) {
    constexpr std::string_view kSecretMarker = "generateContentGOCSPX-";
    constexpr std::string_view kClientSuffix = ".apps.googleusercontent.com";
    if (found.secret.empty()) {
        std::size_t pos = 0;
        while ((pos = bytes.find(kSecretMarker, pos)) != std::string_view::npos) {
            if (pos + kSecretMarker.size() + 28 <= bytes.size()) {
                const auto body = bytes.substr(pos + kSecretMarker.size(), 28);
                if (std::ranges::all_of(body, [](char ch) { return googleOauthChar(static_cast<unsigned char>(ch)); })) {
                    found.secret = "GOCSPX-";
                    found.secret.append(body);
                    break;
                }
            }
            pos += kSecretMarker.size();
        }
    }
    std::size_t pos = 0;
    while ((pos = bytes.find(kClientSuffix, pos)) != std::string_view::npos) {
        std::size_t begin = pos;
        while (begin > 0 && googleOauthChar(static_cast<unsigned char>(bytes[begin - 1]))) --begin;
        const auto body = bytes.substr(begin, pos - begin);
        const auto hyphen = body.rfind('-');
        if (hyphen != std::string_view::npos && hyphen >= 6) {
            std::size_t project = hyphen;
            while (project > 0 && bytes[begin + project - 1] >= '0' && bytes[begin + project - 1] <= '9') --project;
            if (hyphen - project >= 6 && body.size() >= hyphen + 9) {
                const auto id = std::string(body.substr(project)) + std::string(kClientSuffix);
                if (std::ranges::find(found.clientIds, id) == found.clientIds.end()) found.clientIds.push_back(id);
            }
        }
        pos += kClientSuffix.size();
    }
}

std::vector<AntigravityBinaryClient> antigravityClientsFromScan(const AntigravityBinaryScan& found) {
    if (found.secret.empty()) return {};
    std::vector<AntigravityBinaryClient> clients;
    clients.reserve(found.clientIds.size());
    // Put agy's consumer desktop client first so browser sign-in pairs it with the consumer secret
    // instead of another client ID that happens to sort earlier in the binary.
    for (const auto& id : found.clientIds) {
        if (id == kAntigravityDesktopClientId) clients.push_back({id, found.secret});
    }
    for (const auto& id : found.clientIds) {
        if (id != kAntigravityDesktopClientId) clients.push_back({id, found.secret});
    }
    return clients;
}

std::vector<AntigravityBinaryClient> antigravityClientsInBinary(std::string_view bytes) {
    AntigravityBinaryScan found;
    scanAntigravityBinary(bytes, found);
    return antigravityClientsFromScan(found);
}

std::string mergeCliCredentialJson(CliCredentialFormat format, std::string_view existingJson, const TokenRecord& winner) {
    if (format == CliCredentialFormat::VibeEnv) return mergeVibeEnv(existingJson, winner.accessToken);
    std::string json = looksLikeObject(existingJson) ? std::string(existingJson) : emptySkeleton(format);
    auto root = skipWs(json, 0);
    if (root >= json.size() || json[root] != '{' || !matchingBrace(json, root)) {
        json = emptySkeleton(format);
        root = 0;
    }

    if (format == CliCredentialFormat::ClaudeOauth) {
        json = ensureNestedObject(std::move(json), root, "claudeAiOauth");
        root = skipWs(json, 0);
        const auto nested = nestedObject(json, root, "claudeAiOauth");
        if (!nested) return json;
        json = setStringField(std::move(json), nested->first, "accessToken", winner.accessToken);
        json = setStringField(std::move(json), nested->first, "refreshToken", winner.refreshToken);
        json = setObjectField(std::move(json), nested->first, "expiresAt", winner.expiresAtMs ? std::to_string(*winner.expiresAtMs) : "null");
        return json;
    }

    if (format == CliCredentialFormat::CodexTokens) {
        if (winner.refreshToken.empty() && winner.accessToken.starts_with("sk-")) {
            json = setStringField(std::move(json), root, "auth_mode", "apikey");
            json = setStringField(std::move(json), root, "OPENAI_API_KEY", winner.accessToken);
            json = setObjectField(std::move(json), root, "tokens", "null");
            json = setObjectField(std::move(json), root, "account_id", "null");
            return json;
        }
        json = setStringField(std::move(json), root, "auth_mode", "chatgpt");
        json = setObjectField(std::move(json), root, "OPENAI_API_KEY", "null");
        json = ensureNestedObject(std::move(json), root, "tokens");
        root = skipWs(json, 0);
        const auto nested = nestedObject(json, root, "tokens");
        if (!nested) return json;
        // Codex reads its ChatGPT account from account_id at startup, so take it from the tokens' own claim
        // when the record lacks one. The file's previous id is never reused: it may belong to another login.
        std::string accountId = winner.accountId;
        if (accountId.empty()) accountId = chatgptAccountIdFromJwt(winner.accessToken);
        if (accountId.empty()) accountId = chatgptAccountIdFromJwt(winner.idToken);
        json = setStringField(std::move(json), nested->first, "id_token", winner.idToken);
        json = setStringField(std::move(json), nested->first, "account_id", accountId);
        json = setStringField(std::move(json), nested->first, "access_token", winner.accessToken);
        json = setStringField(std::move(json), nested->first, "refresh_token", winner.refreshToken);
        json = setStringField(std::move(json), skipWs(json, 0), "account_id", accountId);
        // Keep last_refresh describing these tokens; a stale value makes an older login look newer than it is.
        if (winner.observedAtMs) {
            const auto at = std::chrono::sys_time<std::chrono::milliseconds>(std::chrono::milliseconds(*winner.observedAtMs));
            json = setStringField(std::move(json), skipWs(json, 0), "last_refresh", std::format("{:%FT%T}Z", at));
        }
        return json;
    }

    if (format == CliCredentialFormat::GeminiOauth) {
        if (const auto nested = nestedObject(json, root, "token")) {
            json = setStringField(std::move(json), nested->first, "access_token", winner.accessToken);
            json = setStringField(std::move(json), nested->first, "refresh_token", winner.refreshToken);
            if (winner.expiresAtMs) {
                const std::time_t seconds = static_cast<std::time_t>(*winner.expiresAtMs / 1000);
                std::tm utc{};
#if defined(_WIN32)
                gmtime_s(&utc, &seconds);
#else
                gmtime_r(&seconds, &utc);
#endif
                char rendered[32]{};
                std::strftime(rendered, sizeof(rendered), "%Y-%m-%dT%H:%M:%SZ", &utc);
                json = setStringField(std::move(json), nested->first, "expiry", rendered);
            }
            return json;
        }
    }
    if (format == CliCredentialFormat::GrokAuth) {
        if (const auto entry = grokLoginEntry(json, root)) {
            // Keep the CLI's own layout and profile fields; only the token fields change.
            const auto open = entry->first;
            json = setStringField(std::move(json), open, "key", winner.accessToken);
            json = setStringField(std::move(json), open, "refresh_token", winner.refreshToken);
            if (winner.expiresAtMs) json = setStringField(std::move(json), open, "expires_at", rfc3339Ms(*winner.expiresAtMs));
            if (winner.observedAtMs) json = setStringField(std::move(json), open, "create_time", rfc3339Ms(*winner.observedAtMs));
            if (!winner.teamId.empty()) json = setStringField(std::move(json), open, "team_id", winner.teamId);
            return json;
        }
    }
    json = setStringField(std::move(json), root, "access_token", winner.accessToken);
    json = setStringField(std::move(json), root, "refresh_token", winner.refreshToken);
    if (format == CliCredentialFormat::GeminiOauth) {
        json = setObjectField(std::move(json), root, "expiry_date", winner.expiresAtMs ? std::to_string(*winner.expiresAtMs) : "null");
    }
    if (format == CliCredentialFormat::GrokAuth) {
        json = setObjectField(std::move(json), root, "expires_at", winner.expiresAtMs ? std::to_string(*winner.expiresAtMs) : "null");
    }
    if (format == CliCredentialFormat::KimiCredentials) {
        // kimi-cli compares expires_at with time.time(), so it is seconds; milliseconds would look valid forever.
        json = setObjectField(std::move(json), root, "expires_at", winner.expiresAtMs ? std::to_string(*winner.expiresAtMs / 1000) : "null");
    }
    json = setStringField(std::move(json), root, "account_id", winner.accountId);
    json = setStringField(std::move(json), root, "team_id", winner.teamId);
    return json;
}

} // namespace hypelimits
