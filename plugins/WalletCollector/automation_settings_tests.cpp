#include "automation_settings.hpp"
#include "pickup_policy.hpp"

#include <iostream>
#include <limits>

namespace {

using namespace wallet_collector::automation_settings;
using wallet_collector::pickup_policy::CompletionDecision;
using wallet_collector::pickup_policy::DecideCompletion;

int failures = 0;

void Expect(const bool condition, const char* name) {
  if (!condition) {
    std::cerr << "FAILED: " << name << '\n';
    ++failures;
  }
}

} // namespace

int main() {
  Expect(kDefaultQueryDelaySeconds == 1.0, "query delay default");
  Expect(kDefaultRetryDelaySeconds == 0.75, "retry delay default");
  Expect(kDefaultOnlyAdvanceAfterPickup,
         "strict switch defaults on so a miss never advances silently");
  Expect(kMaximumQueryDelaySeconds == 10.0, "query delay upper bound");
  Expect(kMaximumRetryDelaySeconds == 10.0, "retry delay upper bound");
  Expect(kMinimumRetryDelaySeconds > 0.0 &&
             kMinimumRetryDelaySeconds <= kDefaultRetryDelaySeconds,
         "pickup retry delay has a positive lower bound");

  Expect(ClampDelay(2.5, 1.0, 10.0) == 2.5, "valid delay preserved");
  Expect(ClampDelay(0.0, 1.0, 10.0) == 0.0, "zero delay allowed");
  Expect(ClampDelay(-3.0, 1.0, 10.0) == 0.0, "negative delay clamped to zero");
  Expect(ClampDelay(99.0, 1.0, 10.0) == 10.0, "large delay clamped to maximum");
  Expect(ClampDelay(std::numeric_limits<double>::quiet_NaN(), 0.75, 10.0) == 0.75,
         "NaN restores default");
  Expect(ClampDelay(std::numeric_limits<double>::infinity(), 1.0, 10.0) == 10.0,
         "positive infinity clamped to maximum");
  Expect(ClampDelay(-std::numeric_limits<double>::infinity(), 1.0, 10.0) == 0.0,
         "negative infinity clamped to zero");
  Expect(ClampRetryDelay(0.0, 0.75, 10.0) == kMinimumRetryDelaySeconds,
         "zero pickup retry delay is lifted to the positive floor");
  Expect(ClampRetryDelay(-1.0, 0.75, 10.0) == kMinimumRetryDelaySeconds,
         "negative pickup retry delay is lifted to the positive floor");
  Expect(ClampRetryDelay(0.5, 0.75, 10.0) == 0.5,
         "valid pickup retry delay preserved");
  Expect(ClampRetryDelay(99.0, 0.75, 10.0) == 10.0,
         "large pickup retry delay clamped to maximum");
  Expect(ClampRetryDelay(std::numeric_limits<double>::quiet_NaN(), 0.75, 10.0) ==
             0.75,
         "NaN pickup retry delay restores default");

  Expect(ShouldAdvanceAfterMiss(false), "switch off keeps skip-to-next behaviour");
  Expect(!ShouldAdvanceAfterMiss(true), "switch on stops after a miss");
  Expect(DisplayedScannedCount(0, 87) == 87, "idle uses live catalog size");
  Expect(DisplayedScannedCount(88, 87) == 88,
         "active run keeps its scanned snapshot when live records shrink");
  Expect(DisplayedScannedCount(88, 90) == 88,
         "active run does not inflate its scanned count on live growth");

  Expect(DecideCompletion(true, 0, 0, 0, 0) == CompletionDecision::retry_later,
         "empty nearby report retries before any trigger");
  Expect(DecideCompletion(true, 1, 0, 0, 0) == CompletionDecision::give_up,
         "eligible wallet without a trigger is not retried automatically");
  Expect(DecideCompletion(true, 1, 1, 1, 0) == CompletionDecision::accept,
         "confirmed pickup accepted");
  Expect(DecideCompletion(true, 1, 1, 0, 1) == CompletionDecision::give_up,
         "unconfirmed pickup never treated as collected");
  Expect(DecideCompletion(false, 1, 0, 1, 0) == CompletionDecision::give_up,
         "host failure never treated as collected");

  if (failures != 0) return 1;
  std::cout << "WalletCollector automation settings: 28 cases passed\n";
  return 0;
}
