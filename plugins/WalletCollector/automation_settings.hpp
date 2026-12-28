#pragma once

#include <cstdint>

namespace wallet_collector::automation_settings {

constexpr double kDefaultQueryDelaySeconds = 1.0;
constexpr double kDefaultRetryDelaySeconds = 0.75;
constexpr double kMinimumDelaySeconds = 0.0;
constexpr double kMinimumRetryDelaySeconds = 0.25;
constexpr double kMaximumQueryDelaySeconds = 10.0;
constexpr double kMaximumRetryDelaySeconds = 10.0;
constexpr bool kDefaultOnlyAdvanceAfterPickup = true;

// UI input can produce negative values, infinity, or NaN. Keep delays inside
// the advertised range; NaN restores the default instead of poisoning timers.
constexpr double ClampDelay(const double value, const double fallback,
                            const double maximum) noexcept {
  if (value != value) return fallback;
  if (value <= kMinimumDelaySeconds) return kMinimumDelaySeconds;
  if (value > maximum) return maximum;
  return value;
}

// Pickup retries are only issued after host calls that did not start a pickup.
// Keep a positive floor between those calls even when the configured value is
// zero, negative, or NaN, so a rejected request cannot be retried every frame.
constexpr double ClampRetryDelay(const double value, const double fallback,
                                 const double maximum) noexcept {
  if (value != value) return fallback;
  if (value <= kMinimumRetryDelaySeconds) return kMinimumRetryDelaySeconds;
  if (value > maximum) return maximum;
  return value;
}

// A failed or unconfirmed target never counts as collected. When the switch is
// on, a miss halts on the current target without advancing the route cursor.
// Turning the switch off resumes by advancing past that target.
constexpr bool ShouldAdvanceAfterMiss(
    const bool only_advance_after_pickup) noexcept {
  return !only_advance_after_pickup;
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
