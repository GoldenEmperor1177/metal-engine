#include <dxgi1_4.h>

#include <cstdio>

#include "d3d12/api.h"

int main() {
    IDXGIFactory4* factory = nullptr;
    if (CreateDXGIFactory2(0, IID_IDXGIFactory4, reinterpret_cast<void**>(&factory)) != S_OK) {
        std::fprintf(stderr, "CreateDXGIFactory2 failed\n");
        return 1;
    }

    IDXGIAdapter1* adapter = nullptr;
    if (factory->EnumAdapters1(0, &adapter) != S_OK) {
        std::fprintf(stderr, "no adapter\n");
        return 1;
    }
    DXGI_ADAPTER_DESC1 desc{};
    adapter->GetDesc1(&desc);
    std::printf("adapter: ");
    for (const WCHAR* c = desc.Description; *c != 0; ++c) {
        std::printf("%c", static_cast<char>(*c));
    }
    std::printf(", %llu MB\n", static_cast<unsigned long long>(desc.DedicatedVideoMemory >> 20));

    ID3D12Device* device = nullptr;
    const HRESULT hr = D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_ID3D12Device,
                                         reinterpret_cast<void**>(&device));
    if (hr != S_OK || device == nullptr) {
        std::fprintf(stderr, "D3D12CreateDevice failed: 0x%08x\n", static_cast<unsigned>(hr));
        return 1;
    }
    std::printf("D3D12 device created, nodes: %u\n", device->GetNodeCount());

    device->Release();
    adapter->Release();
    factory->Release();
    return 0;
}
