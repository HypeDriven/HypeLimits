#include "provider_parsing.hpp"

#ifdef _MSC_VER
#pragma warning(disable : 4996)
#endif

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string>

namespace hypelimits {
namespace {

std::optional<double> numberAt(std::string_view json, std::string_view key, std::size_t start) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const auto keyAt = json.find(needle, start);
    if (keyAt == std::string_view::npos) return std::nullopt;
    auto at = json.find(':', keyAt + needle.size());
    if (at == std::string_view::npos) return std::nullopt;
    ++at;
    while (at < json.size() && (json[at] == ' ' || json[at] == '\t' || json[at] == '\r' || json[at] == '\n' || json[at] == '"')) ++at;
    std::string tail(json.substr(at, 64));
    char* end{};
    const double value = std::strtod(tail.c_str(), &end);
    if (end == tail.c_str() || !std::isfinite(value)) return std::nullopt;
    return value;
}

std::optional<double> objectNumber(std::string_view json, std::string_view key, std::size_t start) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const auto keyAt = json.find(needle, start);
    if (keyAt == std::string_view::npos) return std::nullopt;
    if (const auto direct = numberAt(json, key, keyAt)) return direct;
    return numberAt(json, "val", keyAt);
}

std::string stringAt(std::string_view json, std::string_view key, std::size_t start) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const auto keyAt = json.find(needle, start);
    if (keyAt == std::string_view::npos) return {};
    const auto colon = json.find(':', keyAt + needle.size());
    if (colon == std::string_view::npos) return {};
    const auto first = json.find('"', colon + 1);
    if (first == std::string_view::npos) return {};
    const auto last = json.find('"', first + 1);
    if (last == std::string_view::npos) return {};
    return std::string(json.substr(first + 1, last - first - 1));
}

bool looksLikeUnix(std::string_view value) {
    if (value.empty()) return false;
    std::size_t i = 0;
    if (value[0] == '-') return false;
    for (; i < value.size(); ++i) {
        if (value[i] < '0' || value[i] > '9') return false;
    }
    return i >= 9;
}

TimePoint fromUtcTm(std::tm utc) {
#ifdef _WIN32
    const std::time_t raw = _mkgmtime(&utc);
#else
    const std::time_t raw = timegm(&utc);
#endif
    if (raw == static_cast<std::time_t>(-1)) return {};
    return std::chrono::system_clock::from_time_t(raw);
}

UsageWindow percentWindow(double usedPercent, std::optional<TimePoint> reset) {
    usedPercent = std::clamp(usedPercent, 0.0, 100.0);
    return UsageWindow{usedPercent, 100.0, "%", reset};
}

// The object a key (or an opening brace) at start begins. Empty when the value is null or anything else, so a search
// inside the result can't read a neighbouring object's fields.
std::string_view objectAt(std::string_view json, std::size_t start) {
    if (start >= json.size()) return {};
    std::size_t open = start;
    if (json[open] != '{') {
        const auto colon = json.find(':', start);
        if (colon == std::string_view::npos) return {};
        open = json.find_first_not_of(" \t\r\n", colon + 1);
        if (open == std::string_view::npos || json[open] != '{') return {};
    }
    int depth = 0;
    bool inString = false;
    bool escaped = false;
    for (std::size_t i = open; i < json.size(); ++i) {
        const char ch = json[i];
        if (inString) {
            if (escaped) escaped = false;
            else if (ch == '\\') escaped = true;
            else if (ch == '"') inString = false;
        } else if (ch == '"') {
            inString = true;
        } else if (ch == '{') {
            ++depth;
        } else if (ch == '}' && --depth == 0) {
            return json.substr(open, i - open + 1);
        }
    }
    return json.substr(open);
}

