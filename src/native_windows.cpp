#include "activity_history.hpp"
#include "running_agents.hpp"
#include "hype_suite.hpp"
#include "alert_engine.hpp"
#include "auto_reauth.hpp"
#include "browser_cookies.hpp"
#include "model.hpp"
#include "provider_parsing.hpp"
#include "token_sync.hpp"
#include "windows_command_line.hpp"

#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x0A00000C
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif

#include <winsock2.h>
#include <windows.h>
#include <processthreadsapi.h>
#include <windowsx.h>
#include <commctrl.h>
#include <objbase.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <winhttp.h>
#include <wincred.h>
#include <mmsystem.h>
#include <uxtheme.h>
#include <netioapi.h>
#include <bcrypt.h>
#include <tlhelp32.h>

#ifndef PROCESS_POWER_THROTTLING_CURRENT_VERSION
#define PROCESS_POWER_THROTTLING_CURRENT_VERSION 1
#endif
#ifndef PROCESS_POWER_THROTTLING_EXECUTION_SPEED
#define PROCESS_POWER_THROTTLING_EXECUTION_SPEED 0x1
#endif
#ifndef THREAD_POWER_THROTTLING_CURRENT_VERSION
#define THREAD_POWER_THROTTLING_CURRENT_VERSION 1
#endif
#ifndef THREAD_POWER_THROTTLING_EXECUTION_SPEED
#define THREAD_POWER_THROTTLING_EXECUTION_SPEED 0x1
#endif
#ifndef MEMORY_PRIORITY_LOW
#define MEMORY_PRIORITY_LOW 2
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <map>
#include <mutex>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace hypelimits;

namespace {

constexpr wchar_t kAppName[] = L"HypeLimits";
constexpr wchar_t kRegistryKey[] = L"Software\\HypeLimits";
constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT kRefreshCompleteMessage = WM_APP + 2;
constexpr UINT kNetworkChangedMessage = WM_APP + 3;
constexpr UINT kAutoReauthMessage = WM_APP + 4;
constexpr UINT kSessionLogMessage = WM_APP + 5;
constexpr UINT kUsageRateLimitedMessage = WM_APP + 6;
constexpr UINT kAgentScanMessage = WM_APP + 7;
constexpr UINT_PTR kPollTimer = 1;
// A poll that never reached a provider (no HTTP answer) is retried once after this, without backing off.
constexpr ULONGLONG kUnreachableRetryMs = 60000;
// Other failed polls back off to at most 4 intervals (1 << 2).
constexpr unsigned int kMaxFailureStreak = 2;
constexpr UINT_PTR kFlashTimer = 2;
constexpr UINT_PTR kActivityTimer = 3;
constexpr UINT kActivityTimerMs = 2000;
constexpr UINT_PTR kTrayRetryTimer = 4;
constexpr UINT kTrayRetryTimerMs = 5000;
// A light agent scan lists only folders with recent agents, so it can run more often than the full scan on each poll.
constexpr UINT_PTR kAgentScanTimer = 5;
constexpr UINT kAgentScanTimerMs = 60000;
constexpr COLORREF kAgentCountText = RGB(122, 196, 255);
constexpr int kAgentCountGap = 12;
constexpr int kAgentsLogicalWidth = 600;
constexpr int kAgentsLogicalHeight = 280;
constexpr int kAgentsMinWindowWidth = 360;
constexpr RECT kAgentsPlot{44, 48, kAgentsLogicalWidth - 18, kAgentsLogicalHeight - 34};
// How close, in logical pixels, the pointer must be to a line to name it.
constexpr double kAgentLineHit = 5.0;
// While counts hold steady the history is still saved this often, so a crash loses little of the graph.
constexpr auto kAgentHistorySaveInterval = std::chrono::minutes{10};
constexpr COLORREF kAgentTotalLine = RGB(236, 238, 242);
constexpr COLORREF kAgentAccountLines[] = {
    RGB(122, 196, 255), RGB(255, 168, 86), RGB(132, 222, 140), RGB(236, 128, 204),
    RGB(250, 218, 96), RGB(166, 152, 255), RGB(104, 222, 210), RGB(255, 118, 118),
};
constexpr ULONGLONG kResetFlashMs = 2000;
constexpr COLORREF kResetRowBackground = RGB(36, 214, 78);
constexpr COLORREF kResetRowText = RGB(255, 255, 255);
constexpr COLORREF kResetRowTrack = RGB(18, 118, 42);
constexpr COLORREF kResetRowFill = RGB(196, 255, 168);
constexpr COLORREF kAlarmRowBackground = RGB(214, 36, 48);
constexpr COLORREF kAlarmRowText = RGB(255, 255, 255);
constexpr COLORREF kAlarmRowTrack = RGB(118, 18, 28);
constexpr COLORREF kAlarmRowFill = RGB(255, 176, 168);
constexpr int kMonitorLogicalMinWidth = 196;
constexpr int kMonitorMinWindowWidth = 140;
constexpr int kMonitorFontPx = 16;
// Bar labels and agent counts use the suite's small text, so a bar every kMonitorBarPitch px leaves room for them.
constexpr int kMonitorSmallFontPx = 13;
constexpr int kMonitorBarPitch = 14;
constexpr int kMonitorDefaultWidth = 230;
constexpr int kMonitorClickSlop = 4;
constexpr int kActivityMinWindowWidth = 420;
constexpr int kActivityDefaultWidth = 720;
constexpr COLORREF kAuthRowBackground = RGB(118, 58, 14);
constexpr COLORREF kAuthRowText = RGB(255, 196, 96);
constexpr COLORREF kAuthRowTrack = RGB(160, 88, 28);
constexpr COLORREF kMonitorBackground = RGB(31, 33, 39);
constexpr COLORREF kDayMarker = RGB(126, 212, 255);
constexpr COLORREF kActivityBackground = RGB(31, 33, 39);
constexpr COLORREF kActivityText = RGB(232, 233, 236);
constexpr COLORREF kActivityMuted = RGB(148, 152, 160);
// Empty cell plus four increasing greens. The legend draws all five, less to more.
constexpr COLORREF kActivityGreenLevels[] = {
    RGB(22, 40, 28),
    RGB(14, 68, 41),
    RGB(0, 109, 50),
    RGB(38, 166, 65),
    RGB(57, 211, 83),
};
// Accounts that are neither selected nor drawing down render at half strength.
constexpr double kIdleAccountDim = 0.5;

enum ControlId {
    IdTab = 100,
    IdStatus,
    IdLogin,
    IdEnabled,
    IdRefresh,
    IdInterval,
    IdSounds,
    IdVolume,
    IdAlwaysOnTop,
    IdLaunchAtLogin,
    IdSyncCliTokens,
    IdSyncWslTokens,
    IdPreviewWarning,
    IdPreviewReset,
    IdThreshold,
    IdCreditBarFull,
    IdDisconnect,
    IdGoogleClientSecret,
    IdClose,
    IdAddAccount,
    IdAccounts,
    IdRotateAccounts,
    IdTrayShow = 300,
    IdTrayRefresh,
    IdTrayOptions,
    IdTrayActivity,
    IdTrayQuit,
    IdTrayAgents,
    IdTrayAutoTile,
    IdWslUserFirst = 500,
};

struct ProviderDefinition {
    std::wstring id;
    std::wstring name;
    std::wstring accountUrl;
    std::wstring guidance;
    std::vector<MetricKind> capabilities;
};

struct MonitorAccount {
    DWORD slot{};
    ProviderSnapshot snapshot;
    // When this run last asked for the account's usage; empty until then, so every account is read once after launch.
    std::optional<TimePoint> lastUsageRead;
};

struct Provider {
    ProviderDefinition definition;
    ProviderSnapshot snapshot;
    std::vector<MonitorAccount> monitorAccounts;
    bool connected{false};
    // Backoff is per provider, so one broken login cannot slow polling for every other account.
    unsigned int failureStreak{0};
    ULONGLONG nextPollTick{0};
    // A poll that never reached the provider gets one quick retry; this stays set until a poll reaches it.
    bool unreachableRetried{false};
    bool polling{false};
    std::optional<std::string> cliLoginsSeen;
};

struct MetricHit {
    RECT rect{};
    std::size_t provider{};
    std::size_t metric{};
    DWORD slot{};
};

std::string utf8(std::wstring_view value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), size, nullptr, nullptr);
    return result;
}

std::wstring wide(std::string_view value) {
    if (value.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), size);
    return result;
}

CounterUnit counterUnitFromLabel(std::string unit) {
    for (char& character : unit) {
        if (character >= 'A' && character <= 'Z') character = static_cast<char>(character - 'A' + 'a');
    }
    if (unit == "token" || unit == "tokens") return CounterUnit::Tokens;
    if (unit == "%" || unit == "percent" || unit == "percentage") return CounterUnit::Percent;
    if (unit == "request" || unit == "requests") return CounterUnit::Requests;
    if (unit == "credit" || unit == "credits") return CounterUnit::Credits;
    if (unit == "$" || unit == "usd" || unit == "eur" || unit == "€" || unit == "cny" || unit == "currency") return CounterUnit::Currency;
    return CounterUnit::Requests;
}

std::wstring formatTokenCount(double value) {
    if (!std::isfinite(value)) return L"0";
    if (!(std::abs(value - std::round(value)) < 0.000001) || std::abs(value) >= 1.0e15) {
        return std::format(L"{:.1f}", value);
    }
    const auto rounded = static_cast<long long>(std::llround(value));
    const bool negative = rounded < 0;
    std::wstring digits = std::to_wstring(negative ? -rounded : rounded);
    std::wstring grouped;
    if (negative) grouped.push_back(L'-');
    for (std::size_t index = 0; index < digits.size(); ++index) {
        if (index > 0 && (digits.size() - index) % 3 == 0) grouped.push_back(L',');
        grouped.push_back(digits[index]);
    }
    return grouped;
}

std::wstring formatActivityDay(CivilDay day) {
    static const wchar_t* weekdays[] = {L"Sunday", L"Monday", L"Tuesday", L"Wednesday", L"Thursday", L"Friday", L"Saturday"};
    static const wchar_t* months[] = {L"", L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun", L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec"};
    const int weekday = std::clamp(sundayIndex(day), 0, 6);
    const unsigned month = day.month >= 1 && day.month <= 12 ? day.month : 0;
    return std::format(L"{}, {} {}, {}", weekdays[weekday], months[month], day.day, day.year);
}

struct ActivityHit {
    RECT rect{};
    CalendarCell cell;
};

struct ActivityFocus {
    std::string providerId;
    std::string accountId;
    friend bool operator==(const ActivityFocus&, const ActivityFocus&) = default;
};

struct ActivityLayout {
    ActivityCalendar calendar;
    ActivityStats stats;
    std::wstring providerLabel;
    int originX{56};
    int originY{78};
    int cell{12};
    int gap{3};
    int width{760};
    int height{280};
    std::vector<ActivityHit> hits;
};

// A point on an agents graph line, in logical pixels. count is the value along the stretch that ends here.
struct AgentsPoint {
    double x{};
    double y{};
    int count{};
};

struct AgentsLine {
    std::string key;
    std::wstring label;
    COLORREF color{};
    bool total{false};
    std::vector<std::vector<AgentsPoint>> polylines;
};

struct AgentsLayout {
    TimePoint from{};
    TimePoint to{};
    int maxCount{1};
    std::optional<int> current;
    std::vector<AgentsLine> lines;
};

DWORD readDword(const wchar_t* name, DWORD fallback) {
    DWORD value = fallback;
    DWORD size = sizeof(value);
    RegGetValueW(HKEY_CURRENT_USER, kRegistryKey, name, RRF_RT_REG_DWORD, nullptr, &value, &size);
    return value;
}

void writeDword(const wchar_t* name, DWORD value) {
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegistryKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
        RegCloseKey(key);
    }
}

std::optional<ULONGLONG> readQword(const wchar_t* name) {
    ULONGLONG value{};
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, kRegistryKey, name, RRF_RT_REG_QWORD, nullptr, &value, &size) != ERROR_SUCCESS) return std::nullopt;
    return value;
}

void writeQword(const wchar_t* name, ULONGLONG value) {
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegistryKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(key, name, 0, REG_QWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
        RegCloseKey(key);
    }
}

std::wstring readString(const wchar_t* name) {
    DWORD size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kRegistryKey, name, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS
        || size < sizeof(wchar_t)) {
        return {};
    }
    std::wstring value(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, kRegistryKey, name, RRF_RT_REG_SZ, nullptr, value.data(), &size) != ERROR_SUCCESS) return {};
    if (const auto n = value.find(L'\0'); n != std::wstring::npos) value.resize(n);
    return value;
}

void writeString(const wchar_t* name, const std::wstring& value) {
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegistryKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                       static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(key);
    }
}

void deleteSetting(const wchar_t* name) {
    HKEY key{};
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegistryKey, 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        RegDeleteValueW(key, name);
        RegCloseKey(key);
    }
}

std::wstring currentExecutablePath() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return {};
    path.resize(length);
    return path;
}

std::wstring unquoteLaunchCommand(std::wstring_view command) {
    if (command.size() >= 2 && command.front() == L'"' && command.back() == L'"') {
        return std::wstring{command.substr(1, command.size() - 2)};
    }
    return std::wstring{command};
}

std::wstring readLaunchAtLoginCommand() {
    DWORD size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                     kAppName, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS) {
        return {};
    }
    if (size < sizeof(wchar_t)) return {};
    std::wstring value(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                     kAppName, RRF_RT_REG_SZ, nullptr, value.data(), &size) != ERROR_SUCCESS) {
        return {};
    }
    if (const auto n = value.find(L'\0'); n != std::wstring::npos) value.resize(n);
    return value;
}

bool sameExecutablePath(std::wstring_view left, std::wstring_view right) {
    if (left.empty() || right.empty()) return false;
    return CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
                                right.data(), static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

bool setLaunchAtLogin(bool enabled) {
    HKEY key{};
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return false;
    LONG result;
    if (enabled) {
        const std::wstring path = currentExecutablePath();
        if (path.empty()) {
            RegCloseKey(key);
            return false;
        }
        const std::wstring quoted = L"\"" + path + L"\"";
        result = RegSetValueExW(key, kAppName, 0, REG_SZ, reinterpret_cast<const BYTE*>(quoted.c_str()),
                                static_cast<DWORD>((quoted.size() + 1) * sizeof(wchar_t)));
    } else {
        result = RegDeleteValueW(key, kAppName);
        if (result == ERROR_FILE_NOT_FOUND) result = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    if (result == ERROR_SUCCESS) writeDword(L"LaunchAtLogin", enabled);
    return result == ERROR_SUCCESS;
}

void syncLaunchAtLoginPath() {
    if (!readDword(L"LaunchAtLogin", 0)) return;
    const std::wstring exe = currentExecutablePath();
    if (exe.empty()) return;
    const std::wstring registered = unquoteLaunchCommand(readLaunchAtLoginCommand());
    if (sameExecutablePath(registered, exe)) return;
    setLaunchAtLogin(true);
}

// Slot zero retains the original Credential Manager target for seamless migration.
DWORD activeAccount(std::wstring_view id) {
    return readDword((L"Provider." + std::wstring(id) + L".ActiveAccount").c_str(), 0);
}
std::wstring accountKey(std::wstring_view id, DWORD slot) {
    return std::wstring(id) + L"/account-" + std::to_wstring(slot);
}
std::wstring accountSetting(std::wstring_view id) {
    const DWORD slot = activeAccount(id);
    return L"Provider." + std::wstring(id) + (slot ? L".Account." + std::to_wstring(slot) : L"");
}
std::wstring accountSettingFor(std::wstring_view id, DWORD slot) {
    return L"Provider." + std::wstring(id) + (slot ? L".Account." + std::to_wstring(slot) : L"");
}

bool managedAccounts(std::wstring_view id) {
    return readDword((L"Provider." + std::wstring(id) + L".ManagedAccounts").c_str(), 0) != 0;
}

class CredentialStore {
    static constexpr int kMaxChunks = 32;
    static constexpr std::string_view kChunkPrefix{"HLCHUNKS:"};

    static std::wstring targetName(std::wstring_view provider, std::wstring_view suffix = {}) {
        std::wstring target = L"HypeLimits/";
        // Explicit account keys bypass the active-slot lookup.
        const auto marker = provider.find(L"/account-");
        if (marker != std::wstring_view::npos) {
            target.append(provider.substr(0, marker));
            const auto slot = provider.substr(marker + 9);
            if (slot != L"0") target += L"/accounts/" + std::wstring(slot);
        } else {
            target.append(provider.begin(), provider.end());
            const auto slot = activeAccount(provider);
            if (slot) target += L"/accounts/" + std::to_wstring(slot);
        }
        if (!suffix.empty()) {
            target.push_back(L'/');
            target.append(suffix.begin(), suffix.end());
        }
        return target;
    }

    static bool writeBlob(const std::wstring& target, std::string_view bytes) {
        if (bytes.size() > CRED_MAX_CREDENTIAL_BLOB_SIZE) return false;
        std::wstring userName{kAppName};
        CREDENTIALW credential{};
        credential.Type = CRED_TYPE_GENERIC;
        credential.TargetName = const_cast<wchar_t*>(target.c_str());
        credential.CredentialBlobSize = static_cast<DWORD>(bytes.size());
        credential.CredentialBlob = reinterpret_cast<BYTE*>(const_cast<char*>(bytes.data()));
        credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
        credential.UserName = userName.data();
        return CredWriteW(&credential, 0) != FALSE;
    }

    static std::optional<std::string> readBlob(const std::wstring& target) {
        PCREDENTIALW credential{};
        if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &credential)) return std::nullopt;
        std::string raw(reinterpret_cast<const char*>(credential->CredentialBlob), credential->CredentialBlobSize);
        CredFree(credential);
        if (raw.size() >= 2 && raw.size() % 2 == 0 && static_cast<unsigned char>(raw[1]) == 0) {
            std::wstring wideBlob(reinterpret_cast<const wchar_t*>(raw.data()), raw.size() / sizeof(wchar_t));
            raw = utf8(wideBlob);
            SecureZeroMemory(wideBlob.data(), wideBlob.size() * sizeof(wchar_t));
        }
        return raw;
    }

    static void deleteBlob(const std::wstring& target) {
        CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0);
    }

    static void deleteChunks(std::wstring_view provider) {
        for (int i = 0; i < kMaxChunks; ++i) deleteBlob(targetName(provider, std::to_wstring(i)));
    }

public:
    static bool save(std::wstring_view provider, std::wstring_view secret) {
        return saveUtf8(provider, utf8(secret));
    }

    static bool saveUtf8(std::wstring_view provider, std::string_view secret) {
        const std::wstring main = targetName(provider);
        if (secret.size() <= CRED_MAX_CREDENTIAL_BLOB_SIZE) {
            if (!writeBlob(main, secret)) return false;
            deleteChunks(provider);
            return true;
        }
        const DWORD chunk = CRED_MAX_CREDENTIAL_BLOB_SIZE;
        const int n = static_cast<int>((secret.size() + chunk - 1) / chunk);
        if (n > kMaxChunks) return false;
        for (int i = 0; i < n; ++i) {
            const std::size_t off = static_cast<std::size_t>(i) * chunk;
            const std::size_t len = std::min<std::size_t>(chunk, secret.size() - off);
            if (!writeBlob(targetName(provider, std::to_wstring(i)), secret.substr(off, len))) return false;
        }
        for (int i = n; i < kMaxChunks; ++i) deleteBlob(targetName(provider, std::to_wstring(i)));
        return writeBlob(main, std::format("{}{}", kChunkPrefix, n));
    }

    static std::optional<std::string> loadUtf8(std::wstring_view provider) {
        auto main = readBlob(targetName(provider));
        if (!main) return std::nullopt;
        if (main->starts_with(kChunkPrefix)) {
            int count = 0;
            for (const char ch : main->substr(kChunkPrefix.size())) {
                if (ch < '0' || ch > '9') {
                    count = 0;
                    break;
                }
                count = count * 10 + (ch - '0');
            }
            if (count <= 0 || count > kMaxChunks) {
                SecureZeroMemory(main->data(), main->size());
                return std::nullopt;
            }
            std::string joined;
            for (int i = 0; i < count; ++i) {
                auto part = readBlob(targetName(provider, std::to_wstring(i)));
                if (!part) {
                    SecureZeroMemory(main->data(), main->size());
                    SecureZeroMemory(joined.data(), joined.size());
                    return std::nullopt;
                }
                joined += *part;
                SecureZeroMemory(part->data(), part->size());
            }
            SecureZeroMemory(main->data(), main->size());
            return joined;
        }
        return main;
    }

    static std::optional<std::wstring> load(std::wstring_view provider) {
        auto bytes = loadUtf8(provider);
        if (!bytes) return std::nullopt;
        auto wideSecret = wide(*bytes);
        SecureZeroMemory(bytes->data(), bytes->size());
        return wideSecret;
    }

    static void remove(std::wstring_view provider) {
        deleteChunks(provider);
        deleteBlob(targetName(provider));
    }

    static bool exists(std::wstring_view provider) {
        auto secret = loadUtf8(provider);
        if (!secret) return false;
        const bool present = !secret->empty();
        SecureZeroMemory(secret->data(), secret->size());
        return present;
    }
};

constexpr std::wstring_view kGoogleClientSecretId{L"oauth-google-client-secret"};

std::string loadGoogleClientSecret() {
    auto stored = CredentialStore::loadUtf8(kGoogleClientSecretId);
    if (!stored) return {};
    return std::move(*stored);
}

bool googleClientSecretConfigured() {
    auto secret = loadGoogleClientSecret();
    const bool ok = !secret.empty();
    if (!secret.empty()) SecureZeroMemory(secret.data(), secret.size());
    return ok;
}

std::wstring userProfile() {
    wchar_t home[MAX_PATH]{};
    GetEnvironmentVariableW(L"USERPROFILE", home, static_cast<DWORD>(std::size(home)));
    return home;
}

std::wstring windowsUserName() {
    wchar_t name[256]{};
    DWORD size = static_cast<DWORD>(std::size(name));
    if (GetUserNameW(name, &size) && name[0] != L'\0') return name;
    const auto home = userProfile();
    const auto slash = home.find_last_of(L"\\/");
    return slash == std::wstring::npos ? home : home.substr(slash + 1);
}

bool wideEqualsIgnoreCase(std::wstring_view left, std::wstring_view right) {
    if (left.size() != right.size()) return false;
    for (std::size_t i = 0; i < left.size(); ++i) {
        if (towlower(left[i]) != towlower(right[i])) return false;
    }
    return true;
}

std::wstring trimWide(std::wstring text) {
    while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ' || text.back() == L'\0')) text.pop_back();
    std::size_t start = 0;
    while (start < text.size() && (text[start] == L' ' || text[start] == L'\t' || text[start] == L'\0')) ++start;
    return text.substr(start);
}

bool skipWslDistroName(std::wstring_view name) {
    return name.empty() || name == L"." || name == L".." || wideEqualsIgnoreCase(name, L"docker-desktop")
        || wideEqualsIgnoreCase(name, L"docker-desktop-data");
}

using DirectoryLookup = UINT (WINAPI*)(LPWSTR, UINT);

std::optional<std::wstring> directoryFromApi(DirectoryLookup lookup) {
    std::wstring directory(MAX_PATH, L'\0');
    for (;;) {
        const UINT capacity = static_cast<UINT>(directory.size());
        const UINT length = lookup(directory.data(), capacity);
        if (length == 0) return std::nullopt;
        if (length < capacity) {
            directory.resize(length);
            return directory;
        }
        directory.resize(static_cast<std::size_t>(length) + 1);
    }
}

std::optional<std::wstring> systemWslExecutable() {
    BOOL wow64 = FALSE;
    const bool useSysnative = IsWow64Process(GetCurrentProcess(), &wow64) && wow64;
    const auto directory = directoryFromApi(useSysnative ? GetWindowsDirectoryW : GetSystemDirectoryW);
    if (!directory) return std::nullopt;
    return *directory + (useSysnative ? L"\\Sysnative\\wsl.exe" : L"\\wsl.exe");
}

std::vector<std::wstring> parseWslDistroList(std::string_view raw) {
    std::wstring text;
    if (raw.size() >= 2 && static_cast<unsigned char>(raw[0]) == 0xFF && static_cast<unsigned char>(raw[1]) == 0xFE) {
        text.assign(reinterpret_cast<const wchar_t*>(raw.data() + 2), (raw.size() - 2) / sizeof(wchar_t));
    } else if (raw.size() >= 2 && raw.size() % 2 == 0 && static_cast<unsigned char>(raw[1]) == 0) {
        text.assign(reinterpret_cast<const wchar_t*>(raw.data()), raw.size() / sizeof(wchar_t));
    } else {
        text = wide(raw);
    }
    std::vector<std::wstring> distros;
    std::wstring line;
    for (wchar_t ch : text) {
        if (ch == L'\n') {
            line = trimWide(std::move(line));
            if (!skipWslDistroName(line)) distros.push_back(std::move(line));
            line.clear();
        } else {
            line.push_back(ch);
        }
    }
    line = trimWide(std::move(line));
    if (!skipWslDistroName(line)) distros.push_back(std::move(line));
    return distros;
}

std::vector<std::wstring> listWslDistros() {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE reader{};
    HANDLE writer{};
    if (!CreatePipe(&reader, &writer, &sa, 0)) return {};
    SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = writer;
    si.hStdError = writer;
    PROCESS_INFORMATION pi{};
    std::string raw;
    if (const auto wslExe = systemWslExecutable()) {
        std::wstring command;
        appendWindowsCommandLineArgument(command, *wslExe);
        command += L" --list --quiet";
        if (CreateProcessW(wslExe->c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            CloseHandle(writer);
            writer = nullptr;
            if (WaitForSingleObject(pi.hProcess, 4000) == WAIT_TIMEOUT) TerminateProcess(pi.hProcess, 1);
            char buffer[1024];
            DWORD read = 0;
            while (ReadFile(reader, buffer, sizeof(buffer), &read, nullptr) && read > 0) raw.append(buffer, read);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        } else {
            CloseHandle(writer);
            writer = nullptr;
        }
    } else {
        CloseHandle(writer);
        writer = nullptr;
    }
    CloseHandle(reader);
    auto distros = parseWslDistroList(raw);
    if (!distros.empty()) return distros;

    WIN32_FIND_DATAW find{};
    HANDLE handle = FindFirstFileW(L"\\\\wsl.localhost\\*", &find);
    if (handle == INVALID_HANDLE_VALUE) handle = FindFirstFileW(L"\\\\wsl$\\*", &find);
    if (handle == INVALID_HANDLE_VALUE) return {};
    do {
        std::wstring name = find.cFileName;
        if (!skipWslDistroName(name)) distros.push_back(std::move(name));
    } while (FindNextFileW(handle, &find));
    FindClose(handle);
    return distros;
}

struct WslHome {
    std::wstring distro;
    std::wstring user;
    std::wstring home;
};

std::wstring directoryIfExists(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) return {};
    return path;
}

std::vector<WslHome> discoverWslHomes() {
    std::vector<WslHome> homes;
    for (const auto& distro : listWslDistros()) {
        std::wstring root = directoryIfExists(L"\\\\wsl.localhost\\" + distro + L"\\home");
        if (root.empty()) root = directoryIfExists(L"\\\\wsl$\\" + distro + L"\\home");
        if (root.empty()) continue;
        WIN32_FIND_DATAW find{};
        HANDLE handle = FindFirstFileW((root + L"\\*").c_str(), &find);
        if (handle == INVALID_HANDLE_VALUE) continue;
        do {
            if ((find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
            if (find.cFileName[0] == L'.') continue;
            homes.push_back(WslHome{distro, find.cFileName, root + L"\\" + find.cFileName});
            if (homes.size() >= 16) break;
        } while (FindNextFileW(handle, &find));
        FindClose(handle);
        if (homes.size() >= 16) break;
    }
    return homes;
}

// Replaced from the UI thread while workers read it, so readers hold their own reference to one list.
std::mutex wslHomesMutex;
std::shared_ptr<const std::vector<WslHome>> wslHomesList = std::make_shared<const std::vector<WslHome>>();

std::shared_ptr<const std::vector<WslHome>> cachedWslHomes() {
    std::lock_guard lock(wslHomesMutex);
    return wslHomesList;
}

void setCachedWslHomes(std::vector<WslHome> homes) {
    auto list = std::make_shared<const std::vector<WslHome>>(std::move(homes));
    std::lock_guard lock(wslHomesMutex);
    wslHomesList = std::move(list);
}

std::wstring joinHomeRelative(const std::wstring& home, std::string_view relative) {
    std::wstring path = home;
    path.push_back(L'\\');
    for (char ch : relative) path.push_back(ch == '/' ? L'\\' : static_cast<wchar_t>(static_cast<unsigned char>(ch)));
    return path;
}

bool wslTokenSyncEnabled() {
    return readDword(L"WslTokenSyncEnabled", 0) != 0;
}

bool wslHomeSyncEnabled(const WslHome& home) {
    const std::wstring key = wide(wslUserSettingKey(utf8(home.distro), utf8(home.user)));
    return readDword(key.c_str(), 1) != 0;
}

std::wstring firstExistingOrFront(const std::vector<std::wstring>& paths) {
    for (const auto& path : paths) {
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return path;
    }
    return paths.empty() ? std::wstring{} : paths.front();
}

bool isWslUncPath(std::wstring_view path) {
    return path.starts_with(L"\\\\wsl.localhost\\") || path.starts_with(L"\\\\wsl$\\");
}

std::optional<std::string> readWslFileViaCat(const std::wstring& unc) {
    std::wstring prefix;
    if (unc.starts_with(L"\\\\wsl.localhost\\")) prefix = L"\\\\wsl.localhost\\";
    else if (unc.starts_with(L"\\\\wsl$\\")) prefix = L"\\\\wsl$\\";
    else return std::nullopt;
    const auto rest = unc.substr(prefix.size());
    const auto slash = rest.find(L'\\');
    if (slash == std::wstring::npos || slash == 0) return std::nullopt;
    const std::wstring distro = rest.substr(0, slash);
    std::wstring linux = rest.substr(slash);
    for (wchar_t& ch : linux) if (ch == L'\\') ch = L'/';
    std::wstring user;
    if (linux.starts_with(L"/home/")) {
        const auto end = linux.find(L'/', 6);
        if (end != std::wstring::npos) user = linux.substr(6, end - 6);
    }
    const auto wslExe = systemWslExecutable();
    if (!wslExe) return std::nullopt;
    std::wstring command = buildWslCatCommandLine(*wslExe, distro, user, linux);

    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE reader{};
    HANDLE writer{};
    if (!CreatePipe(&reader, &writer, &sa, 0)) return std::nullopt;
    SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = writer;
    si.hStdError = writer;
    PROCESS_INFORMATION pi{};
    std::string raw;
    if (CreateProcessW(wslExe->c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(writer);
        writer = nullptr;
        if (WaitForSingleObject(pi.hProcess, 5000) == WAIT_TIMEOUT) TerminateProcess(pi.hProcess, 1);
        char buffer[4096];
        DWORD read = 0;
        while (ReadFile(reader, buffer, sizeof(buffer), &read, nullptr) && read > 0) {
            raw.append(buffer, read);
            if (raw.size() > 1024 * 1024) {
                raw.clear();
                break;
            }
        }
        DWORD exitCode = 1;
        GetExitCodeProcess(pi.hProcess, &exitCode);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(reader);
        if (exitCode != 0 || raw.empty()) return std::nullopt;
        return raw;
    }
    if (writer) CloseHandle(writer);
    CloseHandle(reader);
    return std::nullopt;
}

std::optional<std::string> readUtf8File(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (isWslUncPath(path)) return readWslFileViaCat(path);
        return std::nullopt;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > 1024 * 1024) {
        CloseHandle(file);
        return std::nullopt;
    }
    std::string body(static_cast<std::size_t>(size.QuadPart), '\0');
    DWORD read = 0;
    const BOOL ok = ReadFile(file, body.data(), static_cast<DWORD>(body.size()), &read, nullptr);
    CloseHandle(file);
    if (!ok) return std::nullopt;
    body.resize(read);
    return body;
}

struct AuthMaterial {
    std::string token;
    std::string refreshToken;
    std::string accountId;
    std::string teamId;
    std::optional<std::int64_t> expiresAtMs;
    std::optional<std::int64_t> observedAtMs;
    std::string idToken;
    bool antigravityCli{false};
    std::string displayName;
};

std::string loginDisplayName(const AuthMaterial& auth) {
    if (!auth.displayName.empty()) return auth.displayName;
    auto name = accountNameFromJwt(auth.idToken);
    if (name.empty()) name = accountNameFromJwt(auth.token);
    return name;
}

std::string jsonEscape(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (const unsigned char ch : value) {
        if (ch == '"' || ch == '\\') { out.push_back('\\'); out.push_back(static_cast<char>(ch)); }
        else if (ch == '\n') out += "\\n";
        else out.push_back(static_cast<char>(ch));
    }
    return out;
}

std::string packAuthJson(const AuthMaterial& auth, std::string_view priorRefresh = {}) {
    std::string json = std::format("{{\"access_token\":\"{}\",\"refresh_token\":\"{}\",\"account_id\":\"{}\",\"team_id\":\"{}\"",
                                   jsonEscape(auth.token), jsonEscape(auth.refreshToken), jsonEscape(auth.accountId), jsonEscape(auth.teamId));
    if (auth.expiresAtMs) json += std::format(",\"expires_at\":{}", *auth.expiresAtMs);
    if (auth.observedAtMs) json += std::format(",\"observed_at\":{}", *auth.observedAtMs);
    if (!priorRefresh.empty()) json += ",\"prior_refresh\":\"" + jsonEscape(priorRefresh) + "\"";
    json += ",\"id_token\":\"" + jsonEscape(auth.idToken) + "\",\"display_name\":\"" + jsonEscape(loginDisplayName(auth)) + "\"}";
    return json;
}

AuthMaterial parseAuthJson(const std::string& json) {
    AuthMaterial auth;
    auth.idToken = jsonString(json, "id_token").value_or("");
    auth.token = jsonString(json, "accessToken").value_or(jsonString(json, "access_token").value_or(jsonString(json, "token").value_or(jsonString(json, "api_key").value_or(std::string{}))));
    auth.refreshToken = jsonString(json, "refreshToken").value_or(jsonString(json, "refresh_token").value_or({}));
    auth.accountId = jsonString(json, "account_id").value_or(jsonString(json, "chatgpt_account_id").value_or({}));
    auth.teamId = jsonString(json, "team_id").value_or(jsonString(json, "teamId").value_or({}));
    auth.displayName = accountNameFromJson(json);
    if (const auto exp = jsonNumber(json, "expires_at")) {
        auto n = static_cast<std::int64_t>(*exp);
        if (n > 0 && n < 10'000'000'000LL) n *= 1000;
        if (n > 0) auth.expiresAtMs = n;
    } else if (const auto expIn = jsonNumber(json, "expires_in")) {
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        auth.expiresAtMs = now + static_cast<std::int64_t>(*expIn * 1000.0);
    }
    if (const auto observed = jsonNumber(json, "observed_at")) {
        auto n = static_cast<std::int64_t>(*observed);
        if (n > 0 && n < 10'000'000'000LL) n *= 1000;
        if (n > 0) auth.observedAtMs = n;
    }
    return auth;
}

std::string sha256Url(std::string_view input);

// Identifies a refresh token without keeping it.
std::string tokenFingerprint(std::string_view token) {
    return token.empty() ? std::string{} : sha256Url(token).substr(0, 16);
}

// Fingerprints of the refresh tokens this slot held before its current one, plus the current one's. A CLI file
// still holding an earlier token is a stale copy of this account, not a login the CLI made.
struct StoredTokenChain {
    std::string earlier;
    std::string current;
};

StoredTokenChain storedTokenChain(std::wstring_view id) {
    StoredTokenChain chain;
    if (auto stored = CredentialStore::loadUtf8(id)) {
        if (!stored->empty() && stored->front() == '{') {
            chain.earlier = jsonString(*stored, "prior_refresh").value_or("");
            auto refresh = jsonString(*stored, "refresh_token").value_or(jsonString(*stored, "refreshToken").value_or(""));
            chain.current = tokenFingerprint(refresh);
            SecureZeroMemory(refresh.data(), refresh.size());
        }
        SecureZeroMemory(stored->data(), stored->size());
    }
    return chain;
}

bool saveAuth(std::wstring_view id, const AuthMaterial& auth) {
    auto chain = storedTokenChain(id);
    if (chain.current != tokenFingerprint(auth.refreshToken)) chain.earlier = appendTokenFingerprint(chain.earlier, chain.current);
    std::string packed = packAuthJson(auth, chain.earlier);
    const bool ok = CredentialStore::saveUtf8(id, packed);
    SecureZeroMemory(packed.data(), packed.size());
    return ok;
}

bool cliTokenSyncEnabled() {
    return readDword(L"TokenSyncEnabled", 0) != 0;
}

void appendJsonFiles(std::vector<std::wstring>& paths, const std::wstring& directory) {
    WIN32_FIND_DATAW find{};
    HANDLE handle = FindFirstFileW((directory + L"\\*.json").c_str(), &find);
    if (handle == INVALID_HANDLE_VALUE) return;
    do {
        if (find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring path = directory + L"\\" + find.cFileName;
        if (std::ranges::find(paths, path) == paths.end()) paths.push_back(std::move(path));
    } while (FindNextFileW(handle, &find));
    FindClose(handle);
}

std::vector<std::wstring> cliCredentialPathsForHome(const std::wstring& home, std::wstring_view id) {
    std::vector<std::wstring> paths;
    for (const auto& relative : cliHomeRelativePaths(utf8(id))) paths.push_back(joinHomeRelative(home, relative));
    if (id == L"moonshot") {
        appendJsonFiles(paths, home + L"\\.kimi-code\\credentials");
        appendJsonFiles(paths, home + L"\\.kimi\\credentials");
    }
    return paths;
}

std::vector<std::wstring> windowsCliCredentialPaths(std::wstring_view id) {
    return cliCredentialPathsForHome(userProfile(), id);
}

std::vector<std::wstring> wslCliReadPaths(std::wstring_view id) {
    std::vector<std::wstring> paths;
    if (!wslTokenSyncEnabled()) return paths;
    const auto homes = cachedWslHomes();
    for (const auto& home : *homes) {
        if (!wslHomeSyncEnabled(home)) continue;
        auto userPaths = cliCredentialPathsForHome(home.home, id);
        paths.insert(paths.end(), userPaths.begin(), userPaths.end());
    }
    return paths;
}

std::vector<std::wstring> allCliReadPaths(std::wstring_view id) {
    auto paths = windowsCliCredentialPaths(id);
    auto wsl = wslCliReadPaths(id);
    paths.insert(paths.end(), wsl.begin(), wsl.end());
    return paths;
}

std::wstring cliSyncPath(std::wstring_view id) {
    return firstExistingOrFront(windowsCliCredentialPaths(id));
}

std::vector<std::wstring> tokenSyncWritePaths(std::wstring_view id) {
    std::vector<std::wstring> paths;
    auto windows = cliSyncPath(id);
    if (!windows.empty()) paths.push_back(std::move(windows));
    if (!cliTokenSyncEnabled() || !wslTokenSyncEnabled()) return paths;
    const auto homes = cachedWslHomes();
    for (const auto& home : *homes) {
        if (!wslHomeSyncEnabled(home)) continue;
        auto path = firstExistingOrFront(cliCredentialPathsForHome(home.home, id));
        if (!path.empty()) paths.push_back(std::move(path));
    }
    return paths;
}

AuthMaterial loadStoredAuth(std::wstring_view id) {
    AuthMaterial auth;
    if (auto stored = CredentialStore::loadUtf8(id)) {
        if (!stored->empty()) {
            if (stored->front() == '{') auth = parseAuthJson(*stored);
            else auth.token = *stored;
        }
        SecureZeroMemory(stored->data(), stored->size());
    }
    return auth;
}

TokenRecord recordFromAuth(const AuthMaterial& auth) {
    return TokenRecord{auth.token, auth.refreshToken, auth.accountId, auth.teamId, auth.expiresAtMs, auth.observedAtMs, auth.idToken};
}

AuthMaterial authFromRecord(const TokenRecord& record) {
    AuthMaterial auth;
    auth.token = record.accessToken;
    auth.refreshToken = record.refreshToken;
    auth.accountId = record.accountId;
    auth.teamId = record.teamId;
    auth.expiresAtMs = record.expiresAtMs;
    auth.observedAtMs = record.observedAtMs;
    auth.idToken = record.idToken;
    return auth;
}

bool writeUtf8FileAtomic(const std::wstring& path, std::string_view body) {
    const auto slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos) SHCreateDirectoryExW(nullptr, path.substr(0, slash).c_str(), nullptr);
    const std::wstring temp = path + L".tmp";
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const BOOL ok = WriteFile(file, body.data(), static_cast<DWORD>(body.size()), &written, nullptr);
    CloseHandle(file);
    if (!ok || written != body.size()) {
        DeleteFileW(temp.c_str());
        return false;
    }
    if (MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(temp.c_str());
    return false;
}

bool applyAccountToCli(std::wstring_view id, const AuthMaterial& auth);
bool backgroundSyncAllowed(std::wstring_view id);
bool antigravityCliTokenPath(const std::wstring& path);
AuthMaterial loadCliAuth(std::wstring_view id);
std::optional<std::int64_t> accessTokenExpiryMs(const AuthMaterial& auth);

// Vibe's keyring (jaraco) stores the API key as UTF-16 under the service name when that target's username matches,
// and under "username@service" when an older entry for someone else already occupies the service name.
std::optional<std::string> credentialBlobText(const CREDENTIALW& cred) {
    if (!cred.CredentialBlob || cred.CredentialBlobSize == 0) return std::nullopt;
    const DWORD size = cred.CredentialBlobSize;
    if (size % sizeof(wchar_t) == 0) {
        const auto* chars = reinterpret_cast<const wchar_t*>(cred.CredentialBlob);
        std::size_t count = size / sizeof(wchar_t);
        if (count > 0 && chars[0] == L'\uFEFF') { ++chars; --count; }
        while (count > 0 && chars[count - 1] == L'\0') --count;
        if (count > 0 && std::find(chars, chars + count, L'\0') == chars + count) {
            std::string text = utf8(std::wstring(chars, count));
            if (!text.empty()) return text;
        }
    }
    std::string text(reinterpret_cast<const char*>(cred.CredentialBlob), size);
    while (!text.empty() && text.back() == '\0') text.pop_back();
    if (text.empty()) return std::nullopt;
    return text;
}

std::optional<std::string> readKeyringService(const wchar_t* service, const wchar_t* username) {
    PCREDENTIALW cred = nullptr;
    if (CredReadW(service, CRED_TYPE_GENERIC, 0, &cred) && cred) {
        const bool userOk = cred->UserName && wcscmp(cred->UserName, username) == 0;
        auto value = userOk ? credentialBlobText(*cred) : std::optional<std::string>{};
        CredFree(cred);
        if (value && !value->empty()) return value;
    }
    const std::wstring compound = std::wstring(username) + L"@" + service;
    cred = nullptr;
    if (CredReadW(compound.c_str(), CRED_TYPE_GENERIC, 0, &cred) && cred) {
        auto value = credentialBlobText(*cred);
        CredFree(cred);
        if (value && !value->empty()) return value;
    }
    return std::nullopt;
}

std::optional<std::string> readMistralKeyring() {
    if (auto key = readKeyringService(L"ai.mistral.vibe", L"MISTRAL_API_KEY")) return key;
    return readKeyringService(L"vibe", L"MISTRAL_API_KEY");
}

bool writeServicePassword(const wchar_t* service, const wchar_t* username, std::wstring_view password) {
    PCREDENTIALW existing = nullptr;
    if (CredReadW(service, CRED_TYPE_GENERIC, 0, &existing) && existing) {
        std::wstring oldUser = existing->UserName ? existing->UserName : L"";
        std::vector<BYTE> raw;
        if (existing->CredentialBlob && existing->CredentialBlobSize)
            raw.assign(existing->CredentialBlob, existing->CredentialBlob + existing->CredentialBlobSize);
        const DWORD persist = existing->Persist ? existing->Persist : CRED_PERSIST_ENTERPRISE;
        CredFree(existing);
        std::wstring compound = oldUser + L"@" + service;
        CREDENTIALW moved{};
        moved.Type = CRED_TYPE_GENERIC;
        moved.TargetName = compound.data();
        moved.UserName = oldUser.empty() ? const_cast<wchar_t*>(username) : oldUser.data();
        moved.CredentialBlobSize = static_cast<DWORD>(raw.size());
        moved.CredentialBlob = raw.empty() ? nullptr : raw.data();
        moved.Persist = persist;
        moved.Comment = const_cast<wchar_t*>(L"Stored using python-keyring");
        if (!CredWriteW(&moved, 0)) return false;
    }
    std::wstring blob(password);
    CREDENTIALW cred{};
    cred.Type = CRED_TYPE_GENERIC;
    cred.TargetName = const_cast<wchar_t*>(service);
    cred.UserName = const_cast<wchar_t*>(username);
    cred.CredentialBlobSize = static_cast<DWORD>(blob.size() * sizeof(wchar_t));
    cred.CredentialBlob = blob.empty() ? nullptr : reinterpret_cast<LPBYTE>(blob.data());
    cred.Persist = CRED_PERSIST_ENTERPRISE;
    cred.Comment = const_cast<wchar_t*>(L"Stored using python-keyring");
    const BOOL ok = CredWriteW(&cred, 0);
    SecureZeroMemory(blob.data(), blob.size() * sizeof(wchar_t));
    return ok == TRUE;
}

bool writeMistralKeyring(std::string_view key) {
    if (key.empty()) return false;
    const std::wstring password = wide(key);
    const bool current = writeServicePassword(L"ai.mistral.vibe", L"MISTRAL_API_KEY", password);
    const bool legacy = writeServicePassword(L"vibe", L"MISTRAL_API_KEY", password);
    return current && legacy;
}

// Vibe reads the keyring before ~/.vibe/.env when the shell variable is unset, so a differing keyring wins.
void preferMistralKeyring(std::vector<TokenRecord>& records) {
    auto key = readMistralKeyring();
    if (!key || key->empty()) return;
    const bool differs = std::ranges::any_of(records, [&](const TokenRecord& record) {
        return !record.accessToken.empty() && record.accessToken != *key;
    });
    if (records.empty() || differs) {
        for (auto& record : records) SecureZeroMemory(record.accessToken.data(), record.accessToken.size());
        records.clear();
        TokenRecord keyring;
        keyring.accessToken = *key;
        records.push_back(std::move(keyring));
    }
    SecureZeroMemory(key->data(), key->size());
}

// Background sync only imports. A CLI login the user made is never overwritten from here: CLI files are written
// only to pass on a refresh of the file's own token (propagateRefreshToCli) or after an explicit sign-in or account
// selection (applyAccountToCli). Writing a "newer looking" stored copy is how a stale session replaced fresh logins.
void syncProviderTokens(std::wstring_view id) {
    if (!backgroundSyncAllowed(id) || !cliTokenSyncEnabled()) return;
    // Managed accounts follow the selected CLI token through loadAuth and adoptNewerCliToken.
    if (managedAccounts(id)) return;
    const auto format = cliFormatForProvider(utf8(id));
    if (!format) return;
    const auto paths = tokenSyncWritePaths(id);
    if (paths.empty()) return;
    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    std::optional<TokenRecord> best;
    bool bestIsAgy = false;
    for (const auto& path : paths) {
        auto body = readUtf8File(path);
        if (!body) continue;
        auto record = parseCliTokenRecord(*format, *body);
        SecureZeroMemory(body->data(), body->size());
        if (!tokenRecordUsable(record, nowMs)) continue;
        // A Gemini CLI oauth_creds.json expiry can outrank agy even though that login cannot read Antigravity quota.
        const bool agy = id == L"antigravity" && antigravityCliTokenPath(path);
        if (bestIsAgy && !agy) continue;
        if (!best || (agy && !bestIsAgy) || pickLatestValidToken(*best, record, nowMs) == TokenPick::Right) {
            best = std::move(record);
            bestIsAgy = agy;
        }
    }
    if (id == L"mistral") {
        if (auto key = readMistralKeyring()) {
            TokenRecord keyring;
            keyring.accessToken = std::move(*key);
            if (tokenRecordUsable(keyring, nowMs) && (!best || best->accessToken != keyring.accessToken)) {
                if (best) SecureZeroMemory(best->accessToken.data(), best->accessToken.size());
                best = std::move(keyring);
            } else {
                SecureZeroMemory(keyring.accessToken.data(), keyring.accessToken.size());
            }
        }
    }
    if (!best) return;
    const TokenRecord stored = recordFromAuth(loadStoredAuth(id));
    if (stored.accessToken == best->accessToken && stored.refreshToken == best->refreshToken) return;
    if (!tokenRecordUsable(stored, nowMs) || bestIsAgy || pickLatestValidToken(*best, stored, nowMs) == TokenPick::Left) {
        saveAuth(id, authFromRecord(*best));
    }
}

// After HypeLimits rotates a refresh token, update exactly the CLI files that held the consumed token so their
// CLI stays signed in. Files holding any other login are left alone, and missing files are not created.
void propagateRefreshToCli(std::wstring_view id, const std::string& consumedRefreshToken, const AuthMaterial& refreshed) {
    if (consumedRefreshToken.empty()) return;
    const auto format = cliFormatForProvider(utf8(id));
    if (!format) return;
    for (const auto& path : tokenSyncWritePaths(id)) {
        auto body = readUtf8File(path);
        if (!body) continue;
        auto record = parseCliTokenRecord(*format, *body);
        if (record.refreshToken == consumedRefreshToken) {
            auto merged = mergeCliCredentialJson(*format, *body, recordFromAuth(refreshed));
            writeUtf8FileAtomic(path, merged);
            SecureZeroMemory(merged.data(), merged.size());
        }
        SecureZeroMemory(record.accessToken.data(), record.accessToken.size());
        SecureZeroMemory(record.refreshToken.data(), record.refreshToken.size());
        SecureZeroMemory(body->data(), body->size());
    }
}

// A Vibe install (its ~/.vibe folder exists) with no MISTRAL_API_KEY in .env has no login to replace, so give it the
// stored key. Otherwise a key that reached HypeLimits by paste or the Windows keyring never reaches WSL's vibe.
void shareMistralKeyWithSignedOutVibe() {
    if (!backgroundSyncAllowed(L"mistral") || !cliTokenSyncEnabled()) return;
    auto auth = loadStoredAuth(L"mistral");
    if (auth.token.empty()) return;
    // Windows Vibe reads its keyring first, so a key there means the Windows CLI is already signed in.
    auto keyring = readMistralKeyring();
    const bool windowsSignedIn = keyring.has_value();
    if (keyring) SecureZeroMemory(keyring->data(), keyring->size());
    const std::wstring windowsPath = cliSyncPath(L"mistral");
    for (const auto& path : tokenSyncWritePaths(L"mistral")) {
        if (windowsSignedIn && path == windowsPath) continue;
        const auto slash = path.find_last_of(L'\\');
        if (slash == std::wstring::npos) continue;
        const DWORD dir = GetFileAttributesW(path.substr(0, slash).c_str());
        if (dir == INVALID_FILE_ATTRIBUTES || (dir & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
        auto body = readUtf8File(path);
        if (!body && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) continue;
        std::string existing = body.value_or("");
        auto record = parseCliTokenRecord(CliCredentialFormat::VibeEnv, existing);
        if (record.accessToken.empty()) {
            auto merged = mergeCliCredentialJson(CliCredentialFormat::VibeEnv, existing, recordFromAuth(auth));
            writeUtf8FileAtomic(path, merged);
            SecureZeroMemory(merged.data(), merged.size());
        }
        SecureZeroMemory(record.accessToken.data(), record.accessToken.size());
        SecureZeroMemory(existing.data(), existing.size());
        if (body) SecureZeroMemory(body->data(), body->size());
    }
    SecureZeroMemory(auth.token.data(), auth.token.size());
}

void syncAllProviderTokens() {
    if (!cliTokenSyncEnabled()) return;
    for (const wchar_t* id : {L"anthropic", L"openai", L"xai", L"antigravity", L"moonshot", L"mistral"}) syncProviderTokens(id);
    shareMistralKeyWithSignedOutVibe();
}

bool antigravityCliTokenPath(const std::wstring& path) {
    return path.ends_with(L"antigravity-oauth-token");
}

AuthMaterial loadCliAuth(std::wstring_view id) {
    const auto format = cliFormatForProvider(utf8(id));
    std::vector<TokenRecord> records;
    std::vector<TokenRecord> agyRecords;
    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    for (const auto& path : allCliReadPaths(id)) {
        auto json = readUtf8File(path);
        if (!json) continue;
        TokenRecord record = format ? parseCliTokenRecord(*format, *json) : recordFromAuth(parseAuthJson(*json));
        SecureZeroMemory(json->data(), json->size());
        if (record.accessToken.empty() && record.refreshToken.empty()) continue;
        if (id == L"antigravity" && antigravityCliTokenPath(path) && tokenRecordUsable(record, nowMs)) {
            agyRecords.push_back(record);
        }
        records.push_back(std::move(record));
    }
    if (id == L"mistral") preferMistralKeyring(records);
    // The Gemini CLI file can outlive its useful login. agy's own token file is the Antigravity session.
    if (!agyRecords.empty()) {
        AuthMaterial auth = authFromRecord(agyRecords[pickLatestValidTokenIndex(agyRecords, nowMs)]);
        auth.antigravityCli = true;
        return auth;
    }
    if (records.empty()) return {};
    return authFromRecord(records[pickLatestValidTokenIndex(records, nowMs)]);
}

bool allowOfficialCli(std::wstring_view id) {
    return readDword((accountSetting(id) + L".UseOfficialCli").c_str(), 1) != 0;
}

bool providerEnabledSetting(std::wstring_view id) {
    return readDword((L"Provider." + std::wstring(id) + L".Enabled").c_str(), 1) != 0;
}

bool backgroundSyncAllowed(std::wstring_view id) {
    return shouldBackgroundSyncProvider(providerEnabledSetting(id), allowOfficialCli(id));
}

AuthMaterial loadAuth(std::wstring_view id) {
    if (!backgroundSyncAllowed(id)) return loadStoredAuth(id);
    if (managedAccounts(id)) {
        auto stored = loadStoredAuth(id);
        if (!cliTokenSyncEnabled()) return stored;
        const auto cli = loadCliAuth(id);
        const bool same = sameCredentialAccount(recordFromAuth(stored), recordFromAuth(cli));
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        if (same && pickLatestValidToken(recordFromAuth(stored), recordFromAuth(cli), now) == TokenPick::Right) {
            if (saveAuth(id, cli)) return cli;
        }
        return stored;
    }
    AuthMaterial cli;
    if (allowOfficialCli(id)) cli = loadCliAuth(id);
    AuthMaterial stored = loadStoredAuth(id);
    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const TokenRecord cliRecord = recordFromAuth(cli);
    const TokenRecord storedRecord = recordFromAuth(stored);
    // A Gemini CLI oauth_creds.json expiry can outrank agy even though that login cannot read Antigravity quota.
    if (id == L"antigravity" && cli.antigravityCli && tokenRecordUsable(cliRecord, nowMs)) {
        if (pickLatestValidToken(storedRecord, cliRecord, nowMs) != TokenPick::Tie) saveAuth(id, cli);
        return cli;
    }
    const auto pick = pickLatestValidToken(cliRecord, storedRecord, nowMs);
    if (pick == TokenPick::Right) return stored;
    if (pick == TokenPick::Left) return cli;
    return tokenRecordUsable(storedRecord, nowMs) ? stored : cli;
}

bool hasAuth(std::wstring_view id) {
    auto auth = loadAuth(id);
    const bool ok = !auth.token.empty();
    SecureZeroMemory(auth.token.data(), auth.token.size());
    SecureZeroMemory(auth.refreshToken.data(), auth.refreshToken.size());
    return ok;
}

Metric unsupportedMetric(MetricKind kind) {
    Metric metric;
    metric.kind = kind;
    metric.state = MetricState::Unsupported;
    metric.diagnostic = "This provider does not expose a documented, authorized endpoint for this allowance.";
    return metric;
}

Metric authenticationMetric(MetricKind kind) {
    Metric metric;
    metric.kind = kind;
    metric.state = MetricState::AuthenticationRequired;
    metric.diagnostic = "Connect with the provider's official CLI login or paste its access token or API key.";
    return metric;
}

bool metricFetchable(std::wstring_view id, MetricKind kind) {
    if (id == L"deepseek") return kind == MetricKind::ApiCredit;
    return true;
}

Metric initialMetric(std::wstring_view id, MetricKind kind) {
    if (metricFetchable(id, kind)) return authenticationMetric(kind);
    return unsupportedMetric(kind);
}

// Rolling record of every HTTPS request and poll outcome: %LOCALAPPDATA%\HypeLimits\poll.log, with one older file
// kept as poll.log.1. Hosts, paths without query strings, statuses and error codes only; never tokens or bodies.
std::mutex pollLogMutex;

std::filesystem::path pollLogFile() {
    static const std::filesystem::path path = [] {
        PWSTR local{};
        if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)) || !local) return std::filesystem::path{};
        std::filesystem::path root = std::filesystem::path(local) / "HypeLimits";
        CoTaskMemFree(local);
        std::error_code ignored;
        std::filesystem::create_directories(root, ignored);
        return root / "poll.log";
    }();
    return path;
}

void appendPollLog(std::string_view line) {
    const auto path = pollLogFile();
    if (path.empty()) return;
    SYSTEMTIME local{};
    GetLocalTime(&local);
    const std::string text = std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02} {}\r\n", local.wYear, local.wMonth, local.wDay,
                                         local.wHour, local.wMinute, local.wSecond, line);
    const std::scoped_lock lock(pollLogMutex);
    std::error_code error;
    if (std::filesystem::file_size(path, error) > 512 * 1024 && !error) {
        auto older = path;
        older += ".1";
        std::filesystem::rename(path, older, error);
    }
    const HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written{};
    WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(file);
}

constexpr std::string_view kUnreachablePrefix = "The provider could not be reached";

// Why a request got no HTTP answer, short enough for a tooltip.
std::string transportError(DWORD code) {
    std::string reason;
    switch (code) {
    case ERROR_WINHTTP_TIMEOUT: reason = "timed out"; break;
    case ERROR_WINHTTP_NAME_NOT_RESOLVED: reason = "name not resolved"; break;
    case ERROR_WINHTTP_CANNOT_CONNECT: reason = "could not connect"; break;
    case ERROR_WINHTTP_CONNECTION_ERROR: reason = "connection dropped"; break;
    case ERROR_WINHTTP_SECURE_FAILURE: reason = "TLS failure"; break;
    default: break;
    }
    if (reason.empty()) return std::format("{} (Windows error {}).", kUnreachablePrefix, code);
    return std::format("{} ({}, Windows error {}).", kUnreachablePrefix, reason, code);
}

struct HttpResponse {
    DWORD status{};
    std::string body;
    std::string error;
    std::wstring url;
    std::wstring location;
    std::optional<std::chrono::seconds> retryAfter;
};

struct HttpRequest {
    std::wstring host;
    std::wstring path;
    std::wstring method{L"GET"};
    std::string token;
    std::wstring extraHeaders;
    std::string body;
    bool followRedirects{true};
};

HttpResponse httpsRequest(const HttpRequest& spec) {
    HttpResponse result;
    const ULONGLONG startedTick = GetTickCount64();
    HINTERNET session = WinHttpOpen(L"HypeLimits/0.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) { result.error = "Could not initialize Windows networking."; return result; }
    WinHttpSetTimeouts(session, 5000, 5000, 8000, 8000);
    HINTERNET connection = WinHttpConnect(session, spec.host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET request = connection ? WinHttpOpenRequest(connection, spec.method.c_str(), spec.path.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
    if (request && !spec.followRedirects) {
        DWORD disable = WINHTTP_DISABLE_REDIRECTS;
        WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable));
    }
    // Decline an optional client certificate. console.mistral.ai asks for one, and WinHTTP
    // otherwise aborts with ERROR_WINHTTP_CLIENT_AUTH_CERT_NEEDED before any response.
    if (request) WinHttpSetOption(request, WINHTTP_OPTION_CLIENT_CERT_CONTEXT, WINHTTP_NO_CLIENT_CERT_CONTEXT, 0);
    std::wstring headers;
    if (!spec.token.empty()) headers += L"Authorization: Bearer " + wide(spec.token) + L"\r\n";
    headers += spec.extraHeaders;
    if (!spec.body.empty() && headers.find(L"Content-Type:") == std::wstring::npos) {
        headers += L"Content-Type: application/json\r\n";
    }
    BOOL sent = request && (headers.empty() || WinHttpAddRequestHeaders(request, headers.c_str(), static_cast<DWORD>(-1),
                                                    WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE))
                        && WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                              spec.body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(spec.body.data()),
                                              static_cast<DWORD>(spec.body.size()), static_cast<DWORD>(spec.body.size()), 0)
                        && WinHttpReceiveResponse(request, nullptr);
    if (sent) {
        DWORD statusSize = sizeof(result.status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &result.status, &statusSize, WINHTTP_NO_HEADER_INDEX);
        wchar_t location[2048]{};
        DWORD locationSize = sizeof(location);
        if (WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, location, &locationSize,
                                WINHTTP_NO_HEADER_INDEX)) {
            result.location = location;
        }
        wchar_t retryAfter[64]{};
        DWORD retryAfterSize = sizeof(retryAfter);
        if (WinHttpQueryHeaders(request, WINHTTP_QUERY_RETRY_AFTER, WINHTTP_HEADER_NAME_BY_INDEX, retryAfter, &retryAfterSize,
                                WINHTTP_NO_HEADER_INDEX)) {
            result.retryAfter = parseRetryAfter(utf8(retryAfter));
        }
        DWORD urlSize = 0;
        WinHttpQueryOption(request, WINHTTP_OPTION_URL, nullptr, &urlSize);
        if (urlSize > sizeof(wchar_t)) {
            result.url.assign(urlSize / sizeof(wchar_t), L'\0');
            if (WinHttpQueryOption(request, WINHTTP_OPTION_URL, result.url.data(), &urlSize)) {
                if (!result.url.empty() && result.url.back() == L'\0') result.url.pop_back();
            }
        }
        while (result.body.size() < 1024 * 1024) {
            DWORD available{};
            if (!WinHttpQueryDataAvailable(request, &available) || available == 0) break;
            const auto oldSize = result.body.size();
            result.body.resize(oldSize + std::min<DWORD>(available, static_cast<DWORD>(1024 * 1024 - oldSize)));
            DWORD read{};
            if (!WinHttpReadData(request, result.body.data() + oldSize,
                                 static_cast<DWORD>(result.body.size() - oldSize), &read)) {
                result.body.resize(oldSize); break;
            }
            result.body.resize(oldSize + read);
        }
    } else {
        result.error = transportError(GetLastError());
    }
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    SecureZeroMemory(headers.data(), headers.size() * sizeof(wchar_t));
    const std::wstring_view path = std::wstring_view(spec.path).substr(0, spec.path.find(L'?'));
    appendPollLog(std::format("http {} {}{} -> {} {}ms{}", utf8(spec.method), utf8(spec.host), utf8(path), result.status,
                              GetTickCount64() - startedTick, result.status ? std::string{} : " " + result.error));
    return result;
}

HttpResponse httpsGet(std::wstring_view host, std::wstring_view path, std::string_view token, std::wstring extraHeaders = {}) {
    return httpsRequest({std::wstring(host), std::wstring(path), L"GET", std::string(token), std::move(extraHeaders), {}});
}

HttpResponse httpsPost(std::wstring_view host, std::wstring_view path, std::string_view body, std::wstring extraHeaders) {
    HttpRequest spec;
    spec.host = std::wstring(host);
    spec.path = std::wstring(path);
    spec.method = L"POST";
    spec.body = std::string(body);
    spec.extraHeaders = std::move(extraHeaders);
    return httpsRequest(spec);
}

std::string urlEncode(std::string_view value) {
    std::string out;
    for (const unsigned char ch : value) {
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            out.push_back(static_cast<char>(ch));
        } else {
            out += std::format("%{:02X}", ch);
        }
    }
    return out;
}

std::string base64Url(const unsigned char* data, std::size_t size) {
    static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve((size + 2) / 3 * 4);
    for (std::size_t i = 0; i < size; i += 3) {
        unsigned int n = data[i] << 16;
        if (i + 1 < size) n |= data[i + 1] << 8;
        if (i + 2 < size) n |= data[i + 2];
        out.push_back(kTable[(n >> 18) & 63]);
        out.push_back(kTable[(n >> 12) & 63]);
        if (i + 1 < size) out.push_back(kTable[(n >> 6) & 63]);
        if (i + 2 < size) out.push_back(kTable[n & 63]);
    }
    return out;
}

std::string randomUrlToken(std::size_t bytes) {
    std::vector<unsigned char> buffer(bytes);
    BCryptGenRandom(nullptr, buffer.data(), static_cast<ULONG>(buffer.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    return base64Url(buffer.data(), buffer.size());
}

std::string sha256Url(std::string_view input) {
    BCRYPT_ALG_HANDLE alg{};
    unsigned char digest[32]{};
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
    const NTSTATUS hashed = BCryptHash(alg, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(input.data())),
                                       static_cast<ULONG>(input.size()), digest, sizeof(digest));
    BCryptCloseAlgorithmProvider(alg, 0);
    if (hashed != 0) return {};
    return base64Url(digest, sizeof(digest));
}

void applyTokenResponse(AuthMaterial& auth, const std::string& json) {
    if (auto identity = jsonString(json, "id_token")) auth.idToken = *identity;
    if (auto access = jsonString(json, "access_token")) auth.token = *access;
    if (auto refresh = jsonString(json, "refresh_token")) auth.refreshToken = *refresh;
    if (auto account = jsonString(json, "account_id")) auth.accountId = *account;
    if (const auto expIn = jsonNumber(json, "expires_in")) {
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        auth.expiresAtMs = now + static_cast<std::int64_t>(*expIn * 1000.0);
    }
    auth.observedAtMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    if (auth.accountId.empty()) auth.accountId = chatgptAccountIdFromJwt(auth.token);
    if (auth.accountId.empty()) auth.accountId = chatgptAccountIdFromJwt(auth.idToken);
    const auto name = accountNameFromJson(json);
    if (!name.empty()) auth.displayName = name;
}

std::wstring kimiIdentityHeaders() {
    wchar_t computer[MAX_COMPUTERNAME_LENGTH + 1]{};
    DWORD computerSize = static_cast<DWORD>(std::size(computer));
    GetComputerNameW(computer, &computerSize);
    return std::format(
        L"Content-Type: application/x-www-form-urlencoded\r\nAccept: application/json\r\n"
        L"X-Msh-Platform: kimi_cli\r\nX-Msh-Version: hypelimits\r\nX-Msh-Device-Name: {}\r\n"
        L"X-Msh-Device-Model: Windows\r\nX-Msh-Os-Version: Windows\r\nX-Msh-Device-Id: hypelimits-{}\r\n",
        computer, computer);
}

std::wstring kimiUsageHeaders() {
    wchar_t computer[MAX_COMPUTERNAME_LENGTH + 1]{};
    DWORD computerSize = static_cast<DWORD>(std::size(computer));
    GetComputerNameW(computer, &computerSize);
    return std::format(
        L"Accept: application/json\r\n"
        L"X-Msh-Platform: kimi_cli\r\nX-Msh-Version: hypelimits\r\nX-Msh-Device-Name: {}\r\n"
        L"X-Msh-Device-Model: Windows\r\nX-Msh-Os-Version: Windows\r\nX-Msh-Device-Id: hypelimits-{}\r\n",
        computer, computer);
}

constexpr char kGoogleClientId[] = "681255809395-oo8ft2oprdrnp9e3aqf6av3hmdib135j.apps.googleusercontent.com";
constexpr char kGoogleScopes[] =
    "https://www.googleapis.com/auth/cloud-platform https://www.googleapis.com/auth/userinfo.email https://www.googleapis.com/auth/userinfo.profile";
constexpr char kAntigravityScopes[] =
    "https://www.googleapis.com/auth/cloud-platform https://www.googleapis.com/auth/userinfo.email https://www.googleapis.com/auth/userinfo.profile "
    "https://www.googleapis.com/auth/cclog https://www.googleapis.com/auth/experimentsandconfigs";

struct AntigravityOAuthClient {
    std::string id;
    std::string secret;
};

struct GoogleOAuthConfig {
    std::string clientId;
    std::string clientSecret;
    std::string scopes;
    bool fromAgy{false};
};

// The desktop client id and secret ship inside the agy binary. Keep them out of the repo.
// The scan itself lives in the core library so a secret packed against the next string is tested.
std::vector<AntigravityOAuthClient> clientsFromAgyBinary(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    // Keep a tail so a client id or secret that straddles a read is seen on the next pass.
    // The tail must be declared before the lambda that captures it: MSVC rejects a use before the local exists.
    std::string window;
    AntigravityBinaryScan found;
    std::vector<char> buffer(1024 * 1024);
    const auto scan = [&](bool final) {
        scanAntigravityBinary(window, found);
        if (!final && window.size() > 200) {
            const auto drop = window.size() - 200;
            SecureZeroMemory(window.data(), drop);
            window.erase(0, drop);
        }
    };
    DWORD read = 0;
    while (ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) && read > 0) {
        window.append(buffer.data(), read);
        scan(false);
    }
    CloseHandle(file);
    scan(true);
    SecureZeroMemory(buffer.data(), buffer.size());
    SecureZeroMemory(window.data(), window.size());
    auto ordered = antigravityClientsFromScan(found);
    if (!found.secret.empty()) SecureZeroMemory(found.secret.data(), found.secret.size());
    std::vector<AntigravityOAuthClient> clients;
    clients.reserve(ordered.size());
    for (auto& client : ordered) clients.push_back({std::move(client.id), std::move(client.secret)});
    return clients;
}

std::vector<AntigravityOAuthClient> discoverAntigravityOAuthClients() {
    static std::mutex cacheMutex;
    static std::vector<AntigravityOAuthClient> cachedClients;
    {
        std::lock_guard lock(cacheMutex);
        if (!cachedClients.empty()) return cachedClients;
    }
    std::vector<std::wstring> paths;
    const auto cached = cachedWslHomes();
    const auto homes = cached->empty() ? discoverWslHomes() : *cached;
    for (const auto& home : homes) paths.push_back(joinHomeRelative(home.home, ".local/bin/agy"));
    for (const auto& distro : listWslDistros()) {
        paths.push_back(L"\\\\wsl.localhost\\" + distro + L"\\usr\\local\\bin\\agy");
        paths.push_back(L"\\\\wsl$\\" + distro + L"\\usr\\local\\bin\\agy");
    }
    const auto profile = userProfile();
    if (!profile.empty()) paths.push_back(profile + L"\\.local\\bin\\agy.exe");
    wchar_t localAppData[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH) > 0) {
        paths.push_back(std::wstring(localAppData) + L"\\agy\\agy.exe");
    }
    std::vector<AntigravityOAuthClient> clients;
    for (const auto& path : paths) {
        auto found = clientsFromAgyBinary(path);
        clients.insert(clients.end(), found.begin(), found.end());
        if (!clients.empty()) break;
    }
    if (!clients.empty()) {
        std::lock_guard lock(cacheMutex);
        if (cachedClients.empty()) cachedClients = clients;
    }
    return clients;
}

std::optional<GoogleOAuthConfig> resolveGoogleSignInConfig() {
    auto clients = discoverAntigravityOAuthClients();
    if (!clients.empty()) {
        GoogleOAuthConfig config{clients.front().id, clients.front().secret, kAntigravityScopes, true};
        for (auto& client : clients) {
            if (!client.secret.empty()) SecureZeroMemory(client.secret.data(), client.secret.size());
        }
        return config;
    }
    auto secret = loadGoogleClientSecret();
    if (!secret.empty()) return GoogleOAuthConfig{kGoogleClientId, std::move(secret), kGoogleScopes, false};
    return std::nullopt;
}

bool hasGoogleSignInClient() {
    auto config = resolveGoogleSignInConfig();
    if (!config) return false;
    SecureZeroMemory(config->clientSecret.data(), config->clientSecret.size());
    return true;
}

HttpResponse refreshAntigravityToken(const std::string& refreshToken) {
    static std::mutex chosenMutex;
    static std::optional<AntigravityOAuthClient> chosen;
    std::vector<AntigravityOAuthClient> clients;
    {
        std::lock_guard lock(chosenMutex);
        if (chosen) clients.push_back(*chosen);
    }
    auto appendUnique = [&](AntigravityOAuthClient client) {
        const bool exists = std::ranges::any_of(clients, [&](const AntigravityOAuthClient& existing) {
            return existing.id == client.id && existing.secret == client.secret;
        });
        if (!exists) clients.push_back(std::move(client));
        else if (!client.secret.empty()) SecureZeroMemory(client.secret.data(), client.secret.size());
    };
    for (auto& client : discoverAntigravityOAuthClients()) appendUnique(std::move(client));
    if (auto secret = loadGoogleClientSecret(); !secret.empty()) {
        appendUnique({kGoogleClientId, std::move(secret)});
    }
    HttpResponse succeeded;
    for (const auto& client : clients) {
        std::string body = "grant_type=refresh_token&refresh_token=" + urlEncode(refreshToken) +
                           "&client_id=" + urlEncode(client.id) +
                           "&client_secret=" + urlEncode(client.secret);
        HttpResponse response = httpsPost(L"oauth2.googleapis.com", L"/token", body, L"Content-Type: application/x-www-form-urlencoded\r\n");
        SecureZeroMemory(body.data(), body.size());
        if (response.status == 200 && jsonString(response.body, "access_token")) {
            {
                std::lock_guard lock(chosenMutex);
                chosen = client;
            }
            succeeded = std::move(response);
            break;
        }
    }
    for (auto& client : clients) {
        if (!client.secret.empty()) SecureZeroMemory(client.secret.data(), client.secret.size());
    }
    return succeeded;
}

// A rejected refresh token is stale (rotated elsewhere). Retrying it only invites the provider to revoke the
// whole token family, which signs the provider's CLI out. Back off instead.
std::map<std::wstring, ULONGLONG> refreshBlockedUntil;
std::mutex refreshBlockedMutex;

std::wstring refreshBlockKey(std::wstring_view credentialId, const AuthMaterial& auth) {
    return std::wstring(credentialId) + L"|" + wide(auth.refreshToken.substr(auth.refreshToken.size() > 12 ? auth.refreshToken.size() - 12 : 0));
}

bool refreshTokenRejected(std::wstring_view credentialId, const AuthMaterial& auth) {
    std::lock_guard lock(refreshBlockedMutex);
    const auto found = refreshBlockedUntil.find(refreshBlockKey(credentialId, auth));
    return found != refreshBlockedUntil.end() && found->second > GetTickCount64();
}

bool refreshOAuth(std::wstring_view credentialId, AuthMaterial& auth) {
    if (auth.refreshToken.empty()) return false;
    const std::wstring blockKey = refreshBlockKey(credentialId, auth);
    if (refreshTokenRejected(credentialId, auth)) return false;
    const auto slotMarker = credentialId.find(L"/account-");
    const std::wstring providerStorage = slotMarker == std::wstring_view::npos
        ? std::wstring(credentialId) : std::wstring(credentialId.substr(0, slotMarker));
    const std::wstring_view id = providerStorage;
    HttpResponse response;
    if (id == L"anthropic") {
        const std::string body = std::format(
            "{{\"grant_type\":\"refresh_token\",\"refresh_token\":\"{}\",\"client_id\":\"9d1c250a-e61b-44d9-88ed-5944d1962f5e\"}}",
            jsonEscape(auth.refreshToken));
        response = httpsPost(L"platform.claude.com", L"/v1/oauth/token", body, L"Content-Type: application/json\r\n");
    } else if (id == L"openai") {
        const std::string body = "grant_type=refresh_token&refresh_token=" + urlEncode(auth.refreshToken) +
                                 "&client_id=" + urlEncode("app_EMoamEEZ73f0CkXaXp7hrann");
        response = httpsPost(L"auth.openai.com", L"/oauth/token", body, L"Content-Type: application/x-www-form-urlencoded\r\n");
    } else if (id == L"xai") {
        const std::string body = "grant_type=refresh_token&refresh_token=" + urlEncode(auth.refreshToken) +
                                 "&client_id=" + urlEncode("b1a00492-073a-47ea-816f-4c329264a828");
        response = httpsPost(L"auth.x.ai", L"/oauth2/token", body, L"Content-Type: application/x-www-form-urlencoded\r\n");
    } else if (id == L"antigravity") {
        // agy issues refresh tokens for its own desktop client, not the Gemini CLI client.
        response = refreshAntigravityToken(auth.refreshToken);
        if (response.status != 200) return false;
    } else if (id == L"moonshot") {
        const std::string body = "grant_type=refresh_token&refresh_token=" + urlEncode(auth.refreshToken) +
                                 "&client_id=" + urlEncode("17e5f671-d194-4dfb-9706-5516cb48c098");
        response = httpsPost(L"auth.kimi.com", L"/api/oauth/token", body, kimiIdentityHeaders());
    } else {
        return false;
    }
    if (response.status != 200 || !jsonString(response.body, "access_token")) {
        if (response.status >= 400 && response.status < 500 && response.status != 429) {
            std::lock_guard lock(refreshBlockedMutex);
            refreshBlockedUntil[blockKey] = GetTickCount64() + 6ULL * 60 * 60 * 1000;
        }
        return false;
    }
    std::string consumedRefreshToken = auth.refreshToken;
    applyTokenResponse(auth, response.body);
    SecureZeroMemory(response.body.data(), response.body.size());
    // The provider has already consumed the old refresh token, so losing this save would force a new sign-in.
    for (int attempt = 0; attempt < 3 && !saveAuth(credentialId, auth); ++attempt) Sleep(250);
    // Only CLI files that held the consumed token are updated; other slots and other logins are untouched.
    if (slotMarker == std::wstring_view::npos) propagateRefreshToCli(id, consumedRefreshToken, auth);
    SecureZeroMemory(consumedRefreshToken.data(), consumedRefreshToken.size());
    return true;
}

bool providerHasSubscriptionOAuth(std::wstring_view id) {
    return id == L"anthropic" || id == L"openai" || id == L"xai" || id == L"antigravity" || id == L"moonshot" || id == L"mistral";
}

// Mistral sign-in returns a long-lived API key. It cannot be repeated unattended, so silent re-auth stays off.
bool providerHasOfficialReauth(std::wstring_view id) {
    return id == L"anthropic" || id == L"openai" || id == L"xai" || id == L"antigravity" || id == L"moonshot";
}

void markOfficialLogin(std::wstring_view id, bool official) {
    writeDword((accountSetting(id) + L".OfficialLogin").c_str(), official ? 1 : 0);
}

bool accountUsedOfficialSignIn(std::wstring_view id) {
    if (readDword((accountSetting(id) + L".OfficialLogin").c_str(), 0) != 0) return true;
    auto auth = loadAuth(id);
    const bool official = !auth.refreshToken.empty();
    SecureZeroMemory(auth.token.data(), auth.token.size());
    SecureZeroMemory(auth.refreshToken.data(), auth.refreshToken.size());
    return official;
}

std::vector<std::string> cookieHostSuffixes(std::wstring_view id) {
    if (id == L"anthropic") return {"claude.ai", "claude.com", "anthropic.com"};
    if (id == L"openai") return {"chatgpt.com", "openai.com", "auth.openai.com"};
    if (id == L"xai") return {"x.ai", "grok.com", "auth.x.ai"};
    if (id == L"antigravity") return {"google.com", "googleapis.com", "googleusercontent.com"};
    if (id == L"moonshot") return {"kimi.ai", "kimi.com", "moonshot.ai", "auth.kimi.com"};
    return {};
}

std::wstring webViewUserDataFolder() {
    PWSTR local{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)) || !local) return {};
    const std::wstring root = std::wstring(local) + L"\\HypeLimits";
    CoTaskMemFree(local);
    CreateDirectoryW(root.c_str(), nullptr);
    const std::wstring path = root + L"\\WebView2";
    CreateDirectoryW(path.c_str(), nullptr);
    return path;
}

std::optional<std::string> codeFromHttp(const HttpResponse& response) {
    std::string haystack = utf8(response.url) + "\n" + utf8(response.location) + "\n" + response.body;
    return extractAuthorizationCode(haystack);
}

std::string claudeAuthorizeQuery(std::string_view challenge, std::string_view state) {
    // Claude.ai rejects states shorter than 32 random bytes with "Invalid request format".
    return std::format(
        "/cai/oauth/authorize?code=true&client_id=9d1c250a-e61b-44d9-88ed-5944d1962f5e&response_type=code"
        "&redirect_uri=https%3A%2F%2Fplatform.claude.com%2Foauth%2Fcode%2Fcallback"
        "&scope=org%3Acreate_api_key%20user%3Aprofile%20user%3Ainference%20user%3Asessions%3Aclaude_code%20user%3Amcp_servers%20user%3Afile_upload"
        "&code_challenge={}&code_challenge_method=S256&state={}",
        challenge, state);
}

bool exchangeClaudeCode(AuthMaterial& auth, std::string_view code, std::string_view verifier, std::string_view state) {
    const std::string body = std::format(
        "{{\"grant_type\":\"authorization_code\",\"code\":\"{}\",\"redirect_uri\":\"https://platform.claude.com/oauth/code/callback\","
        "\"client_id\":\"9d1c250a-e61b-44d9-88ed-5944d1962f5e\",\"code_verifier\":\"{}\",\"state\":\"{}\"}}",
        jsonEscape(std::string{code}), jsonEscape(std::string{verifier}), jsonEscape(std::string{state}));
    const auto response = httpsPost(L"platform.claude.com", L"/v1/oauth/token", body, L"Content-Type: application/json\r\n");
    if (response.status != 200) return false;
    applyTokenResponse(auth, response.body);
    return !auth.token.empty();
}

struct DevicePoll {
    std::wstring host;
    std::wstring path;
    std::string body;
    std::wstring headers{L"Content-Type: application/x-www-form-urlencoded\r\nAccept: application/json\r\n"};
    int intervalMs{5000};
    DWORD timeoutMs{15 * 60 * 1000};
    std::function<bool(const HttpResponse&, AuthMaterial&)> complete;
};

bool waitForDeviceApproval(HWND parent, const std::wstring& userCode, const std::wstring& verifyUrl, DevicePoll poll, AuthMaterial& auth) {
    ShellExecuteW(parent, L"open", verifyUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    struct State {
        DevicePoll* poll;
        AuthMaterial* auth;
        DWORD lastPoll{};
        bool done{};
        bool ok{};
    } state{&poll, &auth, 0, false, false};

    const std::wstring content = L"A browser window opened for subscription sign-in (the same usage as the provider's own app).\n\nEnter this code if asked:\n\n" +
                                 userCode + L"\n\nWaiting for approval...";
    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.hwndParent = parent;
    cfg.dwFlags = TDF_CALLBACK_TIMER | TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    cfg.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    cfg.pszWindowTitle = kAppName;
    cfg.pszMainInstruction = L"Sign in with your subscription";
    cfg.pszContent = content.c_str();
    cfg.lpCallbackData = reinterpret_cast<LONG_PTR>(&state);
    cfg.pfCallback = [](HWND hwnd, UINT msg, WPARAM wParam, LPARAM, LONG_PTR data) -> HRESULT {
        auto* state = reinterpret_cast<State*>(data);
        if (msg == TDN_TIMER && !state->done) {
            if (wParam - state->lastPoll >= static_cast<WPARAM>(state->poll->intervalMs)) {
                state->lastPoll = static_cast<DWORD>(wParam);
                const auto response = httpsPost(state->poll->host, state->poll->path, state->poll->body, state->poll->headers);
                if (state->poll->complete(response, *state->auth)) {
                    state->ok = true;
                    state->done = true;
                    SendMessageW(hwnd, TDM_CLICK_BUTTON, IDCANCEL, 0);
                } else if (response.body.find("expired") != std::string::npos || response.body.find("access_denied") != std::string::npos) {
                    state->done = true;
                    SendMessageW(hwnd, TDM_CLICK_BUTTON, IDCANCEL, 0);
                } else if (response.body.find("slow_down") != std::string::npos) {
                    state->poll->intervalMs += 5000;
                }
            }
            if (wParam >= state->poll->timeoutMs) {
                state->done = true;
                SendMessageW(hwnd, TDM_CLICK_BUTTON, IDCANCEL, 0);
            }
        }
        if (msg == TDN_BUTTON_CLICKED && wParam == IDCANCEL) state->done = true;
        return S_OK;
    };
    TaskDialogIndirect(&cfg, nullptr, nullptr, nullptr);
    return state.ok && !auth.token.empty();
}

bool waitForDeviceApprovalSilent(HWND parent, const std::wstring& verifyUrl, DevicePoll poll, AuthMaterial& auth,
                                 const std::vector<BrowserCookie>& cookies) {
    poll.timeoutMs = std::min<DWORD>(poll.timeoutMs, 25000);
    std::atomic_bool done{false};
    std::jthread poller([&] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_IDLE);
        DWORD last = 0;
        const DWORD started = GetTickCount();
        while (!done.load() && GetTickCount() - started < poll.timeoutMs) {
            if (GetTickCount() - last >= static_cast<DWORD>(poll.intervalMs)) {
                last = GetTickCount();
                const auto response = httpsPost(poll.host, poll.path, poll.body, poll.headers);
                if (poll.complete(response, auth)) {
                    done = true;
                    return;
                }
                if (response.body.find("expired") != std::string::npos || response.body.find("access_denied") != std::string::npos) {
                    done = true;
                    return;
                }
                if (response.body.find("slow_down") != std::string::npos) poll.intervalMs += 5000;
            }
            Sleep(200);
        }
    });
    runWebViewOAuth(parent, verifyUrl, webViewUserDataFolder(), cookies, poll.timeoutMs);
    done = true;
    if (poller.joinable()) poller.join();
    return !auth.token.empty();
}

bool runClaudeOAuth(HWND parent, AuthMaterial& auth) {
    const std::string verifier = randomUrlToken(32);
    const std::string state = randomUrlToken(32);
    const std::string challenge = sha256Url(verifier);
    const std::wstring url = wide("https://claude.com" + claudeAuthorizeQuery(challenge, state));
    ShellExecuteW(parent, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    CREDUI_INFOW info{sizeof(info), parent, L"Claude subscription sign-in",
                      L"Finish sign-in in the browser, then paste the authorization code (code#state) into the password field.", nullptr};
    wchar_t user[2] = L"-";
    wchar_t secret[2048]{};
    BOOL save = FALSE;
    if (CredUIPromptForCredentialsW(&info, L"HypeLimits/anthropic-oauth", nullptr, 0, user, 2, secret, static_cast<ULONG>(std::size(secret)),
                                    &save, CREDUI_FLAGS_GENERIC_CREDENTIALS | CREDUI_FLAGS_ALWAYS_SHOW_UI | CREDUI_FLAGS_DO_NOT_PERSIST | CREDUI_FLAGS_EXCLUDE_CERTIFICATES) != NO_ERROR ||
        secret[0] == L'\0') {
        SecureZeroMemory(secret, sizeof(secret));
        return false;
    }
    std::string pasted = utf8(secret);
    SecureZeroMemory(secret, sizeof(secret));
    std::string code = pasted;
    if (const auto pos = pasted.find("code="); pos != std::string::npos) {
        code = pasted.substr(pos + 5);
        const auto end = code.find_first_of("&# ");
        if (end != std::string::npos) code = code.substr(0, end);
    } else if (const auto hash = pasted.find('#'); hash != std::string::npos) {
        code = pasted.substr(0, hash);
    }
    const std::string body = std::format(
        "{{\"grant_type\":\"authorization_code\",\"code\":\"{}\",\"redirect_uri\":\"https://platform.claude.com/oauth/code/callback\","
        "\"client_id\":\"9d1c250a-e61b-44d9-88ed-5944d1962f5e\",\"code_verifier\":\"{}\",\"state\":\"{}\"}}",
        jsonEscape(code), jsonEscape(verifier), jsonEscape(state));
    const auto response = httpsPost(L"platform.claude.com", L"/v1/oauth/token", body, L"Content-Type: application/json\r\n");
    if (response.status != 200) return false;
    applyTokenResponse(auth, response.body);
    return !auth.token.empty();
}

bool runCodexOAuth(HWND parent, AuthMaterial& auth) {
    const auto started = httpsPost(L"auth.openai.com", L"/api/accounts/deviceauth/usercode",
                                   R"({"client_id":"app_EMoamEEZ73f0CkXaXp7hrann"})", L"Content-Type: application/json\r\n");
    const auto deviceId = jsonString(started.body, "device_auth_id");
    const auto userCode = jsonString(started.body, "user_code");
    if (started.status != 200 || !deviceId || !userCode) return false;
    DevicePoll poll;
    poll.host = L"auth.openai.com";
    poll.path = L"/api/accounts/deviceauth/token";
    poll.body = std::format("{{\"device_auth_id\":\"{}\",\"user_code\":\"{}\"}}", jsonEscape(*deviceId), jsonEscape(*userCode));
    poll.headers = L"Content-Type: application/json\r\nAccept: application/json\r\n";
    poll.complete = [](const HttpResponse& response, AuthMaterial& out) {
        if (response.status != 200) return false;
        const auto code = jsonString(response.body, "authorization_code");
        const auto verifier = jsonString(response.body, "code_verifier");
        if (!code || !verifier) return false;
        const std::string body = "grant_type=authorization_code&code=" + urlEncode(*code) +
                                 "&code_verifier=" + urlEncode(*verifier) +
                                 "&client_id=" + urlEncode("app_EMoamEEZ73f0CkXaXp7hrann") +
                                 "&redirect_uri=" + urlEncode("https://auth.openai.com/deviceauth/callback");
        const auto tokens = httpsPost(L"auth.openai.com", L"/oauth/token", body, L"Content-Type: application/x-www-form-urlencoded\r\n");
        if (tokens.status != 200) return false;
        applyTokenResponse(out, tokens.body);
        return !out.token.empty();
    };
    return waitForDeviceApproval(parent, wide(*userCode), L"https://auth.openai.com/codex/device", poll, auth);
}

bool runGrokOAuth(HWND parent, AuthMaterial& auth) {
    const std::string startBody = "client_id=" + urlEncode("b1a00492-073a-47ea-816f-4c329264a828") +
                                  "&scope=" + urlEncode("openid profile email offline_access grok-cli:access api:access");
    const auto started = httpsPost(L"auth.x.ai", L"/oauth2/device/code", startBody,
                                   L"Content-Type: application/x-www-form-urlencoded\r\nAccept: application/json\r\n");
    const auto device = jsonString(started.body, "device_code");
    const auto userCode = jsonString(started.body, "user_code");
    auto verify = jsonString(started.body, "verification_uri_complete");
    if (!verify) verify = jsonString(started.body, "verification_uri");
    if (started.status != 200 || !device || !userCode) return false;
    DevicePoll poll;
    poll.host = L"auth.x.ai";
    poll.path = L"/oauth2/token";
    poll.body = "grant_type=" + urlEncode("urn:ietf:params:oauth:grant-type:device_code") +
                "&device_code=" + urlEncode(*device) +
                "&client_id=" + urlEncode("b1a00492-073a-47ea-816f-4c329264a828");
    if (const auto interval = jsonNumber(started.body, "interval")) poll.intervalMs = std::max(1000, static_cast<int>(*interval * 1000.0));
    poll.complete = [](const HttpResponse& response, AuthMaterial& out) {
        if (response.status != 200 || !jsonString(response.body, "access_token")) return false;
        applyTokenResponse(out, response.body);
        return true;
    };
    return waitForDeviceApproval(parent, wide(*userCode), wide(verify.value_or("https://auth.x.ai/oauth2/device")), poll, auth);
}

void sendLoopbackPage(SOCKET client, int status, std::string_view message) {
    const std::string page = std::format(
        "<!doctype html><meta charset=\"utf-8\"><title>HypeLimits</title>"
        "<body style=\"font-family:Segoe UI,sans-serif;margin:3em\"><p>{}</p></body>", message);
    const std::string response = std::format(
        "HTTP/1.1 {} {}\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: {}\r\nConnection: close\r\nCache-Control: no-store\r\n\r\n{}",
        status, status == 200 ? "OK" : "Not Found", page.size(), page);
    send(client, response.data(), static_cast<int>(response.size()), 0);
}

// Antigravity (or Gemini CLI fallback) installed-app login: browser PKCE with a one-shot listener on 127.0.0.1.
bool runGoogleOAuth(HWND parent, AuthMaterial& auth) {
    auto config = resolveGoogleSignInConfig();
    if (!config) return false;
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        SecureZeroMemory(config->clientSecret.data(), config->clientSecret.size());
        return false;
    }
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    int addrLen = sizeof(addr);
    BOOL exclusive = TRUE;
    if (listener != INVALID_SOCKET)
        setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
    if (listener == INVALID_SOCKET || bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        listen(listener, 4) != 0 || getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &addrLen) != 0) {
        if (listener != INVALID_SOCKET) closesocket(listener);
        WSACleanup();
        SecureZeroMemory(config->clientSecret.data(), config->clientSecret.size());
        return false;
    }
    u_long nonBlocking = 1;
    ioctlsocket(listener, FIONBIO, &nonBlocking);

    const std::string verifier = randomUrlToken(32);
    const std::string challenge = sha256Url(verifier);
    const std::string expectedState = randomUrlToken(32);
    const std::string redirect = std::format("http://127.0.0.1:{}/oauth2callback", ntohs(addr.sin_port));
    const std::string url = "https://accounts.google.com/o/oauth2/v2/auth?client_id=" + urlEncode(config->clientId) +
                            "&redirect_uri=" + urlEncode(redirect) + "&response_type=code&scope=" + urlEncode(config->scopes) +
                            "&access_type=offline&prompt=consent&code_challenge=" + challenge +
                            "&code_challenge_method=S256&state=" + expectedState;

    struct State {
        SOCKET listener;
        std::string expectedState;
        std::string code;
        bool done{false};
        bool failed{false};
    } state{listener, expectedState, {}, false, false};

    ShellExecuteW(parent, L"open", wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    const std::wstring content = L"A browser window opened for Google sign-in.\n\nChoose your Google account and allow access there. "
                                 L"This window closes when the browser returns to HypeLimits.";
    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.hwndParent = parent;
    cfg.dwFlags = TDF_CALLBACK_TIMER | TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    cfg.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    cfg.pszWindowTitle = kAppName;
    cfg.pszMainInstruction = L"Sign in with Google";
    cfg.pszContent = content.c_str();
    cfg.lpCallbackData = reinterpret_cast<LONG_PTR>(&state);
    cfg.pfCallback = [](HWND hwnd, UINT msg, WPARAM wParam, LPARAM, LONG_PTR data) -> HRESULT {
        auto* state = reinterpret_cast<State*>(data);
        if (msg == TDN_TIMER && !state->done) {
            for (int i = 0; i < 4 && !state->done; ++i) {
                SOCKET client = accept(state->listener, nullptr, nullptr);
                if (client == INVALID_SOCKET) break;
                u_long blocking = 0;
                ioctlsocket(client, FIONBIO, &blocking);
                DWORD timeout = 2000;
                setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
                std::string request;
                char buffer[2048];
                while (request.size() < 16384 && request.find("\r\n") == std::string::npos) {
                    const int got = recv(client, buffer, sizeof(buffer), 0);
                    if (got <= 0) break;
                    request.append(buffer, static_cast<std::size_t>(got));
                }
                auto callback = parseLoopbackCallback(request, "/oauth2callback");
                SecureZeroMemory(request.data(), request.size());
                if (!callback || callback->state != state->expectedState) {
                    sendLoopbackPage(client, 404, "Not found.");
                } else if (!callback->error.empty() || callback->code.empty()) {
                    sendLoopbackPage(client, 200, "Google sign-in was not completed. You can close this tab.");
                    state->failed = true;
                    state->done = true;
                } else {
                    sendLoopbackPage(client, 200, "Signed in to HypeLimits. You can close this tab.");
                    state->code = std::move(callback->code);
                    state->done = true;
                }
                if (callback) SecureZeroMemory(callback->code.data(), callback->code.size());
                shutdown(client, SD_SEND);
                closesocket(client);
            }
            if (state->done || wParam >= 10 * 60 * 1000) {
                state->done = true;
                SendMessageW(hwnd, TDM_CLICK_BUTTON, IDCANCEL, 0);
            }
        }
        if (msg == TDN_BUTTON_CLICKED && wParam == IDCANCEL) state->done = true;
        return S_OK;
    };
    TaskDialogIndirect(&cfg, nullptr, nullptr, nullptr);
    closesocket(listener);
    WSACleanup();

    bool ok = false;
    if (!state.failed && !state.code.empty()) {
        std::string body = "grant_type=authorization_code&code=" + urlEncode(state.code) +
                           "&redirect_uri=" + urlEncode(redirect) + "&client_id=" + urlEncode(config->clientId) +
                           "&client_secret=" + urlEncode(config->clientSecret) + "&code_verifier=" + urlEncode(verifier);
        auto response = httpsPost(L"oauth2.googleapis.com", L"/token", body, L"Content-Type: application/x-www-form-urlencoded\r\n");
        SecureZeroMemory(body.data(), body.size());
        if (response.status == 200 && jsonString(response.body, "access_token")) {
            applyTokenResponse(auth, response.body);
            auth.antigravityCli = config->fromAgy;
            ok = !auth.token.empty();
        }
        SecureZeroMemory(response.body.data(), response.body.size());
    }
    SecureZeroMemory(state.code.data(), state.code.size());
    SecureZeroMemory(config->clientSecret.data(), config->clientSecret.size());
    return ok;
}

bool startKimiDevice(DevicePoll& poll, std::wstring& userCode, std::wstring& verifyUrl) {
    constexpr char kClient[] = "17e5f671-d194-4dfb-9706-5516cb48c098";
    const std::string startBody = "client_id=" + urlEncode(kClient);
    const auto started = httpsPost(L"auth.kimi.com", L"/api/oauth/device_authorization", startBody, kimiIdentityHeaders());
    const auto device = jsonString(started.body, "device_code");
    const auto code = jsonString(started.body, "user_code");
    auto verify = jsonString(started.body, "verification_uri_complete");
    if (!verify) verify = jsonString(started.body, "verification_uri");
    if (started.status != 200 || !device || !code) return false;
    userCode = wide(*code);
    verifyUrl = wide(verify.value_or("https://www.kimi.com/code/authorize_device"));
    poll.host = L"auth.kimi.com";
    poll.path = L"/api/oauth/token";
    poll.body = "grant_type=" + urlEncode("urn:ietf:params:oauth:grant-type:device_code") +
                "&device_code=" + urlEncode(*device) + "&client_id=" + urlEncode(kClient);
    poll.headers = kimiIdentityHeaders();
    if (const auto interval = jsonNumber(started.body, "interval")) poll.intervalMs = std::max(1000, static_cast<int>(*interval * 1000.0));
    poll.complete = [](const HttpResponse& response, AuthMaterial& out) {
        if (response.status != 200 || !jsonString(response.body, "access_token")) return false;
        applyTokenResponse(out, response.body);
        return true;
    };
    return true;
}

bool runKimiOAuth(HWND parent, AuthMaterial& auth) {
    DevicePoll poll;
    std::wstring userCode;
    std::wstring verifyUrl;
    if (!startKimiDevice(poll, userCode, verifyUrl)) return false;
    return waitForDeviceApproval(parent, userCode, verifyUrl, poll, auth);
}

bool consoleMistralUrl(std::string_view url, std::wstring& path) {
    constexpr std::string_view prefix = "https://console.mistral.ai";
    if (!url.starts_with(prefix)) return false;
    const auto rest = url.substr(prefix.size());
    if (!rest.empty() && rest.front() != '/') return false;
    path = wide(rest.empty() ? std::string_view{"/"} : rest);
    return !path.empty();
}

bool mistralProcessIdOk(std::string_view id) {
    if (id.empty() || id.size() > 200) return false;
    return std::ranges::all_of(id, [](unsigned char ch) {
        return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
    });
}

// Vibe's browser PKCE. The poll is a GET on the absolute poll URL, and the exchange returns an API key.
bool runMistralSignIn(HWND parent, AuthMaterial& auth) {
    const std::string verifier = randomUrlToken(32);
    const std::string challenge = sha256Url(verifier);
    if (challenge.empty()) return false;
    const std::string startBody = std::format("{{\"code_challenge\":\"{}\",\"code_challenge_method\":\"S256\"}}", challenge);
    const auto started = httpsPost(L"console.mistral.ai", L"/api/vibe/sign-in", startBody, L"Content-Type: application/json\r\n");
    const auto processId = jsonString(started.body, "process_id");
    const auto signInUrl = jsonString(started.body, "sign_in_url");
    const auto pollUrl = jsonString(started.body, "poll_url");
    std::wstring signInPath;
    std::wstring pollPath;
    if (started.status != 200 || !processId || !mistralProcessIdOk(*processId) || !signInUrl || !pollUrl
        || !consoleMistralUrl(*signInUrl, signInPath) || !consoleMistralUrl(*pollUrl, pollPath)) {
        return false;
    }
    struct State {
        std::wstring pollPath;
        std::wstring exchangePath;
        std::string verifier;
        AuthMaterial* auth;
        DWORD lastPoll{0};
        int failures{0};
        bool done{false};
        bool ok{false};
    } state{pollPath, L"/api/vibe/sign-in/" + wide(*processId) + L"/exchange", verifier, &auth, 0, 0, false, false};

    ShellExecuteW(parent, L"open", wide(*signInUrl).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    const std::wstring content = L"A browser window opened for Mistral sign-in.\n\nFinish signing in there. This window closes when the API key is ready.";
    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.hwndParent = parent;
    cfg.dwFlags = TDF_CALLBACK_TIMER | TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    cfg.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    cfg.pszWindowTitle = kAppName;
    cfg.pszMainInstruction = L"Sign in with Mistral";
    cfg.pszContent = content.c_str();
    cfg.lpCallbackData = reinterpret_cast<LONG_PTR>(&state);
    cfg.pfCallback = [](HWND hwnd, UINT msg, WPARAM wParam, LPARAM, LONG_PTR data) -> HRESULT {
        auto* state = reinterpret_cast<State*>(data);
        if (msg == TDN_TIMER && !state->done) {
            if (state->lastPoll == 0 || wParam - state->lastPoll >= 3000) {
                state->lastPoll = static_cast<DWORD>(wParam);
                const auto response = httpsGet(L"console.mistral.ai", state->pollPath, {});
                if (response.status == 410) {
                    state->done = true;
                    SendMessageW(hwnd, TDM_CLICK_BUTTON, IDCANCEL, 0);
                } else if (response.status != 200) {
                    if (++state->failures >= 3) {
                        state->done = true;
                        SendMessageW(hwnd, TDM_CLICK_BUTTON, IDCANCEL, 0);
                    }
                } else {
                    state->failures = 0;
                    const auto status = jsonString(response.body, "status").value_or("");
                    if (status == "pending") {
                        // Keep waiting. Vibe polls again after three seconds.
                    } else if (status == "completed") {
                        const auto exchange = jsonString(response.body, "exchange_token");
                        if (!exchange) {
                            state->done = true;
                            SendMessageW(hwnd, TDM_CLICK_BUTTON, IDCANCEL, 0);
                        } else {
                            std::string body = std::format("{{\"exchange_token\":\"{}\",\"code_verifier\":\"{}\"}}",
                                                           jsonEscape(*exchange), jsonEscape(state->verifier));
                            auto exchanged = httpsPost(L"console.mistral.ai", state->exchangePath, body, L"Content-Type: application/json\r\n");
                            auto key = jsonString(exchanged.body, "api_key");
                            SecureZeroMemory(exchanged.body.data(), exchanged.body.size());
                            SecureZeroMemory(body.data(), body.size());
                            if (exchanged.status == 200 && key && !key->empty()) {
                                state->auth->token = *key;
                                SecureZeroMemory(key->data(), key->size());
                                state->ok = true;
                            }
                            state->done = true;
                            SendMessageW(hwnd, TDM_CLICK_BUTTON, IDCANCEL, 0);
                        }
                    } else {
                        state->done = true;
                        SendMessageW(hwnd, TDM_CLICK_BUTTON, IDCANCEL, 0);
                    }
                }
            }
            if (wParam >= 300000) {
                state->done = true;
                SendMessageW(hwnd, TDM_CLICK_BUTTON, IDCANCEL, 0);
            }
        }
        if (msg == TDN_BUTTON_CLICKED && wParam == IDCANCEL) state->done = true;
        return S_OK;
    };
    TaskDialogIndirect(&cfg, nullptr, nullptr, nullptr);
    SecureZeroMemory(state.verifier.data(), state.verifier.size());
    return state.ok && !auth.token.empty();
}

bool runSubscriptionOAuth(HWND parent, std::wstring_view id, AuthMaterial& auth) {
    if (id == L"anthropic") return runClaudeOAuth(parent, auth);
    if (id == L"openai") return runCodexOAuth(parent, auth);
    if (id == L"xai") return runGrokOAuth(parent, auth);
    if (id == L"antigravity") return runGoogleOAuth(parent, auth);
    if (id == L"moonshot") return runKimiOAuth(parent, auth);
    if (id == L"mistral") return runMistralSignIn(parent, auth);
    return false;
}

bool tryClaudeAuthorizeHttp(AuthMaterial& auth, const std::vector<BrowserCookie>& cookies, std::string_view verifier,
                            std::string_view state, std::string_view challenge) {
    const std::wstring path = wide(claudeAuthorizeQuery(challenge, state));
    std::wstring cookie;
    for (const char* host : {"claude.com", "claude.ai", "anthropic.com"}) {
        const auto part = wide(cookieHeaderForHost(cookies, host));
        if (part.empty()) continue;
        if (!cookie.empty()) cookie += L"; ";
        cookie += part;
    }
    HttpRequest spec;
    spec.host = L"claude.com";
    spec.path = path;
    spec.followRedirects = false;
    if (!cookie.empty()) spec.extraHeaders = L"Cookie: " + cookie + L"\r\nAccept: text/html,application/json\r\n";
    auto response = httpsRequest(spec);
    SecureZeroMemory(cookie.data(), cookie.size() * sizeof(wchar_t));
    if (auto code = codeFromHttp(response)) return exchangeClaudeCode(auth, *code, verifier, state);
    for (int hop = 0; hop < 6 && !response.location.empty(); ++hop) {
        std::wstring loc = response.location;
        std::wstring host = spec.host;
        std::wstring nextPath = loc;
        if (loc.starts_with(L"https://")) {
            loc.erase(0, 8);
            const auto slash = loc.find(L'/');
            host = slash == std::wstring::npos ? loc : loc.substr(0, slash);
            nextPath = slash == std::wstring::npos ? L"/" : loc.substr(slash);
        }
        spec.host = host;
        spec.path = nextPath;
        spec.extraHeaders = L"Cookie: " + wide(cookieHeaderForHost(cookies, utf8(host))) + L"\r\nAccept: text/html\r\n";
        response = httpsRequest(spec);
        if (auto code = codeFromHttp(response)) return exchangeClaudeCode(auth, *code, verifier, state);
    }
    return false;
}

bool autoRunOfficialSignIn(HWND parent, std::wstring_view id, AuthMaterial& auth, const std::vector<BrowserCookie>& cookies) {
    if (id == L"anthropic") {
        const std::string verifier = randomUrlToken(32);
        const std::string state = randomUrlToken(32);
        const std::string challenge = sha256Url(verifier);
        if (tryClaudeAuthorizeHttp(auth, cookies, verifier, state, challenge)) return true;
        const std::wstring url = wide("https://claude.com" + claudeAuthorizeQuery(challenge, state));
        const auto captured = runWebViewOAuth(parent, url, webViewUserDataFolder(), cookies, 25000);
        const std::string haystack = utf8(captured.url) + "\n" + utf8(captured.pageText);
        if (const auto code = extractAuthorizationCode(haystack)) return exchangeClaudeCode(auth, *code, verifier, state);
        return false;
    }
    if (id == L"openai") {
        const auto started = httpsPost(L"auth.openai.com", L"/api/accounts/deviceauth/usercode",
                                       R"({"client_id":"app_EMoamEEZ73f0CkXaXp7hrann"})", L"Content-Type: application/json\r\n");
        const auto deviceId = jsonString(started.body, "device_auth_id");
        const auto userCode = jsonString(started.body, "user_code");
        if (started.status != 200 || !deviceId || !userCode) return false;
        DevicePoll poll;
        poll.host = L"auth.openai.com";
        poll.path = L"/api/accounts/deviceauth/token";
        poll.body = std::format("{{\"device_auth_id\":\"{}\",\"user_code\":\"{}\"}}", jsonEscape(*deviceId), jsonEscape(*userCode));
        poll.headers = L"Content-Type: application/json\r\nAccept: application/json\r\n";
        poll.complete = [](const HttpResponse& response, AuthMaterial& out) {
            if (response.status != 200) return false;
            const auto code = jsonString(response.body, "authorization_code");
            const auto verifier = jsonString(response.body, "code_verifier");
            if (!code || !verifier) return false;
            const std::string body = "grant_type=authorization_code&code=" + urlEncode(*code) +
                                     "&code_verifier=" + urlEncode(*verifier) +
                                     "&client_id=" + urlEncode("app_EMoamEEZ73f0CkXaXp7hrann") +
                                     "&redirect_uri=" + urlEncode("https://auth.openai.com/deviceauth/callback");
            const auto tokens = httpsPost(L"auth.openai.com", L"/oauth/token", body, L"Content-Type: application/x-www-form-urlencoded\r\n");
            if (tokens.status != 200) return false;
            applyTokenResponse(out, tokens.body);
            return !out.token.empty();
        };
        return waitForDeviceApprovalSilent(parent, L"https://auth.openai.com/codex/device", poll, auth, cookies);
    }
    if (id == L"xai") {
        const std::string startBody = "client_id=" + urlEncode("b1a00492-073a-47ea-816f-4c329264a828") +
                                      "&scope=" + urlEncode("openid profile email offline_access grok-cli:access api:access");
        const auto started = httpsPost(L"auth.x.ai", L"/oauth2/device/code", startBody,
                                       L"Content-Type: application/x-www-form-urlencoded\r\nAccept: application/json\r\n");
        const auto device = jsonString(started.body, "device_code");
        const auto userCode = jsonString(started.body, "user_code");
        auto verify = jsonString(started.body, "verification_uri_complete");
        if (!verify) verify = jsonString(started.body, "verification_uri");
        if (started.status != 200 || !device || !userCode) return false;
        DevicePoll poll;
        poll.host = L"auth.x.ai";
        poll.path = L"/oauth2/token";
        poll.body = "grant_type=" + urlEncode("urn:ietf:params:oauth:grant-type:device_code") +
                    "&device_code=" + urlEncode(*device) +
                    "&client_id=" + urlEncode("b1a00492-073a-47ea-816f-4c329264a828");
        if (const auto interval = jsonNumber(started.body, "interval")) poll.intervalMs = std::max(1000, static_cast<int>(*interval * 1000.0));
        poll.complete = [](const HttpResponse& response, AuthMaterial& out) {
            if (response.status != 200 || !jsonString(response.body, "access_token")) return false;
            applyTokenResponse(out, response.body);
            return true;
        };
        return waitForDeviceApprovalSilent(parent, wide(verify.value_or("https://auth.x.ai/oauth2/device")), poll, auth, cookies);
    }
    if (id == L"antigravity") {
        auto config = resolveGoogleSignInConfig();
        if (!config) return false;
        const std::string startBody = "client_id=" + urlEncode(config->clientId) +
                                      "&scope=" + urlEncode(config->scopes);
        const auto started = httpsPost(L"oauth2.googleapis.com", L"/device/code", startBody,
                                       L"Content-Type: application/x-www-form-urlencoded\r\n");
        const auto device = jsonString(started.body, "device_code");
        const auto userCode = jsonString(started.body, "user_code");
        auto verify = jsonString(started.body, "verification_url");
        if (!verify) verify = jsonString(started.body, "verification_uri");
        if (started.status != 200 || !device || !userCode) {
            SecureZeroMemory(config->clientSecret.data(), config->clientSecret.size());
            return false;
        }
        DevicePoll poll;
        poll.host = L"oauth2.googleapis.com";
        poll.path = L"/token";
        poll.body = "grant_type=" + urlEncode("urn:ietf:params:oauth:grant-type:device_code") +
                    "&device_code=" + urlEncode(*device) +
                    "&client_id=" + urlEncode(config->clientId) +
                    "&client_secret=" + urlEncode(config->clientSecret);
        SecureZeroMemory(config->clientSecret.data(), config->clientSecret.size());
        if (const auto interval = jsonNumber(started.body, "interval")) poll.intervalMs = std::max(1000, static_cast<int>(*interval * 1000.0));
        poll.complete = [](const HttpResponse& response, AuthMaterial& out) {
            if (response.status != 200 || !jsonString(response.body, "access_token")) return false;
            applyTokenResponse(out, response.body);
            return true;
        };
        return waitForDeviceApprovalSilent(parent, wide(verify.value_or("https://www.google.com/device")), poll, auth, cookies);
    }
    if (id == L"moonshot") {
        if (!auth.refreshToken.empty() && refreshOAuth(id, auth)) return true;
        DevicePoll poll;
        std::wstring userCode;
        std::wstring verifyUrl;
        if (!startKimiDevice(poll, userCode, verifyUrl)) return false;
        return waitForDeviceApprovalSilent(parent, verifyUrl, poll, auth, cookies);
    }
    return false;
}

Metric* metricSlot(ProviderSnapshot& snapshot, MetricKind kind) {
    auto found = std::ranges::find_if(snapshot.metrics, [&](const Metric& metric) { return metric.kind == kind; });
    if (found != snapshot.metrics.end()) return &*found;
    snapshot.metrics.push_back(Metric{kind});
    return &snapshot.metrics.back();
}

void applyWindow(ProviderSnapshot& snapshot, MetricKind kind, const UsageWindow& window, TimePoint now) {
    Metric* metric = metricSlot(snapshot, kind);
    const Metric previous = *metric;
    metric->kind = kind;
    metric->state = MetricState::Current;
    metric->announceAuthentication = false;
    metric->used = window.used;
    metric->capacity = window.capacity;
    metric->remaining = std::max(0.0, window.capacity - window.used);
    metric->unit = window.unit;
    metric->currency = window.currency;
    metric->payAsYouGo = window.payAsYouGo;
    metric->resetAt = window.resetAt;
    metric->observedAt = now;
    metric->diagnostic.clear();
    if (window.payAsYouGo) metric->diagnostic = "Pay-as-you-go covers usage past this included allowance.";
    metric->drawingDown = usageDrewDownSince(previous, *metric);
    if (metric->drawingDown) metric->lastDrawdownAt = now;
}

void applyCredit(ProviderSnapshot& snapshot, const BalanceValue& credit, TimePoint now, std::optional<double> threshold,
                 double barFull) {
    Metric* metric = metricSlot(snapshot, MetricKind::ApiCredit);
    const Metric previous = *metric;
    metric->kind = MetricKind::ApiCredit;
    metric->state = MetricState::Current;
    metric->announceAuthentication = false;
    metric->remaining = credit.amount;
    metric->used = credit.used;
    metric->capacity = credit.capacity;
    metric->currency = credit.currency;
    metric->observedAt = now;
    metric->lowBalanceThreshold = threshold;
    metric->barFullAmount = barFull > 0.0 ? barFull : 100.0;
    metric->diagnostic.clear();
    metric->drawingDown = usageDrewDownSince(previous, *metric);
    if (metric->drawingDown) metric->lastDrawdownAt = now;
}

void applyUsage(ProviderSnapshot& snapshot, const ProviderUsage& usage, TimePoint now, std::optional<double> threshold,
                double barFull) {
    if (usage.session) applyWindow(snapshot, MetricKind::Session, *usage.session, now);
    if (usage.weekly) applyWindow(snapshot, MetricKind::Weekly, *usage.weekly, now);
    if (usage.credit) applyCredit(snapshot, *usage.credit, now, threshold, barFull);
    snapshot.lastSuccessfulRefresh = now;
}

bool metricHasLastValue(const Metric& metric) {
    return metric.used.has_value() || metric.remaining.has_value() || (metric.capacity && *metric.capacity > 0.0);
}

void markAuthenticationFailed(Metric& metric, std::string diagnostic) {
    if (!metricHasLastValue(metric)) {
        const auto kind = metric.kind;
        metric = authenticationMetric(kind);
    } else {
        metric.state = MetricState::AuthenticationRequired;
    }
    metric.announceAuthentication = true;
    if (!diagnostic.empty()) metric.diagnostic = std::move(diagnostic);
}

void failMetric(Metric& metric, DWORD status, const std::string& error) {
    if (status == 401 || status == 403) {
        markAuthenticationFailed(metric, "The saved credential was rejected. Connect again from Options.");
        return;
    }
    metric.state = metricHasLastValue(metric) ? MetricState::Stale : MetricState::Error;
    if (status == 429) {
        metric.diagnostic = "The provider is rate limiting usage checks for this account; HypeLimits waits before asking again.";
        return;
    }
    metric.diagnostic = error.empty() ? "The provider returned HTTP " + std::to_string(status) + "." : error;
}

void markUsageRateLimited(ProviderSnapshot& snapshot, std::wstring_view id) {
    for (auto& metric : snapshot.metrics) {
        if (metricFetchable(id, metric.kind) && metric.state != MetricState::Unsupported) failMetric(metric, 429, {});
    }
}

void finishRefresh(ProviderSnapshot& snapshot, bool gotData, bool authenticationRejected, DWORD lastStatus, const std::string& lastError) {
    for (auto& metric : snapshot.metrics) {
        if (metric.state != MetricState::Refreshing) continue;
        if (authenticationRejected) {
            markAuthenticationFailed(metric, "The saved credential was rejected. Connect again from Options.");
        } else if (gotData) {
            metric.state = MetricState::Unsupported;
            metric.announceAuthentication = false;
            metric.diagnostic = "This provider did not return this allowance for the connected account.";
        } else {
            failMetric(metric, lastStatus, lastError);
        }
    }
}

bool mergeHttpUsage(ProviderSnapshot& snapshot, const HttpResponse& response, const std::optional<ProviderUsage>& parsed,
                    TimePoint now, std::optional<double> threshold, double barFull, DWORD& lastStatus, std::string& lastError,
                    bool& authenticationRejected) {
    lastStatus = response.status;
    lastError = response.error;
    if (response.status == 401 || response.status == 403) authenticationRejected = true;
    if (response.status == 429) noteRateLimited(snapshot, response.retryAfter);
    if (response.status == 200 && parsed) {
        applyUsage(snapshot, *parsed, now, threshold, barFull);
        return true;
    }
    return false;
}

// Expiry from the explicit field, else the access token's own JWT "exp" claim. Unknown means "do not refresh":
// refresh tokens rotate, so a blind refresh would invalidate the copy the provider's CLI is holding.
std::optional<std::int64_t> accessTokenExpiryMs(const AuthMaterial& auth) {
    if (auth.expiresAtMs) return auth.expiresAtMs;
    const auto first = auth.token.find('.');
    if (first == std::string::npos) return std::nullopt;
    const auto second = auth.token.find('.', first + 1);
    if (second == std::string::npos) return std::nullopt;
    std::string payload;
    unsigned int bits = 0;
    int count = 0;
    for (std::size_t i = first + 1; i < second; ++i) {
        const char ch = auth.token[i];
        int value = -1;
        if (ch >= 'A' && ch <= 'Z') value = ch - 'A';
        else if (ch >= 'a' && ch <= 'z') value = ch - 'a' + 26;
        else if (ch >= '0' && ch <= '9') value = ch - '0' + 52;
        else if (ch == '-' || ch == '+') value = 62;
        else if (ch == '_' || ch == '/') value = 63;
        if (value < 0) continue;
        bits = (bits << 6) | static_cast<unsigned int>(value);
        count += 6;
        if (count >= 8) {
            count -= 8;
            payload.push_back(static_cast<char>((bits >> count) & 0xFF));
        }
    }
    if (const auto exp = jsonNumber(payload, "exp")) return static_cast<std::int64_t>(*exp * 1000.0);
    return std::nullopt;
}

bool accessTokenNeedsRefresh(const AuthMaterial& auth) {
    if (auth.refreshToken.empty()) return false;
    const auto expiry = accessTokenExpiryMs(auth);
    if (!expiry) return false;
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    return *expiry <= now;
}

// Account and organization uuids from the Claude profile. Neither is a credential.
struct ClaudeProfile {
    std::string account;
    std::string organization;
    std::string displayName;
};

// Identity and recent credential checks share a cache, including profile endpoint cooldowns.
ClaudeProfile claudeProfile(const AuthMaterial& auth, DWORD* status = nullptr) {
    if (auth.token.empty()) return {};
    struct ProfileCheck {
        ClaudeProfile profile;
        DWORD status{};
        TimePoint nextCheck;
        unsigned int rateLimitStreak{};
    };
    static std::map<std::size_t, ProfileCheck> cache;
    static std::mutex cacheMutex;
    const std::size_t key = std::hash<std::string>{}(auth.token);
    unsigned int rateLimitStreak = 0;
    {
        std::lock_guard lock(cacheMutex);
        if (const auto found = cache.find(key); found != cache.end()) {
            const auto& check = found->second;
            if ((!status && check.status == 200) || check.nextCheck > std::chrono::system_clock::now()) {
                if (status) *status = check.status;
                return check.profile;
            }
            rateLimitStreak = check.rateLimitStreak;
        }
    }
    const auto response = httpsGet(L"api.anthropic.com", L"/api/oauth/profile", auth.token,
                                   L"anthropic-beta: oauth-2025-04-20\r\nanthropic-version: 2023-06-01\r\n");
    if (status) *status = response.status;
    ClaudeProfile profile;
    if (response.status == 200) {
        if (const auto account = response.body.find("\"account\""); account != std::string::npos) {
            profile.account = jsonString(response.body, "uuid", account).value_or(std::string{});
            profile.displayName = accountNameFromJson(response.body);
            if (const auto organization = response.body.find("\"organization\""); organization != std::string::npos) {
                profile.organization = jsonString(response.body, "uuid", organization).value_or(std::string{});
            }
        }
    }
    const auto now = std::chrono::system_clock::now();
    const auto nextCheck = response.status == 429 ? rateLimitDeadline(now, response.retryAfter, rateLimitStreak)
                                                   : now + std::chrono::minutes{5};
    std::lock_guard lock(cacheMutex);
    std::erase_if(cache, [now](const auto& entry) {
        return entry.second.status != 200 && entry.second.nextCheck < now - std::chrono::hours{24};
    });
    if (cache.size() > 64) {
        std::erase_if(cache, [now](const auto& entry) { return entry.second.status == 200 && entry.second.nextCheck <= now; });
    }
    cache[key] = {profile, response.status, nextCheck, response.status == 429 ? rateLimitStreak + 1 : 0};
    return profile;
}

struct MistralIdentity {
    DWORD status{0};
    std::string id;
    std::string displayName;
};

// Successful profiles are cached per access token. A failure is not, so a later poll can still learn the name.
MistralIdentity fetchMistralIdentity(const AuthMaterial& auth) {
    if (auth.token.empty()) return {};
    static std::map<std::size_t, MistralIdentity> cache;
    static std::mutex cacheMutex;
    const std::size_t key = std::hash<std::string>{}(auth.token);
    {
        std::lock_guard lock(cacheMutex);
        if (const auto found = cache.find(key); found != cache.end()) return found->second;
    }
    const auto response = httpsGet(L"api.mistral.ai", L"/v1/users/me", auth.token);
    MistralIdentity identity;
    identity.status = response.status;
    if (response.status != 200) return identity;
    if (const auto parsed = parseMistralUser(response.body)) {
        identity.id = parsed->id;
        identity.displayName = parsed->displayName;
    }
    std::lock_guard lock(cacheMutex);
    if (cache.size() > 64) cache.clear();
    cache[key] = identity;
    return identity;
}

// Stable account identity: the account id a token carries (Codex), else the Claude profile account uuid.
// Empty when unknown.
std::string credentialIdentity(std::wstring_view id, const AuthMaterial& auth) {
    if (!auth.accountId.empty()) return auth.accountId;
    if (id != L"anthropic") return {};
    return claudeProfile(auth).account;
}

std::wstring slotIdentitySetting(std::wstring_view id, DWORD slot) {
    return accountSettingFor(id, slot) + L".Identity";
}

std::wstring slotOrganizationSetting(std::wstring_view id, DWORD slot) {
    return accountSettingFor(id, slot) + L".Organization";
}

std::wstring slotNameSetting(std::wstring_view id, DWORD slot) {
    return accountSettingFor(id, slot) + L".DisplayName";
}

void rememberSlotName(std::wstring_view id, DWORD slot, std::string_view name) {
    if (name.empty()) return;
    const auto setting = slotNameSetting(id, slot);
    const auto label = wide(name);
    if (readString(setting.c_str()) != label) writeString(setting.c_str(), label);
}

std::wstring accountLabel(std::wstring_view id, DWORD slot) {
    const auto name = readString(slotNameSetting(id, slot).c_str());
    return name.empty() ? L"Account " + std::to_wstring(slot + 1) : name;
}

// Claude also keeps the slot's organization so its local logs stay matched after the
// CLI's own config and backups stop naming that account.
void rememberSlotIdentity(std::wstring_view id, DWORD slot, const AuthMaterial& auth) {
    auto name = loginDisplayName(auth);
    if (id == L"anthropic") {
        const auto profileName = claudeProfile(auth).displayName;
        if (!profileName.empty()) name = profileName;
    }
    rememberSlotName(id, slot, name);
    const bool haveIdentity = !readString(slotIdentitySetting(id, slot).c_str()).empty();
    const bool haveOrganization = id != L"anthropic" || !readString(slotOrganizationSetting(id, slot).c_str()).empty();
    if (haveIdentity && haveOrganization) return;
    const auto identity = credentialIdentity(id, auth);
    if (identity.empty()) return;
    if (!haveIdentity) writeString(slotIdentitySetting(id, slot).c_str(), wide(identity));
    if (haveOrganization || utf8(readString(slotIdentitySetting(id, slot).c_str())) != identity) return;
    const auto organization = claudeProfile(auth).organization;
    if (!organization.empty()) writeString(slotOrganizationSetting(id, slot).c_str(), wide(organization));
}

DWORD credentialSlot(std::wstring_view credentialId, std::wstring_view id) {
    const auto marker = credentialId.find(L"/account-");
    if (marker == std::wstring_view::npos) return activeAccount(id);
    return static_cast<DWORD>(std::wcstoul(std::wstring(credentialId.substr(marker + 9)).c_str(), nullptr, 10));
}

// The other saved slot already recorded as this account, if any.
std::optional<DWORD> otherSlotWithIdentity(std::wstring_view id, DWORD slot, std::string_view identity) {
    if (identity.empty()) return std::nullopt;
    const DWORD count = std::min<DWORD>(readDword((L"Provider." + std::wstring(id) + L".AccountCount").c_str(), 1), 100);
    for (DWORD other = 0; other < count; ++other) {
        if (other != slot && utf8(readString(slotIdentitySetting(id, other).c_str())) == identity) return other;
    }
    return std::nullopt;
}

bool cliLoginMatchesSlot(std::wstring_view id, DWORD slot, const AuthMaterial& candidate) {
    const std::string identity = credentialIdentity(id, candidate);
    return cliLoginMayRecoverSlot(utf8(readString(slotIdentitySetting(id, slot).c_str())), identity,
                                  managedAccounts(id), slot == activeAccount(id), otherSlotWithIdentity(id, slot, identity).has_value());
}

// An explicit sign-in decides which account the selected slot holds. If that is a different account, its recorded
// identity and earlier-token fingerprints describe someone else and would let the two accounts overwrite each other.
void bindSelectedSlotToLogin(std::wstring_view id, const AuthMaterial& auth) {
    const DWORD slot = activeAccount(id);
    deleteSetting(slotNameSetting(id, slot).c_str());
    rememberSlotName(id, slot, loginDisplayName(auth));
    const std::string identity = credentialIdentity(id, auth);
    const std::string recorded = utf8(readString(slotIdentitySetting(id, slot).c_str()));
    if (identity.empty() || identity == recorded) return;
    writeString(slotIdentitySetting(id, slot).c_str(), wide(identity));
    deleteSetting(slotOrganizationSetting(id, slot).c_str());
    if (recorded.empty()) return;
    std::string packed = packAuthJson(auth);
    CredentialStore::saveUtf8(id, packed);
    SecureZeroMemory(packed.data(), packed.size());
}

// Every CLI login on this PC (Windows and synced WSL homes) whose access token is still valid, newest first.
// Only unexpired access tokens are offered, so recovery never rotates a CLI's refresh token.
std::vector<AuthMaterial> usableCliLogins(std::wstring_view id, const AuthMaterial& current) {
    std::vector<AuthMaterial> logins;
    const auto format = cliFormatForProvider(utf8(id));
    if (!format) return logins;
    for (const auto& path : allCliReadPaths(id)) {
        auto json = readUtf8File(path);
        if (!json) continue;
        AuthMaterial login = authFromRecord(parseCliTokenRecord(*format, *json));
        SecureZeroMemory(json->data(), json->size());
        const bool duplicate = login.token == current.token
            || std::ranges::any_of(logins, [&](const AuthMaterial& seen) { return seen.token == login.token; });
        if (login.token.empty() || duplicate || accessTokenNeedsRefresh(login)) {
            SecureZeroMemory(login.token.data(), login.token.size());
            SecureZeroMemory(login.refreshToken.data(), login.refreshToken.size());
            continue;
        }
        login.antigravityCli = id == L"antigravity" && antigravityCliTokenPath(path);
        logins.push_back(std::move(login));
    }
    if (id == L"mistral") {
        if (auto key = readMistralKeyring()) {
            const bool duplicate = *key == current.token || std::ranges::any_of(logins, [&](const AuthMaterial& seen) { return seen.token == *key; });
            if (!key->empty() && !duplicate) {
                AuthMaterial login;
                login.token = *key;
                logins.push_back(std::move(login));
            }
            SecureZeroMemory(key->data(), key->size());
        }
    }
    std::ranges::stable_sort(logins, [](const AuthMaterial& left, const AuthMaterial& right) {
        return left.expiresAtMs.value_or(0) > right.expiresAtMs.value_or(0);
    });
    return logins;
}

// The CLI may have refreshed since this credential was loaded. Adopt its unexpired token instead of rotating
// the shared refresh token a second time.
bool adoptNewerCliToken(std::wstring_view id, AuthMaterial& auth) {
    if (!allowOfficialCli(id)) return false;
    // For managed accounts the CLI file holds the selected account's live token only after an explicit selection.
    if (managedAccounts(id) && !readDword((accountSetting(id) + L".SelectionSync").c_str(), 0)) return false;
    AuthMaterial cli = loadCliAuth(id);
    const bool usable = !cli.token.empty() && (cli.token != auth.token || cli.refreshToken != auth.refreshToken)
        && !accessTokenNeedsRefresh(cli) && (cli.expiresAtMs || accessTokenExpiryMs(cli))
        && (!managedAccounts(id) || cliLoginMatchesSlot(id, activeAccount(id), cli));
    if (usable) {
        auth = cli;
        saveAuth(id, auth);
    }
    SecureZeroMemory(cli.token.data(), cli.token.size());
    SecureZeroMemory(cli.refreshToken.data(), cli.refreshToken.size());
    return usable;
}

// Changes whenever a CLI on this PC signs in or refreshes, so a new login does not wait out a provider's backoff.
std::string cliLoginsFingerprint(std::wstring_view id) {
    const auto format = cliFormatForProvider(utf8(id));
    if (!format) return {};
    std::string fingerprints;
    for (const auto& path : allCliReadPaths(id)) {
        auto body = readUtf8File(path);
        if (!body) continue;
        auto record = parseCliTokenRecord(*format, *body);
        SecureZeroMemory(body->data(), body->size());
        fingerprints += tokenFingerprint(record.refreshToken) + ",";
        SecureZeroMemory(record.accessToken.data(), record.accessToken.size());
        SecureZeroMemory(record.refreshToken.data(), record.refreshToken.size());
    }
    return fingerprints;
}

// Keeps a selected account's CLI files on that account's current token. Selection gives every CLI home the same
// credential, so the first holder to refresh it leaves the others with a consumed refresh token and a forced
// sign-in. A newer login a CLI made for this same account is adopted first; then every file still holding one of
// the account's earlier tokens is rewritten. Any other login in a CLI file is the CLI's own and is left alone.
// tokenWorked is false when usage is rate limited; the token must then match the slot's identity before it is written
// out, while adoption proves each login itself. Returns whether a CLI login was adopted.
bool syncSelectedAccountToCli(std::wstring_view credentialId, std::wstring_view id, DWORD slot, AuthMaterial& auth, bool tokenWorked) {
    if (!managedAccounts(id) || !backgroundSyncAllowed(id)) return false;
    if (!readDword((accountSettingFor(id, slot) + L".SelectionSync").c_str(), 0)) return false;
    const auto format = cliFormatForProvider(utf8(id));
    if (!format || auth.token.empty() || auth.refreshToken.empty()) return false;
    struct Target {
        std::wstring path;
        std::string body;
        TokenRecord record;
    };
    std::vector<Target> targets;
    for (const auto& path : allCliReadPaths(id)) {
        auto body = readUtf8File(path);
        if (!body) continue;
        auto record = parseCliTokenRecord(*format, *body);
        targets.push_back({path, std::move(*body), std::move(record)});
    }
    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    auto earlier = storedTokenChain(credentialId).earlier;
    const auto actionFor = [&](const Target& target) {
        return selectedCliTargetAction(target.record, recordFromAuth(auth),
                                       tokenChainContains(earlier, tokenFingerprint(target.record.refreshToken)), nowMs);
    };
    // Only an unexpired access token is adopted, and only for a slot whose account is known, so this never rotates a
    // CLI's refresh token and never lets another account's login replace the selected one.
    const std::string identity = utf8(readString(slotIdentitySetting(id, slot).c_str()));
    bool adopted = false;
    for (const auto& target : targets) {
        if (identity.empty() || actionFor(target) != CliTargetAction::AdoptIfSameAccount) continue;
        AuthMaterial login = authFromRecord(target.record);
        if (accessTokenExpiryMs(login) && !accessTokenNeedsRefresh(login) && credentialIdentity(id, login) == identity
            && saveAuth(credentialId, login)) {
            auth = login;
            earlier = storedTokenChain(credentialId).earlier;
            adopted = true;
        }
        SecureZeroMemory(login.token.data(), login.token.size());
        SecureZeroMemory(login.refreshToken.data(), login.refreshToken.size());
    }
    const bool writable = tokenWorked || adopted
        || (!identity.empty() && !accessTokenNeedsRefresh(auth) && credentialIdentity(id, auth) == identity);
    for (auto& target : targets) {
        if (writable && actionFor(target) == CliTargetAction::Write) {
            auto merged = mergeCliCredentialJson(*format, target.body, recordFromAuth(auth));
            writeUtf8FileAtomic(target.path, merged);
            SecureZeroMemory(merged.data(), merged.size());
        }
        SecureZeroMemory(target.body.data(), target.body.size());
        SecureZeroMemory(target.record.accessToken.data(), target.record.accessToken.size());
        SecureZeroMemory(target.record.refreshToken.data(), target.record.refreshToken.size());
    }
    return adopted;
}

struct CodexDailyFetch {
    DWORD status{0};
    std::optional<std::vector<DailyTokens>> days;
};

// end is exclusive. A gap of 365 days is rejected with "between 1 and 365 days"; 364 is accepted.
CodexDailyFetch fetchCodexDailyRange(const AuthMaterial& auth, CivilDay start, CivilDay end) {
    auto formatDay = [](CivilDay day) {
        return std::format(L"{:04}-{:02}-{:02}", day.year, day.month, day.day);
    };
    const std::wstring path = L"/backend-api/wham/analytics/daily-workspace-usage-counts?start_date="
        + formatDay(start) + L"&end_date=" + formatDay(end) + L"&group_by=day";
    std::wstring extra = L"Accept: application/json\r\n";
    if (!auth.accountId.empty()) extra += L"ChatGPT-Account-Id: " + wide(auth.accountId) + L"\r\n";
    const auto response = httpsGet(L"chatgpt.com", path, auth.token, std::move(extra));
    if (response.status != 200) return {response.status, std::nullopt};
    return {response.status, parseCodexDailyTokens(response.body)};
}

// start receives the first day the report covers. Older saved days are outside it and are kept.
std::optional<std::vector<DailyTokens>> fetchCodexDailyTokens(const AuthMaterial& auth, CivilDay& start) {
    if (auth.token.empty()) return std::nullopt;
    const CivilDay today = localCivilDay(std::chrono::system_clock::now());
    const CivilDay end = shiftCivilDay(today, 1);
    start = shiftCivilDay(today, -363);
    const auto whole = fetchCodexDailyRange(auth, start, end);
    if (whole.status == 200) return whole.days;
    if (whole.status != 400) return std::nullopt;

    // A rejected window must not wipe a saved import, so a failed piece aborts the whole read.
    std::vector<DailyTokens> days;
    for (CivilDay cursor = start; cursor < end; cursor = shiftCivilDay(cursor, 90)) {
        CivilDay chunkEnd = shiftCivilDay(cursor, 90);
        if (chunkEnd > end) chunkEnd = end;
        const auto chunk = fetchCodexDailyRange(auth, cursor, chunkEnd);
        if (chunk.status != 200 || !chunk.days) return std::nullopt;
        days.insert(days.end(), chunk.days->begin(), chunk.days->end());
    }
    return days;
}

void queryProviderUsage(std::wstring_view id, const AuthMaterial& auth, ProviderSnapshot& snapshot,
                       TimePoint now, std::optional<double> threshold, double barFull,
                       DWORD& lastStatus, std::string& lastError, bool& gotData, bool& authenticationRejected) {
    lastStatus = 0;
    lastError.clear();
    gotData = false;
    authenticationRejected = false;
    if (id == L"anthropic") {
        auto response = httpsGet(L"api.anthropic.com", L"/api/oauth/usage", auth.token,
                                 L"anthropic-beta: oauth-2025-04-20\r\nanthropic-version: 2023-06-01\r\nx-app: cli\r\n");
        gotData = mergeHttpUsage(snapshot, response, parseClaudeUsage(response.body), now, threshold, barFull, lastStatus, lastError, authenticationRejected);
    } else if (id == L"openai") {
        std::wstring extra = L"Accept: application/json\r\n";
        if (!auth.accountId.empty()) extra += L"ChatGPT-Account-Id: " + wide(auth.accountId) + L"\r\n";
        auto response = httpsGet(L"chatgpt.com", L"/backend-api/wham/usage", auth.token, extra);
        gotData = mergeHttpUsage(snapshot, response, parseCodexUsage(response.body), now, threshold, barFull, lastStatus, lastError, authenticationRejected);
    } else if (id == L"moonshot") {
        // A Kimi Code login works only on the coding endpoint and a Moonshot platform key only on the balance
        // endpoint, so one endpoint refusing the credential does not reject it while the other returned data.
        bool codingRejected = false;
        bool balanceRejected = false;
        auto coding = httpsGet(L"api.kimi.com", L"/coding/v1/usages", auth.token, kimiUsageHeaders());
        gotData = mergeHttpUsage(snapshot, coding, parseKimiCodingUsage(coding.body), now, threshold, barFull, lastStatus, lastError, codingRejected);
        // A subscription login (it has a refresh token) has no platform balance to ask for.
        if (auth.refreshToken.empty()) {
            auto balance = httpsGet(L"api.moonshot.ai", L"/v1/users/me/balance", auth.token);
            if (mergeHttpUsage(snapshot, balance, parseMoonshotBalance(balance.body) ? ProviderUsage{std::nullopt, std::nullopt, parseMoonshotBalance(balance.body)} : std::optional<ProviderUsage>{},
                               now, threshold, barFull, lastStatus, lastError, balanceRejected)) {
                gotData = true;
            } else if (!gotData) {
                lastStatus = balance.status ? balance.status : lastStatus;
                lastError = balance.error.empty() ? lastError : balance.error;
            }
        }
        authenticationRejected = !gotData && (codingRejected || balanceRejected);
    } else if (id == L"deepseek") {
        // DeepSeek publishes an API key, not an OAuth refresh token.
        auto response = httpsGet(L"api.deepseek.com", L"/user/balance", auth.token);
        const auto parsed = parseDeepSeekBalance(response.body);
        gotData = mergeHttpUsage(snapshot, response, parsed ? ProviderUsage{std::nullopt, std::nullopt, parsed} : std::optional<ProviderUsage>{},
                                 now, threshold, barFull, lastStatus, lastError, authenticationRejected);
    } else if (id == L"xai") {
        auto billing = httpsGet(L"cli-chat-proxy.grok.com", L"/v1/billing?format=credits", auth.token,
                                L"X-XAI-Token-Auth: xai-grok-cli\r\nAccept: application/json\r\n");
        // One endpoint refusing the credential does not reject it while the other returned data (see Kimi above).
        bool billingRejected = false;
        bool prepaidRejected = false;
        gotData = mergeHttpUsage(snapshot, billing, parseGrokBilling(billing.body), now, threshold, barFull, lastStatus, lastError, billingRejected);
        const std::wstring team = wide(auth.teamId.empty() ? "default" : auth.teamId);
        auto prepaid = httpsGet(L"management-api.x.ai", L"/v1/billing/teams/" + team + L"/prepaid/balance", auth.token);
        if (mergeHttpUsage(snapshot, prepaid, parseXaiPrepaidBalance(prepaid.body) ? ProviderUsage{std::nullopt, std::nullopt, parseXaiPrepaidBalance(prepaid.body)} : std::optional<ProviderUsage>{},
                           now, threshold, barFull, lastStatus, lastError, prepaidRejected)) {
            gotData = true;
        }
        authenticationRejected = !gotData && (billingRejected || prepaidRejected);
    } else if (id == L"antigravity") {
        const std::string body = R"({"metadata":{"ideType":"ANTIGRAVITY","platform":"PLATFORM_UNSPECIFIED","pluginType":"GEMINI"}})";
        const std::wstring headers = L"User-Agent: antigravity/1.107.0\r\nContent-Type: application/json\r\n";
        std::wstring host = L"daily-cloudcode-pa.googleapis.com";
        auto assist = httpsRequest({host, L"/v1internal:loadCodeAssist", L"POST", auth.token, headers, body});
        if (assist.status != 200 || !jsonString(assist.body, "cloudaicompanionProject")) {
            host = L"cloudcode-pa.googleapis.com";
            auto prod = httpsRequest({host, L"/v1internal:loadCodeAssist", L"POST", auth.token, headers, body});
            if (prod.status == 200) assist = std::move(prod);
        }
        bool assistRejected = false;
        bool modelsRejected = false;
        gotData = mergeHttpUsage(snapshot, assist, parseAntigravityAssist(assist.body), now, threshold, barFull, lastStatus, lastError, assistRejected);
        std::string project = jsonString(assist.body, "cloudaicompanionProject").value_or({});
        if (!project.empty()) {
            const std::string modelsBody = std::format("{{\"project\":\"{}\"}}", jsonEscape(project));
            auto models = httpsRequest({host, L"/v1internal:fetchAvailableModels", L"POST", auth.token, headers, modelsBody});
            if (mergeHttpUsage(snapshot, models, parseAntigravityModels(models.body), now, threshold, barFull, lastStatus, lastError, modelsRejected)) gotData = true;
        }
        authenticationRejected = !gotData && (assistRejected || modelsRejected);
    } else if (id == L"mistral") {
        // 401 rejects the key. 403/404 on the budget means this member has no allowance to see, not that the key is bad,
        // unless /v1/users/me rejects it too. There is no prepaid balance and no admin usage API.
        auto budget = httpsGet(L"api.mistral.ai", L"/v1/billing/budget", auth.token);
        lastStatus = budget.status;
        lastError = budget.error;
        if (budget.status == 429) noteRateLimited(snapshot, budget.retryAfter);
        const auto parsed = budget.status == 200 ? parseMistralBudget(budget.body) : std::nullopt;
        if (budget.status == 429) {
            // A rate limit is not a verdict on the key, and it must not turn into another request.
        } else {
        const auto profile = fetchMistralIdentity(auth);
        if (budget.status == 200 && parsed) {
            applyUsage(snapshot, *parsed, now, threshold, barFull);
            gotData = true;
        } else if (budget.status == 200) {
            lastError = "The billing response was not a usage object.";
        } else if (budget.status == 401) {
            authenticationRejected = profile.status != 200;
            if (profile.status == 200) gotData = true;
        } else if (budget.status == 403 || budget.status == 404) {
            if (profile.status == 200) gotData = true;
            else if (profile.status == 401) authenticationRejected = true;
            else {
                lastStatus = profile.status >= 400 ? profile.status : 0;
                if (lastStatus == 403 || lastStatus == 404 || lastStatus == 0)
                    lastError = "The billing allowance is not available for this account.";
            }
        }
        }
    }
    settleRateLimit(snapshot, gotData, std::chrono::system_clock::now());
}

// Checks a login against the usage endpoint before it is adopted. An expired or rejected access token is refreshed
// once; that rotation is passed on to the CLI files holding the token, so a working refresh also repairs the CLI.
bool loginAccepted(std::wstring_view id, ProviderSnapshot& probe, AuthMaterial& auth) {
    if (auth.token.empty() && auth.refreshToken.empty()) return false;
    const auto now = std::chrono::system_clock::now();
    DWORD status = 0;
    std::string error;
    bool gotData = false;
    bool rejected = false;
    if (!auth.token.empty() && !accessTokenNeedsRefresh(auth)) {
        queryProviderUsage(id, auth, probe, now, std::nullopt, 100.0, status, error, gotData, rejected);
        if (!rejected) return true;
        if (providerRateLimited(probe, std::chrono::system_clock::now())) return false;
    }
    if (!refreshOAuth(id, auth)) return false;
    queryProviderUsage(id, auth, probe, now, std::nullopt, 100.0, status, error, gotData, rejected);
    return !rejected;
}

// usageRateLimited still maintains the credential (refresh, CLI adoption and sync) but does not ask for usage.
template <typename NotifyRateLimit>
void fetchProviderUsage(std::wstring_view credentialId, AuthMaterial& auth, ProviderSnapshot& snapshot,
                        TimePoint now, std::optional<double> threshold, double barFull, bool usageRateLimited,
                        NotifyRateLimit notifyRateLimit) {
    const auto slotMarker = credentialId.find(L"/account-");
    const std::wstring providerStorage = slotMarker == std::wstring_view::npos
        ? std::wstring(credentialId) : std::wstring(credentialId.substr(0, slotMarker));
    const std::wstring_view id = providerStorage;
    rememberSlotName(id, credentialSlot(credentialId, id), loginDisplayName(auth));
    bool refreshed = false;
    bool adoptedLogin = false;
    if (accessTokenNeedsRefresh(auth) && slotMarker == std::wstring_view::npos && adoptNewerCliToken(id, auth)) {
        // The CLI already holds a fresh token; no refresh needed.
        adoptedLogin = true;
    } else if (accessTokenNeedsRefresh(auth)) {
        refreshed = refreshOAuth(credentialId, auth);
    }
    DWORD lastStatus = 0;
    std::string lastError;
    bool gotData = false;
    bool authenticationRejected = false;
    const auto readUsage = [&](const AuthMaterial& login, bool newLogin = false) {
        if (providerRateLimited(snapshot, std::chrono::system_clock::now()) && !newLogin) return;
        const auto previousDeadline = snapshot.rateLimitedUntil;
        queryProviderUsage(id, login, snapshot, now, threshold, barFull, lastStatus, lastError, gotData, authenticationRejected);
        if (snapshot.rateLimitedUntil && snapshot.rateLimitedUntil != previousDeadline) {
            lastStatus = 429;
            markUsageRateLimited(snapshot, id);
            notifyRateLimit(snapshot);
        }
    };
    // An expired token whose refresh token was rejected needs a sign-in. Usage can't show that: its endpoint may
    // answer 429 before it looks at the token.
    if (!refreshed && accessTokenNeedsRefresh(auth) && refreshTokenRejected(credentialId, auth)) {
        authenticationRejected = true;
    } else if (!usageRateLimited || adoptedLogin) {
        readUsage(auth, adoptedLogin);
    }
    // While usage answers 429 a revoked Claude token looks merely stale. The profile endpoint still tells them apart;
    // only 401 counts, since a token without the profile scope gets 403 and still works.
    if (id == L"anthropic" && !authenticationRejected && !gotData && (usageRateLimited || lastStatus == 429)) {
        DWORD profileStatus = 0;
        const auto profile = claudeProfile(auth, &profileStatus);
        rememberSlotName(id, credentialSlot(credentialId, id), profile.displayName);
        authenticationRejected = profileStatus == 401;
    }
    if (authenticationRejected && !refreshed && slotMarker == std::wstring_view::npos && adoptNewerCliToken(id, auth)) {
        for (auto& metric : snapshot.metrics) {
            if (metricFetchable(id, metric.kind) && metric.state != MetricState::Current) metric.state = MetricState::Refreshing;
        }
        readUsage(auth, true);
    }
    if (authenticationRejected && !refreshed && refreshOAuth(credentialId, auth)) {
        for (auto& metric : snapshot.metrics) {
            if (metricFetchable(id, metric.kind) && metric.state != MetricState::Current) metric.state = MetricState::Refreshing;
        }
        if (providerRateLimited(snapshot, std::chrono::system_clock::now())) {
            authenticationRejected = false;
            lastStatus = 429;
        } else {
            readUsage(auth);
        }
    }
    if (authenticationRejected && slotMarker == std::wstring_view::npos && !managedAccounts(id)) {
        // The CLI file and the stored copy can diverge; one may hold a token the provider has since invalidated.
        // Try the other source before declaring the login rejected.
        std::vector<AuthMaterial> alternates;
        alternates.push_back(loadStoredAuth(id));
        if (allowOfficialCli(id)) alternates.push_back(loadCliAuth(id));
        for (auto& alt : alternates) {
            const bool differs = alt.token != auth.token || alt.refreshToken != auth.refreshToken;
            if (!differs || (alt.token.empty() && alt.refreshToken.empty())) continue;
            if (alt.token.empty() || accessTokenNeedsRefresh(alt)) continue; // never rotate a refresh token speculatively
            if (providerRateLimited(snapshot, std::chrono::system_clock::now())) continue;
            for (auto& metric : snapshot.metrics) {
                if (metricFetchable(id, metric.kind) && metric.state != MetricState::Current) metric.state = MetricState::Refreshing;
            }
            readUsage(alt);
            if (!authenticationRejected) {
                saveAuth(credentialId, alt);
                auth = alt;
            }
            SecureZeroMemory(alt.token.data(), alt.token.size());
            SecureZeroMemory(alt.refreshToken.data(), alt.refreshToken.size());
            if (!authenticationRejected) break;
        }
    }
    const DWORD slot = credentialSlot(credentialId, id);
    if (id == L"mistral" && !authenticationRejected) {
        const auto profile = fetchMistralIdentity(auth);
        const std::string previousName = auth.displayName;
        const std::string previousId = auth.accountId;
        if (!profile.id.empty()) auth.accountId = profile.id;
        if (!profile.displayName.empty()) auth.displayName = profile.displayName;
        if (auth.displayName != previousName || auth.accountId != previousId) saveAuth(credentialId, auth);
    }
    if (authenticationRejected && readDword((accountSettingFor(id, slot) + L".UseOfficialCli").c_str(), 1) != 0) {
        // The saved login is dead. Recover from any live CLI login for the same account, e.g. Claude Code in WSL.
        for (auto& login : usableCliLogins(id, auth)) {
            if (authenticationRejected && cliLoginMatchesSlot(id, slot, login)) {
                for (auto& metric : snapshot.metrics) {
                    if (metricFetchable(id, metric.kind) && metric.state != MetricState::Current) metric.state = MetricState::Refreshing;
                }
                readUsage(login, true);
                if (!authenticationRejected) {
                    saveAuth(credentialId, login);
                    auth = login;
                }
            }
            SecureZeroMemory(login.token.data(), login.token.size());
            SecureZeroMemory(login.refreshToken.data(), login.refreshToken.size());
        }
    }
    if (gotData && !authenticationRejected) rememberSlotIdentity(id, slot, auth);
    // A rate limit on usage says nothing about the login, so it must not hold up passing a new login on to other homes.
    if (slotMarker == std::wstring_view::npos && !authenticationRejected && (gotData || usageRateLimited || lastStatus == 429)
        && syncSelectedAccountToCli(credentialId, id, slot, auth, gotData) && !gotData) {
        // A new login gets one usage read of its own, so its numbers appear as soon as the provider allows.
        readUsage(auth, true);
    }
    if (usageRateLimited || lastStatus == 429) {
        // No read marked these as refreshing, so settle them here. A login that recovered stops being orange.
        if (lastStatus == 0) lastStatus = 429;
        for (auto& metric : snapshot.metrics) {
            if (metricFetchable(id, metric.kind) && (authenticationRejected || metric.state == MetricState::AuthenticationRequired)) {
                metric.state = MetricState::Refreshing;
            }
        }
    }
    snapshot.lastReadUnreachable = !gotData && !authenticationRejected && lastStatus == 0 && lastError.starts_with(kUnreachablePrefix);
    finishRefresh(snapshot, gotData, authenticationRejected, lastStatus, lastError);
    for (auto& metric : snapshot.metrics) metric.recordAllowanceReading(now);
}

std::wstring kindName(MetricKind kind) {
    return wide(metricKindName(kind));
}

std::wstring metricTitle(std::wstring_view providerId, MetricKind kind) {
    if (providerId == L"mistral") {
        if (kind == MetricKind::Weekly) return L"Vibe";
        if (kind == MetricKind::Session) return L"API";
    }
    return kindName(kind);
}

const wchar_t* monitorBarLabel(std::wstring_view providerId, MetricKind kind) {
    if (providerId == L"mistral") {
        if (kind == MetricKind::Weekly) return L"Vibe";
        if (kind == MetricKind::Session) return L"API";
    }
    return kind == MetricKind::Session ? L"S" : kind == MetricKind::Weekly ? L"W" : L"$";
}

std::wstring stateName(MetricState state) {
    return wide(metricStateName(state));
}

std::wstring formatTime(const std::optional<TimePoint>& value) {
    if (!value) return L"Unknown";
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(value->time_since_epoch()).count();
    if (seconds < 0) return L"Unknown";
    // FILETIME is 100-nanosecond ticks since 1601-01-01 UTC.
    constexpr unsigned long long kFileTimeEpoch = 11644473600ULL;
    ULARGE_INTEGER ticks{};
    ticks.QuadPart = (static_cast<unsigned long long>(seconds) + kFileTimeEpoch) * 10000000ULL;
    FILETIME file{};
    file.dwLowDateTime = ticks.LowPart;
    file.dwHighDateTime = ticks.HighPart;
    SYSTEMTIME utc{};
    if (!FileTimeToSystemTime(&file, &utc)) return L"Unknown";
    DYNAMIC_TIME_ZONE_INFORMATION zone{};
    SYSTEMTIME local{};
    // The PC's time zone, including its daylight-saving rules. The TZ environment variable is not consulted.
    const bool converted = GetDynamicTimeZoneInformation(&zone) != TIME_ZONE_ID_INVALID
        && SystemTimeToTzSpecificLocalTimeEx(&zone, &utc, &local);
    if (!converted && !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) return L"Unknown";
    wchar_t date[64]{};
    wchar_t clock[64]{};
    const int dateLength = GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &local, nullptr, date, static_cast<int>(std::size(date)), nullptr);
    const int timeLength = GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &local, nullptr, clock, static_cast<int>(std::size(clock)));
    if (dateLength > 1 && timeLength > 1) return std::wstring(date) + L" " + clock;
    return std::format(L"{:04}-{:02}-{:02} {:02}:{:02}:{:02}", local.wYear, local.wMonth, local.wDay, local.wHour, local.wMinute, local.wSecond);
}

COLORREF lerpColor(COLORREF from, COLORREF to, double activity) {
    activity = std::clamp(activity, 0.0, 1.0);
    auto channel = [&](int shift) {
        const int start = (from >> shift) & 0xFF;
        const int end = (to >> shift) & 0xFF;
        return static_cast<int>(std::lround(start + (end - start) * activity));
    };
    return RGB(channel(0), channel(8), channel(16));
}

COLORREF remainingColor(double remaining, double activity = 0.0) {
    const auto color = applyUsageActivity(statusColor(remaining), activity);
    return RGB(color.red, color.green, color.blue);
}

ULONGLONG pollIntervalMs() {
    return static_cast<ULONGLONG>(std::clamp<DWORD>(readDword(L"PollingMinutes", 5), 1, 1440)) * 60000ULL;
}

std::wstring tooltipText(const Provider& provider, const ProviderSnapshot& snapshot, const Metric& metric, DWORD slot) {
    std::wstring text = provider.definition.name + L" — " + accountLabel(provider.definition.id, slot) + L" — " + metricTitle(provider.definition.id, metric.kind) + L"\r\n";
    const auto now = std::chrono::system_clock::now();
    if (metric.used && metric.capacity) {
        text += std::format(L"{:.0f} / {:.0f} {} used\r\n", *metric.used, *metric.capacity, wide(metric.unit));
    }
    if (metric.kind == MetricKind::ApiCredit && metric.remaining) {
        text += std::format(L"{}{:.2f} remaining\r\n", wide(metric.currency), *metric.remaining);
    } else if (const auto fraction = metric.remainingFraction()) {
        text += std::format(L"{:.0f}% remaining\r\n", *fraction * 100.0);
        if (const auto marker = metric.allowanceHistory.marker(now); marker.fraction) {
            text += std::format(L"60 min ago: {:.0f}% remaining\r\n", *marker.fraction * 100.0);
        }
        const auto midnight = timePointOnLocalDay(localCivilDay(now), 0, 0);
        if (const auto marker = metric.allowanceHistory.startOfDayMarker(midnight, now)) {
            if (marker->firstReadingAt) {
                text += std::format(L"Start of day (first reading {}): {:.0f}% remaining\r\n",
                                    formatTime(marker->firstReadingAt), marker->fraction * 100.0);
            } else {
                text += std::format(L"Start of day: {:.0f}% remaining\r\n", marker->fraction * 100.0);
            }
        }
    } else if (metric.remaining) {
        text += std::format(L"{}{:.2f} remaining\r\n", wide(metric.currency), *metric.remaining);
    }
    if (metric.resetAt) {
        text += (*metric.resetAt <= now ? L"Reset passed: " : L"Resets: ") + formatTime(metric.resetAt) + L"\r\n";
    }
    if (snapshot.lastSuccessfulRefresh) text += L"Last refreshed: " + formatTime(snapshot.lastSuccessfulRefresh) + L"\r\n";
    if (provider.monitorAccounts.size() > 1 && slot != activeAccount(provider.definition.id) && metric.state == MetricState::Current) {
        const auto poll = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::milliseconds{pollIntervalMs()});
        const auto idle = idleAccountInterval(poll);
        if (!accountUsageReadDue(snapshot, false, false, now, now, poll)) {
            text += std::format(L"Not in use: checked every {} min\r\n", std::chrono::duration_cast<std::chrono::minutes>(idle).count());
        }
    }
    if (metric.lastDrawdownAt) text += L"Last usage increase seen: " + formatTime(metric.lastDrawdownAt) + L"\r\n";
    text += L"Status: " + stateName(metric.state);
    if (!metric.diagnostic.empty()) text += L"\r\n" + wide(metric.diagnostic);
    if (providerRateLimited(snapshot, now)) text += L"\r\nUsage checks resume after " + formatTime(snapshot.rateLimitedUntil);
    if (metric.state == MetricState::AuthenticationRequired) text += L"\r\nClick to reconnect.";
    return text;
}

class App {
public:
    bool initialize(HINSTANCE instance);
    int run();
    void showOptionsWindow() { showOptions(); }
    void notifyNetworkChanged() { if (trayWindow_) PostMessageW(trayWindow_, kNetworkChangedMessage, 0, 0); }

private:
    static LRESULT CALLBACK floatingProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK optionsProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK trayProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK activityProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK agentsProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT onFloating(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT onOptions(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT onTray(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT onActivity(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT onAgents(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

    void createProviders();
    void seedMonitorAccounts(Provider& provider);
    void createOptionsControls();
    void discoverAndBuildWslControls(bool forceDiscover);
    void syncWslControlVisibility();
    void layoutOptions(int width, int height);
    void updateAll();
    void updateOptions();
    void paintFloating();
    void layoutMonitor();
    void renderMonitorBitmap();
    void destroyMonitorBitmap();
    void syncFloatingWindowSize();
    void applyLowSystemPriorities();
    static void applyWorkerPriorities();
    [[nodiscard]] double monitorScale() const;
    [[nodiscard]] POINT toLogical(POINT client) const;
    // Hype suite participation (HYPE-SUITE.md): n is the window's place in this app's rank order.
    void setSuiteRole(HWND window, int n, int minWidth, int prefWidth, double ratio);
    void saveWindowFrame(HWND window, const wchar_t* key) const;
    bool restoreWindowFrame(HWND window, const wchar_t* key);
    void rescueWindows();
    [[nodiscard]] hypesuite::Sizing aspectSizing(HWND window, int minWidth, double logicalWidth, double logicalHeight) const;
    [[nodiscard]] double activityScale() const;
    [[nodiscard]] POINT activityToLogical(POINT client) const;
    bool refresh(bool queueIfBusy = false, bool scheduled = false);
    void startSessionLogScan();
    void startAgentScan(bool full);
    [[nodiscard]] int runningAgentsFor(const Provider& provider, DWORD slot) const;
    void armPollTimer();
    void connectProvider();
    void addAccount();
    void showAccountMenu(std::size_t index, POINT screen);
    bool selectAccount(std::size_t index, DWORD slot, bool interactive = true);
    void clearSelectedUsageState(Provider& provider);
    bool rotateAccounts();
    void reloadCliConnections();
    bool attemptAutoReauth(std::size_t index);
    void queueAutoReauth();
    void processAutoReauth();
    void showOptions(std::optional<std::size_t> provider = std::nullopt);
    void toggleMonitor();
    void showTrayMenu();
    void toggleActivity();
    void paintActivity();
    [[nodiscard]] ActivityLayout layoutActivity() const;
    void renderActivityBitmap();
    void destroyActivityBitmap();
    void syncActivityWindowSize();
    void toggleAgents();
    void paintAgents();
    [[nodiscard]] AgentsLayout layoutAgents() const;
    void renderAgentsBitmap();
    void destroyAgentsBitmap();
    void syncAgentsWindowSize(int width);
    void recordAgentHistory(TimePoint at);
    void saveAgentHistory();
    void updateAgentsHover(POINT client);
    void updateTrayIcon();
    HICON createGaugeIcon(std::optional<double> remaining);
    void activateTooltip(POINT clientPoint);
    void playWarning();
    void playReset();
    void playAlarm();
    void playTone(bool reset);
    short* beginSound(int sampleRate, int samples);
    enum class RowFlash { Reset, Alarm };
    void startRowFlash(const std::string& providerId, RowFlash kind);
    void tickRowFlashes();
    void persistGoogleClientSecretField();
    void syncGoogleSecretControls();
    [[nodiscard]] HWND dialogParent() const;
    [[nodiscard]] const MetricHit* hitAt(POINT client) const;
    [[nodiscard]] std::optional<std::pair<std::size_t, DWORD>> monitorBlockAt(POINT client) const;
    void setMonitorHover(std::optional<std::pair<std::size_t, DWORD>> hover);
    [[nodiscard]] ActivityFocus activityFocusAt(POINT client) const;
    void setActivityFocus(ActivityFocus focus);
    [[nodiscard]] const ProviderSnapshot& hitSnapshotFor(const MetricHit& hit) const;
    [[nodiscard]] bool authenticationFailedAt(POINT client) const;
    void handleMonitorClick(POINT client);

    HINSTANCE instance_{};
    HWND trayWindow_{};
    HWND floatingWindow_{};
    HWND optionsWindow_{};
    HWND activityWindow_{};
    HWND agentsWindow_{};
    HWND agentsTooltip_{};
    HWND tooltip_{};
    HWND tab_{};
    HWND status_{};
    HWND login_{};
    HWND addAccount_{};
    HWND accounts_{};
    HWND rotateAccounts_{};
    HWND enabled_{};
    HWND refresh_{};
    HWND interval_{};
    HWND intervalLabel_{};
    HWND sounds_{};
    HWND volume_{};
    HWND volumeLabel_{};
    HWND alwaysOnTop_{};
    HWND launchAtLogin_{};
    HWND syncCliTokens_{};
    HWND syncWslTokens_{};
    HWND wslUsersLabel_{};
    HWND wslEmpty_{};
    std::vector<HWND> wslUserChecks_{};
    HWND previewWarning_{};
    HWND previewReset_{};
    HWND threshold_{};
    HWND thresholdLabel_{};
    HWND creditBarFull_{};
    HWND creditBarFullLabel_{};
    HWND disconnect_{};
    HWND googleSecretLabel_{};
    HWND googleSecret_{};
    HWND close_{};
    HFONT font_{};
    HICON trayIcon_{};
    HBRUSH darkBrush_{};
    HBRUSH editBrush_{};
    HANDLE networkNotification_{};
    UINT taskbarCreatedMessage_{};
    std::vector<Provider> providers_;
    std::vector<MetricHit> hits_;
    std::wstring activeTooltip_;
    std::size_t selectedProvider_{0};
    HBITMAP monitorBitmap_{};
    void* monitorBits_{};
    int monitorBmpW_{};
    int monitorBmpH_{};
    int logicalWidth_{kMonitorDefaultWidth};
    // The width the panel's text asks for, which Auto tile prefers.
    int naturalWidth_{kMonitorDefaultWidth};
    // One heading per provider, then one block of bars per account, in logical pixels.
    struct MonitorHeading {
        std::size_t provider{0};
        int top{0};
        std::wstring label;
    };
    struct MonitorBlock {
        std::size_t provider{0};
        MonitorAccount account;
        int top{0};
        int bottom{0};
        int firstBar{0};
        // The provider's agent-count column, shared by its accounts so their bars line up.
        int countWidth{0};
    };
    std::vector<MonitorHeading> monitorHeadings_;
    std::vector<MonitorBlock> monitorBlocks_;
    // The account block under the pointer: provider index and slot.
    std::optional<std::pair<std::size_t, DWORD>> monitorHover_;
    int logicalHeight_{48};
    AlertEngine alerts_;
    TokenHistory activityHistory_;
    SessionLogCache sessionLogCache_;
    bool sessionLogCacheLoaded_{false};
    // Claude slot label -> imported local token total at the previous session-log scan.
    std::vector<std::pair<std::string, double>> claudeLocalTotals_;
    std::jthread sessionScanThread_;
    std::atomic_bool sessionScanRunning_{false};
    // Owned by the agent scan thread while it runs.
    AgentScanState agentScanState_;
    // Per WSL distro; used only by the agent scan thread.
    std::map<std::string, LinuxProcessCache> linuxProcessCaches_;
    std::jthread agentScanThread_;
    std::atomic_bool agentScanRunning_{false};
    std::atomic_bool agentFullScanQueued_{false};
    std::vector<RunningAgentCount> runningAgents_;
    // From the last session-log scan, to put a Claude agent on the saved login for its organization.
    std::vector<OrganizationAccountLink> claudeLinks_;
    std::vector<SavedAccountSlot> claudeSlots_;
    AgentHistory agentHistory_;
    TimePoint agentHistorySavedAt_{};
    HBITMAP agentsBitmap_{};
    int agentsBmpW_{};
    int agentsBmpH_{};
    bool agentsTracking_{false};
    // Lines under the pointer, by key; the total line's key is empty.
    std::vector<std::string> agentsHover_;
    std::wstring agentsTooltipText_;
    std::optional<CivilDay> activityHoverDay_;
    ActivityFocus activityFocus_;
    bool activityTracking_{false};
    HBITMAP activityBitmap_{};
    void* activityBits_{};
    int activityBmpW_{};
    int activityBmpH_{};
    hypesuite::Drag floatingDrag_;
    hypesuite::Drag activityDrag_;
    hypesuite::Drag agentsDrag_;
    // Where the right-click that opened the menu was, for Auto tile.
    POINT menuPoint_{};
    int activityLogicalWidth_{1};
    int activityLogicalHeight_{1};
    std::vector<ULONGLONG> rowFlashUntil_;
    std::vector<char> rowFlashAlarm_;
    std::vector<unsigned char> soundBuffer_;
    std::jthread refreshThread_;
    std::atomic_bool refreshing_{false};
    bool refreshQueued_{false};
    ULONGLONG lastRefreshTick_{0};
    std::vector<char> autoReauthTried_;
    std::vector<std::size_t> autoReauthQueue_;
    bool autoReauthBusy_{false};
    bool signInInProgress_{false};
    // Set while a second or later account is being added, so its sign-in leaves the CLI on the selected account.
    bool addingBackgroundAccount_{false};
};

VOID CALLBACK networkChangedCallback(PVOID context, PMIB_IPINTERFACE_ROW, MIB_NOTIFICATION_TYPE) {
    static_cast<App*>(context)->notifyNetworkChanged();
}

App* appFrom(HWND hwnd) {
    return reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

bool ownStyleVisible(HWND hwnd) {
    return hwnd && (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_VISIBLE);
}

LRESULT CALLBACK App::floatingProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    if (message == WM_NCDESTROY) hypesuite::removeProperties(hwnd);
    if (auto* self = appFrom(hwnd)) return self->onFloating(hwnd, message, wParam, lParam);
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK App::optionsProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    if (auto* self = appFrom(hwnd)) return self->onOptions(hwnd, message, wParam, lParam);
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK App::trayProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    if (auto* self = appFrom(hwnd)) return self->onTray(hwnd, message, wParam, lParam);
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK App::activityProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    if (message == WM_NCDESTROY) hypesuite::removeProperties(hwnd);
    if (auto* self = appFrom(hwnd)) return self->onActivity(hwnd, message, wParam, lParam);
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK App::agentsProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    if (message == WM_NCDESTROY) hypesuite::removeProperties(hwnd);
    if (auto* self = appFrom(hwnd)) return self->onAgents(hwnd, message, wParam, lParam);
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

std::vector<DWORD> listAccountSlots(std::wstring_view id) {
    std::vector<DWORD> slots;
    if (managedAccounts(id)) {
        const DWORD count = std::min<DWORD>(readDword((L"Provider." + std::wstring(id) + L".AccountCount").c_str(), 1), 100);
        for (DWORD slot = 0; slot < count; ++slot) {
            auto auth = loadStoredAuth(accountKey(id, slot));
            const bool exists = !auth.token.empty() || !auth.refreshToken.empty();
            if (exists) rememberSlotName(id, slot, loginDisplayName(auth));
            SecureZeroMemory(auth.token.data(), auth.token.size());
            SecureZeroMemory(auth.refreshToken.data(), auth.refreshToken.size());
            if (exists) slots.push_back(slot);
        }
    }
    if (slots.empty()) slots.push_back(activeAccount(id));
    return slots;
}

void restoredMetricDiagnostic(Metric& metric) {
    metric.diagnostic = "Showing the last successful value while a refresh is pending.";
    if (metric.payAsYouGo) metric.diagnostic += " Pay-as-you-go covers usage past this included allowance.";
}

void saveUsageCooldown(std::wstring_view id, DWORD slot, const ProviderSnapshot& snapshot) {
    const auto base = accountSettingFor(id, slot);
    const auto deadline = base + L".UsageRetryUnix";
    const auto streak = base + L".UsageRateLimitStreak";
    if (snapshot.rateLimitedUntil) {
        const auto seconds = std::chrono::ceil<std::chrono::seconds>(*snapshot.rateLimitedUntil).time_since_epoch().count();
        writeQword(deadline.c_str(), static_cast<ULONGLONG>(seconds));
    } else {
        deleteSetting(deadline.c_str());
    }
    // The streak outlives the deadline: it spaces reads while the account recovers (rateLimitRecoverySpacing).
    if (snapshot.rateLimitStreak > 0) writeDword(streak.c_str(), snapshot.rateLimitStreak);
    else deleteSetting(streak.c_str());
}

void restoreUsageCooldown(ProviderSnapshot& snapshot, std::wstring_view id, DWORD slot) {
    using namespace std::chrono;
    const auto base = accountSettingFor(id, slot);
    if (const auto stored = readQword((base + L".UsageRetryUnix").c_str())) {
        const auto maximum = static_cast<ULONGLONG>(floor<seconds>(TimePoint::max()).time_since_epoch().count());
        snapshot.rateLimitedUntil = *stored > maximum ? TimePoint::max() : TimePoint{seconds{*stored}};
    } else {
        snapshot.rateLimitedUntil.reset();
    }
    snapshot.rateLimitStreak = readDword((base + L".UsageRateLimitStreak").c_str(), 0);
    if (providerRateLimited(snapshot, system_clock::now()) && !providerAuthenticationFailed(snapshot)) {
        markUsageRateLimited(snapshot, id);
    }
}

// Credit stores a currency code. A plan window stores its own unit ("%", "requests", "credits", or a currency symbol).
void restoreMetricUnit(Metric& metric, const std::wstring& prefix) {
    metric.payAsYouGo = readDword((prefix + L".Payg").c_str(), 0) != 0;
    if (metric.kind == MetricKind::ApiCredit) {
        metric.currency = readDword((prefix + L".Currency").c_str(), 1) == 2 ? "CNY " : "$";
        metric.unit = metric.currency;
        return;
    }
    metric.currency.clear();
    const auto unit = utf8(readString((prefix + L".Unit").c_str()));
    metric.unit = unit.empty() ? "%" : unit;
    if (metric.unit != "%" && metric.unit != "requests" && metric.unit != "credits") metric.currency = metric.unit;
}

void restoreAccountSnapshot(ProviderSnapshot& snapshot, std::wstring_view id, DWORD slot) {
    const std::wstring base = accountSettingFor(id, slot);
    bool restored = false;
    for (auto& metric : snapshot.metrics) {
        const std::wstring prefix = base + L"." + std::to_wstring(static_cast<int>(metric.kind));
        const auto used = readQword((prefix + L".UsedMicros").c_str());
        const auto capacity = readQword((prefix + L".CapacityMicros").c_str());
        const auto remaining = readQword((prefix + L".RemainingMicros").c_str());
        const auto observed = readQword((prefix + L".ObservedUnix").c_str());
        const auto reset = readQword((prefix + L".ResetUnix").c_str());
        if (!observed || (!used && !capacity && !remaining)) continue;
        metric.state = MetricState::Stale;
        if (used) metric.used = *used / 1000000.0;
        if (capacity) metric.capacity = *capacity / 1000000.0;
        if (remaining) metric.remaining = *remaining / 1000000.0;
        metric.observedAt = TimePoint{std::chrono::seconds{*observed}};
        if (reset) metric.resetAt = TimePoint{std::chrono::seconds{*reset}};
        if (const auto drawdown = readQword((prefix + L".DrawdownUnix").c_str())) {
            metric.lastDrawdownAt = TimePoint{std::chrono::seconds{*drawdown}};
        }
        restoreMetricUnit(metric, prefix);
        restoredMetricDiagnostic(metric);
        restored = true;
    }
    if (restored) {
        const auto first = std::ranges::find_if(snapshot.metrics, [](const Metric& metric) { return metric.observedAt.has_value(); });
        if (first != snapshot.metrics.end()) snapshot.lastSuccessfulRefresh = first->observedAt;
    }
}

void App::seedMonitorAccounts(Provider& provider) {
    const auto slots = listAccountSlots(provider.definition.id);
    const DWORD active = activeAccount(provider.definition.id);
    std::vector<MonitorAccount> rows;
    rows.reserve(slots.size());
    for (const DWORD slot : slots) {
        MonitorAccount row;
        row.slot = slot;
        if (const auto previous = std::ranges::find(provider.monitorAccounts, slot, &MonitorAccount::slot);
            previous != provider.monitorAccounts.end()) {
            row.lastUsageRead = previous->lastUsageRead;
        }
        if (slot == active) {
            row.snapshot = provider.snapshot;
        } else {
            row.snapshot = provider.snapshot;
            const auto previous = std::ranges::find_if(provider.monitorAccounts, [slot](const MonitorAccount& known) { return known.slot == slot; });
            const bool known = previous != provider.monitorAccounts.end();
            row.snapshot.id = utf8(accountKey(provider.definition.id, slot));
            for (std::size_t i = 0; i < row.snapshot.metrics.size() && i < provider.definition.capabilities.size(); ++i) {
                const auto kind = provider.definition.capabilities[i];
                auto& metric = row.snapshot.metrics[i];
                metric = initialMetric(provider.definition.id, kind);
                if (known) {
                    const auto prior = std::ranges::find(previous->snapshot.metrics, kind, &Metric::kind);
                    if (prior != previous->snapshot.metrics.end()) metric.allowanceHistory = prior->allowanceHistory;
                }
            }
            restoreAccountSnapshot(row.snapshot, provider.definition.id, slot);
        }
        restoreUsageCooldown(row.snapshot, provider.definition.id, slot);
        rows.push_back(std::move(row));
    }
    provider.monitorAccounts = std::move(rows);
    const auto selected = std::ranges::find(provider.monitorAccounts, active, &MonitorAccount::slot);
    if (selected != provider.monitorAccounts.end()) provider.snapshot = selected->snapshot;
}

std::vector<MonitorAccount> monitorRowsFor(const Provider& provider) {
    if (!provider.monitorAccounts.empty()) return provider.monitorAccounts;
    return {{activeAccount(provider.definition.id), provider.snapshot}};
}

std::wstring runningAgentsLabel(int count) {
    return std::to_wstring(count);
}

// The provider's name, with a sign-in or stale note when any of its shown accounts needs one. Which account it is
// shows in that account's tooltip.
std::wstring monitorHeadingLabel(const Provider& provider, const std::vector<MonitorAccount>& accounts) {
    std::wstring label = provider.definition.name;
    const auto stale = [](const MonitorAccount& account) {
        return std::ranges::any_of(account.snapshot.metrics, [](const Metric& metric) {
            return metric.visibleOnMonitor() && (metric.state == MetricState::Stale || metric.state == MetricState::Error);
        });
    };
    if (std::ranges::any_of(accounts, [](const MonitorAccount& account) { return providerAuthenticationFailed(account.snapshot); })) {
        label += L"  ·  Sign in";
    } else if (std::ranges::any_of(accounts, stale)) {
        label += L"  ·  Stale";
    }
    return label;
}

void App::createProviders() {
    std::vector<ProviderDefinition> definitions = {
        {L"anthropic", L"Anthropic Claude", L"https://claude.ai/settings/usage",
         L"Connect with Claude Code's login or an OAuth access token. HypeLimits uses the same /api/oauth/usage endpoint as Claude Code /usage.",
         {MetricKind::Session, MetricKind::Weekly, MetricKind::ApiCredit}},
        {L"openai", L"OpenAI Codex", L"https://chatgpt.com/codex",
         L"Connect with the Codex CLI login or a ChatGPT access token. HypeLimits uses Codex's /backend-api/wham/usage endpoint.",
         {MetricKind::Session, MetricKind::Weekly, MetricKind::ApiCredit}},
        {L"moonshot", L"Moonshot Kimi", L"https://www.kimi.com/code",
         L"Connect with Kimi Code's subscription login (the same device-code flow as the official CLI, at kimi.ai / kimi.com) or paste a Kimi Code / Moonshot API key. Session and weekly usage come from /coding/v1/usages; a platform key fetches prepaid API credit.",
         {MetricKind::Session, MetricKind::Weekly, MetricKind::ApiCredit}},
        {L"deepseek", L"DeepSeek", L"https://platform.deepseek.com/",
         L"A DeepSeek API key fetches prepaid balance from /user/balance. DeepSeek does not publish session or weekly allowances.",
         {MetricKind::ApiCredit}},
        {L"mistral", L"Mistral", L"https://console.mistral.ai/",
         L"Connect with Vibe's browser sign-in or paste a Mistral API key. Monthly Vibe Code and API allowances come from /v1/billing/budget. The key is the same one Vibe stores for the CLI.",
         {MetricKind::Session, MetricKind::Weekly}},
        {L"xai", L"xAI Grok", L"https://console.x.ai/",
         L"A Grok CLI login fetches SuperGrok usage from cli-chat-proxy billing. A Management API key fetches prepaid API credit.",
         {MetricKind::Session, MetricKind::Weekly, MetricKind::ApiCredit}},
        {L"antigravity", L"Google Antigravity", L"https://antigravity.google/",
         L"Connect with Google sign-in or the Antigravity CLI (agy) login. HypeLimits reads the desktop OAuth client automatically from an installed agy binary; the Google OAuth client secret field below is only needed if agy is not installed. HypeLimits uses Cloud Code Assist loadCodeAssist and fetchAvailableModels.",
         {MetricKind::Session, MetricKind::Weekly, MetricKind::ApiCredit}},
    };
    for (auto& definition : definitions) {
        Provider provider;
        provider.definition = std::move(definition);
        provider.snapshot.id = utf8(activeAccount(provider.definition.id) ? accountKey(provider.definition.id, activeAccount(provider.definition.id)) : provider.definition.id);
        provider.snapshot.displayName = utf8(provider.definition.name);
        provider.snapshot.enabled = readDword((L"Provider." + provider.definition.id + L".Enabled").c_str(), 1) != 0;
        provider.connected = hasAuth(provider.definition.id);
        for (const auto capability : provider.definition.capabilities) provider.snapshot.metrics.push_back(initialMetric(provider.definition.id, capability));
        for (auto& metric : provider.snapshot.metrics) {
            if (metric.kind != MetricKind::ApiCredit) continue;
            metric.lowBalanceThreshold = readDword((L"Provider." + provider.definition.id + L".ThresholdCents").c_str(), 1000) / 100.0;
            metric.barFullAmount = readDword((L"Provider." + provider.definition.id + L".CreditBarFullCents").c_str(), 10000) / 100.0;
        }
        if (provider.connected) {
            bool restored = false;
            for (auto& metric : provider.snapshot.metrics) {
                const std::wstring prefix = accountSetting(provider.definition.id) + L"." + std::to_wstring(static_cast<int>(metric.kind));
                const auto used = readQword((prefix + L".UsedMicros").c_str());
                const auto capacity = readQword((prefix + L".CapacityMicros").c_str());
                const auto remaining = readQword((prefix + L".RemainingMicros").c_str());
                const auto observed = readQword((prefix + L".ObservedUnix").c_str());
                const auto reset = readQword((prefix + L".ResetUnix").c_str());
                if (!observed || (!used && !capacity && !remaining)) {
                    if (metricFetchable(provider.definition.id, metric.kind)) metric.state = MetricState::Refreshing;
                    continue;
                }
                metric.state = MetricState::Stale;
                if (used) metric.used = *used / 1000000.0;
                if (capacity) metric.capacity = *capacity / 1000000.0;
                if (remaining) metric.remaining = *remaining / 1000000.0;
                metric.observedAt = TimePoint{std::chrono::seconds{*observed}};
                if (reset) metric.resetAt = TimePoint{std::chrono::seconds{*reset}};
                if (const auto drawdown = readQword((prefix + L".DrawdownUnix").c_str())) {
                    metric.lastDrawdownAt = TimePoint{std::chrono::seconds{*drawdown}};
                }
                restoreMetricUnit(metric, prefix);
                restoredMetricDiagnostic(metric);
                if (metric.kind == MetricKind::ApiCredit) {
                    metric.lowBalanceThreshold = readDword((L"Provider." + provider.definition.id + L".ThresholdCents").c_str(), 1000) / 100.0;
                    metric.barFullAmount = readDword((L"Provider." + provider.definition.id + L".CreditBarFullCents").c_str(), 10000) / 100.0;
                }
                restored = true;
            }
            if (restored) {
                const auto first = std::ranges::find_if(provider.snapshot.metrics, [](const Metric& metric) { return metric.observedAt.has_value(); });
                if (first != provider.snapshot.metrics.end()) provider.snapshot.lastSuccessfulRefresh = first->observedAt;
            }
        }
        for (const auto& metric : provider.snapshot.metrics) {
            const std::wstring warningName = L"Alert." + wide(provider.snapshot.id) + L"." + std::to_wstring(static_cast<int>(metric.kind)) + L".Warned";
            if (readDword(warningName.c_str(), 0)) alerts_.restoreWarning(provider.snapshot.id, metric.kind, metric.resetAt.value_or(TimePoint{}));
        }
        seedMonitorAccounts(provider);
        providers_.push_back(std::move(provider));
    }
    autoReauthTried_.assign(providers_.size(), 0);
}

bool App::initialize(HINSTANCE instance) {
    instance_ = instance;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    applyLowSystemPriorities();
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES | ICC_TAB_CLASSES | ICC_BAR_CLASSES};
    InitCommonControlsEx(&controls);
    createProviders();
    darkBrush_ = CreateSolidBrush(RGB(31, 33, 39));
    editBrush_ = CreateSolidBrush(RGB(45, 48, 56));

    const WNDCLASSEXW floatingClass{sizeof(WNDCLASSEXW), CS_DBLCLKS, floatingProc, 0, 0, instance_, nullptr,
        LoadCursorW(nullptr, IDC_ARROW), nullptr, nullptr, L"HypeLimitsFloating", nullptr};
    const WNDCLASSEXW optionsClass{sizeof(WNDCLASSEXW), CS_DBLCLKS, optionsProc, 0, 0, instance_, nullptr,
        LoadCursorW(nullptr, IDC_ARROW), darkBrush_, nullptr, L"HypeLimitsOptions", nullptr};
    const WNDCLASSEXW activityClass{sizeof(WNDCLASSEXW), CS_DBLCLKS, activityProc, 0, 0, instance_, nullptr,
        LoadCursorW(nullptr, IDC_ARROW), nullptr, nullptr, L"HypeLimitsActivity", nullptr};
    const WNDCLASSEXW agentsClass{sizeof(WNDCLASSEXW), CS_DBLCLKS, agentsProc, 0, 0, instance_, nullptr,
        LoadCursorW(nullptr, IDC_ARROW), nullptr, nullptr, L"HypeLimitsAgents", nullptr};
    const WNDCLASSEXW trayClass{sizeof(WNDCLASSEXW), 0, trayProc, 0, 0, instance_, nullptr,
        nullptr, nullptr, nullptr, L"HypeLimitsTray", nullptr};
    if (!RegisterClassExW(&floatingClass) || !RegisterClassExW(&optionsClass) || !RegisterClassExW(&activityClass)
        || !RegisterClassExW(&agentsClass) || !RegisterClassExW(&trayClass)) return false;

    // Explorer broadcasts TaskbarCreated to top-level windows.
    trayWindow_ = CreateWindowExW(WS_EX_TOOLWINDOW, trayClass.lpszClassName, kAppName, WS_POPUP, 0, 0, 0, 0,
                                  nullptr, nullptr, instance_, this);
    taskbarCreatedMessage_ = RegisterWindowMessageW(L"TaskbarCreated");
    NotifyIpInterfaceChange(AF_UNSPEC, networkChangedCallback, this, FALSE, &networkNotification_);
    const int x = static_cast<int>(readDword(L"MonitorX", 30));
    const int y = static_cast<int>(readDword(L"MonitorY", 30));
    const int width = std::max(static_cast<int>(readDword(L"MonitorWidth", kMonitorDefaultWidth)), kMonitorMinWindowWidth);
    floatingWindow_ = CreateWindowExW(WS_EX_TOOLWINDOW | (readDword(L"AlwaysOnTop", 1) ? WS_EX_TOPMOST : 0),
        floatingClass.lpszClassName, kAppName, WS_POPUP, x, y, width, 80, nullptr, nullptr, instance_, this);
    optionsWindow_ = CreateWindowExW(WS_EX_APPWINDOW, optionsClass.lpszClassName, L"HypeLimits Options",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 720, 820, nullptr, nullptr, instance_, this);
    const int activityX = static_cast<int>(readDword(L"ActivityX", 30));
    const int activityY = static_cast<int>(readDword(L"ActivityY", 160));
    const int activityWidth = std::max(static_cast<int>(readDword(L"ActivityWidth", kActivityDefaultWidth)), kActivityMinWindowWidth);
    activityWindow_ = CreateWindowExW(WS_EX_TOOLWINDOW | (readDword(L"AlwaysOnTop", 1) ? WS_EX_TOPMOST : 0),
        activityClass.lpszClassName, L"HypeLimits Activity", WS_POPUP, activityX, activityY, activityWidth, 240,
        nullptr, nullptr, instance_, this);
    const int agentsWidth = std::max(static_cast<int>(readDword(L"AgentsWidth", kAgentsLogicalWidth)), kAgentsMinWindowWidth);
    agentsWindow_ = CreateWindowExW(WS_EX_TOOLWINDOW | (readDword(L"AlwaysOnTop", 1) ? WS_EX_TOPMOST : 0),
        agentsClass.lpszClassName, L"HypeLimits Agents", WS_POPUP, static_cast<int>(readDword(L"AgentsX", 60)),
        static_cast<int>(readDword(L"AgentsY", 200)), agentsWidth, agentsWidth * kAgentsLogicalHeight / kAgentsLogicalWidth,
        nullptr, nullptr, instance_, this);
    if (!trayWindow_ || !floatingWindow_ || !optionsWindow_ || !activityWindow_ || !agentsWindow_) return false;
    for (HWND window : {floatingWindow_, activityWindow_, agentsWindow_}) {
        hypesuite::allowPlace(window);
        hypesuite::squareCorners(window);
        hypesuite::applyOpacity(window);
    }
    hypesuite::setProperties(floatingWindow_, hypesuite::WindowRole{hypesuite::kAppHypeLimits, hypesuite::kAppHypeLimits * 100,
        hypesuite::Kind::Content, kMonitorMinWindowWidth, logicalHeight_, naturalWidth_, logicalHeight_});
    setSuiteRole(activityWindow_, 1, kActivityMinWindowWidth, kActivityDefaultWidth,
                 static_cast<double>(activityLogicalHeight_) / activityLogicalWidth_);
    setSuiteRole(agentsWindow_, 2, kAgentsMinWindowWidth, kAgentsLogicalWidth, static_cast<double>(kAgentsLogicalHeight) / kAgentsLogicalWidth);

    BOOL dark = TRUE;
    DwmSetWindowAttribute(optionsWindow_, 20, &dark, sizeof(dark));
    activityHistory_ = parseTokenHistory(utf8(readString(L"ActivityHistory")));
    agentHistory_ = parseAgentHistory(utf8(readString(L"AgentHistory")));
    agentHistory_.prune(std::chrono::system_clock::now());
    createOptionsControls();
    RECT optionsClient{};
    GetClientRect(optionsWindow_, &optionsClient);
    layoutOptions(optionsClient.right, optionsClient.bottom);
    updateTrayIcon();

    if (!readDword(L"FirstRunComplete", 0)) {
        const int answer = MessageBoxW(optionsWindow_, L"Would you like HypeLimits to start automatically when you log in?\n\nYou can change this later in Options.",
                                       L"Start HypeLimits at login?", MB_ICONQUESTION | MB_YESNO);
        if (answer == IDYES && !setLaunchAtLogin(true)) {
            MessageBoxW(optionsWindow_, L"Windows rejected the launch-at-login change.", kAppName, MB_ICONWARNING);
        }
        writeDword(L"FirstRunComplete", 1);
    }
    syncLaunchAtLoginPath();
    if (!readDword(L"TokenSyncAsked", 0)) {
        const int answer = MessageBoxW(optionsWindow_,
            L"Keep the tokens in your terminal synced with HypeLimits?\n\n"
            L"If you choose Yes, HypeLimits will use the latest valid sign-in from either this app or the official CLI configs (Claude Code, Codex, Grok, Antigravity/Gemini, Kimi, Vibe) and write that token to both, so you sign in less often.\n\n"
            L"You can change this later in Options. Secrets stay out of HypeLimits logs.",
            L"Sync terminal tokens with HypeLimits?", MB_ICONQUESTION | MB_YESNO);
        writeDword(L"TokenSyncEnabled", answer == IDYES ? 1 : 0);
        writeDword(L"TokenSyncAsked", 1);
        if (syncCliTokens_) Button_SetCheck(syncCliTokens_, answer == IDYES ? BST_CHECKED : BST_UNCHECKED);
    }
    syncAllProviderTokens();
    for (auto& provider : providers_) provider.connected = hasAuth(provider.definition.id);

    updateAll();
    armPollTimer();
    SetTimer(trayWindow_, kAgentScanTimer, kAgentScanTimerMs, nullptr);
    refresh();

    syncActivityWindowSize();
    syncAgentsWindowSize(agentsWidth);
    // Saved frames win. A window saved before them keeps its older position values, and any window whose center is
    // off every monitor comes back.
    if (restoreWindowFrame(floatingWindow_, L"MonitorFrame")) syncFloatingWindowSize();
    if (restoreWindowFrame(activityWindow_, L"ActivityFrame")) syncActivityWindowSize();
    if (restoreWindowFrame(agentsWindow_, L"AgentsFrame")) {
        RECT agentsRect{};
        GetWindowRect(agentsWindow_, &agentsRect);
        syncAgentsWindowSize(agentsRect.right - agentsRect.left);
    }
    rescueWindows();
    if (readDword(L"MonitorVisible", 1)) ShowWindow(floatingWindow_, SW_SHOWNOACTIVATE);
    if (readDword(L"ActivityVisible", 0)) ShowWindow(activityWindow_, SW_SHOWNOACTIVATE);
    if (readDword(L"AgentsVisible", 0)) ShowWindow(agentsWindow_, SW_SHOWNOACTIVATE);
    return true;
}

void App::setSuiteRole(HWND window, int n, int minWidth, int prefWidth, double ratio) {
    if (!window) return;
    hypesuite::setProperties(window, hypesuite::WindowRole{
        hypesuite::kAppHypeLimits, hypesuite::kAppHypeLimits * 100 + n, hypesuite::Kind::Aspect, minWidth,
        std::max(1, hypesuite::roundAway(minWidth * ratio)), prefWidth, std::max(1, hypesuite::roundAway(prefWidth * ratio))});
}

hypesuite::Sizing App::aspectSizing(HWND window, int minWidth, double logicalWidth, double logicalHeight) const {
    const double ratio = std::max(1.0, logicalHeight) / std::max(1.0, logicalWidth);
    const int width = hypesuite::roundAway(minWidth * hypesuite::windowScale(window));
    return hypesuite::Sizing{hypesuite::Kind::Aspect, width, std::max(1, hypesuite::roundAway(width * ratio)),
                             std::max(1.0, logicalWidth), std::max(1.0, logicalHeight)};
}

void App::saveWindowFrame(HWND window, const wchar_t* key) const {
    if (!window) return;
    writeString(key, hypesuite::formatFrame(hypesuite::saveFrame(hypesuite::visibleFrame(window), hypesuite::monitors())));
}

bool App::restoreWindowFrame(HWND window, const wchar_t* key) {
    const auto saved = hypesuite::parseFrame(readString(key));
    if (!window || !saved) return false;
    const auto frame = hypesuite::windowRectForFrame(window, hypesuite::restoreFrame(*saved, hypesuite::monitors()));
    SetWindowPos(window, nullptr, frame.left, frame.top, frame.width(), frame.height(), SWP_NOZORDER | SWP_NOACTIVATE);
    return true;
}

// A window whose center left every monitor goes back where its saved frame says, by the restore rules.
void App::rescueWindows() {
    const auto screens = hypesuite::monitors();
    const std::pair<HWND, const wchar_t*> windows[]{
        {floatingWindow_, L"MonitorFrame"}, {activityWindow_, L"ActivityFrame"}, {agentsWindow_, L"AgentsFrame"}};
    for (const auto& [window, key] : windows) {
        if (!window) continue;
        const auto current = hypesuite::visibleFrame(window);
        if (hypesuite::centerOnAnyMonitor(current, screens)) continue;
        const auto saved = hypesuite::parseFrame(readString(key)).value_or(hypesuite::saveFrame(current, screens));
        const auto frame = hypesuite::windowRectForFrame(window, hypesuite::restoreFrame(saved, screens));
        SetWindowPos(window, nullptr, frame.left, frame.top, frame.width(), frame.height(), SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

int App::run() {
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return static_cast<int>(message.wParam);
}

void App::createOptionsControls() {
    font_ = CreateFontW(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                        DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    auto make = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
        HWND control = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10,
                                       optionsWindow_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        SetWindowTheme(control, L"DarkMode_Explorer", nullptr);
        return control;
    };
    tab_ = make(WC_TABCONTROLW, L"", WS_TABSTOP | WS_CLIPSIBLINGS | TCS_OWNERDRAWFIXED | TCS_MULTILINE, IdTab);
    int widestTab = 72;
    {
        HDC dc = GetDC(tab_);
        const auto oldFont = SelectObject(dc, font_);
        for (std::size_t index = 0; index < providers_.size(); ++index) {
            TCITEMW item{TCIF_TEXT};
            item.pszText = providers_[index].definition.name.data();
            TabCtrl_InsertItem(tab_, static_cast<int>(index), &item);
            SIZE size{};
            GetTextExtentPoint32W(dc, providers_[index].definition.name.c_str(),
                                  static_cast<int>(providers_[index].definition.name.size()), &size);
            widestTab = std::max(widestTab, static_cast<int>(size.cx) + 20);
        }
        SelectObject(dc, oldFont);
        ReleaseDC(tab_, dc);
    }
    SendMessageW(tab_, TCM_SETMINTABWIDTH, 0, widestTab);
    status_ = make(L"EDIT", L"", WS_BORDER | ES_LEFT | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL, IdStatus);
    login_ = make(L"BUTTON", L"Log in / Connect", BS_PUSHBUTTON | WS_TABSTOP, IdLogin);
    addAccount_ = make(L"BUTTON", L"Add account", BS_PUSHBUTTON | WS_TABSTOP, IdAddAccount);
    accounts_ = make(L"BUTTON", L"Choose account", BS_PUSHBUTTON | WS_TABSTOP, IdAccounts);
    rotateAccounts_ = make(L"BUTTON", L"Automatically rotate accounts when allowance runs out", BS_AUTOCHECKBOX | WS_TABSTOP, IdRotateAccounts);
    enabled_ = make(L"BUTTON", L"Show on the floating monitor and refresh this provider", BS_AUTOCHECKBOX | WS_TABSTOP, IdEnabled);
    refresh_ = make(L"BUTTON", L"Refresh provider status", BS_PUSHBUTTON | WS_TABSTOP, IdRefresh);
    disconnect_ = make(L"BUTTON", L"Disconnect", BS_PUSHBUTTON | WS_TABSTOP, IdDisconnect);
    intervalLabel_ = make(L"STATIC", L"Refresh interval (minutes)", SS_LEFT, 0);
    interval_ = make(L"EDIT", L"5", WS_BORDER | ES_NUMBER | WS_TABSTOP, IdInterval);
    sounds_ = make(L"BUTTON", L"Enable alert sounds", BS_AUTOCHECKBOX | WS_TABSTOP, IdSounds);
    volume_ = make(TRACKBAR_CLASSW, L"", TBS_AUTOTICKS | WS_TABSTOP, IdVolume);
    volumeLabel_ = make(L"STATIC", L"Alert volume", SS_LEFT, 0);
    SendMessageW(volume_, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
    alwaysOnTop_ = make(L"BUTTON", L"Keep floating windows above other windows", BS_AUTOCHECKBOX | WS_TABSTOP, IdAlwaysOnTop);
    launchAtLogin_ = make(L"BUTTON", L"Start HypeLimits when I log in", BS_AUTOCHECKBOX | WS_TABSTOP, IdLaunchAtLogin);
    syncCliTokens_ = make(L"BUTTON", L"Keep terminal CLI tokens synced with HypeLimits", BS_AUTOCHECKBOX | WS_TABSTOP, IdSyncCliTokens);
    syncWslTokens_ = make(L"BUTTON", L"Also use WSL CLI tokens", BS_AUTOCHECKBOX | WS_TABSTOP, IdSyncWslTokens);
    wslUsersLabel_ = make(L"STATIC", L"WSL users", SS_LEFT, 0);
    wslEmpty_ = make(L"STATIC", L"No WSL users found", SS_LEFT, 0);
    previewWarning_ = make(L"BUTTON", L"Preview warning", BS_PUSHBUTTON | WS_TABSTOP, IdPreviewWarning);
    previewReset_ = make(L"BUTTON", L"Preview reset", BS_PUSHBUTTON | WS_TABSTOP, IdPreviewReset);
    thresholdLabel_ = make(L"STATIC", L"API credit low-balance threshold ($)", SS_LEFT, 0);
    threshold_ = make(L"EDIT", L"10.00", WS_BORDER | WS_TABSTOP, IdThreshold);
    creditBarFullLabel_ = make(L"STATIC", L"API credit bar full ($)", SS_LEFT, 0);
    creditBarFull_ = make(L"EDIT", L"100.00", WS_BORDER | WS_TABSTOP, IdCreditBarFull);
    googleSecretLabel_ = make(L"STATIC", L"Google OAuth client secret", SS_LEFT, 0);
    googleSecret_ = make(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | ES_PASSWORD | WS_TABSTOP, IdGoogleClientSecret);
    ShowWindow(googleSecretLabel_, SW_HIDE);
    ShowWindow(googleSecret_, SW_HIDE);
    close_ = make(L"BUTTON", L"Close", BS_DEFPUSHBUTTON | WS_TABSTOP, IdClose);
    SetWindowTextW(interval_, std::to_wstring(readDword(L"PollingMinutes", 5)).c_str());
    Button_SetCheck(sounds_, readDword(L"SoundsEnabled", 1) ? BST_CHECKED : BST_UNCHECKED);
    SendMessageW(volume_, TBM_SETPOS, TRUE, readDword(L"SoundVolume", 60));
    Button_SetCheck(alwaysOnTop_, readDword(L"AlwaysOnTop", 1) ? BST_CHECKED : BST_UNCHECKED);
    Button_SetCheck(launchAtLogin_, readDword(L"LaunchAtLogin", 0) ? BST_CHECKED : BST_UNCHECKED);
    Button_SetCheck(syncCliTokens_, readDword(L"TokenSyncEnabled", 0) ? BST_CHECKED : BST_UNCHECKED);
    Button_SetCheck(syncWslTokens_, readDword(L"WslTokenSyncEnabled", 0) ? BST_CHECKED : BST_UNCHECKED);
    discoverAndBuildWslControls(false);
}

void App::discoverAndBuildWslControls(bool forceDiscover) {
    if (forceDiscover || wslTokenSyncEnabled()) setCachedWslHomes(discoverWslHomes());
    const auto homes = cachedWslHomes();
    for (HWND hwnd : wslUserChecks_) {
        if (hwnd) DestroyWindow(hwnd);
    }
    wslUserChecks_.clear();
    for (std::size_t i = 0; i < homes->size(); ++i) {
        const auto& home = (*homes)[i];
        const std::wstring label = L"Sync " + home.user + L" on " + home.distro;
        HWND check = CreateWindowExW(0, L"BUTTON", label.c_str(),
            WS_CHILD | BS_AUTOCHECKBOX | WS_TABSTOP, 0, 0, 10, 10, optionsWindow_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(IdWslUserFirst + static_cast<int>(i))), instance_, nullptr);
        SendMessageW(check, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        SetWindowTheme(check, L"DarkMode_Explorer", nullptr);
        Button_SetCheck(check, wslHomeSyncEnabled(home) ? BST_CHECKED : BST_UNCHECKED);
        wslUserChecks_.push_back(check);
    }
    syncWslControlVisibility();
}

void App::syncWslControlVisibility() {
    const bool enabled = syncWslTokens_ && Button_GetCheck(syncWslTokens_) == BST_CHECKED;
    ShowWindow(wslUsersLabel_, enabled ? SW_SHOW : SW_HIDE);
    ShowWindow(wslEmpty_, enabled && wslUserChecks_.empty() ? SW_SHOW : SW_HIDE);
    for (HWND hwnd : wslUserChecks_) ShowWindow(hwnd, enabled ? SW_SHOW : SW_HIDE);
}

void App::syncGoogleSecretControls() {
    const bool show = selectedProvider_ < providers_.size()
        && providers_[selectedProvider_].definition.id == L"antigravity";
    ShowWindow(googleSecretLabel_, show ? SW_SHOW : SW_HIDE);
    ShowWindow(googleSecret_, show ? SW_SHOW : SW_HIDE);
    if (!show) return;
    SetWindowTextW(googleSecretLabel_, googleClientSecretConfigured()
        ? L"Google OAuth client secret (saved — optional fallback when agy is not installed; paste to replace)"
        : L"Google OAuth client secret (optional — only needed if agy is not installed)");
}

void App::persistGoogleClientSecretField() {
    if (!googleSecret_) return;
    wchar_t value[512]{};
    GetWindowTextW(googleSecret_, value, static_cast<int>(std::size(value)));
    std::wstring text = value;
    SecureZeroMemory(value, sizeof(value));
    while (!text.empty() && iswspace(text.front())) text.erase(text.begin());
    while (!text.empty() && iswspace(text.back())) text.pop_back();
    if (text.empty()) return;
    if (!CredentialStore::save(kGoogleClientSecretId, text)) {
        SecureZeroMemory(text.data(), text.size() * sizeof(wchar_t));
        MessageBoxW(optionsWindow_, L"Windows Credential Manager rejected the Google OAuth client secret.", kAppName, MB_ICONERROR);
        return;
    }
    SecureZeroMemory(text.data(), text.size() * sizeof(wchar_t));
    SetWindowTextW(googleSecret_, L"");
    syncGoogleSecretControls();
}

void App::layoutOptions(int width, int height) {
    const int margin = 16;
    const int innerLeft = margin + 12;
    const int innerWidth = std::max(120, width - innerLeft - margin);
    auto tabHeight = [&] {
        return 10 + std::max(1, TabCtrl_GetRowCount(tab_)) * 28;
    };
    int tabH = tabHeight();
    MoveWindow(tab_, margin, margin, width - margin * 2, tabH, TRUE);
    tabH = tabHeight();
    MoveWindow(tab_, margin, margin, width - margin * 2, tabH, TRUE);
    int y = margin + tabH + 12;
    int extraBottom = 0;
    if (ownStyleVisible(syncWslTokens_)) extraBottom += 28;
    if (ownStyleVisible(wslUsersLabel_)) extraBottom += 22;
    if (ownStyleVisible(wslEmpty_)) extraBottom += 22;
    extraBottom += 24 * static_cast<int>(std::count_if(wslUserChecks_.begin(), wslUserChecks_.end(), ownStyleVisible));
    if (ownStyleVisible(creditBarFull_)) extraBottom += 34;
    if (ownStyleVisible(googleSecret_)) extraBottom += 56;
    const int statusH = std::max(90, height - y - 374 - extraBottom);
    MoveWindow(status_, innerLeft, y, innerWidth, statusH, TRUE);
    y += statusH + 10;

    int x = innerLeft;
    auto placeButton = [&](HWND hwnd, int buttonWidth, int buttonHeight) {
        if (!ownStyleVisible(hwnd)) return;
        if (x > innerLeft && x + buttonWidth > width - margin) {
            x = innerLeft;
            y += buttonHeight + 8;
        }
        MoveWindow(hwnd, x, y, buttonWidth, buttonHeight, TRUE);
        x += buttonWidth + 8;
    };
    placeButton(login_, 145, 32);
    placeButton(refresh_, 185, 32);
    placeButton(disconnect_, 105, 32);
    y += 40;

    x = innerLeft;
    placeButton(addAccount_, 130, 32);
    placeButton(accounts_, 150, 32);
    y += 40;
    MoveWindow(rotateAccounts_, innerLeft, y, innerWidth, 28, TRUE);
    y += 32;
    MoveWindow(enabled_, innerLeft, y, innerWidth, 28, TRUE);
    y += 32;
    if (ownStyleVisible(googleSecret_)) {
        MoveWindow(googleSecretLabel_, innerLeft, y, innerWidth, 22, TRUE);
        y += 24;
        MoveWindow(googleSecret_, innerLeft, y, innerWidth, 26, TRUE);
        y += 34;
    }
    if (ownStyleVisible(threshold_)) {
        const int fieldWidth = 88;
        MoveWindow(thresholdLabel_, innerLeft, y, std::max(80, innerWidth - fieldWidth - 8), 26, TRUE);
        MoveWindow(threshold_, innerLeft + innerWidth - fieldWidth, y, fieldWidth, 26, TRUE);
        y += 34;
    }
    if (ownStyleVisible(creditBarFull_)) {
        const int fieldWidth = 88;
        MoveWindow(creditBarFullLabel_, innerLeft, y, std::max(80, innerWidth - fieldWidth - 8), 26, TRUE);
        MoveWindow(creditBarFull_, innerLeft + innerWidth - fieldWidth, y, fieldWidth, 26, TRUE);
        y += 34;
    }
    MoveWindow(intervalLabel_, innerLeft, y, std::max(80, innerWidth - 80), 26, TRUE);
    MoveWindow(interval_, innerLeft + innerWidth - 72, y, 72, 26, TRUE);
    y += 34;
    MoveWindow(sounds_, innerLeft, y, innerWidth, 26, TRUE);
    y += 30;
    const int previewTotal = 115 + 8 + 108;
    MoveWindow(volumeLabel_, innerLeft, y, 110, 26, TRUE);
    MoveWindow(volume_, innerLeft + 115, y - 4, std::max(80, innerWidth - 115 - previewTotal - 8), 32, TRUE);
    MoveWindow(previewWarning_, width - margin - previewTotal, y - 2, 115, 30, TRUE);
    MoveWindow(previewReset_, width - margin - 108, y - 2, 108, 30, TRUE);
    y += 36;
    MoveWindow(alwaysOnTop_, innerLeft, y, innerWidth, 26, TRUE);
    y += 28;
    MoveWindow(launchAtLogin_, innerLeft, y, innerWidth, 26, TRUE);
    y += 28;
    MoveWindow(syncCliTokens_, innerLeft, y, innerWidth, 26, TRUE);
    y += 28;
    if (ownStyleVisible(syncWslTokens_)) {
        MoveWindow(syncWslTokens_, innerLeft, y, innerWidth, 26, TRUE);
        y += 28;
    }
    if (ownStyleVisible(wslUsersLabel_)) {
        MoveWindow(wslUsersLabel_, innerLeft, y, innerWidth, 22, TRUE);
        y += 22;
    }
    for (HWND hwnd : wslUserChecks_) {
        if (!ownStyleVisible(hwnd)) continue;
        MoveWindow(hwnd, innerLeft + 12, y, std::max(80, innerWidth - 12), 22, TRUE);
        y += 24;
    }
    if (ownStyleVisible(wslEmpty_)) {
        MoveWindow(wslEmpty_, innerLeft + 12, y, innerWidth - 12, 22, TRUE);
    }
    MoveWindow(close_, width - margin - 88, height - 46, 88, 30, TRUE);
}

void App::updateOptions() {
    if (selectedProvider_ >= providers_.size()) return;
    const auto& provider = providers_[selectedProvider_];
    const bool canEdit = !refreshing_ && !signInInProgress_ && !autoReauthBusy_;
    for (HWND control : {login_, addAccount_, accounts_, disconnect_}) EnableWindow(control, canEdit);
    Button_SetCheck(rotateAccounts_, readDword((L"Provider." + provider.definition.id + L".RotateAccounts").c_str(), 0) ? BST_CHECKED : BST_UNCHECKED);
    std::wstring text = L"Selected credential: " + accountLabel(provider.definition.id, activeAccount(provider.definition.id)) + L"\r\n";
    for (const auto& metric : provider.snapshot.metrics) {
        text += metricTitle(provider.definition.id, metric.kind) + L": " + stateName(metric.state) + L"\r\n";
        if (metric.used) text += std::format(L"  Used: {:.0f} {}\r\n", *metric.used, wide(metric.unit));
        if (metric.capacity) text += std::format(L"  Capacity: {:.0f} {}\r\n", *metric.capacity, wide(metric.unit));
        if (metric.remaining) text += std::format(L"  Remaining: {}{:.2f}\r\n", wide(metric.currency), *metric.remaining);
        text += L"  Reset: " + formatTime(metric.resetAt) + L"\r\n";
        if (!metric.diagnostic.empty()) text += L"  " + wide(metric.diagnostic) + L"\r\n";
    }
    text += L"\r\n" + provider.definition.guidance + L"\r\nLast successful refresh: " + formatTime(provider.snapshot.lastSuccessfulRefresh);
    if (readDword((accountSetting(provider.definition.id) + L".SyncFailed").c_str(), 0))
        text += L"\r\nCredential sync failed. Select the account again to retry Windows/WSL sync.";
    if (!cliFormatForProvider(utf8(provider.definition.id)))
        text += L"\r\nThis provider has no supported local CLI credential file; account selection applies to HypeLimits.";
    SetWindowTextW(status_, text.c_str());
    Button_SetCheck(enabled_, provider.snapshot.enabled ? BST_CHECKED : BST_UNCHECKED);
    const std::wstring thresholdName = L"Provider." + provider.definition.id + L".ThresholdCents";
    // A poll can land mid-edit; leave the text being typed alone.
    if (GetFocus() != threshold_) {
        SetWindowTextW(threshold_, std::format(L"{}.{:02}", readDword(thresholdName.c_str(), 1000) / 100,
                                               readDword(thresholdName.c_str(), 1000) % 100).c_str());
    }
    const std::wstring barFullName = L"Provider." + provider.definition.id + L".CreditBarFullCents";
    if (GetFocus() != creditBarFull_) {
        SetWindowTextW(creditBarFull_, std::format(L"{}.{:02}", readDword(barFullName.c_str(), 10000) / 100,
                                                   readDword(barFullName.c_str(), 10000) % 100).c_str());
    }
    const bool hasCredit = std::ranges::any_of(provider.definition.capabilities,
                                               [](MetricKind kind) { return kind == MetricKind::ApiCredit; });
    ShowWindow(threshold_, hasCredit ? SW_SHOW : SW_HIDE);
    ShowWindow(thresholdLabel_, hasCredit ? SW_SHOW : SW_HIDE);
    ShowWindow(creditBarFull_, hasCredit ? SW_SHOW : SW_HIDE);
    ShowWindow(creditBarFullLabel_, hasCredit ? SW_SHOW : SW_HIDE);
    ShowWindow(disconnect_, provider.connected ? SW_SHOW : SW_HIDE);
    syncGoogleSecretControls();
    syncWslControlVisibility();
    RECT client{};
    GetClientRect(optionsWindow_, &client);
    layoutOptions(client.right, client.bottom);
}

void App::applyLowSystemPriorities() {
    SetPriorityClass(GetCurrentProcess(), IDLE_PRIORITY_CLASS);
    SetProcessPriorityBoost(GetCurrentProcess(), TRUE);

    MEMORY_PRIORITY_INFORMATION memory{};
    memory.MemoryPriority = MEMORY_PRIORITY_LOW;
    SetProcessInformation(GetCurrentProcess(), ProcessMemoryPriority, &memory, sizeof(memory));

    PROCESS_POWER_THROTTLING_STATE power{};
    power.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    power.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    power.StateMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &power, sizeof(power));

    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
}

void App::applyWorkerPriorities() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_IDLE);
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);

    THREAD_POWER_THROTTLING_STATE power{};
    power.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
    power.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
    power.StateMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
    SetThreadInformation(GetCurrentThread(), ThreadPowerThrottling, &power, sizeof(power));
}

double App::monitorScale() const {
    RECT client{};
    GetClientRect(floatingWindow_, &client);
    return static_cast<double>(std::max(1, static_cast<int>(client.right))) / static_cast<double>(std::max(1, logicalWidth_));
}

POINT App::toLogical(POINT client) const {
    const double scale = monitorScale();
    return {static_cast<int>(std::lround(client.x / scale)), static_cast<int>(std::lround(client.y / scale))};
}

void App::destroyMonitorBitmap() {
    if (monitorBitmap_) {
        DeleteObject(monitorBitmap_);
        monitorBitmap_ = nullptr;
        monitorBits_ = nullptr;
        monitorBmpW_ = 0;
        monitorBmpH_ = 0;
    }
}

void App::layoutMonitor() {
    hits_.clear();
    monitorHeadings_.clear();
    monitorBlocks_.clear();
    HDC dc = GetDC(floatingWindow_);
    if (!dc) {
        logicalWidth_ = naturalWidth_ = kMonitorLogicalMinWidth;
        logicalHeight_ = 48;
        return;
    }
    const auto oldFont = SelectObject(dc, font_);
    const auto textWidth = [&](const std::wstring& text) {
        SIZE size{};
        GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &size);
        return static_cast<int>(size.cx);
    };

    // The text decides the preferred width; the window's own width, at its DPI, decides the drawn width.
    struct Group {
        std::size_t provider;
        std::wstring label;
        std::vector<MonitorAccount> accounts;
        int countWidth;
    };
    std::vector<Group> groups;
    int maxText = 0;
    for (std::size_t providerIndex = 0; providerIndex < providers_.size(); ++providerIndex) {
        const auto& provider = providers_[providerIndex];
        std::vector<MonitorAccount> shown;
        for (auto& account : monitorRowsFor(provider)) {
            if (monitorIncludesProvider(account.snapshot)) shown.push_back(std::move(account));
        }
        if (shown.empty()) continue;
        Group group{providerIndex, monitorHeadingLabel(provider, shown), std::move(shown), 0};
        maxText = std::max(maxText, textWidth(group.label));
        for (const auto& account : group.accounts) {
            if (const int agents = runningAgentsFor(provider, account.slot); agents > 0) {
                group.countWidth = std::max(group.countWidth, textWidth(runningAgentsLabel(agents)));
            }
        }
        groups.push_back(std::move(group));
    }
    constexpr wchar_t kEmpty[] = L"Configure an account in Options";
    if (groups.empty()) maxText = std::max(maxText, textWidth(kEmpty));
    naturalWidth_ = std::max(kMonitorLogicalMinWidth, maxText + 20);
    RECT client{};
    GetClientRect(floatingWindow_, &client);
    const double scale = hypesuite::windowScale(floatingWindow_);
    logicalWidth_ = client.right > 0 ? std::max(kMonitorMinWindowWidth, hypesuite::roundAway(client.right / scale)) : naturalWidth_;

    int y = 8;
    if (groups.empty()) {
        RECT wrap{10, 12, logicalWidth_ - 10, 12};
        DrawTextW(dc, kEmpty, -1, &wrap, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
        logicalHeight_ = std::max(48, static_cast<int>(wrap.bottom) + 12);
    } else {
        for (auto& group : groups) {
            const auto& provider = providers_[group.provider];
            const int headingTop = y;
            monitorHeadings_.push_back({group.provider, headingTop, std::move(group.label)});
            y += 25;
            std::optional<MetricHit> headingHit;
            for (auto& account : group.accounts) {
                MonitorBlock block{group.provider, account, y - 6, 0, y, group.countWidth};
                const auto& snapshot = block.account.snapshot;
                std::optional<std::size_t> firstMetric;
                bool drewBar = false;
                for (std::size_t metricIndex = 0; metricIndex < snapshot.metrics.size(); ++metricIndex) {
                    const auto& metric = snapshot.metrics[metricIndex];
                    if (!metric.visibleOnMonitor() || !metric.remainingFraction()) continue;
                    if (!firstMetric) firstMetric = metricIndex;
                    hits_.push_back({RECT{8, y - 6, logicalWidth_ - 8, y + 8}, group.provider, metricIndex, account.slot});
                    y += kMonitorBarPitch;
                    drewBar = true;
                }
                if (providerAuthenticationFailed(snapshot) && !drewBar) {
                    for (std::size_t metricIndex = 0; metricIndex < snapshot.metrics.size(); ++metricIndex) {
                        if (!snapshot.metrics[metricIndex].visibleOnMonitor()) continue;
                        firstMetric = metricIndex;
                        hits_.push_back({RECT{8, y - 6, logicalWidth_ - 8, y + 12}, group.provider, metricIndex, account.slot});
                        y += 18;
                        break;
                    }
                }
                block.bottom = y - 5;
                if (firstMetric) {
                    hits_.push_back({RECT{0, block.top, logicalWidth_, block.bottom}, group.provider, *firstMetric, account.slot});
                    // The heading stands for the selected account, else the first one shown.
                    if (!headingHit || account.slot == activeAccount(provider.definition.id)) {
                        headingHit = MetricHit{RECT{0, headingTop, logicalWidth_, headingTop + 19}, group.provider, *firstMetric, account.slot};
                    }
                }
                monitorBlocks_.push_back(std::move(block));
                // A gap between accounts, so each account's bars read as one row.
                y += 5;
            }
            if (headingHit) hits_.push_back(*headingHit);
            y += 2;
        }
        logicalHeight_ = std::max(48, y + 1);
    }
    SelectObject(dc, oldFont);
    ReleaseDC(floatingWindow_, dc);
}

void App::syncFloatingWindowSize() {
    layoutMonitor();
    RECT window{};
    GetWindowRect(floatingWindow_, &window);
    RECT client{};
    GetClientRect(floatingWindow_, &client);
    int width = client.right - client.left;
    if (width <= 0) width = window.right - window.left;
    const double scale = hypesuite::windowScale(floatingWindow_);
    width = std::max(width, hypesuite::roundAway(kMonitorMinWindowWidth * scale));
    // The height follows the content at the window's DPI; the width is the user's (or Auto tile's) and only stretches the bars.
    const int height = std::max(1, static_cast<int>(std::lround(
        static_cast<double>(logicalHeight_) * static_cast<double>(width) / static_cast<double>(std::max(1, logicalWidth_)))));
    if (window.right - window.left != width || window.bottom - window.top != height) {
        SetWindowPos(floatingWindow_, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    hypesuite::setProperties(floatingWindow_, hypesuite::WindowRole{hypesuite::kAppHypeLimits, hypesuite::kAppHypeLimits * 100,
        hypesuite::Kind::Content, kMonitorMinWindowWidth, logicalHeight_, naturalWidth_, logicalHeight_});
}

void App::renderMonitorBitmap() {
    layoutMonitor();
    destroyMonitorBitmap();

    RECT client{};
    GetClientRect(floatingWindow_, &client);
    const int renderScale = std::max(2, (std::max(1, static_cast<int>(client.right)) + logicalWidth_ - 1) / logicalWidth_);
    const int bmpW = logicalWidth_ * renderScale;
    const int bmpH = logicalHeight_ * renderScale;

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = bmpW;
    info.bmiHeader.biHeight = -bmpH;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    HDC windowDc = GetDC(floatingWindow_);
    monitorBitmap_ = CreateDIBSection(windowDc, &info, DIB_RGB_COLORS, &monitorBits_, nullptr, 0);
    HDC mem = CreateCompatibleDC(windowDc);
    const auto oldBmp = SelectObject(mem, monitorBitmap_);
    HFONT drawFont = CreateFontW(-kMonitorFontPx * renderScale, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    const auto oldFont = SelectObject(mem, drawFont);
    HFONT smallFont = CreateFontW(-kMonitorSmallFontPx * renderScale, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

    RECT full{0, 0, bmpW, bmpH};
    HBRUSH background = CreateSolidBrush(kMonitorBackground);
    FillRect(mem, &full, background);
    DeleteObject(background);
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, RGB(232, 233, 236));

    const int s = renderScale;
    auto scaled = [s](RECT rect) {
        return RECT{rect.left * s, rect.top * s, rect.right * s, rect.bottom * s};
    };

    const bool any = !monitorBlocks_.empty();
    const ULONGLONG nowTick = GetTickCount64();
    const auto now = std::chrono::system_clock::now();
    const auto today = localCivilDay(now);
    const auto midnight = timePointOnLocalDay(today, 0, 0);
    const auto nextMidnight = timePointOnLocalDay(shiftCivilDay(today, 1), 0, 0);
    std::optional<TimePoint> nextMarkerUpdate;
    const auto scheduleMarkerUpdate = [&](TimePoint changeAt) {
        if (!nextMarkerUpdate || changeAt < *nextMarkerUpdate) nextMarkerUpdate = changeAt;
    };
    bool fading = false;
    const auto accountActivity = [&](const MonitorAccount& account) {
        double activity = 0.0;
        for (const auto& metric : account.snapshot.metrics) {
            if (metric.visibleOnMonitor()) activity = std::max(activity, usageActivityBrightness(metric.lastDrawdownAt, now));
        }
        return activity;
    };
    const auto flashState = [&](std::size_t providerIndex, DWORD slot) {
        const bool providerFlashing = providerIndex < rowFlashUntil_.size() && rowFlashUntil_[providerIndex] > nowTick;
        const bool alarm = providerFlashing && providerIndex < rowFlashAlarm_.size() && rowFlashAlarm_[providerIndex];
        // A low-balance alarm tints only the selected account. A reset still tints every account of that provider.
        const bool flashing = providerFlashing && (!alarm || slot == activeAccount(providers_[providerIndex].definition.id));
        return std::pair{flashing, alarm};
    };

    for (const auto& heading : monitorHeadings_) {
        const auto& provider = providers_[heading.provider];
        const DWORD selectedSlot = activeAccount(provider.definition.id);
        double activity = 0.0;
        bool idle = true;
        for (const auto& block : monitorBlocks_) {
            if (block.provider != heading.provider) continue;
            const double blockActivity = accountActivity(block.account);
            activity = std::max(activity, blockActivity);
            idle = idle && block.account.slot != selectedSlot && blockActivity <= 0.0;
        }
        COLORREF color = lerpColor(RGB(148, 152, 160), RGB(248, 250, 252), activity);
        if (idle) color = lerpColor(color, kMonitorBackground, kIdleAccountDim);
        SetTextColor(mem, color);
        RECT nameRect = scaled({10, heading.top, logicalWidth_ - 10, heading.top + 20});
        DrawTextW(mem, heading.label.c_str(), -1, &nameRect, DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }

    for (const auto& block : monitorBlocks_) {
        const auto& provider = providers_[block.provider];
        const auto& account = block.account;
        const auto [flashing, alarmFlash] = flashState(block.provider, account.slot);
        const bool authFailed = !flashing && providerAuthenticationFailed(account.snapshot);
        const double activity = accountActivity(account);
        fading = fading || activity > 0.0;
        const bool idle = !flashing && !authFailed && account.slot != activeAccount(provider.definition.id) && activity <= 0.0;
        auto shade = [idle](COLORREF color) { return idle ? lerpColor(color, kMonitorBackground, kIdleAccountDim) : color; };
        const bool hovered = monitorHover_ && monitorHover_->first == block.provider && monitorHover_->second == account.slot;
        RECT row = scaled({0, block.top, logicalWidth_, block.bottom});
        if (flashing || authFailed || hovered) {
            const COLORREF tintColor = flashing ? (alarmFlash ? kAlarmRowBackground : kResetRowBackground)
                : authFailed ? kAuthRowBackground
                             : hypesuite::colorRef(hypesuite::blend(hypesuite::color::background, 0xffffff, 0.07));
            HBRUSH tint = CreateSolidBrush(tintColor);
            FillRect(mem, &row, tint);
            DeleteObject(tint);
        }
        if (flashing) SetTextColor(mem, alarmFlash ? kAlarmRowText : kResetRowText);
        else if (authFailed) SetTextColor(mem, kAuthRowText);
        else SetTextColor(mem, shade(lerpColor(RGB(148, 152, 160), RGB(248, 250, 252), activity)));
        const int countColumn = block.countWidth > 0 ? block.countWidth + 6 : 0;
        SelectObject(mem, smallFont);
        if (const int agents = runningAgentsFor(provider, account.slot); agents > 0) {
            const auto previous = GetTextColor(mem);
            if (!flashing && !authFailed) SetTextColor(mem, shade(kAgentCountText));
            const auto count = runningAgentsLabel(agents);
            RECT countRect = scaled({logicalWidth_ - 10 - block.countWidth, block.firstBar - 5, logicalWidth_ - 10, block.firstBar + 11});
            DrawTextW(mem, count.c_str(), -1, &countRect, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);
            SetTextColor(mem, previous);
        }
        int y = block.firstBar;
        bool drewBar = false;
        for (const auto& metric : account.snapshot.metrics) {
            if (!metric.visibleOnMonitor() || !metric.remainingFraction()) continue;
            drewBar = true;
            const wchar_t* label = monitorBarLabel(provider.definition.id, metric.kind);
            const bool wideLabel = provider.definition.id == L"mistral";
            RECT labelRect = scaled({12, y - 5, wideLabel ? 58 : 28, y + 11});
            DrawTextW(mem, label, -1, &labelRect, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_NOCLIP);
            RECT bar = scaled({wideLabel ? 62 : 30, y, std::max(wideLabel ? 72 : 40, logicalWidth_ - 12 - countColumn), y + 6});
            HBRUSH track = CreateSolidBrush(flashing ? (alarmFlash ? kAlarmRowTrack : kResetRowTrack) : (authFailed ? kAuthRowTrack : shade(lerpColor(RGB(46, 48, 56), RGB(78, 82, 94), activity))));
            FillRect(mem, &bar, track);
            DeleteObject(track);
            if (const auto fraction = metric.remainingFraction()) {
                RECT fill = bar;
                fill.right = fill.left + barFillWidth(fill.right - fill.left, *fraction, 2 * s);
                HBRUSH color = CreateSolidBrush(flashing ? (alarmFlash ? kAlarmRowFill : kResetRowFill)
                    : (authFailed ? kAuthRowText : shade(remainingColor(*fraction, activity))));
                FillRect(mem, &fill, color);
                DeleteObject(color);
            }
            const auto drawMarker = [&](double fraction, LONG top, LONG bottom, COLORREF color) {
                const LONG x = std::clamp(bar.left + static_cast<LONG>(std::lround((bar.right - bar.left) * fraction)),
                                          bar.left + s, bar.right - s);
                RECT outline{x - s, top - s / 2, x + s, bottom + s / 2};
                FillRect(mem, &outline, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
                RECT tick{x - s / 2, top, x - s / 2 + s, bottom};
                HBRUSH markerBrush = CreateSolidBrush(shade(color));
                FillRect(mem, &tick, markerBrush);
                DeleteObject(markerBrush);
            };
            const auto marker = metric.allowanceHistory.marker(now);
            if (marker.fraction) {
                drawMarker(*marker.fraction, bar.top - s / 2, bar.bottom + s / 2, RGB(248, 250, 252));
            }
            if (marker.nextUpdate) scheduleMarkerUpdate(*marker.nextUpdate);
            if (const auto dayMarker = metric.allowanceHistory.startOfDayMarker(midnight, now)) {
                // Keep the white tick visible below the blue tick when their positions coincide.
                drawMarker(dayMarker->fraction, bar.top - 2 * s, bar.top + 2 * s, kDayMarker);
                scheduleMarkerUpdate(nextMidnight);
            }
            y += kMonitorBarPitch;
        }
        if (authFailed && !drewBar) {
            RECT loginRect = scaled({12, y - 5, logicalWidth_ - 10, y + 11});
            DrawTextW(mem, L"Login required", -1, &loginRect, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_NOCLIP);
        }
        SelectObject(mem, drawFont);
    }
    if (!any) {
        RECT empty = scaled({10, 12, logicalWidth_ - 10, logicalHeight_ - 8});
        DrawTextW(mem, L"Configure an account in Options", -1, &empty, DT_WORDBREAK | DT_NOPREFIX | DT_NOCLIP);
    }
    if (nextMarkerUpdate || fading) {
        auto delay = fading ? std::chrono::milliseconds{kActivityTimerMs} : std::chrono::milliseconds{USER_TIMER_MAXIMUM};
        if (nextMarkerUpdate) {
            delay = std::min(delay, std::chrono::ceil<std::chrono::milliseconds>(*nextMarkerUpdate - std::chrono::system_clock::now()));
        }
        SetTimer(floatingWindow_, kActivityTimer, static_cast<UINT>(std::max(delay.count(), std::int64_t{USER_TIMER_MINIMUM})), nullptr);
    } else {
        KillTimer(floatingWindow_, kActivityTimer);
    }

    SelectObject(mem, oldFont);
    DeleteObject(drawFont);
    DeleteObject(smallFont);
    SelectObject(mem, oldBmp);
    DeleteDC(mem);
    ReleaseDC(floatingWindow_, windowDc);
    monitorBmpW_ = bmpW;
    monitorBmpH_ = bmpH;
}

void App::paintFloating() {
    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(floatingWindow_, &paint);
    RECT client{};
    GetClientRect(floatingWindow_, &client);
    if (!monitorBitmap_) renderMonitorBitmap();
    if (monitorBitmap_ && client.right > 0 && client.bottom > 0) {
        HDC mem = CreateCompatibleDC(dc);
        const auto oldBmp = SelectObject(mem, monitorBitmap_);
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        StretchBlt(dc, 0, 0, client.right, client.bottom, mem, 0, 0, monitorBmpW_, monitorBmpH_, SRCCOPY);
        SelectObject(mem, oldBmp);
        DeleteDC(mem);
    }
    hypesuite::drawBorder(dc, client, hypesuite::windowScale(floatingWindow_));
    EndPaint(floatingWindow_, &paint);
}

void App::activateTooltip(POINT clientPoint) {
    const auto* found = hitAt(clientPoint);
    if (!found) {
        SendMessageW(tooltip_, TTM_TRACKACTIVATE, FALSE, 0);
        return;
    }
    const auto& hitSnapshot = hitSnapshotFor(*found);
    activeTooltip_ = tooltipText(providers_[found->provider], hitSnapshot, hitSnapshot.metrics[std::min(found->metric, hitSnapshot.metrics.size() - 1)], found->slot);
    TOOLINFOW info{sizeof(info)};
    info.hwnd = floatingWindow_;
    info.uId = 1;
    info.lpszText = activeTooltip_.data();
    SendMessageW(tooltip_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&info));
    POINT screen = clientPoint;
    ClientToScreen(floatingWindow_, &screen);
    SendMessageW(tooltip_, TTM_TRACKPOSITION, 0, MAKELPARAM(screen.x + 14, screen.y + 18));
    SendMessageW(tooltip_, TTM_TRACKACTIVATE, TRUE, reinterpret_cast<LPARAM>(&info));
}

struct RefreshResult {
    std::size_t index{};
    DWORD slot{};
    bool active{false};
    std::wstring credentialId;
    AuthMaterial auth;
    DWORD thresholdCents{};
    DWORD barFullCents{};
    ProviderSnapshot snapshot;
    bool importedDaily{false};
    std::vector<DailyTokens> importedDays;
    CivilDay importedFrom{};
    bool usageRateLimited{false};
};

struct UsageRateLimitNotice {
    std::size_t index;
    DWORD slot;
    TimePoint until;
    unsigned int streak;
};

struct SessionScanResult {
    bool scanned{false};
    std::vector<LocalSessionImport> imports;
    std::vector<OrganizationAccountLink> claudeLinks;
    std::vector<SavedAccountSlot> claudeSlots;
    std::vector<DuplicateSessionTokens> duplicates;
};

std::filesystem::path sessionLogCacheFile() {
    PWSTR local{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)) || !local) return {};
    const std::filesystem::path path = std::filesystem::path(local) / "HypeLimits" / "session-log-tokens.txt";
    CoTaskMemFree(local);
    return path;
}

// The Windows profile, and each WSL home included by the WSL CLI sync checkboxes.
std::vector<std::filesystem::path> sessionLogHomes() {
    std::vector<std::filesystem::path> homes;
    const auto profile = userProfile();
    if (!profile.empty()) homes.emplace_back(profile);
    if (wslTokenSyncEnabled()) {
        const auto wslHomes = cachedWslHomes();
        for (const auto& home : *wslHomes) {
            if (wslHomeSyncEnabled(home) && !home.home.empty()) homes.emplace_back(home.home);
        }
    }
    return homes;
}

using NtQueryInformationProcessFunction = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);

NtQueryInformationProcessFunction ntQueryInformationProcess() {
    static const auto function = reinterpret_cast<NtQueryInformationProcessFunction>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess")));
    return function;
}

struct ProcessUnicodeString {
    USHORT length;
    USHORT maximumLength;
    PWSTR buffer;
};

std::optional<std::wstring> processCommandLine(HANDLE process) {
    const auto query = ntQueryInformationProcess();
    if (!query) return std::nullopt;
    constexpr ULONG kProcessCommandLineInformation = 60;
    std::vector<std::byte> buffer(4096);
    ULONG needed = 0;
    LONG status = query(process, kProcessCommandLineInformation, buffer.data(), static_cast<ULONG>(buffer.size()), &needed);
    if (status < 0 && needed > buffer.size() && needed <= 1024 * 1024) {
        buffer.resize(needed);
        status = query(process, kProcessCommandLineInformation, buffer.data(), static_cast<ULONG>(buffer.size()), &needed);
    }
    if (status < 0) return std::nullopt;
    const auto* text = reinterpret_cast<const ProcessUnicodeString*>(buffer.data());
    if (!text->buffer || text->length == 0) return std::wstring{};
    return std::wstring(text->buffer, text->length / sizeof(wchar_t));
}

// One variable from another 64-bit process's environment block, read through its process parameters.
std::wstring processEnvironmentValue(HANDLE process, std::wstring_view name) {
#if defined(_M_X64) || defined(_M_ARM64)
    const auto query = ntQueryInformationProcess();
    BOOL wow64 = FALSE;
    if (!query || !IsWow64Process(process, &wow64) || wow64) return {};
    struct {
        PVOID reserved1;
        PVOID pebBaseAddress;
        PVOID reserved2[2];
        ULONG_PTR uniqueProcessId;
        PVOID reserved3;
    } basic{};
    if (query(process, 0, &basic, sizeof(basic), nullptr) < 0 || !basic.pebBaseAddress) return {};
    const auto read = [&](const void* at, void* into, SIZE_T size) {
        SIZE_T got = 0;
        return ReadProcessMemory(process, at, into, size, &got) && got == size;
    };
    // PEB.ProcessParameters, then RTL_USER_PROCESS_PARAMETERS.Environment and .EnvironmentSize, on 64-bit Windows.
    PVOID parameters{};
    PVOID environment{};
    SIZE_T size = 0;
    if (!read(static_cast<const std::byte*>(basic.pebBaseAddress) + 0x20, &parameters, sizeof(parameters)) || !parameters ||
        !read(static_cast<const std::byte*>(parameters) + 0x80, &environment, sizeof(environment)) || !environment ||
        !read(static_cast<const std::byte*>(parameters) + 0x3F0, &size, sizeof(size))) {
        return {};
    }
    size = std::min<SIZE_T>(size, 256 * 1024) / sizeof(wchar_t) * sizeof(wchar_t);
    std::wstring block(size / sizeof(wchar_t), L'\0');
    if (size == 0 || !read(environment, block.data(), size)) return {};
    for (std::wstring_view rest{block}; !rest.empty();) {
        const auto end = rest.find(L'\0');
        const auto variable = rest.substr(0, end);
        if (variable.empty()) break;
        if (variable.size() > name.size() && variable[name.size()] == L'=' &&
            CompareStringOrdinal(variable.data(), static_cast<int>(name.size()), name.data(), static_cast<int>(name.size()), TRUE) == CSTR_EQUAL) {
            return std::wstring(variable.substr(name.size() + 1));
        }
        if (end == std::wstring_view::npos) break;
        rest.remove_prefix(end + 1);
    }
#else
    (void)process;
    (void)name;
#endif
    return {};
}

// Claude Code and Codex processes in this logon session. One this app may not open, such as one Codex runs as its
// sandbox user, is listed as unreadable when its program is an agent CLI, since its transcripts cannot be read either.
std::vector<AgentProcess> listWindowsAgentProcesses() {
    std::vector<AgentProcess> processes;
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) return processes;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return processes;
    PROCESSENTRY32W entry{sizeof(entry)};
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
        const std::wstring_view exe{entry.szExeFile};
        const auto is = [&](std::wstring_view name) {
            return CompareStringOrdinal(exe.data(), static_cast<int>(exe.size()), name.data(), static_cast<int>(name.size()), TRUE) == CSTR_EQUAL;
        };
        const bool cli = is(L"claude.exe") || is(L"codex.exe");
        if (!cli && !is(L"node.exe") && !is(L"bun.exe") && !is(L"deno.exe")) continue;
        DWORD processSession = 0;
        if (!ProcessIdToSessionId(entry.th32ProcessID, &processSession) || processSession != session) continue;
        AgentProcess process{"windows", entry.th32ProcessID, entry.th32ParentProcessID, 0, {}, {}, false};
        HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, entry.th32ProcessID);
        const bool memory = handle != nullptr;
        if (!handle) handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
        const auto commandLine = handle ? processCommandLine(handle) : std::nullopt;
        if (!commandLine) {
            if (handle) CloseHandle(handle);
            if (!cli) continue;
            process.args.push_back(utf8(exe));
            process.unreadable = true;
            processes.push_back(std::move(process));
            continue;
        }
        FILETIME created{}, exited{}, kernel{}, user{};
        if (GetProcessTimes(handle, &created, &exited, &kernel, &user)) {
            process.start = (static_cast<std::uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
        }
        int count = 0;
        if (LPWSTR* argv = commandLine->empty() ? nullptr : CommandLineToArgvW(commandLine->c_str(), &count)) {
            for (int i = 0; i < count; ++i) process.args.push_back(utf8(argv[i]));
            LocalFree(argv);
        }
        const auto provider = agentProcessProvider(process.args);
        if (provider.empty()) {
            CloseHandle(handle);
            continue;
        }
        if (memory) {
            const auto dir = processEnvironmentValue(handle, provider == "anthropic" ? L"CLAUDE_CONFIG_DIR" : L"CODEX_HOME");
            if (!dir.empty() && std::filesystem::path(dir).is_absolute()) process.configDir = dir;
        }
        CloseHandle(handle);
        processes.push_back(std::move(process));
    }
    CloseHandle(snapshot);
    return processes;
}

// Each WSL distro with a home included in CLI sync, with the Linux HOME of each included home.
std::vector<LinuxProcessSource> wslProcessSources() {
    std::vector<LinuxProcessSource> sources;
    if (!wslTokenSyncEnabled()) return sources;
    const auto homes = cachedWslHomes();
    for (const auto& home : *homes) {
        if (!wslHomeSyncEnabled(home) || home.home.empty()) continue;
        const auto at = home.home.find(home.distro);
        if (at == std::wstring::npos) continue;
        auto name = utf8(home.distro);
        auto source = std::ranges::find(sources, name, &LinuxProcessSource::name);
        if (source == sources.end()) {
            sources.push_back(LinuxProcessSource{name, std::filesystem::path(home.home.substr(0, at + home.distro.size()) + L"\\"), {}});
            source = std::prev(sources.end());
        }
        source->homes.push_back("/home/" + utf8(home.user));
    }
    return sources;
}

struct AgentScanResult {
    bool scanned{false};
    TimePoint at{};
    std::vector<RunningAgentCount> counts;
};

void App::startAgentScan(bool full) {
    if (agentScanRunning_.exchange(true)) {
        if (full) agentFullScanQueued_ = true;
        return;
    }
    full = agentFullScanQueued_.exchange(false) || full;
    agentScanThread_ = std::jthread([this, homes = sessionLogHomes(), sources = wslProcessSources(), full] {
        applyWorkerPriorities();
        const auto now = std::chrono::system_clock::now();
        auto processes = listWindowsAgentProcesses();
        for (const auto& source : sources) {
            auto listed = listLinuxAgentProcesses(linuxProcessCaches_[source.name], source);
            processes.insert(processes.end(), std::make_move_iterator(listed.begin()), std::make_move_iterator(listed.end()));
        }
        std::erase_if(linuxProcessCaches_, [&](const auto& cache) {
            return std::ranges::find(sources, cache.first, &LinuxProcessSource::name) == sources.end();
        });
        recordAgentProcesses(agentScanState_, processes, now);
        auto* result = new AgentScanResult;
        result->scanned = scanAgentFiles(agentScanState_, homes, now, full);
        result->at = now;
        if (result->scanned) result->counts = runningAgentCounts(agentScanState_, now);
        if (!PostMessageW(trayWindow_, kAgentScanMessage, 0, reinterpret_cast<LPARAM>(result))) delete result;
        agentScanRunning_ = false;
    });
}

// Claude agents go on the saved login for their organization. Every other running agent, and a Claude agent whose
// organization matches no saved login, is on the selected account, because the CLIs run on the selected login.
int App::runningAgentsFor(const Provider& provider, DWORD slot) const {
    const auto id = utf8(provider.definition.id);
    const bool selected = slot == activeAccount(provider.definition.id);
    std::vector<std::string> organizations;
    for (const auto& count : runningAgents_) {
        if (count.providerId == id && count.accountId != kLocalSessionAccount) organizations.push_back(count.accountId);
    }
    const auto matches = id == "anthropic" ? matchOrganizationsToSlots(claudeLinks_, claudeSlots_, organizations)
                                           : std::vector<OrganizationSlotMatch>{};
    int total = 0;
    for (const auto& count : runningAgents_) {
        if (count.providerId != id) continue;
        const auto match = std::ranges::find(matches, count.accountId, &OrganizationSlotMatch::organizationId);
        const bool mine = match != matches.end() ? match->slotId == std::to_string(slot) : selected;
        if (mine) total += count.count;
    }
    return total;
}

void App::startSessionLogScan() {
    if (sessionScanRunning_.exchange(true)) return;
    auto homes = sessionLogHomes();
    std::vector<SavedAccountSlot> claudeSlots;
    std::vector<OrganizationAccountLink> savedLinks;
    for (const DWORD slot : listAccountSlots(L"anthropic")) {
        SavedAccountSlot saved;
        saved.slotId = std::to_string(slot);
        saved.accountUuid = utf8(readString(slotIdentitySetting(L"anthropic", slot).c_str()));
        auto organization = utf8(readString(slotOrganizationSetting(L"anthropic", slot).c_str()));
        if (!saved.accountUuid.empty() && !organization.empty()) savedLinks.push_back({saved.accountUuid, std::move(organization)});
        claudeSlots.push_back(std::move(saved));
    }
    sessionScanThread_ = std::jthread([this, homes = std::move(homes), claudeSlots = std::move(claudeSlots),
                                       savedLinks = std::move(savedLinks)] {
        applyWorkerPriorities();
        if (!sessionLogCacheLoaded_) {
            const auto file = sessionLogCacheFile();
            if (!file.empty()) sessionLogCache_ = loadSessionLogCache(file);
            sessionLogCacheLoaded_ = true;
        }
        // The request ledger is large and only matters during a scan, so it stays on disk in between. Without a
        // usable ledger every log still on disk is read again to rebuild it.
        auto requestsFile = sessionLogCacheFile();
        if (!requestsFile.empty()) requestsFile.replace_filename(L"session-log-requests.bin");
        // An empty ledger beside Claude totals it should describe is as unusable as a missing one.
        const bool usableRequests = !requestsFile.empty() && loadSessionRequests(sessionLogCache_, requestsFile)
            && (!sessionLogCache_.requests.empty() || std::ranges::none_of(sessionLogCache_.entries, [](const SessionLogCacheEntry& entry) {
                    return entry.providerId == "anthropic" && entry.requestsRecorded && !entry.days.empty();
                }));
        if (!usableRequests) {
            for (auto& entry : sessionLogCache_.entries) entry.requestsRecorded = false;
        }
        bool anyHome = false;
        bool changed = false;
        std::vector<OrganizationAccountLink> claudeLinks = savedLinks;
        for (const auto& home : homes) {
            const auto status = refreshSessionLogCache(sessionLogCache_, home);
            if (status == SessionLogScan::Unavailable) continue;
            anyHome = true;
            if (status == SessionLogScan::Updated) changed = true;
            for (auto& link : claudeOrganizationLinks(home)) claudeLinks.push_back(std::move(link));
        }
        auto* result = new SessionScanResult;
        result->scanned = anyHome;
        if (anyHome) {
            if (changed) {
                const auto file = sessionLogCacheFile();
                if (!file.empty()) storeSessionLogCache(sessionLogCache_, file);
                if (!requestsFile.empty()) storeSessionRequests(sessionLogCache_, requestsFile);
            }
            result->imports = sessionLogImports(sessionLogCache_);
            result->duplicates = std::move(sessionLogCache_.duplicates);
            result->claudeLinks = std::move(claudeLinks);
            result->claudeSlots = claudeSlots;
        }
        sessionLogCache_.requests = {};
        if (!PostMessageW(trayWindow_, kSessionLogMessage, 0, reinterpret_cast<LPARAM>(result))) delete result;
        sessionScanRunning_ = false;
    });
}

// Returns false when no refresh is or will be in flight, so the caller must keep the poll timer armed itself.
bool App::refresh(bool queueIfBusy, bool scheduled) {
    startSessionLogScan();
    startAgentScan(true);
    if (signInInProgress_) return false;
    if (refreshing_.exchange(true)) {
        // A reconnect during an in-flight refresh would otherwise keep the old rejected-credential result on screen.
        if (queueIfBusy) refreshQueued_ = true;
        return true;
    }
    const ULONGLONG nowTick = GetTickCount64();
    // A CLI sign-in or refresh is worth acting on now, even for a provider that is backing off.
    for (auto& provider : providers_) {
        const auto& id = provider.definition.id;
        if (!provider.snapshot.enabled || !backgroundSyncAllowed(id)) continue;
        auto logins = cliLoginsFingerprint(id);
        if (provider.cliLoginsSeen && *provider.cliLoginsSeen != logins) {
            provider.nextPollTick = 0;
            provider.failureStreak = 0;
        }
        provider.cliLoginsSeen = std::move(logins);
    }
    // A scheduled poll skips providers that are still backing off; every other trigger refreshes everything.
    for (auto& provider : providers_) provider.polling = provider.snapshot.enabled && (!scheduled || provider.nextPollTick <= nowTick);
    if (scheduled && std::ranges::none_of(providers_, &Provider::polling)) {
        refreshing_ = false;
        return false;
    }
    lastRefreshTick_ = nowTick;
    const auto nowTime = std::chrono::system_clock::now();
    // Refresh now (the only caller that queues) reads every account; other triggers leave idle accounts alone.
    const bool manual = queueIfBusy;
    const auto pollInterval = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::milliseconds{pollIntervalMs()});

    std::vector<RefreshResult> requests;
    for (std::size_t index = 0; index < providers_.size(); ++index) {
        auto& provider = providers_[index];
        if (!provider.polling) continue;
        if (provider.monitorAccounts.empty()) seedMonitorAccounts(provider);
        const DWORD active = activeAccount(provider.definition.id);
        const std::wstring prefix = L"Provider." + provider.definition.id;
        const DWORD threshold = readDword((prefix + L".ThresholdCents").c_str(), 1000);
        const DWORD barFull = readDword((prefix + L".CreditBarFullCents").c_str(), 10000);
        for (auto& account : provider.monitorAccounts) {
            const bool isActive = account.slot == active;
            // An account the provider rate limited keeps its last values until the Retry-After time passes. One that
            // is recovering from 429s, or idle, keeps them until its next read is due.
            const bool rateLimited = providerRateLimited(account.snapshot, nowTime);
            const bool due = accountUsageReadDue(account.snapshot, isActive, manual, account.lastUsageRead, nowTime, pollInterval);
            // The selected account's credential and CLI files are still looked after while its usage read waits.
            bool usageLimited = rateLimited || !due;
            if (usageLimited) {
                const char* reason = rateLimited ? "429 cooldown"
                    : account.lastUsageRead && nowTime - *account.lastUsageRead < rateLimitRecoverySpacing(account.snapshot.rateLimitStreak)
                        ? "429 recovery spacing" : "idle";
                appendPollLog(std::format("hold {} account {}: {}", utf8(provider.definition.id), account.slot, reason));
            }
            if (usageLimited && !isActive) continue;
            const std::string storedLogin = usageLimited ? storedTokenChain(provider.definition.id).current : std::string{};
            AuthMaterial auth = isActive ? loadAuth(provider.definition.id) : loadStoredAuth(accountKey(provider.definition.id, account.slot));
            // loadAuth adopted a newer CLI login, which gets one usage read of its own.
            if (usageLimited && !storedLogin.empty() && !auth.refreshToken.empty()
                && tokenFingerprint(auth.refreshToken) != storedLogin) {
                usageLimited = false;
                account.snapshot.rateLimitedUntil.reset();
                account.snapshot.rateLimitStreak = 0;
            }
            if (auth.token.empty()) {
                for (auto& metric : account.snapshot.metrics) {
                    if (metricFetchable(provider.definition.id, metric.kind)) {
                        markAuthenticationFailed(metric, "The saved credential was rejected. Connect again from Options.");
                    }
                }
                if (isActive) provider.snapshot = account.snapshot;
                continue;
            }
            if (!usageLimited) {
                for (auto& metric : account.snapshot.metrics) {
                    if (metricFetchable(provider.definition.id, metric.kind)) metric.state = MetricState::Refreshing;
                }
                account.lastUsageRead = nowTime;
            }
            if (isActive) provider.snapshot = account.snapshot;
            requests.push_back({index, account.slot, isActive,
                isActive ? provider.definition.id : accountKey(provider.definition.id, account.slot),
                std::move(auth), threshold, barFull, account.snapshot});
            requests.back().usageRateLimited = usageLimited;
        }
    }
    updateAll();
    refreshThread_ = std::jthread([this, requests = std::move(requests)]() mutable {
        applyWorkerPriorities();
        const auto now = std::chrono::system_clock::now();
        for (auto& request : requests) {
            fetchProviderUsage(request.credentialId, request.auth, request.snapshot, now, request.thresholdCents / 100.0,
                               request.barFullCents / 100.0, request.usageRateLimited, [&](const ProviderSnapshot& snapshot) {
                auto* notice = new UsageRateLimitNotice{request.index, request.slot, *snapshot.rateLimitedUntil, snapshot.rateLimitStreak};
                if (!PostMessageW(trayWindow_, kUsageRateLimitedMessage, 0, reinterpret_cast<LPARAM>(notice))) delete notice;
            });
            const bool openai = request.credentialId == L"openai" || request.credentialId.rfind(L"openai/account-", 0) == 0;
            const bool usageReady = std::ranges::any_of(request.snapshot.metrics, [](const Metric& metric) {
                return metric.state == MetricState::Current;
            });
            if (openai && usageReady) {
                if (auto days = fetchCodexDailyTokens(request.auth, request.importedFrom)) {
                    request.importedDaily = true;
                    request.importedDays = std::move(*days);
                }
            }
            SecureZeroMemory(request.auth.token.data(), request.auth.token.size());
            SecureZeroMemory(request.auth.refreshToken.data(), request.auth.refreshToken.size());
        }
        auto* completed = new std::vector<RefreshResult>(std::move(requests));
        if (!PostMessageW(trayWindow_, kRefreshCompleteMessage, 0, reinterpret_cast<LPARAM>(completed))) delete completed;
    });
    return true;
}

// The poll timer is one-shot. Every path that kills it must re-arm it, or polling silently stops for good.
// It fires when the next enabled provider is due, at most one base interval and at least a minute away; failing
// providers back off individually (see refresh()).
void App::armPollTimer() {
    const ULONGLONG now = GetTickCount64();
    const ULONGLONG interval = pollIntervalMs();
    ULONGLONG delay = interval;
    for (const auto& provider : providers_) {
        if (!provider.snapshot.enabled) continue;
        delay = std::min(delay, provider.nextPollTick > now ? provider.nextPollTick - now : 0ULL);
    }
    delay = std::clamp(delay, std::min(kUnreachableRetryMs, interval), interval);
    const ULONGLONG jitter = now % 5001ULL;
    SetTimer(trayWindow_, kPollTimer, static_cast<UINT>(std::min<ULONGLONG>(delay + jitter, 0xFFFFFFFEULL)), nullptr);
}

void App::reloadCliConnections() {
    if (refreshing_ || signInInProgress_ || autoReauthBusy_) return;
    if (cliTokenSyncEnabled()) syncAllProviderTokens();
    for (auto& provider : providers_) provider.connected = hasAuth(provider.definition.id);
    updateAll();
    refresh();
}

bool App::attemptAutoReauth(std::size_t index) {
    if (index >= providers_.size()) return false;
    if (signInInProgress_ || managedAccounts(providers_[index].definition.id)) return false;
    auto& provider = providers_[index];
    const auto id = provider.definition.id;
    if (!shouldAutoReauthenticate(providerHasOfficialReauth(id), accountUsedOfficialSignIn(id), false)) return false;

    if (allowOfficialCli(id)) {
        syncProviderTokens(id);
        AuthMaterial cli = loadAuth(id);
        if (!cli.refreshToken.empty() && refreshOAuth(id, cli) && !cli.token.empty()) {
            provider.connected = true;
            SecureZeroMemory(cli.token.data(), cli.token.size());
            SecureZeroMemory(cli.refreshToken.data(), cli.refreshToken.size());
            return true;
        }
        SecureZeroMemory(cli.token.data(), cli.token.size());
        SecureZeroMemory(cli.refreshToken.data(), cli.refreshToken.size());
    }

    auto cookies = loadInstalledBrowserCookies(cookieHostSuffixes(id));
    AuthMaterial auth = loadAuth(id);
    const bool ok = autoRunOfficialSignIn(dialogParent(), id, auth, cookies);
    secureClearCookies(cookies);
    if (ok && !auth.token.empty() && saveAuth(id, auth)) {
        markOfficialLogin(id, true);
        provider.connected = true;
        SecureZeroMemory(auth.token.data(), auth.token.size());
        SecureZeroMemory(auth.refreshToken.data(), auth.refreshToken.size());
        return true;
    }
    SecureZeroMemory(auth.token.data(), auth.token.size());
    SecureZeroMemory(auth.refreshToken.data(), auth.refreshToken.size());
    return false;
}

void App::queueAutoReauth() {
    if (signInInProgress_ || autoReauthBusy_ || refreshing_) return;
    if (autoReauthTried_.size() < providers_.size()) autoReauthTried_.resize(providers_.size(), 0);
    for (std::size_t index = 0; index < providers_.size(); ++index) {
        const auto& provider = providers_[index];
        if (!provider.snapshot.enabled || !provider.connected) continue;
        if (!providerAuthenticationFailed(provider.snapshot)) continue;
        if (!shouldAutoReauthenticate(providerHasOfficialReauth(provider.definition.id),
                                      accountUsedOfficialSignIn(provider.definition.id),
                                      autoReauthTried_[index] != 0)) {
            continue;
        }
        autoReauthTried_[index] = 1;
        autoReauthQueue_.push_back(index);
    }
    if (!autoReauthBusy_ && !autoReauthQueue_.empty()) PostMessageW(trayWindow_, kAutoReauthMessage, 0, 0);
}

void App::processAutoReauth() {
    if (autoReauthBusy_ || signInInProgress_ || refreshing_ || autoReauthQueue_.empty()) return;
    autoReauthBusy_ = true;
    const std::size_t index = autoReauthQueue_.front();
    autoReauthQueue_.erase(autoReauthQueue_.begin());
    const bool ok = attemptAutoReauth(index);
    autoReauthBusy_ = false;
    if (ok) {
        // Keep the tried flag: it clears only once a refresh returns current data. Clearing it here loops forever
        // when re-auth "succeeds" with a token the usage endpoint still rejects.
        refresh();
        return;
    }
    if (!autoReauthQueue_.empty()) PostMessageW(trayWindow_, kAutoReauthMessage, 0, 0);
}

HWND App::dialogParent() const {
    if (ownStyleVisible(optionsWindow_)) return optionsWindow_;
    if (ownStyleVisible(floatingWindow_)) return floatingWindow_;
    return trayWindow_;
}

const MetricHit* App::hitAt(POINT client) const {
    const POINT logical = toLogical(client);
    const auto found = std::find_if(hits_.begin(), hits_.end(), [&](const MetricHit& hit) { return PtInRect(&hit.rect, logical); });
    return found == hits_.end() ? nullptr : &*found;
}

std::optional<std::pair<std::size_t, DWORD>> App::monitorBlockAt(POINT client) const {
    const POINT logical = toLogical(client);
    for (const auto& block : monitorBlocks_) {
        if (logical.y >= block.top && logical.y < block.bottom) return std::pair{block.provider, block.account.slot};
    }
    return std::nullopt;
}

void App::setMonitorHover(std::optional<std::pair<std::size_t, DWORD>> hover) {
    if (hover == monitorHover_) return;
    monitorHover_ = hover;
    destroyMonitorBitmap();
    InvalidateRect(floatingWindow_, nullptr, FALSE);
}

ActivityFocus App::activityFocusAt(POINT client) const {
    const auto* hit = hitAt(client);
    if (!hit || hit->provider >= providers_.size()) return {};
    const auto& provider = providers_[hit->provider];
    ActivityFocus focus;
    focus.providerId = utf8(provider.definition.id);
    // One row is the whole provider. Several rows are one saved account each.
    if (provider.monitorAccounts.size() > 1) focus.accountId = std::to_string(hit->slot);
    return focus;
}

void App::setActivityFocus(ActivityFocus focus) {
    if (focus == activityFocus_) return;
    activityFocus_ = std::move(focus);
    destroyActivityBitmap();
    if (activityWindow_) InvalidateRect(activityWindow_, nullptr, FALSE);
}

const ProviderSnapshot& App::hitSnapshotFor(const MetricHit& hit) const {
    const auto& provider = providers_[hit.provider];
    const auto row = std::ranges::find_if(provider.monitorAccounts, [&](const MonitorAccount& account) { return account.slot == hit.slot; });
    return row != provider.monitorAccounts.end() ? row->snapshot : provider.snapshot;
}

bool App::authenticationFailedAt(POINT client) const {
    const auto* hit = hitAt(client);
    return hit && providerAuthenticationFailed(hitSnapshotFor(*hit));
}

void App::handleMonitorClick(POINT client) {
    if (autoReauthBusy_ || signInInProgress_) return;
    const auto* hit = hitAt(client);
    if (!hit || !providerAuthenticationFailed(hitSnapshotFor(*hit))) return;
    selectedProvider_ = hit->provider;
    // A rejected non-selected account must be selected first so the sign-in replaces that account's credential.
    if (hit->slot != activeAccount(providers_[hit->provider].definition.id) && !selectAccount(hit->provider, hit->slot, true)) return;
    connectProvider();
}

// An explicit selection overrides newest-token arbitration. Roll back files on failure.
bool applyAccountToCli(std::wstring_view id, const AuthMaterial& auth) {
    const auto format = cliFormatForProvider(utf8(id));
    if (!format) return true; // No official CLI credential file is known for this provider.
    std::vector<std::wstring> paths;
    auto includeHome = [&](const std::wstring& home) {
        auto candidates = cliCredentialPathsForHome(home, id);
        bool found = false;
        for (const auto& path : candidates) {
            if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
            paths.push_back(path);
            found = true;
        }
        if (!found && !candidates.empty()) paths.push_back(candidates.front());
    };
    includeHome(userProfile());
    for (const auto& home : discoverWslHomes()) {
        if (wslHomeSyncEnabled(home)) includeHome(home.home);
    }
    std::vector<std::optional<std::string>> backups;
    for (const auto& path : paths) {
        auto body = readUtf8File(path);
        if (!body && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            for (auto& backup : backups) if (backup) SecureZeroMemory(backup->data(), backup->size());
            return false;
        }
        backups.push_back(std::move(body));
    }
    bool ok = true;
    for (std::size_t i = 0; i < paths.size(); ++i) {
        auto merged = mergeCliCredentialJson(*format, backups[i].value_or(""), recordFromAuth(auth));
        const bool written = writeUtf8FileAtomic(paths[i], merged);
        SecureZeroMemory(merged.data(), merged.size());
        if (written) continue;
        ok = false;
        for (std::size_t j = 0; j < i; ++j) {
            if (backups[j]) writeUtf8FileAtomic(paths[j], *backups[j]);
            else DeleteFileW(paths[j].c_str());
        }
        break;
    }
    if (ok && id == L"mistral" && !writeMistralKeyring(auth.token)) {
        ok = false;
        for (std::size_t j = 0; j < paths.size(); ++j) {
            if (backups[j]) writeUtf8FileAtomic(paths[j], *backups[j]);
            else DeleteFileW(paths[j].c_str());
        }
    }
    for (auto& body : backups) if (body) SecureZeroMemory(body->data(), body->size());
    return ok;
}

bool App::selectAccount(std::size_t index, DWORD slot, bool interactive) {
    if (refreshing_ || signInInProgress_ || autoReauthBusy_) return false;
    auto& provider = providers_[index];
    const auto& id = provider.definition.id;
    auto auth = loadStoredAuth(accountKey(id, slot));
    if (auth.token.empty() && auth.refreshToken.empty()) return false;
    const bool synced = applyAccountToCli(id, auth);
    SecureZeroMemory(auth.token.data(), auth.token.size());
    SecureZeroMemory(auth.refreshToken.data(), auth.refreshToken.size());
    if (!synced) {
        writeDword((accountSetting(id) + L".SyncFailed").c_str(), 1);
        if (interactive) MessageBoxW(dialogParent(), L"Could not sync the credential to every Windows and selected WSL CLI file. Check file access and WSL availability. The selected account was not changed; earlier writes were rolled back where possible.", kAppName, MB_ICONERROR);
        return false;
    }
    writeDword((L"Provider." + id + L".ManagedAccounts").c_str(), 1);
    writeDword((L"Provider." + id + L".ActiveAccount").c_str(), slot);
    writeDword((accountSetting(id) + L".SelectionSync").c_str(), 1);
    writeDword((accountSetting(id) + L".SyncFailed").c_str(), 0);
    provider.connected = true;
    // Keep the newly selected account's last values and drawdown time, so the very next poll can already show it
    // drawing down instead of spending a poll on a fresh baseline.
    const auto known = std::ranges::find_if(provider.monitorAccounts, [slot](const MonitorAccount& row) { return row.slot == slot; });
    if (known != provider.monitorAccounts.end()) {
        const bool enabled = provider.snapshot.enabled;
        provider.snapshot = known->snapshot;
        provider.snapshot.enabled = enabled;
    } else {
        provider.snapshot.lastSuccessfulRefresh.reset();
        provider.snapshot.rateLimitedUntil.reset();
        provider.snapshot.rateLimitStreak = 0;
        for (auto& metric : provider.snapshot.metrics) metric = initialMetric(id, metric.kind);
    }
    provider.snapshot.id = utf8(slot ? accountKey(id, slot) : id);
    provider.failureStreak = 0;
    provider.nextPollTick = 0;
    seedMonitorAccounts(provider);
    if (index < autoReauthTried_.size()) autoReauthTried_[index] = 0;
    updateAll();
    return true;
}

void App::showAccountMenu(std::size_t index, POINT screen) {
    const auto& id = providers_[index].definition.id;
    HMENU menu = CreatePopupMenu();
    const DWORD count = std::min<DWORD>(readDword((L"Provider." + id + L".AccountCount").c_str(), 1), 100);
    const bool busy = refreshing_ || signInInProgress_ || autoReauthBusy_;
    for (DWORD slot = 0; slot < count; ++slot) {
        auto auth = loadStoredAuth(accountKey(id, slot));
        const bool exists = !auth.token.empty() || !auth.refreshToken.empty();
        SecureZeroMemory(auth.token.data(), auth.token.size());
        SecureZeroMemory(auth.refreshToken.data(), auth.refreshToken.size());
        if (!exists) continue;
        auto label = accountLabel(id, slot);
        // Native menus treat ampersands as keyboard accelerators.
        for (std::size_t at = 0; (at = label.find(L'&', at)) != std::wstring::npos; at += 2) label.insert(at, 1, L'&');
        AppendMenuW(menu, MF_STRING | (slot == activeAccount(id) ? MF_CHECKED : 0) | (busy ? MF_GRAYED : 0), 1000 + slot, label.c_str());
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (busy ? MF_GRAYED : 0), 2000, L"Add account...");
    const UINT chosen = hypesuite::trackMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, dialogParent());
    DestroyMenu(menu);
    if (chosen == 2000) { selectedProvider_ = index; addAccount(); }
    else if (chosen >= 1000 && chosen < 1100 && selectAccount(index, chosen - 1000)) refresh();
}

void App::addAccount() {
    if (refreshing_ || signInInProgress_ || autoReauthBusy_) return;
    const auto index = selectedProvider_;
    const auto id = providers_[index].definition.id;
    const DWORD previous = activeAccount(id);
    const bool wasManaged = managedAccounts(id);
    // Preserve a legacy CLI-only login before entering managed-account mode.
    auto old = loadAuth(id);
    if (!old.token.empty() && !saveAuth(id, old)) return;
    SecureZeroMemory(old.token.data(), old.token.size());
    SecureZeroMemory(old.refreshToken.data(), old.refreshToken.size());
    const DWORD slot = readDword((L"Provider." + id + L".AccountCount").c_str(), 1);
    if (slot >= 100) { MessageBoxW(dialogParent(), L"Up to 100 account slots are supported per provider.", kAppName, MB_ICONINFORMATION); return; }
    // Only the provider's first account becomes the selected one; later accounts are added alongside it.
    bool firstAccount = true;
    for (DWORD other = 0; other < slot && firstAccount; ++other) {
        auto auth = loadStoredAuth(accountKey(id, other));
        firstAccount = auth.token.empty() && auth.refreshToken.empty();
        SecureZeroMemory(auth.token.data(), auth.token.size());
        SecureZeroMemory(auth.refreshToken.data(), auth.refreshToken.size());
    }
    writeDword((L"Provider." + id + L".ManagedAccounts").c_str(), 1);
    writeDword((L"Provider." + id + L".ActiveAccount").c_str(), slot);
    addingBackgroundAccount_ = !firstAccount;
    connectProvider();
    addingBackgroundAccount_ = false;
    writeDword((L"Provider." + id + L".ActiveAccount").c_str(), previous);
    auto added = loadStoredAuth(accountKey(id, slot));
    const bool saved = !added.token.empty();
    SecureZeroMemory(added.token.data(), added.token.size());
    SecureZeroMemory(added.refreshToken.data(), added.refreshToken.size());
    if (saved) {
        writeDword((L"Provider." + id + L".AccountCount").c_str(), slot + 1);
        if (firstAccount) selectAccount(index, slot);
    } else {
        writeDword((L"Provider." + id + L".ManagedAccounts").c_str(), wasManaged ? 1 : 0);
    }
    providers_[index].connected = hasAuth(id);
    seedMonitorAccounts(providers_[index]);
    updateAll();
    refresh();
}

bool App::rotateAccounts() {
    const auto now = std::chrono::system_clock::now();
    bool changed = false;
    for (std::size_t index = 0; index < providers_.size(); ++index) {
        auto& provider = providers_[index];
        const auto& id = provider.definition.id;
        if (!provider.snapshot.enabled || !provider.connected ||
            !readDword((L"Provider." + id + L".RotateAccounts").c_str(), 0)) continue;
        const auto blockedUntil = exhaustedUntil(provider.snapshot, now);
        if (!blockedUntil) {
            const bool recovered = std::ranges::any_of(provider.snapshot.metrics, [](const Metric& metric) {
                return metric.state == MetricState::Current && metric.observedAt.has_value();
            }) && std::ranges::all_of(provider.snapshot.metrics, [](const Metric& metric) {
                return metric.state == MetricState::Unsupported ||
                    (metric.state == MetricState::Current && (metric.payAsYouGo || (metric.remaining && *metric.remaining > 0) ||
                    (metric.capacity && metric.used && *metric.capacity > *metric.used)));
            });
            if (recovered) deleteSetting((accountSetting(id) + L".ExhaustedUntil").c_str());
            continue;
        }
        const DWORD active = activeAccount(id);
        writeQword((accountSetting(id) + L".ExhaustedUntil").c_str(),
            static_cast<ULONGLONG>(std::chrono::duration_cast<std::chrono::seconds>(blockedUntil->time_since_epoch()).count()));
        const DWORD count = std::min<DWORD>(readDword((L"Provider." + id + L".AccountCount").c_str(), 1), 100);
        for (DWORD step = 1; step < count; ++step) {
            const DWORD candidate = (active + step) % count;
            const auto prefix = L"Provider." + id + (candidate ? L".Account." + std::to_wstring(candidate) : L"");
            const auto until = readQword((prefix + L".ExhaustedUntil").c_str()).value_or(0);
            if (until > static_cast<ULONGLONG>(std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count())) continue;
            auto auth = loadStoredAuth(accountKey(id, candidate));
            const bool exists = !auth.token.empty() || !auth.refreshToken.empty();
            SecureZeroMemory(auth.token.data(), auth.token.size());
            SecureZeroMemory(auth.refreshToken.data(), auth.refreshToken.size());
            if (!exists) continue;
            if (selectAccount(index, candidate, false)) changed = true;
            break;
        }
    }
    return changed;
}

void App::connectProvider() {
    if (signInInProgress_ || autoReauthBusy_ || refreshing_) return;
    struct SignInGuard {
        bool& flag;
        explicit SignInGuard(bool& value) : flag(value) { flag = true; }
        ~SignInGuard() { flag = false; }
    } guard{signInInProgress_};
    persistGoogleClientSecretField();
    auto& provider = providers_[selectedProvider_];
    AuthMaterial cliProbe = loadCliAuth(provider.definition.id);
    const bool cliReady = !cliProbe.token.empty();
    SecureZeroMemory(cliProbe.token.data(), cliProbe.token.size());
    SecureZeroMemory(cliProbe.refreshToken.data(), cliProbe.refreshToken.size());
    const bool canOAuth = providerHasSubscriptionOAuth(provider.definition.id);
    const bool mistral = provider.definition.id == L"mistral";
    HWND parent = dialogParent();

    TASKDIALOG_BUTTON buttons[3]{};
    int buttonCount = 0;
    constexpr int kSignIn = 100;
    constexpr int kPaste = 101;
    constexpr int kUseCli = 102;
    if (canOAuth) {
        buttons[buttonCount].nButtonID = kSignIn;
        buttons[buttonCount].pszButtonText = mistral
            ? L"Sign in with subscription\nOpens Vibe's browser sign-in and stores the API key it returns"
            : L"Sign in with subscription\nUses the same session and weekly usage as the provider's own app";
        ++buttonCount;
    }
    buttons[buttonCount].nButtonID = kPaste;
    buttons[buttonCount].pszButtonText = mistral
        ? L"Paste a token or API key\nThe same Mistral API key Vibe stores for the CLI"
        : canOAuth
        ? L"Paste a token or API key\nPrepaid API credit, or a token copied from the official CLI"
        : L"Paste API key\nThis provider uses a platform API key for balance";
    ++buttonCount;
    if (cliReady) {
        buttons[buttonCount].nButtonID = kUseCli;
        buttons[buttonCount].pszButtonText = L"Use the official CLI login already on this PC";
        ++buttonCount;
    }

    const std::wstring heading = L"Connect " + provider.definition.name;
    TASKDIALOGCONFIG cfg{};
    cfg.cbSize = sizeof(cfg);
    cfg.hwndParent = parent;
    cfg.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    cfg.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    cfg.pszWindowTitle = kAppName;
    cfg.pszMainInstruction = heading.c_str();
    cfg.pszContent = mistral
        ? L"Sign in with Vibe or paste a Mistral API key. Both read the monthly Vibe Code and API allowances from api.mistral.ai/v1/billing/budget. There is no prepaid balance. When adding an account, choose the intended account on the sign-in page."
        : L"Subscription sign-in fetches plan session/weekly allowances. A platform API key fetches prepaid credit only. When adding an account, choose the intended account on the provider's sign-in page.";
    cfg.cButtons = static_cast<UINT>(buttonCount);
    cfg.pButtons = buttons;
    cfg.nDefaultButton = buttons[0].nButtonID;
    int chosen = IDCANCEL;
    TaskDialogIndirect(&cfg, &chosen, nullptr, nullptr);

    if (chosen == kUseCli) {
        AuthMaterial cli = loadCliAuth(provider.definition.id);
        ProviderSnapshot probe = provider.snapshot;
        probe.rateLimitedUntil.reset();
        probe.rateLimitStreak = 0;
        const bool accepted = loginAccepted(provider.definition.id, probe, cli);
        // Two slots sharing one login strand each other: whichever refreshes first consumes the other's refresh token.
        if (accepted) {
            const auto owner = otherSlotWithIdentity(provider.definition.id, activeAccount(provider.definition.id),
                                                     credentialIdentity(provider.definition.id, cli));
            if (owner) {
                SecureZeroMemory(cli.token.data(), cli.token.size());
                SecureZeroMemory(cli.refreshToken.data(), cli.refreshToken.size());
                MessageBoxW(parent, (L"The " + provider.definition.name + L" CLI login on this PC is already saved as "
                    + accountLabel(provider.definition.id, *owner) + L". Select that account instead, or sign in to a different account in the CLI first.").c_str(),
                    kAppName, MB_ICONWARNING);
                return;
            }
        }
        const bool saved = accepted && saveAuth(provider.definition.id, cli);
        if (saved) {
            bindSelectedSlotToLogin(provider.definition.id, cli);
            clearSelectedUsageState(provider);
            if (probe.rateLimitedUntil) {
                saveUsageCooldown(provider.definition.id, activeAccount(provider.definition.id), probe);
                seedMonitorAccounts(provider);
                updateAll();
            }
        }
        SecureZeroMemory(cli.token.data(), cli.token.size());
        SecureZeroMemory(cli.refreshToken.data(), cli.refreshToken.size());
        if (!accepted) {
            MessageBoxW(parent, (L"The " + provider.definition.name + L" CLI login saved on this PC was rejected by the provider: "
                L"it has been signed out or revoked, even if a CLI window that is already open still works.\n\n"
                L"Sign in again in the CLI (for example `codex login` or `claude /login`) and choose this option again, "
                L"or choose \"Sign in with subscription\".").c_str(), kAppName, MB_ICONWARNING);
            return;
        }
        if (!saved) return;
        writeDword((accountSetting(provider.definition.id) + L".UseOfficialCli").c_str(), 1);
        provider.snapshot.enabled = true;
        writeDword((L"Provider." + provider.definition.id + L".Enabled").c_str(), 1);
        markOfficialLogin(provider.definition.id, true);
        if (selectedProvider_ < autoReauthTried_.size()) autoReauthTried_[selectedProvider_] = 0;
        provider.connected = true;
        PostMessageW(trayWindow_, WM_COMMAND, IdTrayRefresh, 0);
        return;
    }
    if (chosen == kSignIn) {
        if (provider.definition.id == L"antigravity" && !hasGoogleSignInClient()) {
            showOptions(selectedProvider_);
            MessageBoxW(optionsWindow_,
                L"HypeLimits could not find an installed Antigravity CLI (agy) to read Google's desktop OAuth client automatically. Install agy, or paste a Google OAuth client secret on this tab first.",
                kAppName, MB_ICONWARNING);
            return;
        }
        AuthMaterial auth;
        if (!runSubscriptionOAuth(parent, provider.definition.id, auth) || auth.token.empty()) {
            MessageBoxW(parent, L"Subscription sign-in did not complete. You can try again or paste a token.", kAppName, MB_ICONWARNING);
            return;
        }
        if (!saveAuth(provider.definition.id, auth)) {
            MessageBoxW(parent, L"Windows Credential Manager rejected the credential.", kAppName, MB_ICONERROR);
            return;
        }
        bindSelectedSlotToLogin(provider.definition.id, auth);
        clearSelectedUsageState(provider);
        writeDword((accountSetting(provider.definition.id) + L".UseOfficialCli").c_str(), 1);
        provider.snapshot.enabled = true;
        writeDword((L"Provider." + provider.definition.id + L".Enabled").c_str(), 1);
        markOfficialLogin(provider.definition.id, true);
        if (selectedProvider_ < autoReauthTried_.size()) autoReauthTried_[selectedProvider_] = 0;
        provider.connected = true;
        // An explicit sign-in is the one background-free case that may replace the CLI's login.
        if (!addingBackgroundAccount_ && cliTokenSyncEnabled() && allowOfficialCli(provider.definition.id)) applyAccountToCli(provider.definition.id, auth);
        SecureZeroMemory(auth.token.data(), auth.token.size());
        SecureZeroMemory(auth.refreshToken.data(), auth.refreshToken.size());
        PostMessageW(trayWindow_, WM_COMMAND, IdTrayRefresh, 0);
        return;
    }
    if (chosen != kPaste) return;

    ShellExecuteW(parent, L"open", provider.definition.accountUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    CREDUI_INFOW info{sizeof(info), parent, L"Connect provider", L"Paste the provider access token or API key into the password field. It will be stored in Windows Credential Manager.", nullptr};
    wchar_t user[2] = L"-";
    wchar_t secret[1024]{};
    BOOL save = FALSE;
    const DWORD result = CredUIPromptForCredentialsW(&info, (L"HypeLimits/" + provider.definition.id).c_str(),
        nullptr, 0, user, static_cast<ULONG>(std::size(user)), secret, static_cast<ULONG>(std::size(secret)), &save,
        CREDUI_FLAGS_GENERIC_CREDENTIALS | CREDUI_FLAGS_ALWAYS_SHOW_UI | CREDUI_FLAGS_DO_NOT_PERSIST | CREDUI_FLAGS_EXCLUDE_CERTIFICATES);
    if (result == NO_ERROR && secret[0] != L'\0') {
        if (!CredentialStore::save(provider.definition.id, secret)) {
            MessageBoxW(parent, L"Windows Credential Manager rejected the credential.", kAppName, MB_ICONERROR);
        } else {
            writeDword((accountSetting(provider.definition.id) + L".UseOfficialCli").c_str(), 1);
            provider.snapshot.enabled = true;
            writeDword((L"Provider." + provider.definition.id + L".Enabled").c_str(), 1);
            auto pasted = parseAuthJson(utf8(secret));
            markOfficialLogin(provider.definition.id, !pasted.refreshToken.empty());
            SecureZeroMemory(pasted.token.data(), pasted.token.size());
            SecureZeroMemory(pasted.refreshToken.data(), pasted.refreshToken.size());
            // A pasted credential may be any account, so the slot learns its identity again from the next good poll.
            deleteSetting((accountSetting(provider.definition.id) + L".Identity").c_str());
            deleteSetting((accountSetting(provider.definition.id) + L".Organization").c_str());
            deleteSetting(slotNameSetting(provider.definition.id, activeAccount(provider.definition.id)).c_str());
            clearSelectedUsageState(provider);
            if (selectedProvider_ < autoReauthTried_.size()) autoReauthTried_[selectedProvider_] = 0;
            provider.connected = true;
        }
        SecureZeroMemory(secret, sizeof(secret));
        PostMessageW(trayWindow_, WM_COMMAND, IdTrayRefresh, 0);
    } else {
        SecureZeroMemory(secret, sizeof(secret));
    }
}

// A new login starts without the previous login's rate limit or allowance history.
void App::clearSelectedUsageState(Provider& provider) {
    const DWORD active = activeAccount(provider.definition.id);
    provider.snapshot.rateLimitedUntil.reset();
    provider.snapshot.rateLimitStreak = 0;
    saveUsageCooldown(provider.definition.id, active, provider.snapshot);
    if (provider.snapshot.id == utf8(active ? accountKey(provider.definition.id, active) : provider.definition.id)) {
        for (auto& metric : provider.snapshot.metrics) metric.allowanceHistory = {};
    }
    for (auto& account : provider.monitorAccounts) {
        if (account.slot != active) continue;
        account.snapshot.rateLimitedUntil.reset();
        account.snapshot.rateLimitStreak = 0;
        for (auto& metric : account.snapshot.metrics) metric.allowanceHistory = {};
    }
}

void App::updateAll() {
    // The monitor draws these copies, so hiding or showing a provider must reach them.
    for (auto& provider : providers_) {
        for (auto& account : provider.monitorAccounts) account.snapshot.enabled = provider.snapshot.enabled;
    }
    destroyMonitorBitmap();
    syncFloatingWindowSize();
    InvalidateRect(floatingWindow_, nullptr, FALSE);
    destroyActivityBitmap();
    if (activityWindow_) {
        syncActivityWindowSize();
        InvalidateRect(activityWindow_, nullptr, FALSE);
    }
    updateOptions();
    updateTrayIcon();
    // provider.snapshot is the selected account. Other saved accounts stay display-only and do not alert.
    bool lowAlarm = false;
    for (const auto& provider : providers_) {
        for (const auto& event : alerts_.observe(provider.snapshot)) {
            const std::wstring warningName = L"Alert." + wide(event.providerId) + L"." + std::to_wstring(static_cast<int>(event.metricKind)) + L".Warned";
            if (event.kind == AlertKind::Warning) {
                writeDword(warningName.c_str(), 1);
                playWarning();
            } else if (event.kind == AlertKind::AllowanceReset) {
                deleteSetting(warningName.c_str());
                playReset();
                startRowFlash(event.providerId, RowFlash::Reset);
            } else if (event.kind == AlertKind::LowAlarm) {
                lowAlarm = true;
                startRowFlash(event.providerId, RowFlash::Alarm);
            }
        }
    }
    if (lowAlarm) playAlarm();
}

HICON App::createGaugeIcon(std::optional<double> remaining) {
    constexpr int size = 32;
    BITMAPV5HEADER header{};
    header.bV5Size = sizeof(header);
    header.bV5Width = size;
    header.bV5Height = -size;
    header.bV5Planes = 1;
    header.bV5BitCount = 32;
    header.bV5Compression = BI_BITFIELDS;
    header.bV5RedMask = 0x00FF0000;
    header.bV5GreenMask = 0x0000FF00;
    header.bV5BlueMask = 0x000000FF;
    header.bV5AlphaMask = 0xFF000000;
    void* raw{};
    HDC dc = GetDC(nullptr);
    HBITMAP colorBitmap = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&header), DIB_RGB_COLORS, &raw, nullptr, 0);
    ReleaseDC(nullptr, dc);
    auto* pixels = static_cast<DWORD*>(raw);
    const COLORREF color = remaining ? remainingColor(*remaining) : RGB(120, 126, 138);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const double dx = x - 15.5;
            const double dy = y - 15.5;
            const double radius = std::sqrt(dx * dx + dy * dy);
            double angle = std::atan2(dy, dx);
            const bool gap = angle > 0.65 && angle < 2.49;
            if (radius >= 9.0 && radius <= 13.0 && !gap) {
                pixels[y * size + x] = 0xFF000000 | (GetRValue(color) << 16) | (GetGValue(color) << 8) | GetBValue(color);
            } else if (radius < 2.8) {
                pixels[y * size + x] = 0xFF000000 | (GetRValue(color) << 16) | (GetGValue(color) << 8) | GetBValue(color);
            } else {
                pixels[y * size + x] = 0;
            }
        }
    }
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO info{TRUE, 0, 0, mask, colorBitmap};
    HICON icon = CreateIconIndirect(&info);
    DeleteObject(mask);
    DeleteObject(colorBitmap);
    return icon;
}

void App::updateTrayIcon() {
    std::vector<ProviderSnapshot> snapshots;
    for (const auto& provider : providers_) snapshots.push_back(provider.snapshot);
    const auto aggregate = aggregateStatus(snapshots);
    HICON newIcon = createGaugeIcon(aggregate.remainingFraction);
    NOTIFYICONDATAW data{sizeof(data)};
    data.hWnd = trayWindow_;
    data.uID = 1;
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data.uCallbackMessage = kTrayMessage;
    data.hIcon = newIcon;
    std::wstring signIn;
    for (const auto& provider : providers_) {
        if (!provider.snapshot.enabled || !providerAuthenticationFailed(provider.snapshot)) continue;
        if (!signIn.empty()) signIn += L", ";
        signIn += provider.definition.name;
    }
    std::wstring tooltip = L"HypeLimits — status unknown or disconnected";
    if (!signIn.empty()) tooltip = L"Sign in required: " + signIn;
    if (aggregate.remainingFraction) {
        const auto found = std::find_if(providers_.begin(), providers_.end(), [&](const Provider& p) { return p.snapshot.id == aggregate.providerId; });
        if (found != providers_.end()) {
            std::wstring usage = std::format(L"{} — {:.0f}% {} remaining", found->definition.name,
                *aggregate.remainingFraction * 100.0, metricTitle(found->definition.id, aggregate.kind));
            if (aggregate.resetAt) usage += L", resets " + formatTime(aggregate.resetAt);
            tooltip = signIn.empty() ? usage : tooltip + L" · " + usage;
        }
    }
    wcsncpy_s(data.szTip, tooltip.c_str(), _TRUNCATE);
    if (Shell_NotifyIconW(NIM_MODIFY, &data)) {
        KillTimer(trayWindow_, kTrayRetryTimer);
    } else if (Shell_NotifyIconW(NIM_ADD, &data)) {
        data.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &data);
        KillTimer(trayWindow_, kTrayRetryTimer);
    } else {
        SetTimer(trayWindow_, kTrayRetryTimer, kTrayRetryTimerMs, nullptr);
    }
    if (trayIcon_) DestroyIcon(trayIcon_);
    trayIcon_ = newIcon;
}

void App::showOptions(std::optional<std::size_t> provider) {
    if (provider && *provider < providers_.size()) selectedProvider_ = *provider;
    TabCtrl_SetCurSel(tab_, static_cast<int>(selectedProvider_));
    discoverAndBuildWslControls(true);
    updateOptions();
    ShowWindow(optionsWindow_, SW_SHOW);
    RECT client{};
    GetClientRect(optionsWindow_, &client);
    layoutOptions(client.right, client.bottom);
    SetForegroundWindow(optionsWindow_);
}

void App::toggleMonitor() {
    const bool visible = IsWindowVisible(floatingWindow_) != FALSE;
    ShowWindow(floatingWindow_, visible ? SW_HIDE : SW_SHOWNOACTIVATE);
    writeDword(L"MonitorVisible", !visible);
    saveWindowFrame(floatingWindow_, L"MonitorFrame");
    if (visible) setActivityFocus({});
}

void App::showTrayMenu() {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, IdTrayShow, IsWindowVisible(floatingWindow_) ? L"Hide Monitor" : L"Show Monitor");
    AppendMenuW(menu, MF_STRING, IdTrayActivity, IsWindowVisible(activityWindow_) ? L"Hide Activity" : L"Show Activity");
    AppendMenuW(menu, MF_STRING, IdTrayAgents, IsWindowVisible(agentsWindow_) ? L"Hide Agents" : L"Show Agents");
    AppendMenuW(menu, MF_STRING, IdTrayRefresh, L"Refresh now");
    AppendMenuW(menu, MF_STRING, IdTrayOptions, L"Options...");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IdTrayAutoTile, L"Auto tile");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IdTrayQuit, L"Quit");
    POINT cursor{};
    GetCursorPos(&cursor);
    menuPoint_ = cursor;
    SetForegroundWindow(trayWindow_);
    hypesuite::trackMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN, cursor.x, cursor.y, trayWindow_);
    DestroyMenu(menu);
}

ActivityLayout App::layoutActivity() const {
    const auto now = std::chrono::system_clock::now();
    ActivityLayout layout;
    layout.calendar = activityCalendar(activityHistory_, now, activityFocus_.providerId, activityFocus_.accountId);
    layout.stats = activityStats(activityHistory_, now, activityFocus_.providerId, activityFocus_.accountId);
    if (!activityFocus_.providerId.empty()) {
        const auto found = std::ranges::find_if(providers_, [&](const Provider& provider) {
            return utf8(provider.definition.id) == activityFocus_.providerId;
        });
        layout.providerLabel = found == providers_.end() ? wide(activityFocus_.providerId) : found->definition.name;
        if (!activityFocus_.accountId.empty()) {
            unsigned long slot = 0;
            bool numeric = true;
            for (const unsigned char character : activityFocus_.accountId) {
                if (character < '0' || character > '9') {
                    numeric = false;
                    break;
                }
                slot = slot * 10 + static_cast<unsigned long>(character - '0');
            }
            layout.providerLabel += L" ";
            layout.providerLabel += numeric ? accountLabel(wide(activityFocus_.providerId), slot) : wide(activityFocus_.accountId);
        }
    }
    const int weeks = std::max(1, static_cast<int>(layout.calendar.weeks.size()));
    layout.cell = 12;
    layout.gap = 3;
    layout.originX = 56;
    layout.originY = 78;
    const int gridWidth = weeks * (layout.cell + layout.gap);
    layout.width = std::max(760, layout.originX + gridWidth + 18);
    layout.hits.reserve(static_cast<std::size_t>(weeks) * 7);
    for (int week = 0; week < static_cast<int>(layout.calendar.weeks.size()); ++week) {
        for (int row = 0; row < 7; ++row) {
            const auto& cell = layout.calendar.weeks[static_cast<std::size_t>(week)].days[static_cast<std::size_t>(row)];
            if (!cell) continue;
            ActivityHit hit;
            hit.cell = *cell;
            const int left = layout.originX + week * (layout.cell + layout.gap);
            const int top = layout.originY + 18 + row * (layout.cell + layout.gap);
            hit.rect = RECT{left, top, left + layout.cell, top + layout.cell};
            layout.hits.push_back(hit);
        }
    }
    const int legendY = layout.originY + 18 + 7 * (layout.cell + layout.gap) + 14;
    layout.height = legendY + layout.cell + 40;
    return layout;
}

double App::activityScale() const {
    RECT client{};
    GetClientRect(activityWindow_, &client);
    return static_cast<double>(std::max(1, static_cast<int>(client.right))) / static_cast<double>(std::max(1, activityLogicalWidth_));
}

POINT App::activityToLogical(POINT client) const {
    const double scale = activityScale();
    return {static_cast<int>(std::lround(client.x / scale)), static_cast<int>(std::lround(client.y / scale))};
}

void App::destroyActivityBitmap() {
    if (!activityBitmap_) return;
    DeleteObject(activityBitmap_);
    activityBitmap_ = nullptr;
    activityBits_ = nullptr;
    activityBmpW_ = 0;
    activityBmpH_ = 0;
}

void App::syncActivityWindowSize() {
    if (!activityWindow_) return;
    const ActivityLayout layout = layoutActivity();
    activityLogicalWidth_ = std::max(1, layout.width);
    activityLogicalHeight_ = std::max(1, layout.height);
    RECT window{};
    GetWindowRect(activityWindow_, &window);
    RECT client{};
    GetClientRect(activityWindow_, &client);
    int width = static_cast<int>(client.right - client.left);
    if (width <= 0) width = static_cast<int>(window.right - window.left);
    width = std::max(width, kActivityMinWindowWidth);
    const int height = std::max(1, static_cast<int>(std::lround(
        static_cast<double>(activityLogicalHeight_) * static_cast<double>(width) / static_cast<double>(activityLogicalWidth_))));
    if (window.right - window.left != width || window.bottom - window.top != height) {
        SetWindowPos(activityWindow_, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    setSuiteRole(activityWindow_, 1, kActivityMinWindowWidth, kActivityDefaultWidth,
                 static_cast<double>(activityLogicalHeight_) / activityLogicalWidth_);
}

void App::renderActivityBitmap() {
    const ActivityLayout layout = layoutActivity();
    activityLogicalWidth_ = std::max(1, layout.width);
    activityLogicalHeight_ = std::max(1, layout.height);
    destroyActivityBitmap();

    RECT client{};
    GetClientRect(activityWindow_, &client);
    const int renderScale = std::max(2, (std::max(1, static_cast<int>(client.right)) + activityLogicalWidth_ - 1) / activityLogicalWidth_);
    const int bmpW = activityLogicalWidth_ * renderScale;
    const int bmpH = activityLogicalHeight_ * renderScale;

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = bmpW;
    info.bmiHeader.biHeight = -bmpH;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    HDC windowDc = GetDC(activityWindow_);
    activityBitmap_ = CreateDIBSection(windowDc, &info, DIB_RGB_COLORS, &activityBits_, nullptr, 0);
    HDC mem = CreateCompatibleDC(windowDc);
    const auto oldBmp = SelectObject(mem, activityBitmap_);
    const int scale = renderScale;
    HFONT valueFont = CreateFontW(-15 * scale, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT labelFont = CreateFontW(-11 * scale, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    auto scaled = [scale](RECT rect) {
        return RECT{rect.left * scale, rect.top * scale, rect.right * scale, rect.bottom * scale};
    };

    RECT full{0, 0, bmpW, bmpH};
    HBRUSH background = CreateSolidBrush(kActivityBackground);
    FillRect(mem, &full, background);
    DeleteObject(background);
    SetBkMode(mem, TRANSPARENT);

    const wchar_t* statLabels[] = {
        L"Lifetime tokens",
        L"Peak tokens per day",
        L"Longest streak",
        L"Current streak",
    };
    const std::wstring statValues[] = {
        formatTokenCount(layout.stats.lifetimeTokens),
        formatTokenCount(layout.stats.peakTokensPerDay),
        std::format(L"{} day{}", layout.stats.longestStreakDays, layout.stats.longestStreakDays == 1 ? L"" : L"s"),
        std::format(L"{} day{}", layout.stats.currentStreakDays, layout.stats.currentStreakDays == 1 ? L"" : L"s"),
    };
    const int statWidth = std::max(120, (layout.width - 32) / 4);
    const auto labelSelected = SelectObject(mem, labelFont);
    for (int index = 0; index < 4; ++index) {
        RECT label = scaled({16 + index * statWidth, 12, 16 + (index + 1) * statWidth - 8, 28});
        RECT value = scaled({16 + index * statWidth, 30, 16 + (index + 1) * statWidth - 8, 58});
        SetTextColor(mem, kActivityMuted);
        SelectObject(mem, labelFont);
        DrawTextW(mem, statLabels[index], -1, &label, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);
        SetTextColor(mem, kActivityText);
        SelectObject(mem, valueFont);
        DrawTextW(mem, statValues[index].c_str(), -1, &value, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);
    }

    SelectObject(mem, labelFont);
    SetTextColor(mem, kActivityMuted);
    const wchar_t* weekdays[] = {L"Sun", L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat"};
    for (int row = 0; row < 7; ++row) {
        RECT label = scaled({4, layout.originY + 18 + row * (layout.cell + layout.gap), layout.originX - 6,
                             layout.originY + 18 + row * (layout.cell + layout.gap) + layout.cell});
        DrawTextW(mem, weekdays[row], -1, &label, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);
    }
    for (std::size_t week = 0; week < layout.calendar.weeks.size(); ++week) {
        const auto& column = layout.calendar.weeks[week];
        if (column.monthLabel.empty()) continue;
        const auto labelText = wide(column.monthLabel);
        RECT label = scaled({
            layout.originX + static_cast<int>(week) * (layout.cell + layout.gap),
            layout.originY,
            layout.originX + static_cast<int>(week) * (layout.cell + layout.gap) + 48,
            layout.originY + 16,
        });
        DrawTextW(mem, labelText.c_str(), -1, &label, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);
    }
    for (const auto& hit : layout.hits) {
        const int level = std::clamp(hit.cell.level, 0, 4);
        RECT box = scaled(hit.rect);
        HBRUSH brush = CreateSolidBrush(kActivityGreenLevels[level]);
        FillRect(mem, &box, brush);
        DeleteObject(brush);
        if (activityHoverDay_ && *activityHoverDay_ == hit.cell.day) {
            const int thickness = std::max(1, scale / 2);
            HBRUSH frame = CreateSolidBrush(kActivityText);
            RECT top{box.left, box.top, box.right, box.top + thickness};
            RECT bottom{box.left, box.bottom - thickness, box.right, box.bottom};
            RECT left{box.left, box.top, box.left + thickness, box.bottom};
            RECT right{box.right - thickness, box.top, box.right, box.bottom};
            FillRect(mem, &top, frame);
            FillRect(mem, &bottom, frame);
            FillRect(mem, &left, frame);
            FillRect(mem, &right, frame);
            DeleteObject(frame);
        }
    }

    const int legendY = layout.originY + 18 + 7 * (layout.cell + layout.gap) + 14;
    RECT less = scaled({layout.originX, legendY, layout.originX + 36, legendY + layout.cell});
    DrawTextW(mem, L"Less", -1, &less, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);
    for (int level = 0; level < 5; ++level) {
        RECT swatch = scaled({
            layout.originX + 42 + level * (layout.cell + layout.gap),
            legendY,
            layout.originX + 42 + level * (layout.cell + layout.gap) + layout.cell,
            legendY + layout.cell,
        });
        HBRUSH brush = CreateSolidBrush(kActivityGreenLevels[level]);
        FillRect(mem, &swatch, brush);
        DeleteObject(brush);
    }
    RECT more = scaled({
        layout.originX + 42 + 5 * (layout.cell + layout.gap) + 8,
        legendY,
        layout.originX + 42 + 5 * (layout.cell + layout.gap) + 52,
        legendY + layout.cell,
    });
    DrawTextW(mem, L"More", -1, &more, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);
    const std::wstring yearTotal = layout.providerLabel.empty()
        ? std::format(L"{} tokens in the last year", formatTokenCount(layout.calendar.yearTokens))
        : std::format(L"{} — {} tokens in the last year", layout.providerLabel, formatTokenCount(layout.calendar.yearTokens));
    RECT year = scaled({more.right / scale + 8, legendY, layout.width - 16, legendY + layout.cell});
    DrawTextW(mem, yearTotal.c_str(), -1, &year, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);

    std::wstring readout = layout.providerLabel.empty()
        ? L"Point at a day to see its token count and date."
        : layout.providerLabel + L". Point at a day to see its token count and date.";
    if (activityHoverDay_) {
        const auto found = std::ranges::find_if(layout.hits, [&](const ActivityHit& hit) {
            return hit.cell.day == *activityHoverDay_;
        });
        if (found != layout.hits.end()) {
            readout = std::format(L"{} tokens on {}", formatTokenCount(found->cell.tokens), formatActivityDay(found->cell.day));
            if (!layout.providerLabel.empty()) readout += L" — " + layout.providerLabel;
        }
    }
    RECT readoutRect = scaled({16, legendY + layout.cell + 12, layout.width - 16, legendY + layout.cell + 34});
    SetTextColor(mem, kActivityText);
    SelectObject(mem, valueFont);
    DrawTextW(mem, readout.c_str(), -1, &readoutRect, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);

    SelectObject(mem, labelSelected);
    DeleteObject(valueFont);
    DeleteObject(labelFont);
    SelectObject(mem, oldBmp);
    DeleteDC(mem);
    ReleaseDC(activityWindow_, windowDc);
    activityBmpW_ = bmpW;
    activityBmpH_ = bmpH;
}

void App::paintActivity() {
    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(activityWindow_, &paint);
    RECT client{};
    GetClientRect(activityWindow_, &client);
    if (!activityBitmap_) renderActivityBitmap();
    if (activityBitmap_ && client.right > 0 && client.bottom > 0) {
        HDC mem = CreateCompatibleDC(dc);
        const auto oldBmp = SelectObject(mem, activityBitmap_);
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        StretchBlt(dc, 0, 0, client.right, client.bottom, mem, 0, 0, activityBmpW_, activityBmpH_, SRCCOPY);
        SelectObject(mem, oldBmp);
        DeleteDC(mem);
    }
    hypesuite::drawBorder(dc, client, hypesuite::windowScale(activityWindow_));
    EndPaint(activityWindow_, &paint);
}

void App::toggleActivity() {
    if (!activityWindow_) return;
    const bool visible = IsWindowVisible(activityWindow_) != FALSE;
    if (visible) {
        ShowWindow(activityWindow_, SW_HIDE);
        writeDword(L"ActivityVisible", 0);
        saveWindowFrame(activityWindow_, L"ActivityFrame");
        return;
    }
    syncActivityWindowSize();
    RECT rect{};
    GetWindowRect(activityWindow_, &rect);
    if (!MonitorFromRect(&rect, MONITOR_DEFAULTTONULL)) SetWindowPos(activityWindow_, nullptr, 30, 160, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    ShowWindow(activityWindow_, SW_SHOW);
    SetForegroundWindow(activityWindow_);
    writeDword(L"ActivityVisible", 1);
    saveWindowFrame(activityWindow_, L"ActivityFrame");
    if (floatingWindow_ && IsWindowVisible(floatingWindow_)) {
        POINT cursor{};
        if (GetCursorPos(&cursor)) {
            POINT client = cursor;
            ScreenToClient(floatingWindow_, &client);
            RECT bounds{};
            GetClientRect(floatingWindow_, &bounds);
            setActivityFocus(PtInRect(&bounds, client) ? activityFocusAt(client) : ActivityFocus{});
        }
    }
    destroyActivityBitmap();
    InvalidateRect(activityWindow_, nullptr, FALSE);
}

LRESULT App::onActivity(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == hypesuite::placeMessage()) {
        hypesuite::applyPlace(hwnd, lParam);
        destroyActivityBitmap();
        syncActivityWindowSize();
        InvalidateRect(hwnd, nullptr, FALSE);
        saveWindowFrame(hwnd, L"ActivityFrame");
        return 0;
    }
    switch (message) {
    case WM_DPICHANGED:
        rescueWindows();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT) {
            POINT cursor{};
            GetCursorPos(&cursor);
            ScreenToClient(hwnd, &cursor);
            if (const auto shape = hypesuite::cursorFor(hypesuite::edgesAt(hwnd, cursor))) {
                SetCursor(LoadCursorW(nullptr, shape));
                return TRUE;
            }
        }
        break;
    case WM_LBUTTONDOWN: {
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        POINT cursor{};
        GetCursorPos(&cursor);
        activityDrag_.begin(hwnd, cursor, hypesuite::edgesAt(hwnd, point));
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (activityDrag_.active() && (wParam & MK_LBUTTON)) {
            POINT cursor{};
            GetCursorPos(&cursor);
            if (const auto rect = activityDrag_.step(cursor, aspectSizing(hwnd, kActivityMinWindowWidth, activityLogicalWidth_, activityLogicalHeight_), kMonitorClickSlop)) {
                SetWindowPos(hwnd, nullptr, rect->left, rect->top, rect->right - rect->left, rect->bottom - rect->top, SWP_NOZORDER | SWP_NOACTIVATE);
            }
            return 0;
        }
        if (wParam & MK_LBUTTON) return 0;
        const ActivityLayout layout = layoutActivity();
        const POINT logical = activityToLogical(POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
        std::optional<CivilDay> hover;
        for (const auto& hit : layout.hits) {
            if (PtInRect(&hit.rect, logical)) {
                hover = hit.cell.day;
                break;
            }
        }
        if (hover != activityHoverDay_) {
            activityHoverDay_ = hover;
            destroyActivityBitmap();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        if (!activityTracking_) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
            activityTracking_ = TrackMouseEvent(&track) != FALSE;
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        activityTracking_ = false;
        if (activityHoverDay_) {
            activityHoverDay_.reset();
            destroyActivityBitmap();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONUP: {
        const bool wasResizing = activityDrag_.resizing();
        const bool moved = activityDrag_.end();
        if (moved) saveWindowFrame(hwnd, L"ActivityFrame");
        if (wasResizing && moved) {
            destroyActivityBitmap();
            syncActivityWindowSize();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
        activityDrag_.cancel();
        return 0;
    case WM_RBUTTONUP:
        showTrayMenu();
        return 0;
    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE) {
            ShowWindow(hwnd, SW_HIDE);
            writeDword(L"ActivityVisible", 0);
            return 0;
        }
        break;
    case WM_CLOSE:
        ShowWindow(hwnd, SW_HIDE);
        writeDword(L"ActivityVisible", 0);
        return 0;
    case WM_SIZE:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_PAINT:
        paintActivity();
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

std::wstring localClock(TimePoint at) {
    try {
        const std::chrono::zoned_time local{std::chrono::current_zone(), std::chrono::floor<std::chrono::minutes>(at)};
        return std::format(L"{:%H:%M}", local.get_local_time());
    } catch (const std::exception&) {
        return {};
    }
}

double distanceToSegment(double px, double py, const AgentsPoint& a, const AgentsPoint& b) {
    const double dx = b.x - a.x;
    const double dy = b.y - a.y;
    const double length = dx * dx + dy * dy;
    const double t = length > 0.0 ? std::clamp(((px - a.x) * dx + (py - a.y) * dy) / length, 0.0, 1.0) : 0.0;
    return std::hypot(px - (a.x + t * dx), py - (a.y + t * dy));
}

void App::recordAgentHistory(TimePoint at) {
    std::map<std::string, int> counts;
    for (const auto& provider : providers_) {
        for (const auto& row : monitorRowsFor(provider)) {
            if (const int agents = runningAgentsFor(provider, row.slot); agents > 0) {
                counts[utf8(provider.definition.id) + "/" + std::to_string(row.slot)] += agents;
            }
        }
    }
    const bool started = agentHistory_.record(at, std::move(counts));
    agentHistory_.prune(std::chrono::system_clock::now());
    if (started || std::chrono::system_clock::now() - agentHistorySavedAt_ >= kAgentHistorySaveInterval) saveAgentHistory();
    if (agentsWindow_ && IsWindowVisible(agentsWindow_)) {
        destroyAgentsBitmap();
        InvalidateRect(agentsWindow_, nullptr, FALSE);
    }
}

void App::saveAgentHistory() {
    writeString(L"AgentHistory", wide(serializeAgentHistory(agentHistory_)));
    agentHistorySavedAt_ = std::chrono::system_clock::now();
}

AgentsLayout App::layoutAgents() const {
    AgentsLayout layout;
    layout.to = std::chrono::system_clock::now();
    layout.from = layout.to - kAgentHistorySpan;
    const auto keys = agentHistory_.accounts(layout.from);
    std::vector<std::pair<std::string, std::vector<std::vector<AgentStep>>>> series;
    series.emplace_back(std::string{}, agentHistory_.runs({}, layout.from, layout.to));
    for (const auto& key : keys) series.emplace_back(key, agentHistory_.runs(key, layout.from, layout.to));
    for (const auto& [key, runs] : series) {
        for (const auto& run : runs) {
            for (const auto& step : run) layout.maxCount = std::max(layout.maxCount, step.count);
        }
    }
    const auto& segments = agentHistory_.segments();
    if (!segments.empty() && layout.to - segments.back().end <= kAgentHistoryGap) {
        int total = 0;
        for (const auto& [key, count] : segments.back().counts) total += count;
        layout.current = total;
    }
    const double left = kAgentsPlot.left;
    const double width = kAgentsPlot.right - kAgentsPlot.left;
    const double bottom = kAgentsPlot.bottom;
    const double height = kAgentsPlot.bottom - kAgentsPlot.top;
    const double span = std::chrono::duration<double>(layout.to - layout.from).count();
    const auto xOf = [&](TimePoint at) { return left + width * std::chrono::duration<double>(at - layout.from).count() / span; };
    const auto yOf = [&](int count) { return bottom - height * count / layout.maxCount; };
    for (std::size_t index = 0; index < series.size(); ++index) {
        const auto& [key, runs] = series[index];
        AgentsLine line;
        line.key = key;
        line.total = key.empty();
        line.color = line.total ? kAgentTotalLine : kAgentAccountLines[(index - 1) % std::size(kAgentAccountLines)];
        if (line.total) {
            line.label = L"Total";
        } else {
            const auto slash = key.find('/');
            const auto providerId = wide(key.substr(0, slash));
            const DWORD slot = static_cast<DWORD>(std::stoul(key.substr(slash + 1)));
            const auto found = std::ranges::find(providers_, providerId, [](const Provider& provider) { return provider.definition.id; });
            line.label = (found == providers_.end() ? providerId : found->definition.name) + L" — " + accountLabel(providerId, slot);
        }
        for (const auto& run : runs) {
            std::vector<AgentsPoint> points;
            points.push_back({xOf(run.front().at), yOf(run.front().count), run.front().count});
            for (std::size_t i = 1; i < run.size(); ++i) {
                const int held = run[i - 1].count;
                points.push_back({xOf(run[i].at), yOf(held), held});
                if (i + 1 < run.size() && run[i].count != held) points.push_back({xOf(run[i].at), yOf(run[i].count), run[i].count});
            }
            line.polylines.push_back(std::move(points));
        }
        layout.lines.push_back(std::move(line));
    }
    return layout;
}

void App::destroyAgentsBitmap() {
    if (!agentsBitmap_) return;
    DeleteObject(agentsBitmap_);
    agentsBitmap_ = nullptr;
    agentsBmpW_ = 0;
    agentsBmpH_ = 0;
}

void App::syncAgentsWindowSize(int width) {
    if (!agentsWindow_) return;
    width = std::max(width, kAgentsMinWindowWidth);
    const int height = std::max(1, width * kAgentsLogicalHeight / kAgentsLogicalWidth);
    SetWindowPos(agentsWindow_, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void App::renderAgentsBitmap() {
    destroyAgentsBitmap();
    const AgentsLayout layout = layoutAgents();
    RECT client{};
    GetClientRect(agentsWindow_, &client);
    const int scale = std::max(2, (std::max(1, static_cast<int>(client.right)) + kAgentsLogicalWidth - 1) / kAgentsLogicalWidth);
    const int bmpW = kAgentsLogicalWidth * scale;
    const int bmpH = kAgentsLogicalHeight * scale;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = bmpW;
    info.bmiHeader.biHeight = -bmpH;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    HDC windowDc = GetDC(agentsWindow_);
    void* bits = nullptr;
    agentsBitmap_ = CreateDIBSection(windowDc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    HDC mem = CreateCompatibleDC(windowDc);
    const auto oldBmp = SelectObject(mem, agentsBitmap_);
    HFONT titleFont = CreateFontW(-15 * scale, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT labelFont = CreateFontW(-11 * scale, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    const auto scaled = [scale](RECT rect) {
        return RECT{rect.left * scale, rect.top * scale, rect.right * scale, rect.bottom * scale};
    };
    RECT full{0, 0, bmpW, bmpH};
    HBRUSH background = CreateSolidBrush(kActivityBackground);
    FillRect(mem, &full, background);
    DeleteObject(background);
    SetBkMode(mem, TRANSPARENT);

    const auto oldFont = SelectObject(mem, titleFont);
    SetTextColor(mem, kActivityText);
    RECT title = scaled({16, 12, kAgentsLogicalWidth - 16, 34});
    DrawTextW(mem, L"Running agents — last 24 hours", -1, &title, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);
    if (layout.current) {
        const auto now = std::format(L"{} now", *layout.current);
        DrawTextW(mem, now.c_str(), -1, &title, DT_RIGHT | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);
    }

    SelectObject(mem, labelFont);
    SetTextColor(mem, kActivityMuted);
    const COLORREF grid = lerpColor(kActivityBackground, kActivityMuted, 0.22);
    HPEN gridPen = CreatePen(PS_SOLID, 1, grid);
    const auto oldPen = SelectObject(mem, gridPen);
    std::vector<int> ticks{0, layout.maxCount};
    if (layout.maxCount >= 2) ticks.insert(ticks.begin() + 1, (layout.maxCount + 1) / 2);
    for (const int tick : ticks) {
        const int y = kAgentsPlot.bottom - (kAgentsPlot.bottom - kAgentsPlot.top) * tick / layout.maxCount;
        MoveToEx(mem, kAgentsPlot.left * scale, y * scale, nullptr);
        LineTo(mem, kAgentsPlot.right * scale, y * scale);
        RECT label = scaled({0, y - 8, kAgentsPlot.left - 8, y + 8});
        const auto text = std::to_wstring(tick);
        DrawTextW(mem, text.c_str(), -1, &label, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);
    }
    for (int hours = 0; hours <= 24; hours += 6) {
        const int x = kAgentsPlot.left + (kAgentsPlot.right - kAgentsPlot.left) * hours / 24;
        MoveToEx(mem, x * scale, kAgentsPlot.top * scale, nullptr);
        LineTo(mem, x * scale, kAgentsPlot.bottom * scale);
        const auto text = hours == 24 ? std::wstring(L"now") : localClock(layout.from + std::chrono::hours{hours});
        RECT label = scaled({x - 40, kAgentsPlot.bottom + 6, x + 40, kAgentsPlot.bottom + 22});
        const UINT align = hours == 0 ? DT_LEFT : hours == 24 ? DT_RIGHT : DT_CENTER;
        if (hours == 0) label.left = x * scale;
        if (hours == 24) label.right = x * scale;
        DrawTextW(mem, text.c_str(), -1, &label, align | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);
    }
    SelectObject(mem, oldPen);
    DeleteObject(gridPen);

    const bool anyLine = std::ranges::any_of(layout.lines, [](const AgentsLine& line) { return !line.polylines.empty(); });
    if (!anyLine) {
        SetTextColor(mem, kActivityMuted);
        RECT empty = scaled(kAgentsPlot);
        DrawTextW(mem, L"No agent scans recorded yet. The graph fills in as agents are checked each minute.", -1, &empty,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);
    }
    // The total goes underneath, so an account carrying every agent still shows its own color on top.
    for (const auto& line : layout.lines) {
        const bool hovered = std::ranges::find(agentsHover_, line.key) != agentsHover_.end();
        const bool dimmed = !agentsHover_.empty() && !hovered;
        COLORREF color = dimmed ? lerpColor(line.color, kActivityBackground, 0.65) : line.color;
        // Logical widths: 2.5 for the total, 1.5 for an account, one more for a hovered line.
        const int width = (line.total ? 5 * scale : 3 * scale) / 2 + (hovered ? scale : 0);
        HPEN pen = CreatePen(PS_SOLID, std::max(1, width), color);
        const auto previous = SelectObject(mem, pen);
        for (const auto& polyline : line.polylines) {
            std::vector<POINT> points;
            points.reserve(polyline.size());
            for (const auto& point : polyline) {
                points.push_back({static_cast<LONG>(std::lround(point.x * scale)), static_cast<LONG>(std::lround(point.y * scale))});
            }
            if (points.size() >= 2) Polyline(mem, points.data(), static_cast<int>(points.size()));
        }
        SelectObject(mem, previous);
        DeleteObject(pen);
    }

    SelectObject(mem, oldFont);
    DeleteObject(titleFont);
    DeleteObject(labelFont);
    SelectObject(mem, oldBmp);
    DeleteDC(mem);
    ReleaseDC(agentsWindow_, windowDc);
    agentsBmpW_ = bmpW;
    agentsBmpH_ = bmpH;
}

void App::paintAgents() {
    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(agentsWindow_, &paint);
    RECT client{};
    GetClientRect(agentsWindow_, &client);
    if (!agentsBitmap_) renderAgentsBitmap();
    if (agentsBitmap_ && client.right > 0 && client.bottom > 0) {
        HDC mem = CreateCompatibleDC(dc);
        const auto oldBmp = SelectObject(mem, agentsBitmap_);
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        StretchBlt(dc, 0, 0, client.right, client.bottom, mem, 0, 0, agentsBmpW_, agentsBmpH_, SRCCOPY);
        SelectObject(mem, oldBmp);
        DeleteDC(mem);
    }
    hypesuite::drawBorder(dc, client, hypesuite::windowScale(agentsWindow_));
    EndPaint(agentsWindow_, &paint);
}

void App::toggleAgents() {
    if (!agentsWindow_) return;
    if (IsWindowVisible(agentsWindow_)) {
        ShowWindow(agentsWindow_, SW_HIDE);
        SendMessageW(agentsTooltip_, TTM_TRACKACTIVATE, FALSE, 0);
        writeDword(L"AgentsVisible", 0);
        saveWindowFrame(agentsWindow_, L"AgentsFrame");
        return;
    }
    RECT rect{};
    GetWindowRect(agentsWindow_, &rect);
    if (!MonitorFromRect(&rect, MONITOR_DEFAULTTONULL)) SetWindowPos(agentsWindow_, nullptr, 60, 200, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    destroyAgentsBitmap();
    ShowWindow(agentsWindow_, SW_SHOW);
    SetForegroundWindow(agentsWindow_);
    writeDword(L"AgentsVisible", 1);
    saveWindowFrame(agentsWindow_, L"AgentsFrame");
    InvalidateRect(agentsWindow_, nullptr, FALSE);
}

// Names every line within reach of the pointer, with its count there, in a tooltip that follows the pointer.
void App::updateAgentsHover(POINT client) {
    RECT bounds{};
    GetClientRect(agentsWindow_, &bounds);
    const double toLogical = static_cast<double>(kAgentsLogicalWidth) / std::max(1, static_cast<int>(bounds.right));
    const double x = client.x * toLogical;
    const double y = client.y * toLogical;
    const AgentsLayout layout = layoutAgents();
    std::vector<std::string> hover;
    std::wstring text;
    for (const auto& line : layout.lines) {
        double best = kAgentLineHit;
        std::optional<int> count;
        for (const auto& polyline : line.polylines) {
            for (std::size_t i = 1; i < polyline.size(); ++i) {
                const double distance = distanceToSegment(x, y, polyline[i - 1], polyline[i]);
                if (distance <= best) {
                    best = distance;
                    count = polyline[i].count;
                }
            }
        }
        if (!count) continue;
        hover.push_back(line.key);
        if (!text.empty()) text += L"\r\n";
        text += std::format(L"{}: {} agent{}", line.label, *count, *count == 1 ? L"" : L"s");
    }
    if (!text.empty()) {
        const double fraction = std::clamp((x - kAgentsPlot.left) / (kAgentsPlot.right - kAgentsPlot.left), 0.0, 1.0);
        const auto at = layout.from + std::chrono::duration_cast<TimePoint::duration>(
            std::chrono::duration<double>(fraction * std::chrono::duration<double>(kAgentHistorySpan).count()));
        text = localClock(at) + L"\r\n" + text;
    }
    if (hover != agentsHover_) {
        agentsHover_ = std::move(hover);
        destroyAgentsBitmap();
        InvalidateRect(agentsWindow_, nullptr, FALSE);
    }
    if (text.empty()) {
        SendMessageW(agentsTooltip_, TTM_TRACKACTIVATE, FALSE, 0);
        agentsTooltipText_.clear();
        return;
    }
    TOOLINFOW info{sizeof(info)};
    info.hwnd = agentsWindow_;
    info.uId = 1;
    if (text != agentsTooltipText_) {
        agentsTooltipText_ = std::move(text);
        info.lpszText = agentsTooltipText_.data();
        SendMessageW(agentsTooltip_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&info));
    }
    POINT screen = client;
    ClientToScreen(agentsWindow_, &screen);
    SendMessageW(agentsTooltip_, TTM_TRACKPOSITION, 0, MAKELPARAM(screen.x + 14, screen.y + 18));
    SendMessageW(agentsTooltip_, TTM_TRACKACTIVATE, TRUE, reinterpret_cast<LPARAM>(&info));
}

LRESULT App::onAgents(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == hypesuite::placeMessage()) {
        hypesuite::applyPlace(hwnd, lParam);
        RECT rect{};
        GetWindowRect(hwnd, &rect);
        syncAgentsWindowSize(rect.right - rect.left);
        destroyAgentsBitmap();
        InvalidateRect(hwnd, nullptr, FALSE);
        saveWindowFrame(hwnd, L"AgentsFrame");
        return 0;
    }
    switch (message) {
    case WM_DPICHANGED:
        rescueWindows();
        return 0;
    case WM_CREATE: {
        agentsTooltip_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                                         CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, hwnd, nullptr, instance_, nullptr);
        TOOLINFOW info{sizeof(info)};
        info.uFlags = TTF_TRACK | TTF_ABSOLUTE;
        info.hwnd = hwnd;
        info.uId = 1;
        info.lpszText = const_cast<wchar_t*>(L"");
        SendMessageW(agentsTooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&info));
        SendMessageW(agentsTooltip_, TTM_SETMAXTIPWIDTH, 0, 420);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT) {
            POINT cursor{};
            GetCursorPos(&cursor);
            ScreenToClient(hwnd, &cursor);
            if (const auto shape = hypesuite::cursorFor(hypesuite::edgesAt(hwnd, cursor))) {
                SetCursor(LoadCursorW(nullptr, shape));
                return TRUE;
            }
        }
        break;
    case WM_LBUTTONDOWN: {
        const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        POINT cursor{};
        GetCursorPos(&cursor);
        SendMessageW(agentsTooltip_, TTM_TRACKACTIVATE, FALSE, 0);
        agentsDrag_.begin(hwnd, cursor, hypesuite::edgesAt(hwnd, point));
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (agentsDrag_.active() && (wParam & MK_LBUTTON)) {
            POINT cursor{};
            GetCursorPos(&cursor);
            if (const auto rect = agentsDrag_.step(cursor, aspectSizing(hwnd, kAgentsMinWindowWidth, kAgentsLogicalWidth, kAgentsLogicalHeight), kMonitorClickSlop)) {
                SetWindowPos(hwnd, nullptr, rect->left, rect->top, rect->right - rect->left, rect->bottom - rect->top, SWP_NOZORDER | SWP_NOACTIVATE);
            }
            return 0;
        }
        if (wParam & MK_LBUTTON) return 0;
        updateAgentsHover({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
        if (!agentsTracking_) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
            agentsTracking_ = TrackMouseEvent(&track) != FALSE;
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        agentsTracking_ = false;
        SendMessageW(agentsTooltip_, TTM_TRACKACTIVATE, FALSE, 0);
        agentsTooltipText_.clear();
        if (!agentsHover_.empty()) {
            agentsHover_.clear();
            destroyAgentsBitmap();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONUP: {
        const bool wasResizing = agentsDrag_.resizing();
        const bool moved = agentsDrag_.end();
        if (moved) saveWindowFrame(hwnd, L"AgentsFrame");
        if (wasResizing && moved) {
            destroyAgentsBitmap();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
        agentsDrag_.cancel();
        return 0;
    case WM_RBUTTONUP:
        showTrayMenu();
        return 0;
    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE) {
            toggleAgents();
            return 0;
        }
        break;
    case WM_CLOSE:
        if (IsWindowVisible(hwnd)) toggleAgents();
        return 0;
    case WM_SIZE:
        destroyAgentsBitmap();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_PAINT:
        paintAgents();
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

short* App::beginSound(int sampleRate, int samples) {
    const DWORD dataBytes = static_cast<DWORD>(samples) * sizeof(short);
    // SND_ASYNC keeps reading this buffer, so stop any sound still playing from it before it is replaced.
    PlaySoundW(nullptr, nullptr, 0);
    soundBuffer_.assign(44 + dataBytes, 0);
    auto put16 = [&](std::size_t offset, WORD value) { memcpy(soundBuffer_.data() + offset, &value, sizeof(value)); };
    auto put32 = [&](std::size_t offset, DWORD value) { memcpy(soundBuffer_.data() + offset, &value, sizeof(value)); };
    memcpy(soundBuffer_.data(), "RIFF", 4); put32(4, 36 + dataBytes); memcpy(soundBuffer_.data() + 8, "WAVEfmt ", 8);
    put32(16, 16); put16(20, 1); put16(22, 1); put32(24, static_cast<DWORD>(sampleRate)); put32(28, static_cast<DWORD>(sampleRate * 2));
    put16(32, 2); put16(34, 16); memcpy(soundBuffer_.data() + 36, "data", 4); put32(40, dataBytes);
    return reinterpret_cast<short*>(soundBuffer_.data() + 44);
}

void App::playTone(bool reset) {
    if (!readDword(L"SoundsEnabled", 1)) return;
    const int volume = std::clamp<int>(readDword(L"SoundVolume", 60), 0, 100);
    if (volume == 0) return;
    constexpr int sampleRate = 22050;
    const int durationMs = reset ? 300 : 190;
    const int samples = sampleRate * durationMs / 1000;
    auto* output = beginSound(sampleRate, samples);
    for (int index = 0; index < samples; ++index) {
        const double seconds = static_cast<double>(index) / sampleRate;
        double frequency = reset && index > sampleRate * 0.15 ? 880.0 : (reset ? 660.0 : 430.0);
        const bool silence = reset && index > sampleRate * 0.11 && index < sampleRate * 0.15;
        const double envelope = std::min(1.0, index / 220.0) * std::min(1.0, (samples - index) / 440.0);
        output[index] = silence ? 0 : static_cast<short>(std::sin(6.283185307 * frequency * seconds) * 9000 * volume / 100.0 * envelope);
    }
    PlaySoundW(reinterpret_cast<LPCWSTR>(soundBuffer_.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

void App::playAlarm() {
    if (!readDword(L"SoundsEnabled", 1)) return;
    const int volume = std::clamp<int>(readDword(L"SoundVolume", 60), 0, 100);
    if (volume == 0) return;
    constexpr int sampleRate = 22050;
    constexpr int durationMs = 2000;
    const int samples = sampleRate * durationMs / 1000;
    auto* output = beginSound(sampleRate, samples);
    const int group = sampleRate * 666 / 1000;
    const int beep = sampleRate * 140 / 1000;
    const int gap = sampleRate * 70 / 1000;
    for (int index = 0; index < samples; ++index) {
        const int pos = index % group;
        int into = -1;
        double frequency = 0.0;
        if (pos < beep) {
            frequency = 740.0;
            into = pos;
        } else if (pos >= beep + gap && pos < beep + gap + beep) {
            frequency = 988.0;
            into = pos - beep - gap;
        }
        if (into < 0) continue;
        const double seconds = static_cast<double>(index) / sampleRate;
        const double envelope = std::min(1.0, into / 60.0) * std::min(1.0, (beep - into) / 90.0);
        output[index] = static_cast<short>(std::sin(6.283185307 * frequency * seconds) * 8000 * volume / 100.0 * envelope);
    }
    PlaySoundW(reinterpret_cast<LPCWSTR>(soundBuffer_.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

void App::playWarning() {
    playTone(false);
}

void App::playReset() {
    playTone(true);
}

void App::startRowFlash(const std::string& providerId, RowFlash kind) {
    if (rowFlashUntil_.size() < providers_.size()) rowFlashUntil_.resize(providers_.size());
    if (rowFlashAlarm_.size() < providers_.size()) rowFlashAlarm_.resize(providers_.size());
    for (std::size_t index = 0; index < providers_.size(); ++index) {
        if (providers_[index].snapshot.id != providerId) continue;
        rowFlashUntil_[index] = GetTickCount64() + kResetFlashMs;
        rowFlashAlarm_[index] = kind == RowFlash::Alarm;
        destroyMonitorBitmap();
        InvalidateRect(floatingWindow_, nullptr, FALSE);
        tickRowFlashes();
        return;
    }
}

void App::tickRowFlashes() {
    const ULONGLONG now = GetTickCount64();
    bool any = false;
    bool expired = false;
    ULONGLONG next = 0;
    for (std::size_t index = 0; index < rowFlashUntil_.size(); ++index) {
        auto& until = rowFlashUntil_[index];
        if (until == 0) continue;
        if (until <= now) {
            until = 0;
            if (index < rowFlashAlarm_.size()) rowFlashAlarm_[index] = 0;
            expired = true;
            continue;
        }
        any = true;
        if (next == 0 || until < next) next = until;
    }
    if (expired) {
        destroyMonitorBitmap();
        InvalidateRect(floatingWindow_, nullptr, FALSE);
    }
    if (any) {
        SetTimer(trayWindow_, kFlashTimer, static_cast<UINT>(std::max<ULONGLONG>(next - now, 16)), nullptr);
    } else {
        KillTimer(trayWindow_, kFlashTimer);
    }
}

LRESULT App::onFloating(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == hypesuite::placeMessage()) {
        hypesuite::applyPlace(hwnd, lParam);
        destroyMonitorBitmap();
        syncFloatingWindowSize();
        InvalidateRect(hwnd, nullptr, FALSE);
        saveWindowFrame(hwnd, L"MonitorFrame");
        return 0;
    }
    switch (message) {
    case WM_DPICHANGED:
        rescueWindows();
        return 0;
    case WM_CREATE: {
        tooltip_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                                   CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, hwnd, nullptr, instance_, nullptr);
        TOOLINFOW info{sizeof(info)};
        info.uFlags = TTF_TRACK | TTF_ABSOLUTE;
        info.hwnd = hwnd;
        info.uId = 1;
        info.lpszText = const_cast<wchar_t*>(L"");
        SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&info));
        SendMessageW(tooltip_, TTM_SETMAXTIPWIDTH, 0, 420);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_TIMER:
        if (wParam == kActivityTimer) {
            KillTimer(hwnd, kActivityTimer);
            destroyMonitorBitmap();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_PAINT: paintFloating(); return 0;
    case WM_SIZE:
        // A new width lays the bars out again at the same text size.
        destroyMonitorBitmap();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT) {
            POINT cursor{};
            GetCursorPos(&cursor);
            ScreenToClient(hwnd, &cursor);
            if (const auto shape = hypesuite::cursorFor(hypesuite::edgesAt(hwnd, cursor))) {
                SetCursor(LoadCursorW(nullptr, shape));
                return TRUE;
            }
            if (authenticationFailedAt(cursor)) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
        }
        break;
    case WM_LBUTTONDOWN: {
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        POINT cursor{};
        GetCursorPos(&cursor);
        floatingDrag_.begin(hwnd, cursor, hypesuite::edgesAt(hwnd, point));
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        setActivityFocus(activityFocusAt(point));
        setMonitorHover(floatingDrag_.active() ? std::nullopt : monitorBlockAt(point));
        if (floatingDrag_.active() && (wParam & MK_LBUTTON)) {
            POINT cursor{};
            GetCursorPos(&cursor);
            const int minWidth = hypesuite::roundAway(kMonitorMinWindowWidth * hypesuite::windowScale(hwnd));
            const hypesuite::Sizing sizing{hypesuite::Kind::Content, minWidth, 1, static_cast<double>(naturalWidth_), static_cast<double>(logicalHeight_)};
            if (const auto rect = floatingDrag_.step(cursor, sizing, kMonitorClickSlop)) {
                SetWindowPos(hwnd, nullptr, rect->left, rect->top, rect->right - rect->left, rect->bottom - rect->top, SWP_NOZORDER | SWP_NOACTIVATE);
            }
        } else if (!(wParam & MK_LBUTTON)) {
            activateTooltip(point);
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&track);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        setActivityFocus({});
        setMonitorHover(std::nullopt);
        SendMessageW(tooltip_, TTM_TRACKACTIVATE, FALSE, 0);
        return 0;
    case WM_LBUTTONUP: {
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        setActivityFocus(activityFocusAt(point));
        const bool wasResizing = floatingDrag_.resizing();
        const bool moved = floatingDrag_.end();
        if (moved) saveWindowFrame(hwnd, L"MonitorFrame");
        if (wasResizing && moved) {
            destroyMonitorBitmap();
            syncFloatingWindowSize();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        if (!moved && !wasResizing) handleMonitorClick(point);
        return 0;
    }
    case WM_CAPTURECHANGED:
        floatingDrag_.cancel();
        return 0;
    case WM_LBUTTONDBLCLK: {
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        if (authenticationFailedAt(point)) return 0;
        const auto* found = hitAt(point);
        if (found) showOptions(found->provider);
        else showOptions();
        return 0;
    }
    case WM_RBUTTONUP: {
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        const auto* found = hitAt(point);
        if (!found) { showTrayMenu(); return 0; }
        const auto index = found->provider;
        ClientToScreen(hwnd, &point);
        showAccountMenu(index, point);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT App::onOptions(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE: return 0;
    case WM_SIZE: layoutOptions(LOWORD(lParam), HIWORD(lParam)); return 0;
    case WM_CLOSE:
        persistGoogleClientSecretField();
        ShowWindow(hwnd, SW_HIDE);
        return 0;
    case WM_NOTIFY:
        if (reinterpret_cast<NMHDR*>(lParam)->idFrom == IdTab && reinterpret_cast<NMHDR*>(lParam)->code == TCN_SELCHANGE) {
            persistGoogleClientSecretField();
            selectedProvider_ = static_cast<std::size_t>(TabCtrl_GetCurSel(tab_));
            updateOptions();
        }
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IdAddAccount: addAccount(); return 0;
        case IdAccounts: {
            POINT point{}; GetCursorPos(&point);
            showAccountMenu(selectedProvider_, point); return 0;
        }
        case IdRotateAccounts:
            writeDword((L"Provider." + providers_[selectedProvider_].definition.id + L".RotateAccounts").c_str(), Button_GetCheck(rotateAccounts_) == BST_CHECKED);
            return 0;
        case IdLogin:
            connectProvider(); return 0;
        case IdEnabled: {
            auto& provider = providers_[selectedProvider_];
            provider.snapshot.enabled = Button_GetCheck(enabled_) == BST_CHECKED;
            writeDword((L"Provider." + provider.definition.id + L".Enabled").c_str(), provider.snapshot.enabled);
            if (provider.snapshot.enabled && provider.connected) refresh();
            updateAll();
            return 0;
        }
        case IdRefresh: refresh(true); return 0;
        case IdDisconnect:
            if (refreshing_ || signInInProgress_ || autoReauthBusy_) return 0;
            CredentialStore::remove(providers_[selectedProvider_].definition.id);
            writeDword((accountSetting(providers_[selectedProvider_].definition.id) + L".UseOfficialCli").c_str(), 0);
            providers_[selectedProvider_].snapshot.enabled = false;
            writeDword((L"Provider." + providers_[selectedProvider_].definition.id + L".Enabled").c_str(), 0);
            markOfficialLogin(providers_[selectedProvider_].definition.id, false);
            if (selectedProvider_ < autoReauthTried_.size()) autoReauthTried_[selectedProvider_] = 0;
            providers_[selectedProvider_].connected = false;
            {
                const std::wstring prefix = accountSetting(providers_[selectedProvider_].definition.id);
                deleteSetting((prefix + L".SelectionSync").c_str());
                deleteSetting((prefix + L".ExhaustedUntil").c_str());
                deleteSetting((prefix + L".Identity").c_str());
                deleteSetting((prefix + L".Organization").c_str());
                deleteSetting((prefix + L".DisplayName").c_str());
                clearSelectedUsageState(providers_[selectedProvider_]);
                providers_[selectedProvider_].snapshot.rateLimitStreak = 0;
                for (const auto& metric : providers_[selectedProvider_].snapshot.metrics) {
                    for (const auto* field : {L"UsedMicros", L"CapacityMicros", L"RemainingMicros", L"ObservedUnix", L"ResetUnix", L"Currency", L"DrawdownUnix", L"Unit", L"Payg"})
                        deleteSetting((prefix + L"." + std::to_wstring(static_cast<int>(metric.kind)) + L"." + field).c_str());
                }
                deleteSetting((prefix + L".BalanceMicros").c_str());
                deleteSetting((prefix + L".ObservedUnix").c_str());
                deleteSetting((prefix + L".Currency").c_str());
            }
            for (auto& metric : providers_[selectedProvider_].snapshot.metrics) metric = initialMetric(providers_[selectedProvider_].definition.id, metric.kind);
            updateAll();
            return 0;
        case IdSounds: writeDword(L"SoundsEnabled", Button_GetCheck(sounds_) == BST_CHECKED); return 0;
        case IdAlwaysOnTop: {
            const bool top = Button_GetCheck(alwaysOnTop_) == BST_CHECKED;
            writeDword(L"AlwaysOnTop", top);
            SetWindowPos(floatingWindow_, top ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            if (activityWindow_) {
                SetWindowPos(activityWindow_, top ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
            if (agentsWindow_) {
                SetWindowPos(agentsWindow_, top ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
            return 0;
        }
        case IdLaunchAtLogin: {
            const bool enabled = Button_GetCheck(launchAtLogin_) == BST_CHECKED;
            if (!setLaunchAtLogin(enabled)) {
                Button_SetCheck(launchAtLogin_, enabled ? BST_UNCHECKED : BST_CHECKED);
                MessageBoxW(hwnd, L"Windows rejected the launch-at-login change.", kAppName, MB_ICONWARNING);
            }
            return 0;
        }
        case IdSyncCliTokens: {
            const bool enabled = Button_GetCheck(syncCliTokens_) == BST_CHECKED;
            writeDword(L"TokenSyncAsked", 1);
            writeDword(L"TokenSyncEnabled", enabled ? 1 : 0);
            if (enabled) reloadCliConnections();
            return 0;
        }
        case IdSyncWslTokens: {
            const bool enabled = Button_GetCheck(syncWslTokens_) == BST_CHECKED;
            writeDword(L"WslTokenSyncEnabled", enabled ? 1 : 0);
            if (enabled) discoverAndBuildWslControls(true);
            else syncWslControlVisibility();
            {
                RECT client{};
                GetClientRect(hwnd, &client);
                layoutOptions(client.right, client.bottom);
            }
            reloadCliConnections();
            return 0;
        }
        case IdPreviewWarning: playWarning(); return 0;
        case IdPreviewReset: playReset(); return 0;
        case IdClose:
            persistGoogleClientSecretField();
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        case IdGoogleClientSecret:
            if (HIWORD(wParam) == EN_KILLFOCUS) persistGoogleClientSecretField();
            return 0;
        case IdInterval:
            if (HIWORD(wParam) == EN_KILLFOCUS) {
                wchar_t value[16]{}; GetWindowTextW(interval_, value, static_cast<int>(std::size(value)));
                const DWORD minutes = std::clamp<DWORD>(wcstoul(value, nullptr, 10), 1, 1440);
                writeDword(L"PollingMinutes", minutes);
                armPollTimer();
                SetWindowTextW(interval_, std::to_wstring(minutes).c_str());
            }
            return 0;
        case IdThreshold:
            if (HIWORD(wParam) == EN_KILLFOCUS) {
                wchar_t value[32]{}; GetWindowTextW(threshold_, value, static_cast<int>(std::size(value)));
                const double dollars = std::clamp(wcstod(value, nullptr), 0.0, 1000000.0);
                const std::wstring name = L"Provider." + providers_[selectedProvider_].definition.id + L".ThresholdCents";
                writeDword(name.c_str(), static_cast<DWORD>(std::lround(dollars * 100.0)));
                for (auto& metric : providers_[selectedProvider_].snapshot.metrics) {
                    if (metric.kind == MetricKind::ApiCredit) metric.lowBalanceThreshold = dollars;
                }
                for (auto& account : providers_[selectedProvider_].monitorAccounts) {
                    for (auto& metric : account.snapshot.metrics) {
                        if (metric.kind == MetricKind::ApiCredit) metric.lowBalanceThreshold = dollars;
                    }
                }
            }
            return 0;
        case IdCreditBarFull:
            if (HIWORD(wParam) == EN_KILLFOCUS) {
                wchar_t value[32]{}; GetWindowTextW(creditBarFull_, value, static_cast<int>(std::size(value)));
                const double dollars = std::clamp(wcstod(value, nullptr), 0.01, 1000000.0);
                const std::wstring name = L"Provider." + providers_[selectedProvider_].definition.id + L".CreditBarFullCents";
                writeDword(name.c_str(), static_cast<DWORD>(std::lround(dollars * 100.0)));
                SetWindowTextW(creditBarFull_, std::format(L"{:.2f}", dollars).c_str());
                for (auto& metric : providers_[selectedProvider_].snapshot.metrics) {
                    if (metric.kind == MetricKind::ApiCredit) metric.barFullAmount = dollars;
                }
                for (auto& account : providers_[selectedProvider_].monitorAccounts) {
                    for (auto& metric : account.snapshot.metrics) {
                        if (metric.kind == MetricKind::ApiCredit) metric.barFullAmount = dollars;
                    }
                }
                updateAll();
            }
            return 0;
        default: {
            const int index = LOWORD(wParam) - IdWslUserFirst;
            const auto wslHomes = cachedWslHomes();
            if (index >= 0 && static_cast<std::size_t>(index) < wslUserChecks_.size()
                && static_cast<std::size_t>(index) < wslHomes->size()) {
                const auto& home = (*wslHomes)[static_cast<std::size_t>(index)];
                writeDword(wide(wslUserSettingKey(utf8(home.distro), utf8(home.user))).c_str(),
                           Button_GetCheck(wslUserChecks_[static_cast<std::size_t>(index)]) == BST_CHECKED ? 1 : 0);
                reloadCliConnections();
                return 0;
            }
            break;
        }
        }
        break;
    case WM_HSCROLL:
        if (reinterpret_cast<HWND>(lParam) == volume_) writeDword(L"SoundVolume", static_cast<DWORD>(SendMessageW(volume_, TBM_GETPOS, 0, 0)));
        return 0;
    case WM_DRAWITEM: {
        const auto* draw = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
        if (draw->CtlID != IdTab) break;
        HBRUSH brush = CreateSolidBrush((draw->itemState & ODS_SELECTED) ? RGB(54, 58, 68) : RGB(38, 41, 48));
        FillRect(draw->hDC, &draw->rcItem, brush);
        DeleteObject(brush);
        TCITEMW item{TCIF_TEXT};
        wchar_t label[80]{};
        item.pszText = label;
        item.cchTextMax = static_cast<int>(std::size(label));
        TabCtrl_GetItem(tab_, static_cast<int>(draw->itemID), &item);
        SetBkMode(draw->hDC, TRANSPARENT);
        SetTextColor(draw->hDC, RGB(232, 233, 236));
        RECT textRect = draw->rcItem;
        DrawTextW(draw->hDC, label, -1, &textRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);
        return TRUE;
    }
    case WM_CTLCOLORSTATIC:
        SetBkMode(reinterpret_cast<HDC>(wParam), TRANSPARENT);
        SetTextColor(reinterpret_cast<HDC>(wParam), RGB(232, 233, 236));
        return reinterpret_cast<LRESULT>(darkBrush_);
    case WM_CTLCOLOREDIT:
        SetBkColor(reinterpret_cast<HDC>(wParam), RGB(45, 48, 56));
        SetTextColor(reinterpret_cast<HDC>(wParam), RGB(232, 233, 236));
        return reinterpret_cast<LRESULT>(editBrush_);
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT App::onTray(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (taskbarCreatedMessage_ && message == taskbarCreatedMessage_) {
        updateTrayIcon();
        return 0;
    }
    switch (message) {
    case kUsageRateLimitedMessage: {
        std::unique_ptr<UsageRateLimitNotice> notice(reinterpret_cast<UsageRateLimitNotice*>(lParam));
        if (notice->index >= providers_.size()) return 0;
        auto& provider = providers_[notice->index];
        const auto row = std::ranges::find(provider.monitorAccounts, notice->slot, &MonitorAccount::slot);
        if (row == provider.monitorAccounts.end()) return 0;
        row->snapshot.rateLimitedUntil = notice->until;
        row->snapshot.rateLimitStreak = notice->streak;
        markUsageRateLimited(row->snapshot, provider.definition.id);
        saveUsageCooldown(provider.definition.id, notice->slot, row->snapshot);
        if (notice->slot == activeAccount(provider.definition.id)) provider.snapshot = row->snapshot;
        updateAll();
        return 0;
    }
    case kAgentScanMessage: {
        std::unique_ptr<AgentScanResult> completed(reinterpret_cast<AgentScanResult*>(lParam));
        auto counts = completed->scanned ? std::move(completed->counts) : std::vector<RunningAgentCount>{};
        const auto same = [](const RunningAgentCount& left, const RunningAgentCount& right) {
            return left.providerId == right.providerId && left.accountId == right.accountId && left.count == right.count;
        };
        if (!std::ranges::equal(counts, runningAgents_, same)) {
            runningAgents_ = std::move(counts);
            destroyMonitorBitmap();
            syncFloatingWindowSize();
            InvalidateRect(floatingWindow_, nullptr, FALSE);
        }
        if (completed->scanned) recordAgentHistory(completed->at);
        return 0;
    }
    case kSessionLogMessage: {
        std::unique_ptr<SessionScanResult> completed(reinterpret_cast<SessionScanResult*>(lParam));
        if (!completed->scanned) return 0;
        claudeLinks_ = completed->claudeLinks;
        claudeSlots_ = completed->claudeSlots;
        bool historyChanged = false;
        std::vector<LocalSessionImport> others;
        for (const auto& import : completed->imports) {
            if (import.providerId == "anthropic") continue;
            others.push_back(LocalSessionImport{import.providerId, std::string(kLocalSessionAccount), import.days});
        }
        if (replaceImportedDailyTokensKeepingTotals(activityHistory_, others, std::nullopt, completed->duplicates)) historyChanged = true;
        const auto claude = assignClaudeSessionImports(completed->imports, completed->claudeLinks, completed->claudeSlots);
        if (replaceImportedDailyTokensKeepingTotals(activityHistory_, claude, std::nullopt, completed->duplicates)) historyChanged = true;
        // New tokens in an account's local Claude logs are drawdown even when its usage endpoint gave no new numbers.
        const auto drawing = accountsWithNewLocalTokens(claudeLocalTotals_, claude);
        const auto anthropic = std::ranges::find_if(providers_, [](const Provider& p) { return p.definition.id == L"anthropic"; });
        if (!drawing.empty() && anthropic != providers_.end()) {
            const auto now = std::chrono::system_clock::now();
            const DWORD active = activeAccount(anthropic->definition.id);
            for (auto& account : anthropic->monitorAccounts) {
                if (std::ranges::find(drawing, std::to_string(account.slot)) == drawing.end()) continue;
                markLocalDrawdown(account.snapshot, now);
                if (account.slot == active) markLocalDrawdown(anthropic->snapshot, now);
                for (const auto& metric : account.snapshot.metrics) {
                    if (!metric.lastDrawdownAt || *metric.lastDrawdownAt != now) continue;
                    const std::wstring prefix = accountSettingFor(anthropic->definition.id, account.slot) + L"." + std::to_wstring(static_cast<int>(metric.kind));
                    writeQword((prefix + L".DrawdownUnix").c_str(), static_cast<ULONGLONG>(std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count()));
                }
            }
            updateAll();
        }
        if (historyChanged) {
            writeString(L"ActivityHistory", wide(serializeTokenHistory(activityHistory_)));
            destroyActivityBitmap();
            if (activityWindow_) InvalidateRect(activityWindow_, nullptr, FALSE);
        }
        return 0;
    }
    case kRefreshCompleteMessage: {
        std::unique_ptr<std::vector<RefreshResult>> completed(reinterpret_cast<std::vector<RefreshResult>*>(lParam));
        for (auto& result : *completed) {
            if (result.index >= providers_.size()) continue;
            auto& provider = providers_[result.index];
            result.snapshot.enabled = provider.snapshot.enabled;
            const auto row = std::ranges::find_if(provider.monitorAccounts, [&](const MonitorAccount& account) { return account.slot == result.slot; });
            // A local-log drawdown found while this poll was in flight is newer than the poll's starting copy.
            if (row != provider.monitorAccounts.end()) keepLaterDrawdowns(result.snapshot, row->snapshot);
            if (result.active) {
                keepLaterDrawdowns(result.snapshot, provider.snapshot);
                provider.snapshot = result.snapshot;
            }
            if (row != provider.monitorAccounts.end()) row->snapshot = result.snapshot;
            saveUsageCooldown(provider.definition.id, result.slot, result.snapshot);
            for (const auto& metric : result.snapshot.metrics) {
                const std::wstring prefix = accountSettingFor(provider.definition.id, result.slot) + L"." + std::to_wstring(static_cast<int>(metric.kind));
                // The provider no longer reports this limit, so an old value must not come back after a restart.
                if (metric.state == MetricState::Unsupported) {
                    for (const auto* field : {L"UsedMicros", L"CapacityMicros", L"RemainingMicros", L"ObservedUnix", L"ResetUnix", L"Currency", L"DrawdownUnix", L"Unit", L"Payg"})
                        deleteSetting((prefix + L"." + field).c_str());
                    continue;
                }
                if ((metric.state != MetricState::Current && metric.state != MetricState::Stale) || !metric.observedAt) continue;
                if (metric.used) writeQword((prefix + L".UsedMicros").c_str(), static_cast<ULONGLONG>(std::llround(*metric.used * 1000000.0)));
                if (metric.capacity) writeQword((prefix + L".CapacityMicros").c_str(), static_cast<ULONGLONG>(std::llround(*metric.capacity * 1000000.0)));
                if (metric.remaining) writeQword((prefix + L".RemainingMicros").c_str(), static_cast<ULONGLONG>(std::llround(*metric.remaining * 1000000.0)));
                writeQword((prefix + L".ObservedUnix").c_str(), static_cast<ULONGLONG>(std::chrono::duration_cast<std::chrono::seconds>(metric.observedAt->time_since_epoch()).count()));
                if (metric.lastDrawdownAt) {
                    writeQword((prefix + L".DrawdownUnix").c_str(), static_cast<ULONGLONG>(std::chrono::duration_cast<std::chrono::seconds>(metric.lastDrawdownAt->time_since_epoch()).count()));
                }
                if (metric.resetAt) {
                    writeQword((prefix + L".ResetUnix").c_str(), static_cast<ULONGLONG>(std::chrono::duration_cast<std::chrono::seconds>(metric.resetAt->time_since_epoch()).count()));
                } else {
                    deleteSetting((prefix + L".ResetUnix").c_str());
                }
                writeString((prefix + L".Unit").c_str(), wide(metric.unit));
                writeDword((prefix + L".Currency").c_str(), metric.currency == "CNY " ? 2 : 1);
                writeDword((prefix + L".Payg").c_str(), metric.payAsYouGo ? 1 : 0);
            }
        }
        std::vector<TokenObservation> observations;
        for (const auto& result : *completed) {
            if (result.index >= providers_.size()) continue;
            // Slot number only. Credentials stay in Credential Manager and are not part of this history.
            const std::string providerId = utf8(providers_[result.index].definition.id);
            const std::string accountId = std::to_string(result.slot);
            for (const auto& metric : result.snapshot.metrics) {
                if (!metric.used || !metric.observedAt) continue;
                TokenObservation sample;
                sample.providerId = providerId;
                sample.accountId = accountId;
                sample.window = metric.kind == MetricKind::Weekly ? AllowanceWindow::Weekly : AllowanceWindow::Session;
                sample.unit = metric.kind == MetricKind::ApiCredit
                    ? (metric.currency.empty() ? CounterUnit::Credits : CounterUnit::Currency)
                    : counterUnitFromLabel(metric.unit);
                sample.used = *metric.used;
                sample.state = metric.state;
                sample.observedAt = *metric.observedAt;
                observations.push_back(std::move(sample));
            }
        }
        bool historyChanged = recordTokenObservations(activityHistory_, observations);
        for (const auto& result : *completed) {
            if (!result.importedDaily || result.index >= providers_.size()) continue;
            const std::string providerId = utf8(providers_[result.index].definition.id);
            const std::string accountId = std::to_string(result.slot);
            if (replaceImportedDailyTokensKeepingTotals(activityHistory_,
                    std::array{LocalSessionImport{providerId, accountId, result.importedDays}}, result.importedFrom)) {
                historyChanged = true;
            }
        }
        if (historyChanged) {
            writeString(L"ActivityHistory", wide(serializeTokenHistory(activityHistory_)));
            destroyActivityBitmap();
            if (activityWindow_) InvalidateRect(activityWindow_, nullptr, FALSE);
        }
        for (const auto& result : *completed) {
            if (result.index >= providers_.size()) continue;
            const auto shown = std::ranges::find_if(result.snapshot.metrics, [](const Metric& metric) {
                return metric.state != MetricState::Unsupported && metric.state != MetricState::Unavailable;
            });
            std::string outcome = "no data";
            if (std::ranges::any_of(result.snapshot.metrics, [](const Metric& metric) { return metric.state == MetricState::Current; })) {
                outcome = "Current";
            } else if (shown != result.snapshot.metrics.end()) {
                outcome = metricStateName(shown->state);
                if (!shown->diagnostic.empty()) outcome += ": " + shown->diagnostic;
            }
            appendPollLog(std::format("done {} account {}{}{}: {}", utf8(providers_[result.index].definition.id), result.slot,
                                      result.active ? " (selected)" : "", result.usageRateLimited ? " (usage not read)" : "", outcome));
        }
        for (auto& provider : providers_) {
            if (!std::exchange(provider.polling, false)) continue;
            // A rate-limited account already waits for its own Retry-After; it must not hold back the other accounts.
            const bool failed = provider.connected && providerPollFailed(provider.snapshot)
                && !providerRateLimited(provider.snapshot, std::chrono::system_clock::now());
            if (failed && provider.snapshot.lastReadUnreachable) {
                // The request never reached the provider (offline, DNS, no free local ports), so it cannot count
                // against a rate limit: retry once soon, then keep the normal cadence without backing off.
                const ULONGLONG delay = provider.unreachableRetried ? pollIntervalMs() : std::min(kUnreachableRetryMs, pollIntervalMs());
                provider.unreachableRetried = true;
                provider.nextPollTick = lastRefreshTick_ + delay;
                continue;
            }
            provider.unreachableRetried = false;
            provider.failureStreak = failed ? std::min(provider.failureStreak + 1, kMaxFailureStreak) : 0U;
            provider.nextPollTick = lastRefreshTick_ + (pollIntervalMs() << provider.failureStreak);
        }
        refreshing_ = false;
        if (refreshQueued_) { refreshQueued_ = false; if (!refresh(true)) armPollTimer(); return 0; }
        if (rotateAccounts()) { if (!refresh()) armPollTimer(); return 0; }
        for (std::size_t index = 0; index < providers_.size(); ++index) {
            if (index < autoReauthTried_.size()
                && !providerAuthenticationFailed(providers_[index].snapshot)
                && std::ranges::any_of(providers_[index].snapshot.metrics,
                                       [](const Metric& metric) { return metric.state == MetricState::Current; })) {
                autoReauthTried_[index] = 0;
            }
        }
        updateAll();
        armPollTimer();
        queueAutoReauth();
        return 0;
    }
    case kAutoReauthMessage:
        processAutoReauth();
        return 0;
    case kTrayMessage:
        switch (LOWORD(lParam)) {
        case WM_CONTEXTMENU: case WM_RBUTTONUP: showTrayMenu(); break;
        case NIN_SELECT: case NIN_KEYSELECT: toggleMonitor(); break;
        }
        return 0;
    case kNetworkChangedMessage:
        // Virtual adapters (WSL, VPN) flap constantly; do not hammer providers or burn rate limits.
        if (GetTickCount64() - lastRefreshTick_ >= 60000) refresh();
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IdTrayShow: toggleMonitor(); break;
        case IdTrayActivity: toggleActivity(); break;
        case IdTrayAgents: toggleAgents(); break;
        case IdTrayRefresh: refresh(true); break;
        case IdTrayOptions: showOptions(); break;
        case IdTrayAutoTile: hypesuite::autoTile(menuPoint_); break;
        case IdTrayQuit:
            persistGoogleClientSecretField();
            DestroyWindow(hwnd);
            break;
        }
        return 0;
    case WM_TIMER:
        if (wParam == kPollTimer) {
            KillTimer(hwnd, kPollTimer);
            // A sign-in or re-auth can own the UI when the poll fires; retry later instead of dropping the poll.
            if (autoReauthBusy_ || !refresh(false, true)) armPollTimer();
        } else if (wParam == kFlashTimer) {
            KillTimer(hwnd, kFlashTimer);
            tickRowFlashes();
        } else if (wParam == kTrayRetryTimer) {
            updateTrayIcon();
        } else if (wParam == kAgentScanTimer) {
            startAgentScan(false);
        }
        return 0;
    case WM_DISPLAYCHANGE:
        rescueWindows();
        return 0;
    case WM_SETTINGCHANGE:
        if (wParam == SPI_SETWORKAREA) rescueWindows();
        break;
    case WM_DESTROY: {
        saveWindowFrame(floatingWindow_, L"MonitorFrame");
        saveWindowFrame(activityWindow_, L"ActivityFrame");
        saveWindowFrame(agentsWindow_, L"AgentsFrame");
        // The worker threads are joined after the message loop ends, which can take as long as a network read. No
        // window may outlive the loop, or it sits on screen unresponsive until they finish.
        if (floatingWindow_) {
            DestroyWindow(floatingWindow_);
            floatingWindow_ = nullptr;
        }
        if (optionsWindow_) {
            DestroyWindow(optionsWindow_);
            optionsWindow_ = nullptr;
        }
        NOTIFYICONDATAW data{sizeof(data)}; data.hWnd = hwnd; data.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &data);
        if (networkNotification_) CancelMibChangeNotify2(networkNotification_);
        if (trayIcon_) DestroyIcon(trayIcon_);
        destroyActivityBitmap();
        if (activityWindow_) {
            DestroyWindow(activityWindow_);
            activityWindow_ = nullptr;
        }
        saveAgentHistory();
        destroyAgentsBitmap();
        if (agentsWindow_) {
            DestroyWindow(agentsWindow_);
            agentsWindow_ = nullptr;
        }
        if (font_) DeleteObject(font_);
        if (darkBrush_) DeleteObject(darkBrush_);
        if (editBrush_) DeleteObject(editBrush_);
        destroyMonitorBitmap();
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR commandLine, int) {
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\HypeLimits.SingleInstance");
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(nullptr, L"HypeLimits is already running.", kAppName, MB_OK | MB_ICONINFORMATION);
        if (mutex) CloseHandle(mutex);
        return 0;
    }

    App app;
    if (!app.initialize(instance)) {
        MessageBoxW(nullptr, L"HypeLimits could not initialize its Windows interface.", kAppName, MB_OK | MB_ICONERROR);
        CloseHandle(mutex);
        return 1;
    }
    if (commandLine && wcsstr(commandLine, L"--options")) app.showOptionsWindow();
    const int result = app.run();
    CloseHandle(mutex);
    return result;
}
