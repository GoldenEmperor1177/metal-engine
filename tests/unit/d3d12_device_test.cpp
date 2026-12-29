#include <dxgi1_4.h>

#include <memory>

#include "check.h"
#include "core/com_util.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

void test_d3d12_device() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});

    int marker = 0;
    void* debug = &marker;
    CHECK(D3D12GetDebugInterface(IID_IUnknown, &debug) == E_NOINTERFACE);
    CHECK(debug == nullptr);
    CHECK(D3D12GetDebugInterface(IID_IUnknown, nullptr) == E_NOINTERFACE);
    CHECK(D3D12EnableExperimentalFeatures(0, nullptr, nullptr, nullptr) == S_OK);
    CHECK(D3D12EnableExperimentalFeatures(1, &IID_IUnknown, nullptr, nullptr) == E_NOINTERFACE);

    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_ID3D12Device, nullptr) == S_FALSE);

    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_ID3D12Device,
                            reinterpret_cast<void**>(&device)) == S_OK);
    CHECK(device != nullptr);
    CHECK(device->GetNodeCount() == 1);

    ID3D12Device* via_macro = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&via_macro)) == S_OK);
    CHECK(via_macro != nullptr);
    CHECK(via_macro->Release() == 0);

    IUnknown* unknown = nullptr;
    CHECK(device->QueryInterface(IID_IUnknown, reinterpret_cast<void**>(&unknown)) == S_OK);
    CHECK(unknown != nullptr);
    CHECK(unknown->Release() == 1);

    int sentinel = 0;
    void* unsupported = &sentinel;
    CHECK(device->QueryInterface(IID_ID3D12CommandQueue, &unsupported) == E_NOINTERFACE);
    CHECK(unsupported == nullptr);
    CHECK(device->QueryInterface(IID_IUnknown, nullptr) == me::kEPointer);

    CHECK(device->Release() == 0);

    void* out = &sentinel;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_ID3D12CommandQueue, &out) ==
          E_NOINTERFACE);
    CHECK(out == nullptr);

    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange): an invalid level on purpose
    CHECK(D3D12CreateDevice(nullptr, static_cast<D3D_FEATURE_LEVEL>(0x1234), IID_ID3D12Device,
                            &out) == E_INVALIDARG);
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_1, IID_ID3D12Device, &out) ==
          DXGI_ERROR_UNSUPPORTED);

    ID3D12Device* not_an_adapter = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_ID3D12Device,
                            reinterpret_cast<void**>(&not_an_adapter)) == S_OK);
    CHECK(D3D12CreateDevice(not_an_adapter, D3D_FEATURE_LEVEL_11_0, IID_ID3D12Device, &out) ==
          E_INVALIDARG);
    CHECK(not_an_adapter->Release() == 0);

    fake_gpus().clear();
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_ID3D12Device, &out) ==
          DXGI_ERROR_UNSUPPORTED);
}
