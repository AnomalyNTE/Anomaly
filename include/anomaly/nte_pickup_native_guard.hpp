#pragma once

#include <cstdint>

namespace anomaly::nte_pickup {

// Restore UFunction flags after a native pickup entry. Once `degraded` is set,
// no further write/read is attempted in this adapter generation. The callbacks
// return true only when their underlying engine-memory operation succeeded.
template <typename WriteFlags, typename ReadFlags>
[[nodiscard]] bool RestoreNativeFlagsWithRetries(
    const std::uint32_t original_flags,
    bool& degraded,
    WriteFlags&& write_flags,
    ReadFlags&& read_flags) noexcept {
    if (degraded) return false;
    constexpr int kMaximumRestoreAttempts = 3;
    for (int attempt = 0; attempt < kMaximumRestoreAttempts; ++attempt) {
        if (!write_flags(original_flags)) continue;
        std::uint32_t observed_flags{};
        if (read_flags(observed_flags) && observed_flags == original_flags) {
            return true;
        }
    }
    degraded = true;
    return false;
}

}  // namespace anomaly::nte_pickup
