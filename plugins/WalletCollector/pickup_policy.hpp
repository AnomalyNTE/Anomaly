#pragma once

#include <cstdint>

namespace wallet_collector::pickup_policy {

enum class CompletionDecision {
  accept,
  retry_later,
  give_up,
};

// Only an explicit confirmation (and a healthy transaction status) proves that
// this wallet was collected. A healthy, empty transaction proves no trigger
// was attempted. A failed transaction counts as proven untouched only when the
// Host explicitly marks its attempts as classified: the Host then records an
// unconfirmed attempt even if the native call reports failure or restoring its
// invocation flags fails. Older Hosts without that handshake remain ambiguous.
// Triggered or unconfirmed transactions may still be resolving and must stop
// without sending another request.
constexpr CompletionDecision DecideCompletion(
    const bool host_ok, const std::uint32_t nearby,
    const std::uint32_t triggered, const std::uint32_t confirmed,
    const std::uint32_t unconfirmed,
    const bool attempts_classified = false) noexcept {
  if (!host_ok) {
    if (attempts_classified && triggered == 0 && confirmed == 0 &&
        unconfirmed == 0)
      return CompletionDecision::retry_later;
    return CompletionDecision::give_up;
  }
  if (confirmed > 0) return CompletionDecision::accept;
  if (nearby == 0 && triggered == 0 && unconfirmed == 0)
    return CompletionDecision::retry_later;
  return CompletionDecision::give_up;
}

}  // namespace wallet_collector::pickup_policy
