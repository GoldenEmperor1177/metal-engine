#include <dxgi1_4.h>

#include <cstring>

#include "check.h"
#include "core/backend.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

void test_component_mapping() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);
    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == S_OK);
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         IID_PPV_ARGS(&allocator)) == S_OK);
    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&list)) == S_OK);

    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = 8;
    desc.Height = 8;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    ID3D12Resource* texture = nullptr;
    CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&texture)) == S_OK);

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 1;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* views = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&views)) == S_OK);
    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors = 1;
    D3D12_ROOT_PARAMETER parameter{};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameter.DescriptorTable = {1, &range};
    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &parameter;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr) ==
          S_OK);
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)) == S_OK);
    blob->Release();

    // The mapping the bound view carries, as the command stream has it.
    auto mapping_bound = [&](UINT mapping) {
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        view.Shader4ComponentMapping = mapping;
        view.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(texture, &view,
                                         views->GetCPUDescriptorHandleForHeapStart());
        list->SetComputeRootSignature(root);
        ID3D12DescriptorHeap* heaps[] = {views};
        list->SetDescriptorHeaps(1, heaps);
        list->SetComputeRootDescriptorTable(0, views->GetGPUDescriptorHandleForHeapStart());
        CHECK(list->Close() == S_OK);
        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        auto stream = fake_log().executed.back();
        CHECK(list->Reset(allocator, nullptr) == S_OK);
        for (const auto& command : stream->commands) {
            if (const auto* set = std::get_if<me::backend::SetTexture>(&command)) {
                return set->swizzle;
            }
        }
        return 0u;
    };
    const UINT identity = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    CHECK(mapping_bound(identity) == identity);
    const UINT swapped = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
        D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_2,
        D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_1,
        D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0,
        D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_3);
    CHECK(mapping_bound(swapped) == swapped);
    const UINT forced = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
        D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1, D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0,
        D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_3,
        D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_3);
    CHECK(mapping_bound(forced) == forced);
    // The always-set bit is added when a program leaves it out, and a source that does not exist
    // (6 or 7) leaves the view with the plain mapping.
    CHECK(mapping_bound(swapped & 0xFFF) == swapped);
    CHECK(mapping_bound(0x1006) == identity);
    CHECK(mapping_bound(0x7 << 9) == identity);

    root->Release();
    views->Release();
    texture->Release();
    list->Release();
    allocator->Release();
    queue->Release();
    device->Release();
}