std::optional<UsageWindow> windowFromObject(std::string_view json, std::size_t start) {
    const auto slice = objectAt(json, start);
    if (slice.empty()) return std::nullopt;
    std::optional<double> used = numberAt(slice, "used_percent", 0);
    if (!used) used = numberAt(slice, "utilization", 0);
    if (!used) used = numberAt(slice, "percent", 0);
    if (!used) used = numberAt(slice, "used", 0);
    std::optional<double> capacity = numberAt(slice, "limit", 0);
    if (!capacity) capacity = numberAt(slice, "capacity", 0);
    if (!used || *used < 0.0) return std::nullopt;
    auto reset = parseTimestamp(stringAt(slice, "resets_at", 0));
    if (!reset) reset = parseTimestamp(stringAt(slice, "reset_at", 0));
    if (!reset) reset = parseTimestamp(stringAt(slice, "resetTime", 0));
    if (!reset) {
        if (const auto unix = numberAt(slice, "reset_at", 0)) reset = parseTimestamp(std::to_string(static_cast<long long>(*unix)));
    }
    if (capacity && *capacity > 0.0 && *used <= *capacity * 2.0 && *capacity != 100.0) {
        return UsageWindow{*used, *capacity, "requests", reset};
    }
    return percentWindow(*used, reset);
}

bool boolAt(std::string_view json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const auto keyAt = json.find(needle);
    if (keyAt == std::string_view::npos) return false;
    auto at = json.find(':', keyAt + needle.size());
    if (at == std::string_view::npos) return false;
    ++at;
    while (at < json.size() && (json[at] == ' ' || json[at] == '\t' || json[at] == '\r' || json[at] == '\n')) ++at;
    if (!json.substr(at).starts_with("true")) return false;
    if (at + 4 >= json.size()) return true;
    const char next = json[at + 4];
    return next == ',' || next == '}' || next == ' ' || next == '\n' || next == '\r' || next == '\t';
}

// A string field of the outermost object. Nested objects, including an organization name, are skipped.
std::optional<std::string> topLevelString(std::string_view json, std::string_view key) {
    std::size_t i = 0;
    while (i < json.size() && (json[i] == ' ' || json[i] == '\t' || json[i] == '\r' || json[i] == '\n')) ++i;
    if (i >= json.size() || json[i] != '{') return std::nullopt;
    int depth = 0;
    bool inString = false;
    bool escaped = false;
    for (; i < json.size(); ++i) {
        const char ch = json[i];
        if (inString) {
            if (escaped) escaped = false;
            else if (ch == '\\') escaped = true;
            else if (ch == '"') inString = false;
            continue;
        }
        if (ch == '"') {
            bool esc = false;
            std::size_t end = std::string_view::npos;
            for (std::size_t j = i + 1; j < json.size(); ++j) {
                if (esc) { esc = false; continue; }
                if (json[j] == '\\') { esc = true; continue; }
                if (json[j] == '"') { end = j; break; }
            }
            if (end == std::string_view::npos) return std::nullopt;
            std::size_t previous = i;
            while (previous > 0 && (json[previous - 1] == ' ' || json[previous - 1] == '\t' || json[previous - 1] == '\r' || json[previous - 1] == '\n')) --previous;
            const bool keyPosition = previous > 0 && (json[previous - 1] == '{' || json[previous - 1] == ',');
            if (depth == 1 && keyPosition && json.substr(i + 1, end - i - 1) == key) {
                std::size_t k = end + 1;
                while (k < json.size() && (json[k] == ' ' || json[k] == '\t' || json[k] == '\r' || json[k] == '\n')) ++k;
                if (k < json.size() && json[k] == ':') {
                    ++k;
                    while (k < json.size() && (json[k] == ' ' || json[k] == '\t' || json[k] == '\r' || json[k] == '\n')) ++k;
                    if (k < json.size() && json[k] == '"') {
                        bool valueEsc = false;
                        for (std::size_t j = k + 1; j < json.size(); ++j) {
                            if (valueEsc) { valueEsc = false; continue; }
                            if (json[j] == '\\') { valueEsc = true; continue; }
                            if (json[j] == '"') return std::string(json.substr(k + 1, j - k - 1));
                        }
                    }
                }
            }
            i = end;
            continue;
        }
        if (ch == '{' || ch == '[') ++depth;
        else if ((ch == '}' || ch == ']') && depth > 0) --depth;
    }
    return std::nullopt;
}

std::string mistralCurrency(std::string code) {
    for (char& ch : code) {
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    }
    if (code == "EUR") return "€";
    if (code == "USD") return "$";
    return code;
}

