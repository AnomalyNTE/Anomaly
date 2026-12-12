#include "render/embedded_host_internal.hpp"

namespace ue5mem::embedded {
namespace {

LRESULT CALLBACK DummyWindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    return DefWindowProcW(window, message, wparam, lparam);
}

}  // namespace

HookTargets DiscoverD3D12HookTargets() {
    HookTargets targets;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    const wchar_t* class_name = L"AnomalyD3D12HookProbe";
    WNDCLASSEXW window_class{
        sizeof(WNDCLASSEXW), CS_CLASSDC, DummyWindowProc, 0, 0, instance, nullptr, nullptr,
        nullptr, nullptr, class_name, nullptr};
    const ATOM atom = RegisterClassExW(&window_class);
    HWND window = CreateWindowExW(
        0, class_name, L"", WS_OVERLAPPEDWINDOW,
        0, 0, 100, 100, nullptr, nullptr, instance, nullptr);
    ID3D12Device* device{};
    ID3D12CommandQueue* queue{};
    ID3D12CommandAllocator* allocator{};
    ID3D12GraphicsCommandList* commands{};
    IDXGIFactory4* factory{};
    IDXGIAdapter* warp_adapter{};
    IDXGISwapChain1* swap_chain{};
    IDXGISwapChain3* swap_chain3{};
    // D3D12 shares a device per adapter within a process. The discovery probe can
    // run before the host creates its device, so keep it on the software adapter.
    bool ready = window != nullptr &&
        SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp_adapter))) &&
        SUCCEEDED(D3D12CreateDevice(warp_adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));
    if (ready) {
        D3D12_COMMAND_QUEUE_DESC queue_description{};
        queue_description.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        ready = SUCCEEDED(device->CreateCommandQueue(&queue_description, IID_PPV_ARGS(&queue)));
    }
    if (ready) {
        DXGI_SWAP_CHAIN_DESC1 swap_description{};
        swap_description.Width = 100;
        swap_description.Height = 100;
        swap_description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        swap_description.SampleDesc.Count = 1;
        swap_description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        swap_description.BufferCount = 2;
        swap_description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        ready = SUCCEEDED(factory->CreateSwapChainForHwnd(
            queue, window, &swap_description, nullptr, nullptr, &swap_chain));
    }
    if (ready) {
        ready = SUCCEEDED(swap_chain->QueryInterface(IID_PPV_ARGS(&swap_chain3)));
    }
    if (ready) {
        auto** factory_table = *reinterpret_cast<void***>(factory);
        auto** queue_table = *reinterpret_cast<void***>(queue);
        auto** swap_table = *reinterpret_cast<void***>(swap_chain);
        auto** swap3_table = *reinterpret_cast<void***>(swap_chain3);
        targets.execute_command_lists = queue_table[10];
        targets.present = swap_table[8];
        targets.resize_buffers = swap_table[13];
        targets.present1 = swap_table[22];
        targets.resize_buffers1 = swap3_table[39];
        targets.create_swap_chain = factory_table[10];
        targets.create_swap_chain_for_hwnd = factory_table[15];
        targets.create_swap_chain_for_core_window = factory_table[16];
        if (SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                IID_PPV_ARGS(&allocator))) &&
            SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                allocator, nullptr, IID_PPV_ARGS(&commands)))) {
            auto** command_table = *reinterpret_cast<void***>(commands);
            targets.reset_command_list = command_table[10];
            targets.resource_barrier = command_table[26];
#ifdef __ID3D12GraphicsCommandList7_INTERFACE_DEFINED__
            ID3D12GraphicsCommandList7* enhanced{};
            if (SUCCEEDED(commands->QueryInterface(IID_PPV_ARGS(&enhanced)))) {
                // ID3D12GraphicsCommandList7::Barrier follows DispatchMesh.
                targets.enhanced_barrier = (*reinterpret_cast<void***>(enhanced))[80];
                enhanced->Release();
            }
#endif
            commands->Close();
        }
    }
    Release(commands);
    Release(allocator);
    Release(swap_chain3);
    Release(swap_chain);
    Release(queue);
    Release(device);
    Release(warp_adapter);
    Release(factory);
    if (window != nullptr) DestroyWindow(window);
    if (atom != 0) UnregisterClassW(class_name, instance);
    return targets;
}

}  // namespace ue5mem::embedded
