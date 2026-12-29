#pragma once

#include <cstdint>
#include <limits>

namespace wallet_collector::automation_settings {

constexpr double kDefaultQueryDelaySeconds = 1.0;
constexpr double kDefaultRetryDelaySeconds = 0.75;
constexpr double kMinimumDelaySeconds = 0.0;
constexpr double kMinimumRetryDelaySeconds = 0.25;
constexpr double kMaximumQueryDelaySeconds = 10.0;
constexpr double kMaximumRetryDelaySeconds = 10.0;
constexpr double kQueryDelayStepSeconds = 0.01;
constexpr double kRetryDelayStepSeconds = 0.01;
constexpr bool kDefaultOnlyAdvanceAfterPickup = true;

// Counted pickup retries are cheap rechecks at the same place. Same-point
// teleport retransmissions are a separate, bounded rescue for teleport mode.
constexpr std::uint32_t kDefaultPickupRetries = 5;
constexpr std::uint32_t kMinimumPickupRetries = 1;
constexpr std::uint32_t kMaximumPickupRetries = 50;
constexpr std::uint32_t kDefaultTeleportResends = 1;
constexpr std::uint32_t kMinimumTeleportResends = 0;
constexpr std::uint32_t kMaximumTeleportResends = 20;

constexpr std::uint32_t ClampPickupRetries(const std::uint32_t value) noexcept {
  return value < kMinimumPickupRetries ? kMinimumPickupRetries
       : value > kMaximumPickupRetries ? kMaximumPickupRetries : value;
}

constexpr std::uint32_t ClampTeleportResends(const std::uint32_t value) noexcept {
  return value > kMaximumTeleportResends ? kMaximumTeleportResends : value;
}

// In retry_delay, pickup_retries includes the one reservation waiting to be
// issued. If the live limit is lowered so that reservation is over budget,
// cancel it and refund that reservation before making the failure decision.
// Retries already issued stay counted even when they exceed the new limit.
constexpr bool ShouldCancelPendingRetry(
    const std::uint32_t retries_used_including_pending,
    const std::uint32_t configured_limit) noexcept {
  return retries_used_including_pending > 0U &&
         retries_used_including_pending > ClampPickupRetries(configured_limit);
}

// Snap to the nearest hundredth after clamping. Hand-edited or older saved
// decimals remain valid; the next snapshot uses whole centiseconds, so repeated
// input steps do not accumulate drift. The host owns numeric input rendering.
constexpr double QuantizeDelay(const double value, const double fallback,
                               const double minimum, const double maximum) noexcept {
  double candidate = value != value ? fallback : value;
  if (candidate <= minimum) return minimum;
  if (candidate >= maximum) return maximum;
  constexpr double kStepsPerSecond = 100.0;
  const double scaled = candidate * kStepsPerSecond;
  // Decimal midpoints such as 0.285 are often one binary ULP below the exact
  // half when parsed into double. Allow a few ULPs at the tie so text entry is
  // rounded consistently half-up, without shifting values that are visibly
  // below the midpoint. The earlier range checks bound scaled to <= 1000.
  constexpr double kUlpsAtTie = 4.0;
  const double tie_guard = kUlpsAtTie *
      (std::numeric_limits<double>::epsilon)() * scaled;
  const auto hundredths =
      static_cast<std::int64_t>(scaled + 0.5 + tie_guard);
  const double quantized = static_cast<double>(hundredths) / kStepsPerSecond;
  return quantized < minimum ? minimum : quantized > maximum ? maximum : quantized;
}

// UI input can produce negative values, infinity, or NaN. Keep delays inside
// the advertised range; NaN restores the default instead of poisoning timers.
constexpr double ClampDelay(const double value, const double fallback,
                            const double maximum) noexcept {
  return QuantizeDelay(value, fallback, kMinimumDelaySeconds, maximum);
}

// Pickup retries are only issued after host calls that did not start a pickup.
// Keep a positive floor between those calls even when the configured value is
// zero, negative, or NaN, so a rejected request cannot be retried every frame.
constexpr double ClampRetryDelay(const double value, const double fallback,
                                 const double maximum) noexcept {
  return QuantizeDelay(value, fallback, kMinimumRetryDelaySeconds, maximum);
}

// A failed or unconfirmed target never counts as collected. When the switch is
// on, an ambiguous miss halts without advancing the route cursor; a safely
// exhausted retry budget either performs one bounded same-point resend and
// finally stops. Turning the switch off resumes by skipping that target.
constexpr bool ShouldAdvanceAfterMiss(
    const bool only_advance_after_pickup) noexcept {
  return !only_advance_after_pickup;
}

// Same-point teleport resends are allowed only for a strictly held target in an
// active developer teleport run, and while the configured per-target budget
// has not been spent. Zero disables resends. These are finite recovery
// attempts, not an indefinite wait for the wallet to become interactable.
constexpr bool ShouldResendSamePoint(
    const bool only_advance_after_pickup, const bool teleport_mode,
    const bool developer_mode, const std::uint32_t used,
    const std::uint32_t configured_limit, const bool has_target) noexcept {
  return !ShouldAdvanceAfterMiss(only_advance_after_pickup) && teleport_mode &&
         developer_mode && has_target &&
         used < ClampTeleportResends(configured_limit);
}

enum class PickupFailureAction {
  retry_pickup,
  resend_same_point,
  mark_miss,
};

// Decide what follows a classified, safely retryable pickup miss. Counted
// pickup retries are consumed first. Once exhausted, a same-point teleport may
// consume its separate finite budget. When both budgets are spent (or a resend
// is unavailable), the caller records a miss: strict mode halts on the current
// target and non-strict mode skips it. There is deliberately no terminal
// "wait forever" outcome.
constexpr PickupFailureAction DecidePickupFailure(
    const bool only_advance_after_pickup, const bool teleport_mode,
    const bool developer_mode, const std::uint32_t retries_used,
    const std::uint32_t configured_retry_limit, const std::uint32_t resends_used,
    const std::uint32_t configured_resend_limit,
    const bool has_target) noexcept {
  if (retries_used < ClampPickupRetries(configured_retry_limit))
    return PickupFailureAction::retry_pickup;
  if (ShouldResendSamePoint(only_advance_after_pickup, teleport_mode,
                            developer_mode, resends_used,
                            configured_resend_limit, has_target))
    return PickupFailureAction::resend_same_point;
  return PickupFailureAction::mark_miss;
}

// "Scanned" is the size of the catalog snapshot used to plan the current run.
// The live catalog is refreshed from game records for the next run; while a
// run is active (or halted on a miss), showing that live size makes a wallet
// appear to vanish even though it is still in the planned route.
constexpr std::uint32_t DisplayedScannedCount(
    const std::uint32_t run_snapshot_count,
    const std::uint32_t live_catalog_count) noexcept {
  return run_snapshot_count != 0U ? run_snapshot_count : live_catalog_count;
}

} // namespace wallet_collector::automation_settings