// One monthly currency allowance. A missing or non-positive initial budget is not an allowance.
std::optional<UsageWindow> mistralBudgetWindow(std::string_view object) {
    if (object.empty()) return std::nullopt;
    const auto percentage = numberAt(object, "usage_percentage", 0);
    const auto initial = numberAt(object, "initial_budget", 0);
    if (!percentage || !initial || *initial <= 0.0) return std::nullopt;
    UsageWindow window;
    window.capacity = *initial;
    window.used = *initial * std::max(0.0, *percentage) / 100.0;
    window.currency = mistralCurrency(stringAt(object, "currency", 0));
    window.unit = window.currency;
    window.resetAt = parseTimestamp(stringAt(object, "reset_at", 0));
    window.payAsYouGo = boolAt(object, "payg_enabled");
    return window;
}

} // namespace

std::optional<std::string> jsonString(std::string_view json, std::string_view key, std::size_t start) {
    auto value = stringAt(json, key, start);
    if (value.empty()) return std::nullopt;
    return value;
}

std::optional<double> jsonNumber(std::string_view json, std::string_view key, std::size_t start) {
    return numberAt(json, key, start);
}

std::optional<LoopbackCallback> parseLoopbackCallback(std::string_view request, std::string_view path) {
    if (!request.starts_with("GET ")) return std::nullopt;
    request.remove_prefix(4);
    const auto space = request.find(' ');
    const auto target = request.substr(0, space);
    const auto question = target.find('?');
    if (target.substr(0, question) != path) return std::nullopt;
    if (question == std::string_view::npos) return std::nullopt;
    const auto decode = [](std::string_view raw) -> std::optional<std::string> {
        std::string out;
        for (std::size_t i = 0; i < raw.size(); ++i) {
            if (raw[i] == '+') {
                out.push_back(' ');
            } else if (raw[i] == '%') {
                if (i + 2 >= raw.size()) return std::nullopt;
                int value = 0;
                for (std::size_t j = i + 1; j <= i + 2; ++j) {
                    const char ch = raw[j];
                    value <<= 4;
                    if (ch >= '0' && ch <= '9') value |= ch - '0';
                    else if (ch >= 'a' && ch <= 'f') value |= ch - 'a' + 10;
                    else if (ch >= 'A' && ch <= 'F') value |= ch - 'A' + 10;
                    else return std::nullopt;
                }
                out.push_back(static_cast<char>(value));
                i += 2;
            } else {
                out.push_back(raw[i]);
            }
        }
        return out;
    };
    LoopbackCallback result;
    auto query = target.substr(question + 1);
    while (!query.empty()) {
        const auto amp = query.find('&');
        const auto pair = query.substr(0, amp);
        query = amp == std::string_view::npos ? std::string_view{} : query.substr(amp + 1);
        const auto eq = pair.find('=');
        if (eq == std::string_view::npos) continue;
        auto value = decode(pair.substr(eq + 1));
        if (!value) return std::nullopt;
        const auto key = pair.substr(0, eq);
        if (key == "code") result.code = std::move(*value);
        else if (key == "state") result.state = std::move(*value);
        else if (key == "error") result.error = std::move(*value);
    }
    if (result.code.empty() && result.error.empty()) return std::nullopt;
    return result;
}

std::optional<std::chrono::seconds> parseRetryAfter(std::string_view value, TimePoint receivedAt) {
    using namespace std::chrono;
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r' || value.back() == '\n')) value.remove_suffix(1);
    if (value.empty()) return std::nullopt;
    if (std::ranges::all_of(value, [](char c) { return c >= '0' && c <= '9'; })) {
        seconds::rep delay{};
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), delay);
        return parsed.ec == std::errc::result_out_of_range ? seconds::max() : seconds{delay};
    }
    std::istringstream input{std::string(value)};
    input.imbue(std::locale::classic());
    std::tm date{};
    input >> std::get_time(&date, "%a, %d %b %Y %H:%M:%S GMT");
    if (input.fail() || input.peek() != std::char_traits<char>::eof()) return std::nullopt;
    const year_month_day day{year{date.tm_year + 1900}, month{static_cast<unsigned>(date.tm_mon + 1)},
                             std::chrono::day{static_cast<unsigned>(date.tm_mday)}};
    if (!day.ok() || date.tm_hour > 23 || date.tm_min > 59 || date.tm_sec > 60) return std::nullopt;
    const auto deadline = sys_days{day} + hours{date.tm_hour} + minutes{date.tm_min} + seconds{date.tm_sec};
    return std::max(seconds::zero(), deadline - floor<seconds>(receivedAt));
}

