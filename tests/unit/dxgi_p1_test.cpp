#include <dxgi1_6.h>
#include <metal_engine.h>

#include <cstring>
#include <memory>

#include "check.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

namespace {

// An enum value the type does not have, as a program with a bug would pass.
// The test itself plays the buggy program, so the sanitizer is told not to object here.
template <typename T> __attribute__((no_sanitize("enum"))) T bad_enum(uint32_t value) {
    static_assert(sizeof(T) == sizeof(uint32_t));
    T out;
    std::memcpy(&out, &value, sizeof out);
    return out;
}

IDXGISwapChain3* make_chain(ID3D12CommandQueue* queue, IDXGIFactory4* factory, UINT flags) {
    DXGI_SWAP_CHAIN_DESC1 sc{};
    sc.Width = 64;
    sc.Height = 32;
    sc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sc.SampleDesc.Count = 1;
    sc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sc.BufferCount = 2;
    sc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sc.Flags = flags;
    IDXGISwapChain1* one = nullptr;
    if (factory->CreateSwapChainForHwnd(queue, 5, &sc, nullptr, nullptr, &one) != S_OK) {
        return nullptr;
    }
    IDXGISwapChain3* three = nullptr;
    one->QueryInterface(IID_PPV_ARGS(&three));
    one->Release();
    return three;
}

} // namespace

