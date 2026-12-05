#include "model.hpp"

#include <algorithm>
#include <cmath>
#include <ranges>
#include <string_view>

namespace hypelimits {

void AllowanceHistory::record(TimePoint observedAt, double fraction, std::optional<TimePoint> resetAt) {
    if (!readings_.empty() && observedAt < readings_.back().observedAt) readings_.clear();
    if (!readings_.empty() && observedAt == readings_.back().observedAt) {
        readings_.back() = {observedAt, fraction, resetAt};
        return;
    }
    // Cover local midnight even on a 25-hour day and keep one predecessor to bridge sparse polls.
    const auto cutoff = std::ranges::upper_bound(readings_, observedAt - std::chrono::hours{26}, {}, &Reading::observedAt);
    if (cutoff != readings_.begin()) readings_.erase(readings_.begin(), cutoff - 1);
    readings_.push_back({observedAt, fraction, resetAt});
}

AllowanceMarker AllowanceHistory::marker(TimePoint now) const {
    const auto cutoff = now - kAllowanceLookback;
    const auto next = std::ranges::upper_bound(readings_, cutoff, {}, &Reading::observedAt);
    AllowanceMarker marker;
    if (next != readings_.end()) marker.nextUpdate = next->observedAt + kAllowanceLookback;
    if (next == readings_.begin()) return marker;

    const auto& reading = *(next - 1);
    if (!reading.resetAt || cutoff < *reading.resetAt) {
        marker.fraction = reading.fraction;
        if (reading.resetAt) {
            const auto expires = *reading.resetAt + kAllowanceLookback;
            if (!marker.nextUpdate || expires < *marker.nextUpdate) marker.nextUpdate = expires;
        }
    }
    return marker;
}

std::optional<AllowanceDayMarker> AllowanceHistory::startOfDayMarker(TimePoint midnight, TimePoint now) const {
    const auto firstToday = std::ranges::upper_bound(readings_, midnight, {}, &Reading::observedAt);
    if (firstToday != readings_.begin()) {
        const auto& latest = *(firstToday - 1);
        if (!latest.resetAt || midnight < *latest.resetAt) return AllowanceDayMarker{latest.fraction, std::nullopt};
    }
    const auto firstValid = std::find_if(firstToday, readings_.end(), [now](const Reading& reading) {
        return reading.observedAt <= now && (!reading.resetAt || reading.observedAt < *reading.resetAt);
    });
    if (firstValid != readings_.end()) {
        return AllowanceDayMarker{firstValid->fraction, firstValid->observedAt};
    }
    return std::nullopt;
}

void Metric::recordAllowanceReading(TimePoint checkedAt) {
    if (kind == MetricKind::ApiCredit || !currency.empty() || state == MetricState::Unsupported) {
        allowanceHistory = {};
        return;
    }
    if (state != MetricState::Current || observedAt != checkedAt) return;
    if (const auto fraction = remainingFraction(); fraction && std::isfinite(*fraction)) {
        allowanceHistory.record(checkedAt, *fraction, resetAt);
    }
}

std::optional<TimePoint> exhaustedUntil(const ProviderSnapshot& provider, TimePoint now) {
    std::optional<TimePoint> until;
    // Prepaid credit running out doesn't end a plan's allowance, so it only counts on an account with no plan window.
    const bool planWindow = std::ranges::any_of(provider.metrics, [](const Metric& metric) {
        return metric.kind != MetricKind::ApiCredit && metric.state == MetricState::Current;
    });
    for (const auto& metric : provider.metrics) {
        if (metric.kind == MetricKind::ApiCredit && planWindow) continue;
        // Pay-as-you-go still serves the key after the included allowance is spent.
        if (metric.payAsYouGo) continue;
        if (metric.state != MetricState::Current || !metric.observedAt || *metric.observedAt > now ||
            now - *metric.observedAt > std::chrono::minutes(15)) continue;
        const bool empty = (metric.remaining && *metric.remaining <= 0) ||
            (metric.used && metric.capacity && *metric.capacity > 0 && *metric.used >= *metric.capacity);
        if (!empty) continue;
        const auto reset = metric.resetAt && *metric.resetAt > now ? *metric.resetAt : TimePoint::max();
        if (!until || reset > *until) until = reset;
    }
    return until;
}


std::optional<double> Metric::remainingFraction() const {
    if (state != MetricState::Current && state != MetricState::Stale && state != MetricState::Refreshing
        && state != MetricState::Error && state != MetricState::AuthenticationRequired) {
        return std::nullopt;
    }
    if (kind == MetricKind::ApiCredit && remaining) {
        const double full = (barFullAmount && *barFullAmount > 0.0) ? *barFullAmount : 100.0;
        return std::clamp(*remaining / full, 0.0, 1.0);
    }
    if (capacity && *capacity > 0.0) {
        if (remaining) {
            return std::clamp(*remaining / *capacity, 0.0, 1.0);
        }
        if (used) {
            return std::clamp(1.0 - (*used / *capacity), 0.0, 1.0);
        }
    }
    return std::nullopt;
}

bool Metric::contributesToAggregate() const {
    if (state == MetricState::AuthenticationRequired) return false;
    return kind != MetricKind::ApiCredit && remainingFraction().has_value();
}

bool Metric::visibleOnMonitor() const {
    if (state == MetricState::AuthenticationRequired && announceAuthentication) return true;
    const bool hasValue = used.has_value() || remaining.has_value() || (capacity && *capacity > 0.0);
    if (!hasValue) return false;
    switch (state) {
    case MetricState::Current:
    case MetricState::Refreshing:
    case MetricState::Stale:
    case MetricState::Error:
    case MetricState::AuthenticationRequired:
        return true;
    case MetricState::Unavailable:
    case MetricState::Unsupported:
        return false;
    }
    return false;
}

bool monitorIncludesProvider(const ProviderSnapshot& provider) {
    if (!provider.enabled) {
        return false;
    }
    return std::ranges::any_of(provider.metrics, [](const Metric& metric) { return metric.visibleOnMonitor(); });
}

bool providerAuthenticationFailed(const ProviderSnapshot& provider) {
    return std::ranges::any_of(provider.metrics, [](const Metric& metric) {
        return metric.visibleOnMonitor() && metric.state == MetricState::AuthenticationRequired;
    });
}

bool providerPollFailed(const ProviderSnapshot& provider) {
    if (std::ranges::any_of(provider.metrics, [](const Metric& metric) { return metric.state == MetricState::Current; })) {
        return false;
    }
    return std::ranges::any_of(provider.metrics, [](const Metric& metric) {
        return metric.state == MetricState::Error || metric.state == MetricState::Stale
            || metric.state == MetricState::AuthenticationRequired;
    });
}

bool shouldAutoReauthenticate(bool providerSupportsOfficialSignIn, bool accountUsedOfficialSignIn, bool alreadyTried) {
    return providerSupportsOfficialSignIn && accountUsedOfficialSignIn && !alreadyTried;
}

std::optional<std::string> extractAuthorizationCode(std::string_view text) {
    auto takeToken = [](std::string_view raw) -> std::optional<std::string> {
        while (!raw.empty() && (raw.back() == '\r' || raw.back() == '\n' || raw.back() == '"' || raw.back() == '\'')) {
            raw.remove_suffix(1);
        }
        if (raw.size() < 8) return std::nullopt;
        return std::string{raw};
    };
    const auto keyed = text.find("code=");
    if (keyed != std::string_view::npos) {
        auto rest = text.substr(keyed + 5);
        const auto end = rest.find_first_of("&?#\"' <>");
        if (auto code = takeToken(end == std::string_view::npos ? rest : rest.substr(0, end))) return code;
    }
    const auto hash = text.find('#');
    if (hash != std::string_view::npos && hash >= 8) {
        auto start = text.find_last_of(" \n\r\"'=<>", hash);
        start = (start == std::string_view::npos) ? 0 : start + 1;
        if (auto code = takeToken(text.substr(start, hash - start))) return code;
    }
    return std::nullopt;
}

std::optional<double> Metric::alertRemainingFraction() const {
    if (state == MetricState::AuthenticationRequired) return std::nullopt;
    if (kind == MetricKind::ApiCredit && remaining && lowBalanceThreshold && *lowBalanceThreshold > 0.0) {
        return std::clamp(*remaining / (*lowBalanceThreshold * 10.0), 0.0, 1.0);
    }
    return remainingFraction();
}

AggregateStatus aggregateStatus(const std::vector<ProviderSnapshot>& providers, TimePoint now) {
    AggregateStatus result;
    for (const auto& provider : providers) {
        if (!provider.enabled) {
            continue;
        }
        for (const auto& metric : provider.metrics) {
            const auto fraction = metric.remainingFraction();
            if (!metric.contributesToAggregate() || !fraction) {
                continue;
            }
            // A stale value from a period that has since ended says nothing about the allowance now.
            if (metric.state == MetricState::Stale && metric.resetAt && *metric.resetAt <= now) continue;
            if (!result.remainingFraction || *fraction < *result.remainingFraction) {
                result.remainingFraction = fraction;
                result.providerId = provider.id;
                result.kind = metric.kind;
                result.resetAt = metric.resetAt;
            }
        }
    }
    return result;
}

int barFillWidth(int width, double remaining, int minGap) {
    if (width <= 0 || !std::isfinite(remaining) || remaining <= 0.0) return 0;
    if (remaining >= 1.0) return width;
    const int fill = static_cast<int>(width * remaining);
    if (minGap <= 0 || width <= 2 * minGap) return fill;
    return std::clamp(fill, minGap, width - minGap);
}

RgbColor statusColor(double remaining) {
    remaining = std::clamp(remaining, 0.0, 1.0);
    if (remaining >= 0.5) {
        const double t = (remaining - 0.5) * 2.0;
        return {static_cast<int>(255 * (1.0 - t)), static_cast<int>(255 * (0.78 + 0.17 * t)), 38};
    }
    const double t = remaining * 2.0;
    return {static_cast<int>(255 * (0.92 + 0.08 * t)), static_cast<int>(255 * (0.18 + 0.60 * t)), 31};
}

double usageActivityBrightness(std::optional<TimePoint> lastDrawdownAt, TimePoint now) {
    if (!lastDrawdownAt) return 0.0;
    const double age = std::chrono::duration<double>(now - *lastDrawdownAt).count();
    const double window = std::chrono::duration<double>(kUsageActivityFade).count();
    if (age <= 0.0) return 1.0;
    if (age >= window) return 0.0;
    const double u = age / window;
    const double smooth = u * u * (3.0 - 2.0 * u);
    return 1.0 - smooth;
}

RgbColor applyUsageActivity(RgbColor color, double activity) {
    activity = std::clamp(activity, 0.0, 1.0);
    auto channel = [&](int value, int lift) {
        const double factor = 0.52 + (1.14 - 0.52) * activity;
        return std::clamp(static_cast<int>(std::lround(value * factor + lift * activity)), 0, 255);
    };
    return {channel(color.red, 20), channel(color.green, 20), channel(color.blue, 14)};
}

bool usageDrewDownSince(const Metric& previous, const Metric& current) {
    constexpr double kEpsilon = 0.05;
    if (current.used && previous.used && *current.used > *previous.used + kEpsilon) return true;
    if (current.remaining && previous.remaining && *current.remaining + kEpsilon < *previous.remaining) return true;
    return false;
}

bool providerRateLimited(const ProviderSnapshot& provider, TimePoint now) {
    return provider.rateLimitedUntil && *provider.rateLimitedUntil > now;
}

std::chrono::seconds rateLimitDelay(std::optional<std::chrono::seconds> retryAfter, unsigned int streak) {
    // Shift the duration's own rep. A bare 1LL becomes a different duration type where seconds uses long.
    const auto factor = std::chrono::seconds::rep{1} << std::min(streak, 4U);
    const std::chrono::seconds floor = std::min(std::chrono::seconds{300} * factor, std::chrono::seconds{3600});
    return std::max(retryAfter.value_or(std::chrono::seconds{0}), floor);
}

TimePoint rateLimitDeadline(TimePoint now, std::optional<std::chrono::seconds> retryAfter, unsigned int streak) {
    using namespace std::chrono;
    const auto delay = rateLimitDelay(retryAfter, streak);
    const auto maxDelay = floor<seconds>(TimePoint::max()) - ceil<seconds>(now);
    return delay > maxDelay ? TimePoint::max() : now + delay;
}

void noteRateLimited(ProviderSnapshot& provider, std::optional<std::chrono::seconds> retryAfter) {
    provider.pendingRetryAfter = std::max(provider.pendingRetryAfter.value_or(std::chrono::seconds{0}),
                                          retryAfter.value_or(std::chrono::seconds{0}));
}

void settleRateLimit(ProviderSnapshot& provider, bool gotData, TimePoint now) {
    if (gotData) {
        provider.rateLimitedUntil.reset();
        if (provider.rateLimitStreak > 0) --provider.rateLimitStreak;
    } else if (provider.pendingRetryAfter) {
        provider.rateLimitedUntil = rateLimitDeadline(now, provider.pendingRetryAfter, provider.rateLimitStreak);
        ++provider.rateLimitStreak;
    }
    provider.pendingRetryAfter.reset();
}

std::chrono::seconds rateLimitRecoverySpacing(unsigned int streak) {
    if (streak == 0) return std::chrono::seconds{0};
    return rateLimitDelay(std::nullopt, streak - 1);
}

std::chrono::seconds idleAccountInterval(std::chrono::seconds pollInterval) {
    return std::max<std::chrono::seconds>(kIdleAccountInterval, pollInterval);
}

bool accountUsageReadDue(const ProviderSnapshot& account, bool selected, bool manual, std::optional<TimePoint> lastRead,
                         TimePoint now, std::chrono::seconds pollInterval) {
    if (manual || !lastRead) return true;
    const auto elapsed = now - *lastRead;
    if (elapsed < rateLimitRecoverySpacing(account.rateLimitStreak)) return false;
    if (selected) return true;
    const bool current = std::ranges::any_of(account.metrics, [](const Metric& metric) { return metric.state == MetricState::Current; });
    const bool unsettled = std::ranges::any_of(account.metrics, [](const Metric& metric) {
        return metric.state == MetricState::Stale || metric.state == MetricState::Error
            || metric.state == MetricState::Refreshing || metric.state == MetricState::AuthenticationRequired;
    });
    if (!current || unsettled) return true;
    const auto idle = idleAccountInterval(pollInterval);
    const bool drawingDown = std::ranges::any_of(account.metrics, [&](const Metric& metric) {
        return metric.lastDrawdownAt && now - *metric.lastDrawdownAt < idle;
    });
    return drawingDown || elapsed >= idle;
}

void markLocalDrawdown(ProviderSnapshot& provider, TimePoint now) {
    for (auto& metric : provider.metrics) {
        if (metric.visibleOnMonitor()) metric.lastDrawdownAt = now;
    }
}

void keepLaterDrawdowns(ProviderSnapshot& target, const ProviderSnapshot& source) {
    for (auto& metric : target.metrics) {
        const auto match = std::ranges::find_if(source.metrics, [&](const Metric& other) { return other.kind == metric.kind; });
        if (match == source.metrics.end() || !match->lastDrawdownAt) continue;
        if (!metric.lastDrawdownAt || *metric.lastDrawdownAt < *match->lastDrawdownAt) metric.lastDrawdownAt = match->lastDrawdownAt;
    }
}

std::string_view metricKindName(MetricKind kind) {
    switch (kind) {
    case MetricKind::Session: return "Session";
    case MetricKind::Weekly: return "Weekly";
    case MetricKind::ApiCredit: return "API credit";
    }
    return "Unknown";
}

std::string_view metricStateName(MetricState state) {
    switch (state) {
    case MetricState::Current: return "Current";
    case MetricState::Refreshing: return "Refreshing";
    case MetricState::Stale: return "Stale";
    case MetricState::Unavailable: return "Unavailable";
    case MetricState::Unsupported: return "Unsupported";
    case MetricState::Error: return "Error";
    case MetricState::AuthenticationRequired: return "Authentication required";
    }
    return "Unknown";
}

} // namespace hypelimits
