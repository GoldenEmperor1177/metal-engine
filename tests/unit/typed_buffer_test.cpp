#include <dxgi1_4.h>

#include <string>

#include "check.h"
#include "core/backend.h"
#include "core/binding.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "shader/translate.h"
#include "tests.h"
#include "typedbuffer_shaders.h"

void test_typed_buffers() {
    // Both the Buffer<float4> and the RWBuffer<uint> become Metal textures at the slots of their
    // registers.
    me::shader::Translation out;
    std::string error;
    CHECK(me::shader::dxil_to_msl(kTypedBufferCS, kTypedBufferCSSize, me::shader::Stage::Compute,
                                  {}, {}, &out, &error));
    CHECK(out.textures.size() == 1 && out.uav_textures.size() == 1 && out.buffer_views.empty() &&
          out.unordered_access_views.empty());
    CHECK(out.msl.find("texture_buffer<") != std::string::npos &&
          out.msl.find("[[texture(" + std::to_string(me::kUavTextureBase) + ")]]") !=
              std::string::npos);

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

    D3D12_HEAP_PROPERTIES upload{};
    upload.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = 1024;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* buffer = nullptr;
    CHECK(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&buffer)) == S_OK);

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 8;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)) == S_OK);
    const UINT step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto at = [&](UINT i) {
        D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += size_t{i} * step;
        return h;
    };
    auto srv = [&](UINT slot, DXGI_FORMAT format, UINT64 first, UINT count) {
        D3D12_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = format;
        d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        d.Buffer.FirstElement = first;
        d.Buffer.NumElements = count;
        device->CreateShaderResourceView(buffer, &d, at(slot));
    };
    // SRVs 0..3: 16 float4 texels from texel 2; a range past the end; a block-compressed format;
    // a depth format. Only the first is a view.
    srv(0, DXGI_FORMAT_R32G32B32A32_FLOAT, 2, 16);
    srv(1, DXGI_FORMAT_R32G32B32A32_FLOAT, 60, 5);
    srv(2, DXGI_FORMAT_BC1_UNORM, 0, 4);
    srv(3, DXGI_FORMAT_D32_FLOAT, 0, 4);
    // UAVs 4..5: 64 R32_UINT texels, and none at all.
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
    uav.Format = DXGI_FORMAT_R32_UINT;
    uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    uav.Buffer.NumElements = 64;
    device->CreateUnorderedAccessView(buffer, nullptr, &uav, at(4));
    uav.Buffer.NumElements = 0;
    device->CreateUnorderedAccessView(buffer, nullptr, &uav, at(5));

    D3D12_DESCRIPTOR_RANGE ranges[2] = {};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = 4;
    ranges[0].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    ranges[1].NumDescriptors = 2;
    ranges[1].BaseShaderRegister = 3;
    ranges[1].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    D3D12_ROOT_PARAMETER param{};
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    param.DescriptorTable = {2, ranges};
    param.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &param;
    ID3DBlob* blob = nullptr;
    ID3D12RootSignature* root = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) ==
          S_OK);
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)) == S_OK);
    CHECK(blob->Release() == 0);
    list->SetComputeRootSignature(root);
    ID3D12DescriptorHeap* heaps[] = {heap};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    CHECK(list->Close() == S_OK);
    ID3D12CommandList* lists[] = {list};
    queue->ExecuteCommandLists(1, lists);
    const auto stream = fake_log().executed.back();

    CHECK(stream->commands.size() == 2);
    const auto& read = std::get<me::backend::SetTexture>(stream->commands[0]);
    CHECK(read.texture == nullptr && read.buffer != nullptr && read.slot == 0 && read.stages == 4 &&
          read.format == DXGI_FORMAT_R32G32B32A32_FLOAT && read.buffer_offset == 32 &&
          read.buffer_size == 256);
    const auto& write = std::get<me::backend::SetTexture>(stream->commands[1]);
    CHECK(write.slot == me::kUavTextureBase + 3 && write.format == DXGI_FORMAT_R32_UINT &&
          write.buffer_offset == 0 && write.buffer_size == 256);

    CHECK(list->Reset(allocator, nullptr) == S_OK); // drops the list's hold on the root signature
    CHECK(root->Release() == 0);
    CHECK(heap->Release() == 0);
    CHECK(buffer->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(device->Release() == 0);
}