std::optional<TimePoint> parseTimestamp(std::string_view value) {
    if (value.empty()) return std::nullopt;
    if (looksLikeUnix(value)) {
        auto seconds = std::strtoll(std::string(value).c_str(), nullptr, 10);
        if (seconds <= 0) return std::nullopt;
        if (seconds >= 100000000000LL) seconds /= 1000; // A 12+ digit stamp is milliseconds.
        return TimePoint{std::chrono::seconds{seconds}};
    }
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (std::sscanf(std::string(value).c_str(), "%d-%d-%dT%d:%d:%d", &year, &month, &day, &hour, &minute, &second) < 3) { // NOLINT
        return std::nullopt;
    }
    std::tm utc{};
    utc.tm_year = year - 1900;
    utc.tm_mon = month - 1;
    utc.tm_mday = day;
    utc.tm_hour = hour;
    utc.tm_min = minute;
    utc.tm_sec = second;
    utc.tm_isdst = 0;
    const auto point = fromUtcTm(utc);
    if (point.time_since_epoch().count() == 0 && year > 1970) return std::nullopt;
    // A "+08:00" style offset: the fields above are local to it.
    if (const auto time = value.find('T'); time != std::string_view::npos) {
        if (const auto sign = value.find_first_of("+-", time); sign != std::string_view::npos) {
            int digits = 0;
            int minutes = 0;
            for (const char ch : value.substr(sign + 1)) {
                if (ch < '0' || ch > '9') continue;
                minutes += (ch - '0') * (digits == 0 ? 600 : digits == 1 ? 60 : digits == 2 ? 10 : digits == 3 ? 1 : 0);
                ++digits;
            }
            const std::chrono::minutes offset{value[sign] == '+' ? minutes : -minutes};
            return point - offset;
        }
    }
    return point;
}

std::optional<BalanceValue> parseMoonshotBalance(std::string_view json) {
    const auto value = numberAt(json, "available_balance", 0);
    if (!value) return std::nullopt;
    return BalanceValue{*value, "$", std::nullopt, std::nullopt};
}

std::optional<BalanceValue> parseDeepSeekBalance(std::string_view json) {
    std::optional<BalanceValue> fallback;
    std::size_t position = 0;
    while ((position = json.find("\"currency\"", position)) != std::string_view::npos) {
        const std::string currency = stringAt(json, "currency", position);
        const auto amount = numberAt(json, "topped_up_balance", position);
        if (amount && !currency.empty()) {
            BalanceValue value{*amount, currency == "USD" ? "$" : currency + " ", std::nullopt, std::nullopt};
            if (currency == "USD") return value;
            if (!fallback) fallback = value;
        }
        ++position;
    }
    return fallback;
}

std::optional<ProviderUsage> parseMistralBudget(std::string_view json) {
    const auto start = json.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos || json[start] != '{') return std::nullopt;
    ProviderUsage usage;
    if (const auto key = json.find("\"vibe_budget\""); key != std::string_view::npos) {
        if (const auto window = mistralBudgetWindow(objectAt(json, key))) usage.weekly = *window;
    }
    if (const auto key = json.find("\"api_budget\""); key != std::string_view::npos) {
        if (const auto window = mistralBudgetWindow(objectAt(json, key))) usage.session = *window;
    }
    return usage;
}

std::optional<MistralAccount> parseMistralUser(std::string_view json) {
    const auto start = json.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos || json[start] != '{') return std::nullopt;
    MistralAccount account;
    account.id = topLevelString(json, "id").value_or("");
    const auto first = topLevelString(json, "first_name").value_or("");
    const auto last = topLevelString(json, "last_name").value_or("");
    if (!first.empty() && !last.empty()) account.displayName = first + " " + last;
    else if (!first.empty()) account.displayName = first;
    else account.displayName = topLevelString(json, "email").value_or("");
    return account;
}

