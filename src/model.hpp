#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hypelimits {

using TimePoint = std::chrono::system_clock::time_point;

enum class MetricKind { Session, Weekly, ApiCredit };
enum class MetricState { Current, Refreshing, Stale, Unavailable, Unsupported, Error, AuthenticationRequired };

inline constexpr auto kAllowanceLookback = std::chrono::minutes{60};

struct AllowanceMarker {
    std::optional<double> fraction;
    std::optional<TimePoint> nextUpdate;
};

struct AllowanceDayMarker {
    double fraction;
    std::optional<TimePoint> firstReadingAt;
};

class AllowanceHistory {
public:
    void record(TimePoint observedAt, double fraction, std::optional<TimePoint> resetAt);
    [[nodiscard]] AllowanceMarker marker(TimePoint now) const;
    [[nodiscard]] std::optional<AllowanceDayMarker> startOfDayMarker(TimePoint midnight, TimePoint now) const;

private:
    struct Reading {
        TimePoint observedAt;
        double fraction;
        std::optional<TimePoint> resetAt;
    };
    std::vector<Reading> readings_;
};

struct Metric {
    MetricKind kind{MetricKind::Session};
    MetricState state{MetricState::Unavailable};
    std::optional<double> used;
    std::optional<double> capacity;
    std::optional<double> remaining;
    std::string unit;
    std::string currency;
    std::optional<TimePoint> observedAt;
    std::optional<TimePoint> resetAt;
    std::string diagnostic;
    std::optional<double> lowBalanceThreshold;
    std::optional<double> barFullAmount;
    bool drawingDown{false};
    // Last time this allowance decreased. Row brightness fades from this instant.
    std::optional<TimePoint> lastDrawdownAt;
    // Set when a saved credential is rejected, so the monitor can show sign-in
    // even if this allowance has no last numeric value.
    bool announceAuthentication{false};
    // Included allowance that keeps working, billed, after it reaches zero. Not exhaustion.
    bool payAsYouGo{false};
    AllowanceHistory allowanceHistory;

    void recordAllowanceReading(TimePoint checkedAt);
    [[nodiscard]] std::optional<double> remainingFraction() const;
    [[nodiscard]] std::optional<double> alertRemainingFraction() const;
    [[nodiscard]] bool contributesToAggregate() const;
    [[nodiscard]] bool visibleOnMonitor() const;
};

struct ProviderSnapshot {
    std::string id;
    std::string displayName;
    bool enabled{true};
    std::vector<Metric> metrics;
    std::optional<TimePoint> lastSuccessfulRefresh;
    // Set on a 429. This account's usage is not requested again before then.
    std::optional<TimePoint> rateLimitedUntil;
    unsigned int rateLimitStreak{0};
    // A 429 seen during the current read. settleRateLimit turns it into a limit once every endpoint has answered.
    std::optional<std::chrono::seconds> pendingRetryAfter;
    // The last usage read got no HTTP answer at all (offline, DNS, timeout, no free local ports). The request never
    // reached the provider, so it is not a reason to back off.
    bool lastReadUnreachable{false};
};

struct AggregateStatus {
    std::optional<double> remainingFraction;
    std::string providerId;
    MetricKind kind{MetricKind::Session};
    std::optional<TimePoint> resetAt;
};

struct RgbColor {
    int red;
    int green;
    int blue;
};

// Only fresh, confirmed exhaustion triggers rotation. Unknown resets require manual retry.
[[nodiscard]] std::optional<TimePoint> exhaustedUntil(const ProviderSnapshot& provider, TimePoint now);

[[nodiscard]] AggregateStatus aggregateStatus(const std::vector<ProviderSnapshot>& providers,
                                              TimePoint now = std::chrono::system_clock::now());
[[nodiscard]] bool monitorIncludesProvider(const ProviderSnapshot& provider);
[[nodiscard]] bool providerAuthenticationFailed(const ProviderSnapshot& provider);
// A poll failed when nothing came back current and some metric is stale, errored, or rejected. Partial results
// (e.g. usage succeeded but credit failed) keep the normal cadence.
[[nodiscard]] bool providerPollFailed(const ProviderSnapshot& provider);
[[nodiscard]] bool shouldAutoReauthenticate(bool providerSupportsOfficialSignIn, bool accountUsedOfficialSignIn,
                                            bool alreadyTried);
[[nodiscard]] std::optional<std::string> extractAuthorizationCode(std::string_view text);
[[nodiscard]] RgbColor statusColor(double remainingFraction);
// Width of a bar's remaining fill in pixels. Any use leaves at least minGap of empty track, and any remaining
// allowance keeps at least minGap of fill, so a tiny spend or a nearly spent allowance never looks full or empty.
[[nodiscard]] int barFillWidth(int width, double remainingFraction, int minGap);
inline constexpr std::chrono::seconds kUsageActivityFade{60 * 60};

// 1 right after a drawdown, easing to 0 across kUsageActivityFade.
[[nodiscard]] double usageActivityBrightness(std::optional<TimePoint> lastDrawdownAt, TimePoint now);
[[nodiscard]] RgbColor applyUsageActivity(RgbColor color, double activity);
[[nodiscard]] bool usageDrewDownSince(const Metric& previous, const Metric& current);
[[nodiscard]] bool providerRateLimited(const ProviderSnapshot& provider, TimePoint now);
[[nodiscard]] TimePoint rateLimitDeadline(TimePoint now, std::optional<std::chrono::seconds> retryAfter, unsigned int streak);
// How long to leave an account's usage alone after a 429: the provider's Retry-After, but at least 5 minutes doubling
// with each consecutive 429 up to an hour. A missing or zero Retry-After must not mean "ask again next poll".
[[nodiscard]] std::chrono::seconds rateLimitDelay(std::optional<std::chrono::seconds> retryAfter, unsigned int streak);
void noteRateLimited(ProviderSnapshot& provider, std::optional<std::chrono::seconds> retryAfter);
// Ends one usage read. Any data clears the limit, so a 429 from one of several endpoints does not stop the others.
// Data lowers the 429 streak by one instead of clearing it, so polling eases back to the normal rate.
void settleRateLimit(ProviderSnapshot& provider, bool gotData, TimePoint now);
// Minimum gap between usage reads while an account recovers from 429s: none at streak 0, else the cooldown one
// step below the streak (5 minutes doubling, up to an hour).
[[nodiscard]] std::chrono::seconds rateLimitRecoverySpacing(unsigned int streak);
// How often an account that is neither selected nor drawing down has its usage read.
inline constexpr std::chrono::minutes kIdleAccountInterval{30};
[[nodiscard]] std::chrono::seconds idleAccountInterval(std::chrono::seconds pollInterval);
// Whether a poll should read this account's usage now (a 429 cooldown is checked separately). The selected account,
// an account drawing down, and an account whose last read did not come back current follow the normal cadence; an
// idle account is read every idleAccountInterval. A manual refresh reads every account.
[[nodiscard]] bool accountUsageReadDue(const ProviderSnapshot& account, bool selected, bool manual,
                                       std::optional<TimePoint> lastRead, TimePoint now, std::chrono::seconds pollInterval);
// Local CLI logs show this account spending tokens, even if the usage endpoint has no new numbers.
void markLocalDrawdown(ProviderSnapshot& provider, TimePoint now);
// A poll result carries the drawdown times from when it started; keep any later local drawdown.
void keepLaterDrawdowns(ProviderSnapshot& target, const ProviderSnapshot& source);
[[nodiscard]] std::string_view metricKindName(MetricKind kind);
[[nodiscard]] std::string_view metricStateName(MetricState state);

} // namespace hypelimits
