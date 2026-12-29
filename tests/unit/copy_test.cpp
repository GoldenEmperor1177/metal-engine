#include <dxgi1_4.h>

#include "check.h"
#include "core/backend.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

namespace {

D3D12_RESOURCE_DESC texture_desc(UINT width, UINT height, UINT layers, UINT mips,
                                 DXGI_FORMAT format) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = width;
    d.Height = height;
    d.DepthOrArraySize = static_cast<UINT16>(layers);
    d.MipLevels = static_cast<UINT16>(mips);
    d.Format = format;
    d.SampleDesc.Count = 1;
    return d;
}

D3D12_RESOURCE_DESC buffer_desc(UINT64 size) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return d;
}

} // namespace

void test_copies() {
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
    auto make = [&](const D3D12_RESOURCE_DESC& desc) {
        ID3D12Resource* resource = nullptr;
        CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                              D3D12_RESOURCE_STATE_COMMON, nullptr,
                                              IID_PPV_ARGS(&resource)) == S_OK);
        return resource;
    };
    auto execute = [&] {
        CHECK(list->Close() == S_OK);
        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        auto stream = fake_log().executed.back();
        CHECK(list->Reset(allocator, nullptr) == S_OK);
        return stream;
    };

    // Descriptors: a range copy moves the slots, and mismatched ranges move nothing.
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 8;
    ID3D12DescriptorHeap* cpu_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&cpu_heap)) == S_OK);
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* gpu_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&gpu_heap)) == S_OK);
    const UINT step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto at = [&](ID3D12DescriptorHeap* h, UINT index) {
        D3D12_CPU_DESCRIPTOR_HANDLE handle = h->GetCPUDescriptorHandleForHeapStart();
        handle.ptr += SIZE_T{index} * step;
        return handle;
    };
    ID3D12Resource* constants = make(buffer_desc(1024));
    D3D12_CONSTANT_BUFFER_VIEW_DESC cbv{};
    cbv.BufferLocation = constants->GetGPUVirtualAddress();
    cbv.SizeInBytes = 256;
    device->CreateConstantBufferView(&cbv, at(cpu_heap, 0));
    cbv.BufferLocation += 256;
    device->CreateConstantBufferView(&cbv, at(cpu_heap, 1));
    cbv.BufferLocation += 256;
    device->CreateConstantBufferView(&cbv, at(cpu_heap, 2));

    // Two source ranges (slot 0, then slots 1 and 2) into two destination ranges (slots 5 and 6,
    // then slot 3), which cuts the source range in the middle.
    const D3D12_CPU_DESCRIPTOR_HANDLE sources[] = {at(cpu_heap, 0), at(cpu_heap, 1)};
    const UINT source_sizes[] = {1, 2};
    const D3D12_CPU_DESCRIPTOR_HANDLE destinations[] = {at(gpu_heap, 5), at(gpu_heap, 3)};
    const UINT destination_sizes[] = {2, 1};
    device->CopyDescriptors(2, destinations, destination_sizes, 2, sources, source_sizes,
                            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    ID3D12RootSignature* root = nullptr;
    {
        D3D12_DESCRIPTOR_RANGE range{};
        range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
        range.NumDescriptors = 1;
        range.OffsetInDescriptorsFromTableStart = 0;
        D3D12_ROOT_PARAMETER parameter{};
        parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameter.DescriptorTable = {1, &range};
        parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        D3D12_ROOT_SIGNATURE_DESC root_desc{};
        root_desc.NumParameters = 1;
        root_desc.pParameters = &parameter;
        ID3DBlob* blob = nullptr;
        CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob,
                                          nullptr) == S_OK);
        CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                          IID_PPV_ARGS(&root)) == S_OK);
        CHECK(blob->Release() == 0);
    }
    ID3D12DescriptorHeap* heaps[] = {gpu_heap};
    auto bound_offset = [&](UINT index) {
        list->SetComputeRootSignature(root);
        list->SetDescriptorHeaps(1, heaps);
        D3D12_GPU_DESCRIPTOR_HANDLE gpu = gpu_heap->GetGPUDescriptorHandleForHeapStart();
        gpu.ptr += UINT64{index} * step;
        list->SetComputeRootDescriptorTable(0, gpu);
        auto stream = execute();
        for (const auto& command : stream->commands) {
            if (const auto* set = std::get_if<me::backend::SetConstantBuffer>(&command)) {
                return set->offset;
            }
        }
        return UINT64_MAX;
    };
    CHECK(bound_offset(5) == 0);          // source slot 0
    CHECK(bound_offset(6) == 256);        // source slot 1
    CHECK(bound_offset(3) == 512);        // source slot 2
    CHECK(bound_offset(4) == UINT64_MAX); // untouched

    // Totals that differ copy nothing; so does a range with no start.
    const UINT short_sizes[] = {1, 1};
    device->CopyDescriptors(2, destinations, short_sizes, 2, sources, source_sizes,
                            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    device->CopyDescriptors(0, nullptr, nullptr, 0, nullptr, nullptr,
                            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    CHECK(bound_offset(3) == 512);
    // The simple form copies a run, and a null size array means single descriptors.
    device->CopyDescriptorsSimple(2, at(gpu_heap, 0), at(cpu_heap, 0),
                                  D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    CHECK(bound_offset(0) == 0 && bound_offset(1) == 256);
    const D3D12_CPU_DESCRIPTOR_HANDLE one_source[] = {at(cpu_heap, 0)};
    const D3D12_CPU_DESCRIPTOR_HANDLE one_destination[] = {at(gpu_heap, 7)};
    device->CopyDescriptors(1, one_destination, nullptr, 1, one_source, nullptr,
                            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    CHECK(bound_offset(7) == 0);

    // CopyResource on buffers: the whole buffer, only between buffers of one size.
    ID3D12Resource* first = make(buffer_desc(128));
    ID3D12Resource* second = make(buffer_desc(128));
    ID3D12Resource* other = make(buffer_desc(64));
    list->CopyResource(second, first);
    auto stream = execute();
    CHECK(stream->commands.size() == 1);
    const auto& buffer_copy = std::get<me::backend::CopyBuffer>(stream->commands[0]);
    CHECK(buffer_copy.size == 128 && buffer_copy.source_offset == 0 &&
          buffer_copy.destination_offset == 0);
    list->CopyResource(other, first);
    list->CopyResource(first, first);
    list->CopyResource(first, nullptr);
    CHECK(execute()->commands.empty());

    // CopyResource on textures: one copy per subresource, and only for the same description.
    ID3D12Resource* from = make(texture_desc(32, 16, 2, 3, DXGI_FORMAT_R8G8B8A8_UNORM));
    ID3D12Resource* to = make(texture_desc(32, 16, 2, 3, DXGI_FORMAT_R8G8B8A8_UNORM));
    list->CopyResource(to, from);
    stream = execute();
    CHECK(stream->commands.size() == 6);
    const auto& last = std::get<me::backend::CopyTexture>(stream->commands[5]);
    CHECK(last.source_mip == 2 && last.source_layer == 1 && last.destination_mip == 2 &&
          last.destination_layer == 1 && last.width == 8 && last.height == 4);
    ID3D12Resource* different = make(texture_desc(32, 16, 2, 3, DXGI_FORMAT_B8G8R8A8_UNORM));
    ID3D12Resource* smaller = make(texture_desc(16, 16, 2, 3, DXGI_FORMAT_R8G8B8A8_UNORM));
    list->CopyResource(different, from);
    list->CopyResource(smaller, from);
    list->CopyResource(constants, from);
    list->CopyResource(from, constants);
    CHECK(execute()->commands.empty());

    // A region copy between textures: a box into a different mip and layer.
    D3D12_TEXTURE_COPY_LOCATION dst{};
    dst.pResource = to;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.SubresourceIndex = 4; // mip 1 of layer 1
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = from;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.SubresourceIndex = 0;
    const D3D12_BOX box = {8, 4, 0, 16, 8, 1};
    list->CopyTextureRegion(&dst, 2, 1, 0, &src, &box);
    stream = execute();
    CHECK(stream->commands.size() == 1);
    const auto& region = std::get<me::backend::CopyTexture>(stream->commands[0]);
    CHECK(region.source_mip == 0 && region.source_layer == 0 && region.source_x == 8 &&
          region.source_y == 4 && region.width == 8 && region.height == 4 &&
          region.destination_mip == 1 && region.destination_layer == 1 &&
          region.destination_x == 2 && region.destination_y == 1);

    // Ignored: past the destination, a box outside the source, a missing subresource, a copy
    // into the same subresource, a depth slice, and a different format.
    list->CopyTextureRegion(&dst, 12, 0, 0, &src, &box);
    const D3D12_BOX outside = {0, 0, 0, 64, 8, 1};
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, &outside);
    D3D12_TEXTURE_COPY_LOCATION missing = src;
    missing.SubresourceIndex = 99;
    list->CopyTextureRegion(&dst, 0, 0, 0, &missing, nullptr);
    list->CopyTextureRegion(&src, 0, 0, 0, &src, nullptr);
    list->CopyTextureRegion(&dst, 0, 0, 1, &src, nullptr);
    D3D12_TEXTURE_COPY_LOCATION other_format = dst;
    other_format.pResource = different;
    list->CopyTextureRegion(&other_format, 0, 0, 0, &src, nullptr);
    CHECK(execute()->commands.empty());

    for (ID3D12Resource* resource :
         {constants, first, second, other, from, to, different, smaller}) {
        CHECK(resource->Release() == 0);
    }
    CHECK(root->Release() == 0);
    CHECK(cpu_heap->Release() == 0);
    CHECK(gpu_heap->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(device->Release() == 0);
}
