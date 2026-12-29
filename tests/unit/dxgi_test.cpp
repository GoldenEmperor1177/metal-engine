#include <dxgi1_4.h>

#include <memory>

#include "check.h"
#include "core/backend.h"
#include "d3d12/api.h"
#include "d3d12/device.h"
#include "fake_gpu.h"
#include "tests.h"

void test_dxgi() {
    fake_gpus().assign({std::make_shared<FakeGpu>("First", 7),
                        std::make_shared<FakeGpu>("Second", 0x100000009ULL)});

    CHECK(CreateDXGIFactory1(IID_IDXGIFactory4, nullptr) == DXGI_ERROR_INVALID_CALL);
    IDXGIFactory4* factory = nullptr;
    CHECK(CreateDXGIFactory2(0x80, IID_IDXGIFactory4, reinterpret_cast<void**>(&factory)) ==
          DXGI_ERROR_INVALID_CALL);
    CHECK(CreateDXGIFactory1(IID_ID3D12Device, reinterpret_cast<void**>(&factory)) ==
          E_NOINTERFACE);
    CHECK(factory == nullptr);

    CHECK(CreateDXGIFactory2(DXGI_CREATE_FACTORY_DEBUG, IID_IDXGIFactory4,
                             reinterpret_cast<void**>(&factory)) == S_OK);
    CHECK(factory->GetCreationFlags() == DXGI_CREATE_FACTORY_DEBUG);

    IDXGIFactory* base = nullptr;
    CHECK(factory->QueryInterface(IID_IDXGIFactory, reinterpret_cast<void**>(&base)) == S_OK);
    CHECK(base->Release() == 1);

    IDXGIAdapter1* adapter = nullptr;
    CHECK(factory->EnumAdapters1(0, &adapter) == S_OK);
    DXGI_ADAPTER_DESC1 desc{};
    CHECK(adapter->GetDesc1(&desc) == S_OK);
    CHECK(desc.Description[0] == 'F' && desc.Description[5] == 0);
    CHECK(desc.VendorId == 0x106B);
    CHECK(desc.AdapterLuid.LowPart == 7 && desc.AdapterLuid.HighPart == 0);
    CHECK(desc.DedicatedVideoMemory == 4096);
    CHECK(desc.Flags == DXGI_ADAPTER_FLAG_NONE);

    IDXGIFactory* parent = nullptr;
    CHECK(adapter->GetParent(IID_IDXGIFactory, reinterpret_cast<void**>(&parent)) == S_OK);
    CHECK(parent->Release() == 2);

    IDXGIOutput* output = reinterpret_cast<IDXGIOutput*>(&desc);
    CHECK(adapter->EnumOutputs(0, &output) == DXGI_ERROR_NOT_FOUND);
    CHECK(output == nullptr);

    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_ID3D12Device,
                            reinterpret_cast<void**>(&device)) == S_OK);
    CHECK(dynamic_cast<me::d3d12::Device*>(device)->gpu().name() == "First");
    CHECK(device->Release() == 0);
    CHECK(adapter->Release() == 0);

    IDXGIAdapter3* second = nullptr;
    CHECK(factory->EnumAdapters1(1, reinterpret_cast<IDXGIAdapter1**>(&second)) == S_OK);
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    CHECK(second->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info) == S_OK);
    CHECK(info.Budget == 4096 && info.CurrentUsage == 1024);
    CHECK(second->QueryVideoMemoryInfo(1, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info) ==
          DXGI_ERROR_INVALID_CALL);
    CHECK(second->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &info) == S_OK);
    CHECK(info.Budget == 0 && info.CurrentUsage == 0);
    CHECK(D3D12CreateDevice(second, D3D_FEATURE_LEVEL_11_0, IID_ID3D12Device,
                            reinterpret_cast<void**>(&device)) == S_OK);
    CHECK(dynamic_cast<me::d3d12::Device*>(device)->gpu().name() == "Second");
    CHECK(device->Release() == 0);
    CHECK(second->Release() == 0);

    IDXGIAdapter* by_luid = nullptr;
    LUID luid;
    luid.LowPart = 9;
    luid.HighPart = 1;
    CHECK(factory->EnumAdapterByLuid(luid, IID_IDXGIAdapter, reinterpret_cast<void**>(&by_luid)) ==
          S_OK);
    CHECK(by_luid->Release() == 0);
    luid.LowPart = 9;
    luid.HighPart = 2;
    CHECK(factory->EnumAdapterByLuid(luid, IID_IDXGIAdapter, reinterpret_cast<void**>(&by_luid)) ==
          DXGI_ERROR_NOT_FOUND);
    luid.LowPart = 1;
    luid.HighPart = 1;
    CHECK(factory->EnumAdapterByLuid(luid, IID_IDXGIAdapter, reinterpret_cast<void**>(&by_luid)) ==
          DXGI_ERROR_NOT_FOUND);

    IDXGIAdapter* none = nullptr;
    CHECK(factory->EnumAdapters(2, &none) == DXGI_ERROR_NOT_FOUND);
    CHECK(none == nullptr);
    CHECK(factory->EnumWarpAdapter(IID_IDXGIAdapter, reinterpret_cast<void**>(&none)) ==
          DXGI_ERROR_NOT_FOUND);
    CHECK(factory->MakeWindowAssociation(0, 0x80) == DXGI_ERROR_INVALID_CALL);
    CHECK(factory->MakeWindowAssociation(3, DXGI_MWA_NO_ALT_ENTER) == S_OK);
    HWND associated = 0;
    CHECK(factory->GetWindowAssociation(&associated) == S_OK && associated == 3);

    CHECK(factory->Release() == 0);
}