std::optional<BalanceValue> parseXaiPrepaidBalance(std::string_view json) {
    const auto totalAt = json.find("\"total\"");
    if (totalAt == std::string_view::npos) return std::nullopt;
    auto amount = numberAt(json, "val", totalAt);
    if (!amount) amount = numberAt(json, "total", 0);
    if (!amount) return std::nullopt;
    return BalanceValue{std::abs(*amount) / 100.0, "$", std::nullopt, std::nullopt};
}

std::optional<ProviderUsage> parseClaudeUsage(std::string_view json) {
    ProviderUsage usage;
    if (const auto five = json.find("\"five_hour\""); five != std::string_view::npos) {
        if (const auto window = windowFromObject(json, five)) usage.session = window;
    }
    if (const auto seven = json.find("\"seven_day\""); seven != std::string_view::npos) {
        if (json.compare(seven, 16, "\"seven_day_sonnet") != 0 && json.compare(seven, 14, "\"seven_day_opus") != 0) {
            if (const auto window = windowFromObject(json, seven)) usage.weekly = window;
        }
    }
    std::size_t kindAt = 0;
    while ((kindAt = json.find("\"kind\"", kindAt)) != std::string_view::npos) {
        const auto kind = stringAt(json, "kind", kindAt);
        const auto objectStart = json.rfind('{', kindAt);
        const auto window = windowFromObject(json, objectStart == std::string_view::npos ? kindAt : objectStart);
        if (window) {
            if (kind == "session" && !usage.session) usage.session = window;
            if ((kind == "weekly_all" || kind == "weekly") && !usage.weekly) usage.weekly = window;
        }
        ++kindAt;
    }
    if (const auto extra = json.find("\"extra_usage\""); extra != std::string_view::npos) {
        const auto used = numberAt(json, "used_credits", extra);
        auto limit = numberAt(json, "monthly_limit", extra);
        if (used && limit && *limit > 0.0) {
            double scale = *limit >= 1000.0 ? 100.0 : 1.0;
            const double remaining = std::max(0.0, (*limit - *used) / scale);
            usage.credit = BalanceValue{remaining, "$", *used / scale, *limit / scale};
        }
    }
    if (!usage.session && !usage.weekly && !usage.credit) return std::nullopt;
    return usage;
}

std::optional<ProviderUsage> parseCodexUsage(std::string_view json) {
    ProviderUsage usage;
    const auto rate = json.find("\"rate_limit\"");
    if (rate == std::string_view::npos && json.find("\"primary_window\"") == std::string_view::npos) {
        if (json.find("\"credits\"") == std::string_view::npos) return std::nullopt;
    }
    auto assignWindow = [&](std::string_view key, bool preferSession) {
        const auto at = json.find("\"" + std::string(key) + "\"");
        if (at == std::string_view::npos) return;
        const auto window = windowFromObject(json, at);
        if (!window) return;
        const auto seconds = numberAt(objectAt(json, at), "limit_window_seconds", 0);
        const bool session = seconds ? *seconds <= 12 * 3600 : preferSession;
        if (session) usage.session = window;
        else usage.weekly = window;
    };
    assignWindow("primary_window", true);
    assignWindow("secondary_window", false);
    if (const auto credits = json.find("\"credits\""); credits != std::string_view::npos) {
        if (const auto balance = numberAt(json, "balance", credits)) {
            usage.credit = BalanceValue{*balance, "$", std::nullopt, std::nullopt};
        }
    }
    if (!usage.session && !usage.weekly && !usage.credit) return std::nullopt;
    return usage;
}

std::optional<ProviderUsage> parseGrokBilling(std::string_view json) {
    ProviderUsage usage;
    const auto configAt = json.find("\"config\"");
    const std::size_t start = configAt == std::string_view::npos ? 0 : configAt;
    auto used = objectNumber(json, "creditUsagePercent", start);
    // The credits view leaves out a zero percentage, as protobuf JSON leaves out every zero number. A response that
    // names its usage period with no percentage is therefore a fresh period with nothing used, not missing data.
    if (!used && json.find("\"currentPeriod\"", start) != std::string_view::npos) used = 0.0;
    auto reset = parseTimestamp(stringAt(json, "billingPeriodEnd", start));
    if (!reset) reset = parseTimestamp(stringAt(json, "end", start));
    if (used && *used >= 0.0) {
        usage.weekly = percentWindow(*used, reset);
    } else {
        const auto consumed = objectNumber(json, "used", start);
        const auto limit = objectNumber(json, "monthlyLimit", start);
        if (consumed && limit && *limit > 0.0) {
            usage.weekly = UsageWindow{*consumed, *limit, "credits", reset};
        } else {
            const auto onDemandUsed = objectNumber(json, "onDemandUsed", start);
            const auto onDemandCap = objectNumber(json, "onDemandCap", start);
            if (onDemandUsed && onDemandCap && *onDemandCap > 0.0) {
                usage.credit = BalanceValue{std::max(0.0, *onDemandCap - *onDemandUsed), "$", std::nullopt, std::nullopt};
            }
        }
    }
    if (!usage.session && !usage.weekly && !usage.credit) return std::nullopt;
    return usage;
}

