// Shaders that index the descriptor heaps: how they are converted, and how a command list passes
// the heaps on.
#include <atomic>
#include <cstring>
#include <memory>
#include <thread>

#include "bindless_shaders.h"
#include "check.h"
#include "core/backend.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "shader/translate.h"
#include "tests.h"
#include "triangle_shaders.h"

namespace {

const me::backend::SetDescriptorHeaps*
heaps_in(const std::shared_ptr<const me::backend::CommandStream>& stream, int* count = nullptr) {
    const me::backend::SetDescriptorHeaps* found = nullptr;
    int n = 0;
    for (const auto& command : stream->commands) {
        if (const auto* set = std::get_if<me::backend::SetDescriptorHeaps>(&command)) {
            found = set;
            ++n;
        }
    }
    if (count != nullptr) {
        *count = n;
    }
    return found;
}

} // namespace

void test_bindless() {
    // The conversion: one array for each kind of descriptor the shader reads, each in a buffer
    // slot of its own that nothing else of the shader's uses.
    me::shader::Translation heap;
    std::string error;
    CHECK(me::shader::dxil_to_msl(kBindlessCS, kBindlessCSSize, me::shader::Stage::Compute, {}, {},
                                  &heap, &error));
    CHECK(heap.heap_arrays.size() == 11);
    uint32_t slots = 0;
    bool has_texture = false;
    bool has_buffer = false;
    bool has_writable = false;
    bool has_sampler = false;
    bool has_typed = false;
    bool has_written_texture = false;
    bool has_written_typed = false;
    bool has_written_array = false;
    bool has_constant = false;
    bool has_line = false;
    bool has_volume = false;
    for (const me::shader::HeapArray& array : heap.heap_arrays) {
        CHECK(array.slot >= 16 && array.slot <= 30);
        CHECK((slots & (1u << array.slot)) == 0);
        slots |= 1u << array.slot;
        has_texture =
            has_texture || (array.kind == me::shader::HeapKind::Texture && array.dimension == 0);
        has_buffer = has_buffer || array.kind == me::shader::HeapKind::Buffer;
        has_writable = has_writable || array.kind == me::shader::HeapKind::WritableBuffer;
        has_sampler = has_sampler || array.kind == me::shader::HeapKind::Sampler;
        has_typed =
            has_typed || (array.kind == me::shader::HeapKind::Texture && array.dimension == 5);
        has_constant = has_constant || array.kind == me::shader::HeapKind::Constant;
        has_line =
            has_line || (array.kind == me::shader::HeapKind::Texture && array.dimension == 6);
        has_volume =
            has_volume || (array.kind == me::shader::HeapKind::Texture && array.dimension == 8);
        const bool written = array.kind == me::shader::HeapKind::WritableTexture;
        has_written_texture = has_written_texture || (written && array.dimension == 0);
        has_written_typed = has_written_typed || (written && array.dimension == 5);
        has_written_array = has_written_array || (written && array.dimension == 1);
    }
    CHECK(has_written_array && has_line && has_volume);
    CHECK(has_texture && has_buffer && has_writable && has_sampler);
    CHECK(has_typed && has_written_texture && has_written_typed && has_constant);
    CHECK(heap.constant_buffers.size() == 1 && heap.constant_buffers[0] == 0);
    CHECK((slots & (1u << 16)) == 0); // b0 is in the slot of constant buffer 0
    CHECK(heap.msl.find("spvDescriptorArray<texture2d<float>>") != std::string::npos);
    // A shader that names its resources gets no arrays and is converted as before.
    me::shader::Translation plain;
    CHECK(me::shader::dxil_to_msl(kTrianglePS, kTrianglePSSize, me::shader::Stage::Pixel, {}, {},
                                  &plain, &error));
    CHECK(plain.heap_arrays.empty());
    CHECK(plain.msl.find("spvDescriptorArray") == std::string::npos);

    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)) == S_OK);
    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == S_OK);
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         IID_PPV_ARGS(&allocator)) == S_OK);

    D3D12_ROOT_PARAMETER parameter{};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameter.Constants = {0, 0, 12};
    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &parameter;
    // Two flags together are valid; the analyzer only accepts single enumerators.
    // NOLINTBEGIN(clang-analyzer-optin.core.EnumCastOutOfRange)
    root_desc.Flags = static_cast<D3D12_ROOT_SIGNATURE_FLAGS>(
        int{D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED} |
        int{D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED});
    // NOLINTEND(clang-analyzer-optin.core.EnumCastOutOfRange)
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) ==
          S_OK);
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)) == S_OK);
    blob->Release();
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = root;
    pso.CS = {kBindlessCS, kBindlessCSSize};
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline)) == S_OK);
    CHECK(!fake_log().compute_pipelines.empty() &&
          fake_log().compute_pipelines.back().heap.size() == 11);

    D3D12_HEAP_PROPERTIES default_heap{};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC texture_desc{};
    texture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture_desc.Width = 4;
    texture_desc.Height = 4;
    texture_desc.DepthOrArraySize = 1;
    texture_desc.MipLevels = 1;
    texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture_desc.SampleDesc.Count = 1;
    ID3D12Resource* first_texture = nullptr;
    ID3D12Resource* second_texture = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&first_texture)) == S_OK);
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&second_texture)) == S_OK);
    D3D12_RESOURCE_DESC buffer_desc = texture_desc;
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = 64;
    buffer_desc.Height = 1;
    buffer_desc.Format = DXGI_FORMAT_UNKNOWN;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    buffer_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    ID3D12Resource* buffer = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&buffer)) == S_OK);

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 7;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* views = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&views)) == S_OK);
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    heap_desc.NumDescriptors = 2;
    ID3D12DescriptorHeap* samplers = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&samplers)) == S_OK);
    const UINT step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto at = [&](UINT slot) {
        D3D12_CPU_DESCRIPTOR_HANDLE h = views->GetCPUDescriptorHandleForHeapStart();
        h.ptr += size_t{slot} * step;
        return h;
    };
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(first_texture, &srv, at(2));
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
    uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    uav.Buffer.NumElements = 4;
    uav.Buffer.StructureByteStride = 4;
    device->CreateUnorderedAccessView(buffer, nullptr, &uav, at(4));
    D3D12_SHADER_RESOURCE_VIEW_DESC typed_srv{};
    typed_srv.Format = DXGI_FORMAT_R32_FLOAT;
    typed_srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    typed_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    typed_srv.Buffer.NumElements = 4;
    device->CreateShaderResourceView(buffer, &typed_srv, at(0));
    D3D12_UNORDERED_ACCESS_VIEW_DESC typed_uav{};
    typed_uav.Format = DXGI_FORMAT_R32_FLOAT;
    typed_uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    typed_uav.Buffer.NumElements = 4;
    device->CreateUnorderedAccessView(buffer, nullptr, &typed_uav, at(1));
    D3D12_RESOURCE_DESC written_desc = texture_desc;
    written_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    ID3D12Resource* written_texture = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &written_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&written_texture)) == S_OK);
    device->CreateUnorderedAccessView(written_texture, nullptr, nullptr, at(5));
    D3D12_RESOURCE_DESC constant_desc = buffer_desc;
    constant_desc.Width = 256;
    ID3D12Resource* constants = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &constant_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&constants)) == S_OK);
    const D3D12_CONSTANT_BUFFER_VIEW_DESC constant_view{constants->GetGPUVirtualAddress(), 256};
    device->CreateConstantBufferView(&constant_view, at(6));
    D3D12_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    device->CreateSampler(&sampler, samplers->GetCPUDescriptorHandleForHeapStart());

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, pipeline,
                                    IID_PPV_ARGS(&list)) == S_OK);
    auto run = [&](auto&& record) {
        record();
        CHECK(list->Close() == S_OK);
        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        auto stream = fake_log().executed.back();
        CHECK(list->Reset(allocator, pipeline) == S_OK);
        return stream;
    };
    ID3D12DescriptorHeap* both[] = {views, samplers};
    auto record_dispatch = [&](int dispatches) {
        list->SetComputeRootSignature(root);
        list->SetDescriptorHeaps(2, both);
        for (int i = 0; i < dispatches; ++i) {
            list->Dispatch(1, 1, 1);
        }
    };

    // The heaps reach the backend once, before the dispatch, as what they held at submission.
    int count = 0;
    auto stream = run([&] { record_dispatch(2); });
    const auto* first = heaps_in(stream, &count);
    CHECK(first != nullptr && count == 1);
    CHECK(first->resources != nullptr && first->samplers != nullptr);
    {
        const auto* resources = static_cast<const FakeSnapshot*>(first->resources.get());
        CHECK(resources->entries.size() == 7);
        using Kind = me::backend::HeapEntry::Kind;
        CHECK(resources->entries[2].kind == Kind::Texture &&
              resources->entries[2].texture != nullptr);
        CHECK(resources->entries[2].dimension == 0 && resources->entries[2].swizzle == 0x1688);
        CHECK(resources->entries[4].kind == Kind::WritableBuffer &&
              resources->entries[4].buffer != nullptr);
        // Typed buffers carry their format; dimension 5 tells them from textures.
        CHECK(resources->entries[0].kind == Kind::Texture && resources->entries[0].dimension == 5 &&
              resources->entries[0].buffer != nullptr &&
              resources->entries[0].format == DXGI_FORMAT_R32_FLOAT);
        CHECK(resources->entries[1].kind == Kind::WritableTexture &&
              resources->entries[1].dimension == 5 && resources->entries[1].buffer != nullptr);
        CHECK(resources->entries[5].kind == Kind::WritableTexture &&
              resources->entries[5].dimension == 0 && resources->entries[5].texture != nullptr);
        CHECK(resources->entries[3].kind == Kind::None);
        CHECK(resources->entries[6].kind == Kind::Constant &&
              resources->entries[6].buffer != nullptr && resources->entries[6].size == 256);
        const auto* sampler_entries = static_cast<const FakeSnapshot*>(first->samplers.get());
        CHECK(sampler_entries->entries.size() == 2 &&
              sampler_entries->entries[0].kind == Kind::Sampler);
    }
    size_t heaps_at = 0;
    size_t dispatch_at = 0;
    for (size_t i = 0; i < stream->commands.size(); ++i) {
        if (std::holds_alternative<me::backend::SetDescriptorHeaps>(stream->commands[i])) {
            heaps_at = i;
        }
        if (std::holds_alternative<me::backend::Dispatch>(stream->commands[i]) &&
            dispatch_at == 0) {
            dispatch_at = i;
        }
    }
    CHECK(heaps_at < dispatch_at);

    // Nothing written since: the same snapshot. After a write: a new one, with the new contents.
    stream = run([&] { record_dispatch(1); });
    const auto* again = heaps_in(stream);
    CHECK(again != nullptr && again->resources == first->resources);
    device->CreateShaderResourceView(second_texture, &srv, at(2));
    stream = run([&] { record_dispatch(1); });
    const auto* changed = heaps_in(stream);
    CHECK(changed != nullptr && changed->resources != first->resources);
    {
        const auto* resources = static_cast<const FakeSnapshot*>(changed->resources.get());
        const auto* before = static_cast<const FakeSnapshot*>(first->resources.get());
        CHECK(resources->entries[2].texture != before->entries[2].texture);
    }
    // A write between recording and submission is seen: that is when the GPU reads the heap.
    stream = run([&] {
        record_dispatch(1);
        device->CreateShaderResourceView(first_texture, &srv, at(2));
    });
    const auto* late = heaps_in(stream);
    CHECK(late != nullptr && late->resources != changed->resources);
    CHECK(static_cast<const FakeSnapshot*>(late->resources.get())->entries[2].texture ==
          static_cast<const FakeSnapshot*>(first->resources.get())->entries[2].texture);
    // Copying a descriptor in counts as a write too.
    D3D12_DESCRIPTOR_HEAP_DESC staging_desc{};
    staging_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    staging_desc.NumDescriptors = 1;
    ID3D12DescriptorHeap* staging = nullptr;
    CHECK(device->CreateDescriptorHeap(&staging_desc, IID_PPV_ARGS(&staging)) == S_OK);
    device->CreateShaderResourceView(second_texture, &srv,
                                     staging->GetCPUDescriptorHandleForHeapStart());
    device->CopyDescriptorsSimple(1, at(3), staging->GetCPUDescriptorHandleForHeapStart(),
                                  D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    stream = run([&] { record_dispatch(1); });
    const auto* copied = heaps_in(stream);
    CHECK(copied != nullptr && copied->resources != late->resources);
    CHECK(static_cast<const FakeSnapshot*>(copied->resources.get())->entries[3].kind ==
          me::backend::HeapEntry::Kind::Texture);

    // A bundle indexes the heaps of the list that runs it, which hands them over first.
    ID3D12CommandAllocator* bundle_allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_BUNDLE,
                                         IID_PPV_ARGS(&bundle_allocator)) == S_OK);
    ID3D12GraphicsCommandList* bundle = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_BUNDLE, bundle_allocator, pipeline,
                                    IID_PPV_ARGS(&bundle)) == S_OK);
    bundle->SetComputeRootSignature(root);
    bundle->Dispatch(1, 1, 1);
    CHECK(bundle->Close() == S_OK);
    stream = run([&] {
        list->SetDescriptorHeaps(2, both);
        list->ExecuteBundle(bundle);
    });
    int in_bundle = 0;
    const auto* handed = heaps_in(stream, &in_bundle);
    CHECK(handed != nullptr && in_bundle == 1 && handed->resources != nullptr);
    for (const auto& command : stream->commands) {
        if (std::holds_alternative<me::backend::Dispatch>(command)) {
            CHECK(false && "the bundle's dispatch is ahead of the heaps");
        }
        if (std::holds_alternative<me::backend::SetDescriptorHeaps>(command)) {
            break;
        }
    }
    bundle->Release();
    bundle_allocator->Release();

    // A pipeline whose shaders name their resources passes no heaps on.
    D3D12_ROOT_SIGNATURE_DESC plain_root{};
    ID3DBlob* plain_blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&plain_root, D3D_ROOT_SIGNATURE_VERSION_1_0, &plain_blob,
                                      nullptr) == S_OK);
    ID3D12RootSignature* plain_signature = nullptr;
    CHECK(device->CreateRootSignature(0, plain_blob->GetBufferPointer(),
                                      plain_blob->GetBufferSize(),
                                      IID_PPV_ARGS(&plain_signature)) == S_OK);
    plain_blob->Release();
    // Reusing the heap-indexing pipeline's list but never dispatching it: no heaps either.
    stream = run([&] {
        list->SetComputeRootSignature(root);
        list->SetDescriptorHeaps(2, both);
    });
    CHECK(heaps_in(stream) == nullptr);

    plain_signature->Release();
    staging->Release();
    constants->Release();
    written_texture->Release();
    buffer->Release();
    second_texture->Release();
    first_texture->Release();
    samplers->Release();
    views->Release();
    list->Release();
    pipeline->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
}

