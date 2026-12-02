#include "alert_engine.hpp"

#include <chrono>

namespace hypelimits {

void AlertEngine::restoreWarning(const std::string& providerId, MetricKind kind, TimePoint period) {
    const auto key = providerId + ":" + std::to_string(static_cast<int>(kind));
    history_[key].warnedPeriod = period;
}

std::vector<AlertEvent> AlertEngine::observe(const ProviderSnapshot& snapshot) {
    std::vector<AlertEvent> events;
    for (const auto& metric : snapshot.metrics) {
        const auto remaining = metric.alertRemainingFraction();
        if (!remaining) {
            continue;
        }

        const auto key = snapshot.id + ":" + std::to_string(static_cast<int>(metric.kind));
        auto& prior = history_[key];
        // A new period only earns the reset sound when the old one was constrained. The tolerance absorbs the small
        // shifts some providers make to the same reset time between polls.
        constexpr auto kResetTolerance = std::chrono::minutes(1);
        bool reset = prior.resetAt && metric.resetAt && *metric.resetAt > *prior.resetAt + kResetTolerance
            && prior.remaining && *prior.remaining <= 0.10;

        if (!reset && *remaining >= 0.50 &&
            ((prior.remaining && *prior.remaining <= 0.10) || prior.increaseObservations > 0)) {
            ++prior.increaseObservations;
            reset = prior.increaseObservations >= 2;
        } else if (*remaining < 0.50) {
            prior.increaseObservations = 0;
        }

        if (reset) {
            events.push_back({AlertKind::AllowanceReset, snapshot.id, metric.kind});
            prior.warnedPeriod.reset();
            prior.increaseObservations = 0;
            prior.alarmedLow = false;
        }

        if (*remaining <= 0.10) {
            const auto period = metric.resetAt.value_or(TimePoint{});
            const bool samePeriod = prior.warnedPeriod
                && (*prior.warnedPeriod > period ? *prior.warnedPeriod - period : period - *prior.warnedPeriod) <= kResetTolerance;
            if (!samePeriod) {
                events.push_back({AlertKind::Warning, snapshot.id, metric.kind});
                prior.warnedPeriod = period;
            }
        }

        // Selected-account snapshots are the only ones observed. Alarm once when that account is being spent and a
        // token window is under 2%, then stay quiet until the window is back to at least 2%.
        constexpr double kAlarmRemaining = 0.02;
        const auto now = std::chrono::system_clock::now();
        const bool freshDrawdown = metric.lastDrawdownAt
            && *metric.lastDrawdownAt <= now + std::chrono::seconds(2)
            && now <= *metric.lastDrawdownAt + std::chrono::seconds(3);
        const bool drawdownMoved = freshDrawdown && (!prior.initialized
            || !prior.lastDrawdownAt
            || *metric.lastDrawdownAt > *prior.lastDrawdownAt);
        const bool drawing = metric.drawingDown || drawdownMoved;
        const bool tokenWindow = metric.kind != MetricKind::ApiCredit && !metric.payAsYouGo
            && (metric.state == MetricState::Current || metric.state == MetricState::Stale)
            && (!metric.resetAt || *metric.resetAt > now);
        if (tokenWindow && *remaining < kAlarmRemaining && drawing && !prior.alarmedLow) {
            events.push_back({AlertKind::LowAlarm, snapshot.id, metric.kind});
            prior.alarmedLow = true;
        } else if (*remaining >= kAlarmRemaining) {
            prior.alarmedLow = false;
        }

        prior.remaining = remaining;
        prior.resetAt = metric.resetAt;
        prior.lastDrawdownAt = metric.lastDrawdownAt;
        prior.initialized = true;
    }
    return events;
}

} // namespace hypelimits