std::optional<ProviderUsage> parseKimiCodingUsage(std::string_view json) {
    ProviderUsage usage;
    const auto usageAt = json.find("\"usage\"");
    if (usageAt != std::string_view::npos) {
        const auto usageObject = objectAt(json, usageAt);
        const auto used = numberAt(usageObject, "used", 0);
        const auto limit = numberAt(usageObject, "limit", 0);
        const auto remaining = numberAt(usageObject, "remaining", 0);
        auto reset = parseTimestamp(stringAt(usageObject, "resetTime", 0));
        if (used && limit && *limit > 0.0) {
            usage.weekly = UsageWindow{*used, *limit, "requests", reset};
        } else if (remaining && limit && *limit > 0.0) {
            usage.weekly = UsageWindow{*limit - *remaining, *limit, "requests", reset};
        }
    }
    std::size_t windowAt = 0;
    while ((windowAt = json.find("\"window\"", windowAt)) != std::string_view::npos) {
        const auto windowObject = objectAt(json, windowAt);
        auto duration = numberAt(windowObject, "duration", 0);
        // Durations count in the window's own unit; minutes when it names none.
        if (duration) {
            const auto unit = stringAt(windowObject, "timeUnit", 0);
            if (unit.find("HOUR") != std::string::npos) *duration *= 60.0;
            else if (unit.find("DAY") != std::string::npos) *duration *= 24.0 * 60.0;
            else if (unit.find("SECOND") != std::string::npos) *duration /= 60.0;
        }
        const auto detailAt = json.find("\"detail\"", windowAt);
        const auto window = windowFromObject(json, detailAt == std::string_view::npos ? windowAt : detailAt);
        if (window && duration) {
            if (*duration <= 12 * 60) usage.session = window;
            else if (!usage.weekly) usage.weekly = window;
        }
        ++windowAt;
    }
    if (!usage.session && !usage.weekly && !usage.credit) return std::nullopt;
    return usage;
}

std::optional<ProviderUsage> parseAntigravityAssist(std::string_view json) {
    ProviderUsage usage;
    const auto available = numberAt(json, "availablePromptCredits", 0);
    const auto monthly = numberAt(json, "monthlyPromptCredits", 0);
    if (available && monthly && *monthly > 0.0) {
        usage.weekly = UsageWindow{*monthly - *available, *monthly, "credits", std::nullopt};
    } else if (available) {
        usage.credit = BalanceValue{*available, "$", std::nullopt, std::nullopt};
    }
    if (!usage.session && !usage.weekly && !usage.credit) return std::nullopt;
    return usage;
}

std::optional<ProviderUsage> parseAntigravityModels(std::string_view json) {
    ProviderUsage usage;
    std::optional<double> lowestRemaining;
    std::optional<TimePoint> reset;
    std::size_t pos = 0;
    while ((pos = json.find("\"remainingFraction\"", pos)) != std::string_view::npos) {
        const auto remaining = numberAt(json, "remainingFraction", pos);
        if (remaining) {
            if (!lowestRemaining || *remaining < *lowestRemaining) {
                lowestRemaining = remaining;
                reset = parseTimestamp(stringAt(json, "resetTime", pos));
            }
        }
        ++pos;
    }
    if (!lowestRemaining) return std::nullopt;
    const double remainingPercent = std::clamp(*lowestRemaining, 0.0, 1.0) * 100.0;
    usage.session = UsageWindow{100.0 - remainingPercent, 100.0, "%", reset};
    return usage;
}

} // namespace hypelimits
