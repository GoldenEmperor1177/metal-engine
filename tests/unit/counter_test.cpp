#include <dxgi1_4.h>

#include <cstring>

#include "check.h"
#include "core/backend.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "shader/translate.h"
#include "tests.h"
#include "uavcounter_shaders.h"

void test_uav_counters() {
    // Both shaders use the counter of u0, which sits in buffer slot 15.
    me::shader::Translation out;
    std::string error;
    CHECK(me::shader::dxil_to_msl(kUavCounterFill, kUavCounterFillSize, me::shader::Stage::Compute,
                                  {}, {}, &out, &error));
    CHECK(out.uav_counters.size() == 1 && out.uav_counters[0] == 0);
    CHECK(out.msl.find("[[buffer(15)]]") != std::string::npos);
    CHECK(me::shader::dxil_to_msl(kUavCounterDrain, kUavCounterDrainSize,
                                  me::shader::Stage::Compute, {}, {}, &out, &error));
    CHECK(out.uav_counters.size() == 1 && out.unordered_access_views.size() == 2);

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
    auto make = [&](UINT64 size) {
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        d.Width = size;
        d.Height = 1;
        d.DepthOrArraySize = 1;
        d.MipLevels = 1;
        d.SampleDesc.Count = 1;
        d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        const uint32_t flag = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        std::memcpy(&d.Flags, &flag, sizeof flag);
        ID3D12Resource* resource = nullptr;
        CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d,
                                              D3D12_RESOURCE_STATE_COMMON, nullptr,
                                              IID_PPV_ARGS(&resource)) == S_OK);
        return resource;
    };
    ID3D12Resource* values = make(256);
    ID3D12Resource* counter = make(8192);

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 1;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* descriptors = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&descriptors)) == S_OK);

    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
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
    CHECK(blob->Release() == 0);

    // Binds the descriptor and returns what was recorded, or null when the view was refused.
    auto bound = [&](ID3D12Resource* counter_resource, UINT64 offset, UINT stride) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
        view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
        view.Buffer.NumElements = 16;
        view.Buffer.StructureByteStride = stride;
        view.Buffer.CounterOffsetInBytes = offset;
        device->CreateUnorderedAccessView(values, counter_resource, &view,
                                          descriptors->GetCPUDescriptorHandleForHeapStart());
        list->SetComputeRootSignature(root);
        ID3D12DescriptorHeap* heaps[] = {descriptors};
        list->SetDescriptorHeaps(1, heaps);
        list->SetComputeRootDescriptorTable(0, descriptors->GetGPUDescriptorHandleForHeapStart());
        CHECK(list->Close() == S_OK);
        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        auto stream = fake_log().executed.back();
        CHECK(list->Reset(allocator, nullptr) == S_OK);
        std::shared_ptr<me::backend::SetConstantBuffer> found;
        for (const auto& command : stream->commands) {
            if (const auto* set = std::get_if<me::backend::SetConstantBuffer>(&command)) {
                found = std::make_shared<me::backend::SetConstantBuffer>(*set);
            }
        }
        return found;
    };

    auto with = bound(counter, 4096, 4);
    CHECK(with != nullptr && with->counter != nullptr && with->counter_offset == 4096);
    auto without = bound(nullptr, 0, 4);
    CHECK(without != nullptr && without->counter == nullptr);
    // Refused: a misaligned offset, an offset past the buffer, an offset with no counter buffer and
    // a counter on a view that is not structured.
    CHECK(bound(counter, 4, 4) == nullptr);
    CHECK(bound(counter, 8192, 4) == nullptr);
    CHECK(bound(nullptr, 4096, 4) == nullptr);
    CHECK(bound(counter, 0, 0) == nullptr);

    with.reset();
    without.reset();
    CHECK(root->Release() == 0);
    CHECK(descriptors->Release() == 0);
    CHECK(counter->Release() == 0);
    CHECK(values->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(device->Release() == 0);
}
