// Compiles every public header a program includes, so the transplanted header set stays complete.
#include <d3d12.h>
#include <d3dx12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include "check.h"
#include "tests.h"

void test_headers() {
    const CD3DX12_HEAP_PROPERTIES upload(D3D12_HEAP_TYPE_UPLOAD);
    CHECK(upload.Type == D3D12_HEAP_TYPE_UPLOAD);
    const CD3DX12_RESOURCE_DESC buffer = CD3DX12_RESOURCE_DESC::Buffer(256);
    CHECK(buffer.Width == 256 && buffer.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER);
    CHECK(__uuidof(ID3D12Device) == IID_ID3D12Device);
}
