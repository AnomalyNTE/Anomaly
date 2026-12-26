#pragma once

#include <cstdint>

namespace wallet_collector::pickup_policy {

enum class CompletionDecision {
  accept,
  retry_later,
  give_up,
};

// The host completes a pickup transaction with COMPLETE even when a trigger was
// attempted but never confirmed. Only an explicit confirmation (and a healthy
// transaction status) proves that this wallet was collected. An empty nearby
// report with no trigger attempt can be retried; anything ambiguous must not
// send a second pickup request against a wallet that may still be resolving.
constexpr CompletionDecision DecideCompletion(
    const bool host_ok, const std::uint32_t nearby,
    const std::uint32_t triggered, const std::uint32_t confirmed,
    const std::uint32_t unconfirmed) noexcept {
  if (!host_ok) return CompletionDecision::give_up;
  if (confirmed > 0) return CompletionDecision::accept;
  if (nearby == 0 && triggered == 0 && unconfirmed == 0)
    return CompletionDecision::retry_later;
  return CompletionDecision::give_up;
}

}  // namespace wallet_collector::pickup_policy
