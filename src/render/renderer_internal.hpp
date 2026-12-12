#pragma once

#include "embedded_host_internal.hpp"

namespace ue5mem::embedded {

class PerformanceTimer final {
public:
    PerformanceTimer(
        EmbeddedPerformanceProbe& probe,
        const EmbeddedPerformanceStage stage,
        const bool active) noexcept
        : probe_(active ? &probe : nullptr), stage_(stage),
          started_(active ? std::chrono::steady_clock::now()
                          : std::chrono::steady_clock::time_point{}) {}

    ~PerformanceTimer() { Stop(); }

    PerformanceTimer(const PerformanceTimer&) = delete;
    PerformanceTimer& operator=(const PerformanceTimer&) = delete;

    void Stop() noexcept {
        if (probe_ == nullptr) return;
        probe_->Record(stage_, std::chrono::steady_clock::now() - started_);
        probe_ = nullptr;
    }

private:
    EmbeddedPerformanceProbe* probe_{};
    EmbeddedPerformanceStage stage_{};
    std::chrono::steady_clock::time_point started_{};
};

inline bool SameComObject(IUnknown* left, IUnknown* right) noexcept {
    if (left == right) return true;
    if (left == nullptr || right == nullptr) return false;
    IUnknown* left_identity{};
    IUnknown* right_identity{};
    const bool compared = SUCCEEDED(left->QueryInterface(IID_PPV_ARGS(&left_identity))) &&
        SUCCEEDED(right->QueryInterface(IID_PPV_ARGS(&right_identity)));
    const bool same = compared && left_identity == right_identity;
    Release(left_identity);
    Release(right_identity);
    return same;
}

inline bool HasRenderer(RendererLifecycle lifecycle) noexcept {
    return lifecycle == RendererLifecycle::Ready || lifecycle == RendererLifecycle::WaitingForQueue;
}

void ReportEmbeddedGate(const EmbeddedState& state, const char* reason,
    const std::string& detail = {}, const char* prefix = "embedded overlay not started: ") noexcept;
void ReportRenderEvent(const EmbeddedState& state, const char* event, const char* message,
    HRESULT result = S_OK) noexcept;
std::string DescribeSwapChainApi(IDXGISwapChain* swap_chain);
std::uint64_t ValidateOutputWindow(const EmbeddedState& state, HWND window);
bool InitializeHostImGui(EmbeddedState& state);
void UpdateOutputArea(EmbeddedState& state);
void UpdateMenuCursor(EmbeddedState& state, bool active);

}  // namespace ue5mem::embedded