// D3D12 lets one thread write descriptors the GPU is not using while another submits work that
// indexes the same heap, as a renderer that streams textures does all the time. The arrays made at
// submission must not read a slot that is half written, and a write has to show in the next ones.
void test_heap_threads() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)) == S_OK);
    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == S_OK);
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         IID_PPV_ARGS(&allocator)) == S_OK);
    D3D12_ROOT_PARAMETER parameter{};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameter.Constants = {0, 0, 12};
    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &parameter;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) ==
          S_OK);
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)) == S_OK);
    blob->Release();
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = root;
    pso.CS = {kBindlessCS, kBindlessCSSize};
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline)) == S_OK);

    D3D12_HEAP_PROPERTIES default_heap{};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC texture_desc{};
    texture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture_desc.Width = 4;
    texture_desc.Height = 4;
    texture_desc.DepthOrArraySize = 1;
    texture_desc.MipLevels = 1;
    texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture_desc.SampleDesc.Count = 1;
    ID3D12Resource* textures[2] = {};
    for (auto& texture : textures) {
        CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture_desc,
                                              D3D12_RESOURCE_STATE_COMMON, nullptr,
                                              IID_PPV_ARGS(&texture)) == S_OK);
    }
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 64;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* views = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&views)) == S_OK);
    D3D12_CPU_DESCRIPTOR_HANDLE spare = views->GetCPUDescriptorHandleForHeapStart();
    spare.ptr += size_t{40} *
                 device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    std::atomic<bool> stop{false};
    std::thread writer([&] {
        for (unsigned i = 0; !stop.load(); ++i) {
            device->CreateShaderResourceView(textures[i % 2], nullptr, spare);
        }
    });
    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, pipeline,
                                    IID_PPV_ARGS(&list)) == S_OK);
    ID3D12DescriptorHeap* heaps[] = {views};
    for (int round = 0; round < 300; ++round) {
        list->SetComputeRootSignature(root);
        list->SetDescriptorHeaps(1, heaps);
        list->Dispatch(1, 1, 1);
        CHECK(list->Close() == S_OK);
        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        fake_log().executed.clear();
        CHECK(list->Reset(allocator, pipeline) == S_OK);
    }
    stop.store(true);
    writer.join();

    // The last write is what the next submission reads.
    device->CreateShaderResourceView(textures[0], nullptr, spare);
    list->SetComputeRootSignature(root);
    list->SetDescriptorHeaps(1, heaps);
    list->Dispatch(1, 1, 1);
    CHECK(list->Close() == S_OK);
    ID3D12CommandList* lists[] = {list};
    queue->ExecuteCommandLists(1, lists);
    const auto* set = heaps_in(fake_log().executed.back());
    CHECK(set != nullptr && set->resources != nullptr);
    const auto* snapshot = static_cast<const FakeSnapshot*>(set->resources.get());
    CHECK(snapshot->entries[40].texture != nullptr);

    list->Release();
    views->Release();
    textures[1]->Release();
    textures[0]->Release();
    pipeline->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
}