void test_dxgi_p1() {
    auto eco = std::make_shared<FakeGpu>("Eco", 1);
    eco->low = true;
    auto big = std::make_shared<FakeGpu>("Big", 2);
    fake_gpus().assign({eco, big});

    CHECK(DXGIDeclareAdapterRemovalSupport() == S_OK);
    IDXGIFactory4* factory4 = nullptr;
    CHECK(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory4)) == S_OK);
    IDXGIFactory5* factory5 = nullptr;
    IDXGIFactory6* factory6 = nullptr;
    CHECK(factory4->QueryInterface(IID_PPV_ARGS(&factory5)) == S_OK);
    CHECK(factory4->QueryInterface(IID_PPV_ARGS(&factory6)) == S_OK);

    // Tearing is available, and only asked about the right way.
    BOOL tearing = FALSE;
    CHECK(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing,
                                        sizeof tearing) == S_OK &&
          tearing == TRUE);
    CHECK(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, 1) ==
          DXGI_ERROR_INVALID_CALL);
    CHECK(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, nullptr,
                                        sizeof tearing) == DXGI_ERROR_INVALID_CALL);
    CHECK(factory5->CheckFeatureSupport(bad_enum<DXGI_FEATURE>(7), &tearing, sizeof tearing) ==
          DXGI_ERROR_INVALID_CALL);

    // Adapters in the order a preference asks for.
    IDXGIAdapter1* adapter = nullptr;
    auto registry_of = [&](DXGI_GPU_PREFERENCE preference, UINT index) -> LONG {
        if (factory6->EnumAdapterByGpuPreference(index, preference, IID_PPV_ARGS(&adapter)) !=
            S_OK) {
            return -1;
        }
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        adapter->Release();
        return static_cast<LONG>(desc.AdapterLuid.LowPart);
    };
    const LONG listed_first = registry_of(DXGI_GPU_PREFERENCE_UNSPECIFIED, 0);
    const LONG listed_second = registry_of(DXGI_GPU_PREFERENCE_UNSPECIFIED, 1);
    CHECK(listed_first != listed_second && listed_first >= 0 && listed_second >= 0);
    CHECK(registry_of(DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, 0) == listed_second);
    CHECK(registry_of(DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, 1) == listed_first);
    CHECK(registry_of(DXGI_GPU_PREFERENCE_MINIMUM_POWER, 0) == listed_first);
    CHECK(registry_of(DXGI_GPU_PREFERENCE_MINIMUM_POWER, 1) == listed_second);
    CHECK(registry_of(DXGI_GPU_PREFERENCE_MINIMUM_POWER, 2) == -1);
    CHECK(registry_of(bad_enum<DXGI_GPU_PREFERENCE>(9), 0) == -1);
    CHECK(factory6->EnumAdapterByGpuPreference(2, DXGI_GPU_PREFERENCE_UNSPECIFIED,
                                               IID_PPV_ARGS(&adapter)) == DXGI_ERROR_NOT_FOUND);

    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);
    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == S_OK);

    // A chain made with the latency flag hands out a wait handle that counts frames in flight.
    IDXGISwapChain3* waitable =
        make_chain(queue, factory4, DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
    CHECK(waitable != nullptr);
    HANDLE frame = waitable->GetFrameLatencyWaitableObject();
    CHECK(frame != nullptr);
    UINT latency = 0;
    CHECK(waitable->GetMaximumFrameLatency(&latency) == S_OK && latency == 1);
    CHECK(ME_WaitForSingleObject(frame, 0) == ME_WAIT_OBJECT_0);
    CHECK(ME_WaitForSingleObject(frame, 0) == ME_WAIT_TIMEOUT); // the one frame is out
    CHECK(waitable->Present(0, 0) == S_OK);                     // and comes back when done
    CHECK(ME_WaitForSingleObject(frame, 0) == ME_WAIT_OBJECT_0);
    CHECK(waitable->SetMaximumFrameLatency(3) == S_OK);
    HANDLE other = waitable->GetFrameLatencyWaitableObject(); // a second handle, the same count
    CHECK(other != nullptr && other != frame);
    CHECK(ME_WaitForSingleObject(other, 0) == ME_WAIT_OBJECT_0);
    CHECK(ME_WaitForSingleObject(frame, 0) == ME_WAIT_OBJECT_0);
    CHECK(ME_WaitForSingleObject(other, 0) == ME_WAIT_TIMEOUT);
    CHECK(waitable->SetMaximumFrameLatency(0) == DXGI_ERROR_INVALID_CALL);
    CHECK(ME_CloseHandle(other) == TRUE);
    CHECK(ME_CloseHandle(frame) == TRUE);
    CHECK(waitable->Present(0, DXGI_PRESENT_ALLOW_TEARING) == DXGI_ERROR_INVALID_CALL);
    waitable->Release();

    // Without the flag there is no handle and the latency cannot be set.
    IDXGISwapChain3* plain = make_chain(queue, factory4, 0);
    CHECK(plain != nullptr);
    CHECK(plain->GetFrameLatencyWaitableObject() == nullptr);
    CHECK(plain->SetMaximumFrameLatency(2) == DXGI_ERROR_INVALID_CALL);
    CHECK(plain->Present(0, DXGI_PRESENT_ALLOW_TEARING) == DXGI_ERROR_INVALID_CALL);
    // The source size starts as the whole buffer, and cannot be set larger or to nothing.
    UINT source_w = 0;
    UINT source_h = 0;
    CHECK(plain->GetSourceSize(&source_w, &source_h) == S_OK && source_w == 64 && source_h == 32);
    CHECK(plain->SetSourceSize(32, 16) == S_OK);
    CHECK(plain->GetSourceSize(&source_w, &source_h) == S_OK && source_w == 32 && source_h == 16);
    CHECK(plain->SetSourceSize(65, 16) == DXGI_ERROR_INVALID_CALL);
    CHECK(plain->SetSourceSize(0, 16) == DXGI_ERROR_INVALID_CALL);
    // Private data works on a swap chain as it does on a D3D12 object.
    const GUID tag = {0x1234, 0x5678, 0x9abc, {1, 2, 3, 4, 5, 6, 7, 8}};
    const uint32_t stored = 0xC0FFEE;
    CHECK(plain->SetPrivateData(tag, sizeof stored, &stored) == S_OK);
    uint32_t loaded = 0;
    UINT loaded_size = sizeof loaded;
    CHECK(plain->GetPrivateData(tag, &loaded_size, &loaded) == S_OK && loaded == stored);
    UINT small_size = 1;
    CHECK(plain->GetPrivateData(tag, &small_size, &loaded) == DXGI_ERROR_MORE_DATA &&
          small_size == sizeof stored);
    CHECK(plain->SetPrivateDataInterface(tag, factory4) == S_OK);
    IUnknown* held = nullptr;
    UINT held_size = sizeof(void*);
    void* stored_pointer = nullptr;
    CHECK(plain->GetPrivateData(tag, &held_size, static_cast<void*>(&stored_pointer)) == S_OK);
    held = static_cast<IUnknown*>(stored_pointer);
    CHECK(held == factory4);
    held->Release();
    plain->Release();

    // The factory keeps private data too, and occlusion registrations hand out cookies.
    CHECK(factory4->SetPrivateData(tag, sizeof stored, &stored) == S_OK);
    loaded = 0;
    loaded_size = sizeof loaded;
    CHECK(factory4->GetPrivateData(tag, &loaded_size, &loaded) == S_OK && loaded == stored);
    CHECK(factory4->SetPrivateData(tag, 0, nullptr) == S_OK);
    loaded_size = sizeof loaded;
    CHECK(factory4->GetPrivateData(tag, &loaded_size, &loaded) == DXGI_ERROR_NOT_FOUND);
    DWORD cookie = 0;
    CHECK(factory5->RegisterOcclusionStatusEvent(nullptr, &cookie) == E_INVALIDARG);

    // Tearing needs the chain made for it, and a sync interval of 0.
    IDXGISwapChain3* tearing_chain =
        make_chain(queue, factory4, DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING);
    CHECK(tearing_chain != nullptr);
    CHECK(tearing_chain->Present(0, DXGI_PRESENT_ALLOW_TEARING) == S_OK);
    CHECK(tearing_chain->Present(1, DXGI_PRESENT_ALLOW_TEARING) == DXGI_ERROR_INVALID_CALL);
    tearing_chain->Release();
    CHECK(make_chain(queue, factory4, 0x80000000u) == nullptr); // a flag that does not exist

    queue->Release();
    device->Release();
    factory6->Release();
    factory5->Release();
    factory4->Release();
}
