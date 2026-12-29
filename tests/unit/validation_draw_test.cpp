// The debug layer's checks at draw time, on resource use, on descriptors and on creation.
#include <dxgi1_4.h>

#include <cstring>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "compute_shaders.h"
#include "core/backend.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"
#include "triangle_shaders.h"

namespace {

struct World {
    ID3D12Device* device = nullptr;
    ID3D12InfoQueue* queue = nullptr;
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    ID3D12RootSignature* root = nullptr;
    ID3D12RootSignature* other_root = nullptr;
    ID3D12RootSignature* compute_root = nullptr;
    ID3D12PipelineState* pso = nullptr;
    ID3D12PipelineState* compute = nullptr;
    ID3D12Resource* vertices = nullptr;
    ID3D12Resource* indices = nullptr;

    static ID3D12RootSignature* make_root(ID3D12Device* device, bool table) {
        D3D12_DESCRIPTOR_RANGE range{};
        range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        range.NumDescriptors = 1;
        range.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[0].DescriptorTable = {1, &range};
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[1].Constants = {0, 0, 4};
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = table ? 2 : 0;
        desc.pParameters = table ? params : nullptr;
        desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        ID3DBlob* blob = nullptr;
        ID3D12RootSignature* root = nullptr;
        CHECK(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) ==
              S_OK);
        CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                          IID_PPV_ARGS(&root)) == S_OK);
        blob->Release();
        return root;
    }

    static ID3D12Resource* buffer(ID3D12Device* device, UINT64 size) {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = size;
        desc.Height = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ID3D12Resource* resource = nullptr;
        CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                              D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                              IID_PPV_ARGS(&resource)) == S_OK);
        return resource;
    }

    World() {
        fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
        fake_log() = {};
        ID3D12Debug* debug = nullptr;
        CHECK(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)) == S_OK);
        debug->EnableDebugLayer();
        debug->Release();
        CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);
        CHECK(device->QueryInterface(IID_PPV_ARGS(&queue)) == S_OK);
        queue->SetMuteDebugOutput(TRUE);
        CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                             IID_PPV_ARGS(&allocator)) == S_OK);
        CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                        IID_PPV_ARGS(&list)) == S_OK);
        root = make_root(device, true);
        other_root = make_root(device, true);
        compute_root = make_root(device, false);
        const D3D12_INPUT_ELEMENT_DESC layout[2] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
             D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, D3D12_APPEND_ALIGNED_ELEMENT,
             D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = root;
        desc.VS = {kTriangleVS, kTriangleVSSize};
        desc.PS = {kTrianglePS, kTrianglePSSize};
        desc.InputLayout = {layout, 2};
        desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        desc.SampleMask = UINT_MAX;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        CHECK(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pso)) == S_OK);
        D3D12_COMPUTE_PIPELINE_STATE_DESC cdesc{};
        cdesc.pRootSignature = compute_root;
        cdesc.CS = {kComputeCS, kComputeCSSize};
        // The compute shader wants a table; a pipeline that is refused is just not there.
        if (device->CreateComputePipelineState(&cdesc, IID_PPV_ARGS(&compute)) != S_OK) {
            compute = nullptr;
        }
        vertices = buffer(device, 4096);
        indices = buffer(device, 64);
        queue->ClearStoredMessages();
    }
    ~World() {
        vertices->Release();
        indices->Release();
        if (compute != nullptr) {
            compute->Release();
        }
        pso->Release();
        compute_root->Release();
        other_root->Release();
        root->Release();
        list->Release();
        allocator->Release();
        queue->Release();
        CHECK(device->Release() == 0);
    }

    // The ids of the messages so far, which are then cleared.
    std::vector<D3D12_MESSAGE_ID> take() {
        std::vector<D3D12_MESSAGE_ID> ids;
        const UINT64 count = queue->GetNumStoredMessages();
        for (UINT64 i = 0; i < count; ++i) {
            SIZE_T size = 0;
            queue->GetMessage(i, nullptr, &size);
            std::vector<char> bytes(size);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(bytes.data());
            CHECK(queue->GetMessage(i, message, &size) == S_OK);
            ids.push_back(message->ID);
        }
        queue->ClearStoredMessages();
        return ids;
    }
    static bool has(const std::vector<D3D12_MESSAGE_ID>& ids, D3D12_MESSAGE_ID id) {
        for (D3D12_MESSAGE_ID found : ids) {
            if (found == id) {
                return true;
            }
        }
        return false;
    }

    void bind_vertices() {
        D3D12_VERTEX_BUFFER_VIEW view{vertices->GetGPUVirtualAddress(), 4096, 28};
        list->IASetVertexBuffers(0, 1, &view);
    }
};

} // namespace

void test_validation_draws() {
    World w;
    ID3D12GraphicsCommandList* list = w.list;

    // A draw with nothing set up says so, once for each thing that is missing.
    list->DrawInstanced(3, 1, 0, 0);
    {
        const auto ids = w.take();
        CHECK(World::has(ids, D3D12_MESSAGE_ID_PIPELINE_STATE_TYPE_MISMATCH));
        CHECK(World::has(ids, D3D12_MESSAGE_ID_COMMAND_LIST_DRAW_ROOT_SIGNATURE_NOT_SET));
        CHECK(World::has(ids, D3D12_MESSAGE_ID_COMMAND_LIST_DRAW_INVALID_PRIMITIVETOPOLOGY));
    }

    // A correct draw says nothing.
    list->SetGraphicsRootSignature(w.root);
    list->SetPipelineState(w.pso);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    w.bind_vertices();
    list->DrawInstanced(3, 1, 0, 0);
    CHECK(w.take().empty());

    // The root signature has to be the pipeline's.
    list->SetGraphicsRootSignature(w.other_root);
    list->DrawInstanced(3, 1, 0, 0);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_COMMAND_LIST_DRAW_ROOT_SIGNATURE_MISMATCH));
    list->SetGraphicsRootSignature(w.root);

    // The topology has to be of the kind the pipeline was made for.
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_LINELIST);
    list->DrawInstanced(3, 1, 0, 0);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_PRIMITIVE_TOPOLOGY_MISMATCH_PIPELINE_STATE));
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    list->DrawInstanced(3, 1, 0, 0);
    CHECK(w.take().empty());

    // A null view unbinds the vertex buffer, and the pipeline reads it.
    list->IASetVertexBuffers(0, 1, nullptr);
    D3D12_VERTEX_BUFFER_VIEW none{};
    list->IASetVertexBuffers(0, 1, &none);
    list->DrawInstanced(3, 1, 0, 0);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_COMMAND_LIST_DRAW_VERTEX_BUFFER_NOT_SET));
    D3D12_VERTEX_BUFFER_VIEW stray{0xDEAD0000, 16, 4};
    list->IASetVertexBuffers(0, 1, &stray);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_SET_VERTEX_BUFFERS_INVALID));
    w.bind_vertices();

    // An indexed draw needs an index buffer that holds what it reads.
    list->DrawIndexedInstanced(3, 1, 0, 0, 0);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_COMMAND_LIST_DRAW_INDEX_BUFFER_NOT_SET));
    D3D12_INDEX_BUFFER_VIEW index{w.indices->GetGPUVirtualAddress(), 12, DXGI_FORMAT_R32_UINT};
    list->IASetIndexBuffer(&index);
    list->DrawIndexedInstanced(3, 1, 0, 0, 0); // three 4-byte indices fit in 12 bytes
    CHECK(w.take().empty());
    list->DrawIndexedInstanced(4, 1, 0, 0, 0);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_COMMAND_LIST_DRAW_INDEX_BUFFER_TOO_SMALL));
    index.Format = DXGI_FORMAT_R8_UINT;
    list->IASetIndexBuffer(&index);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_SET_INDEX_BUFFER_INVALID_DESC));
    index.Format = DXGI_FORMAT_R16_UINT;
    index.BufferLocation = 0xDEAD0000;
    list->IASetIndexBuffer(&index);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_SET_INDEX_BUFFER_INVALID));

    // A scissor with no area draws nothing, which is worth a warning.
    const D3D12_RECT empty{5, 5, 5, 5};
    list->RSSetScissorRects(1, &empty);
    list->DrawInstanced(3, 1, 0, 0);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_DRAW_EMPTY_SCISSOR_RECTANGLE));

    // Dispatching with a graphics pipeline, and with no compute root signature.
    list->Dispatch(1, 1, 1);
    {
        const auto ids = w.take();
        CHECK(World::has(ids, D3D12_MESSAGE_ID_PIPELINE_STATE_TYPE_MISMATCH));
        CHECK(World::has(ids, D3D12_MESSAGE_ID_COMMAND_LIST_DISPATCH_ROOT_SIGNATURE_NOT_SET));
    }
    // A graphics draw with a compute pipeline set.
    if (w.compute != nullptr) {
        list->SetPipelineState(w.compute);
        list->DrawInstanced(3, 1, 0, 0);
        CHECK(World::has(w.take(), D3D12_MESSAGE_ID_PIPELINE_STATE_TYPE_MISMATCH));
        list->SetComputeRootSignature(w.other_root);
        list->Dispatch(1, 1, 1);
        CHECK(World::has(w.take(), D3D12_MESSAGE_ID_COMMAND_LIST_DISPATCH_ROOT_SIGNATURE_MISMATCH));
    }

    // Reset forgets all of it.
    CHECK(list->Close() == S_OK);
    CHECK(list->Reset(w.allocator, nullptr) == S_OK);
    w.queue->ClearStoredMessages();
    list->DrawInstanced(3, 1, 0, 0);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_COMMAND_LIST_DRAW_ROOT_SIGNATURE_NOT_SET));
}

void test_validation_bindings() {
    World w;
    ID3D12GraphicsCommandList* list = w.list;

    // Nothing is set yet.
    D3D12_GPU_DESCRIPTOR_HANDLE none{};
    list->SetGraphicsRootDescriptorTable(0, none);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_SET_DESCRIPTOR_TABLE_INVALID));
    const UINT value = 1;
    const UINT four[4] = {};
    list->SetGraphicsRoot32BitConstants(1, 1, &value, 0);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_SET_ROOT_CONSTANT_INVALID));

    list->SetGraphicsRootSignature(w.root);
    // The table needs a heap that was set on the list.
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 4;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(w.device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)) == S_OK);
    list->SetGraphicsRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_SET_DESCRIPTOR_TABLE_INVALID));
    ID3D12DescriptorHeap* heaps[] = {heap};
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    list->SetGraphicsRoot32BitConstants(1, 4, four, 0);
    CHECK(w.take().size() <= 1);
    list->SetGraphicsRootDescriptorTable(1, heap->GetGPUDescriptorHandleForHeapStart());
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_SET_DESCRIPTOR_TABLE_INVALID)); // not a table
    list->SetGraphicsRootDescriptorTable(9, heap->GetGPUDescriptorHandleForHeapStart());
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_SET_DESCRIPTOR_TABLE_INVALID)); // no such parameter
    list->SetGraphicsRoot32BitConstants(1, 4, four, 2);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_SET_ROOT_CONSTANT_INVALID)); // offset 2 + 4 > 4
    list->SetGraphicsRootConstantBufferView(0, w.vertices->GetGPUVirtualAddress());
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_SET_ROOT_CONSTANT_BUFFER_VIEW_INVALID));

    // Heaps that cannot be set.
    list->SetDescriptorHeaps(1, nullptr);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_SET_DESCRIPTOR_HEAP_INVALID));
    ID3D12DescriptorHeap* twice[] = {heap, heap};
    list->SetDescriptorHeaps(2, twice);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_SET_DESCRIPTOR_HEAP_INVALID));
    ID3D12DescriptorHeap* null_heap[] = {nullptr};
    list->SetDescriptorHeaps(1, null_heap);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_SET_DESCRIPTOR_HEAP_INVALID));
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(w.device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtv_heap)) == S_OK);
    ID3D12DescriptorHeap* hidden[] = {rtv_heap};
    list->SetDescriptorHeaps(1, hidden);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_SET_DESCRIPTOR_HEAP_INVALID));

    // Render targets that are not render target views, or too many.
    D3D12_CPU_DESCRIPTOR_HANDLE srv_slot = heap->GetCPUDescriptorHandleForHeapStart();
    list->OMSetRenderTargets(1, &srv_slot, FALSE, nullptr); // an empty slot is a null view: fine
    CHECK(w.take().empty());
    list->OMSetRenderTargets(9, &srv_slot, TRUE, nullptr);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_SET_RENDER_TARGETS_INVALID));
    list->OMSetRenderTargets(1, nullptr, FALSE, nullptr);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_SET_RENDER_TARGETS_INVALID));
    D3D12_CPU_DESCRIPTOR_HANDLE bad{};
    list->OMSetRenderTargets(1, &bad, FALSE, nullptr);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_SET_RENDER_TARGETS_INVALID));

    // Clearing through something that is not a render target view.
    const float color[4] = {};
    list->ClearRenderTargetView(bad, color, 0, nullptr);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_INVALID_DESCRIPTOR_HANDLE));
    list->ClearDepthStencilView(bad, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_CLEARDEPTHSTENCILVIEW_INVALID));

    rtv_heap->Release();
    heap->Release();
}

void test_validation_states() {
    World w;
    ID3D12GraphicsCommandList* list = w.list;
    ID3D12Resource* a = World::buffer(w.device, 256);
    ID3D12Resource* b = World::buffer(w.device, 256);
    auto move = [&](ID3D12Resource* r, UINT before, UINT after) {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = r;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = static_cast<D3D12_RESOURCE_STATES>(before);
        barrier.Transition.StateAfter = static_cast<D3D12_RESOURCE_STATES>(after);
        list->ResourceBarrier(1, &barrier);
    };

    // Copies that use the states they should say nothing, in any order of the other uses.
    move(a, D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_STATE_COPY_SOURCE);
    move(b, D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyBufferRegion(b, 0, a, 0, 64);
    CHECK(w.take().empty());

    // Copying the wrong way round names both.
    list->CopyBufferRegion(a, 0, b, 0, 64);
    {
        const auto ids = w.take();
        CHECK(ids.size() == 2);
        CHECK(World::has(ids, D3D12_MESSAGE_ID_INVALID_SUBRESOURCE_STATE));
    }
    list->CopyResource(a, b);
    CHECK(w.take().size() == 2);

    // A state that includes the use is fine, and so is a resource the list has not moved.
    move(a, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_GENERIC_READ);
    list->CopyBufferRegion(b, 0, a, 0, 64);
    CHECK(w.take().empty());
    ID3D12Resource* c = World::buffer(w.device, 256);
    list->CopyBufferRegion(c, 0, a, 0, 64);
    CHECK(w.take().empty());

    // Copies that cannot be done are said to be.
    list->CopyBufferRegion(b, 0, a, 200, 100);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_COPYBUFFERREGION_SRCRANGEOUTOFBOUNDS));
    list->CopyBufferRegion(b, 200, a, 0, 100);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_COPYBUFFERREGION_DSTRANGEOUTOFBOUNDS));
    list->CopyBufferRegion(nullptr, 0, a, 0, 4);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_COPYBUFFERREGION_NULLDST));
    list->CopyBufferRegion(b, 0, nullptr, 0, 4);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_COPYBUFFERREGION_NULLSRC));
    list->CopyTextureRegion(nullptr, 0, 0, 0, nullptr, nullptr);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_COPYTEXTUREREGION_NULLDST));

    // A closed list reports once, not once for each way a call looks at it.
    CHECK(list->Close() == S_OK);
    list->CopyTextureRegion(nullptr, 0, 0, 0, nullptr, nullptr);
    CHECK(w.take().size() == 1);

    c->Release();
    b->Release();
    a->Release();
}

void test_validation_creation() {
    World w;
    ID3D12Device* device = w.device;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = 64;
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* resource = nullptr;
    ID3D12Heap* made = nullptr;
    ID3D12DescriptorHeap* descriptors = nullptr;
    ID3D12PipelineState* state = nullptr;
    // Whatever a call made despite the mistake is let go of, so the device ends up unreferenced.
    std::vector<IUnknown*> owned;
    auto keep_all = [&]() {
        for (IUnknown* object :
             std::initializer_list<IUnknown*>{resource, made, descriptors, state}) {
            if (object != nullptr) {
                owned.push_back(object);
            }
        }
        resource = nullptr;
        made = nullptr;
        descriptors = nullptr;
        state = nullptr;
    };

    // A good one says nothing.
    CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&resource)) == S_OK);
    resource->Release();
    resource = nullptr;
    CHECK(w.take().empty());

    // Each mistake is named, and the call still returns what it returned.
    D3D12_RESOURCE_DESC bad = buffer;
    bad.Width = 0;
    CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bad,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&resource)) == E_INVALIDARG);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDDIMENSIONS));
    keep_all();
    bad = buffer;
    bad.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    bad.Format = DXGI_FORMAT_R8_UNORM;
    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bad, D3D12_RESOURCE_STATE_COMMON,
                                    nullptr, IID_PPV_ARGS(&resource));
    {
        const auto ids = w.take();
        CHECK(World::has(ids, D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDMISCFLAGS));
        CHECK(World::has(ids, D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDFORMAT));
    }
    keep_all();
    D3D12_HEAP_PROPERTIES upload = heap;
    upload.Type = D3D12_HEAP_TYPE_UPLOAD;
    device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &buffer,
                                    D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&resource));
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDDESC)); // needs GENERIC_READ
    keep_all();
    D3D12_RESOURCE_DESC texture{};
    texture.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture.Width = 64;
    texture.Height = 64;
    texture.DepthOrArraySize = 1;
    texture.MipLevels = 20; // a 64 x 64 texture has seven
    texture.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture.SampleDesc.Count = 1;
    CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &texture,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&resource)) == E_INVALIDARG);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDMIPLEVELS));
    keep_all();
    texture.MipLevels = 1;
    texture.SampleDesc.Count = 3;
    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &texture,
                                    D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&resource));
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDSAMPLEDESC));
    keep_all();
    // A failure the checks did not explain still leaves a message.
    CHECK(device->CreateCommittedResource(nullptr, D3D12_HEAP_FLAG_NONE, &buffer,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&resource)) == E_INVALIDARG);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDARG_RETURN));
    keep_all();

    // Heaps.
    D3D12_HEAP_DESC heap_desc{};
    heap_desc.SizeInBytes = 1000;
    heap_desc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    device->CreateHeap(&heap_desc, IID_PPV_ARGS(&made));
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_CREATEHEAP_INVALIDSIZE));
    keep_all();
    heap_desc.SizeInBytes = 65536;
    heap_desc.Alignment = 12345;
    device->CreateHeap(&heap_desc, IID_PPV_ARGS(&made));
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_CREATEHEAP_INVALIDALIGNMENT));
    keep_all();

    // Descriptor heaps.
    D3D12_DESCRIPTOR_HEAP_DESC dh{};
    dh.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    dh.NumDescriptors = 0;
    CHECK(device->CreateDescriptorHeap(&dh, IID_PPV_ARGS(&descriptors)) == E_INVALIDARG);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_CREATE_DESCRIPTOR_HEAP_INVALID_DESC));
    keep_all();
    dh.NumDescriptors = 1;
    dh.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    device->CreateDescriptorHeap(&dh, IID_PPV_ARGS(&descriptors));
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_CREATE_DESCRIPTOR_HEAP_INVALID_DESC));
    keep_all();

    // Pipelines.
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pipe{};
    pipe.pRootSignature = w.root;
    pipe.NumRenderTargets = 9;
    pipe.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
    CHECK(device->CreateGraphicsPipelineState(&pipe, IID_PPV_ARGS(&state)) != S_OK);
    {
        const auto ids = w.take();
        CHECK(World::has(ids, D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_VERTEX_SHADER_NOT_SET));
        CHECK(World::has(ids,
                         D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_INVALID_RENDER_TARGET_COUNT));
        CHECK(World::has(ids,
                         D3D12_MESSAGE_ID_CREATEGRAPHICSPIPELINESTATE_INVALID_PRIMITIVETOPOLOGY));
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC cpipe{};
    cpipe.pRootSignature = w.compute_root;
    CHECK(device->CreateComputePipelineState(&cpipe, IID_PPV_ARGS(&state)) != S_OK);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_CREATECOMPUTEPIPELINESTATE_INVALID_SHADER));
    keep_all();

    // Views: the resource has to allow the kind of view.
    ID3D12Resource* plain = World::buffer(device, 256);
    D3D12_DESCRIPTOR_HEAP_DESC dsc{};
    dsc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    dsc.NumDescriptors = 2;
    ID3D12DescriptorHeap* views = nullptr;
    CHECK(device->CreateDescriptorHeap(&dsc, IID_PPV_ARGS(&views)) == S_OK);
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
    uav.Format = DXGI_FORMAT_UNKNOWN;
    uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    uav.Buffer.NumElements = 4;
    uav.Buffer.StructureByteStride = 4;
    device->CreateUnorderedAccessView(plain, nullptr, &uav,
                                      views->GetCPUDescriptorHandleForHeapStart());
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_CREATEUNORDEREDACCESSVIEW_INVALIDDESC));
    keep_all();
    // A view from something that is not a resource of this library.
    D3D12_CPU_DESCRIPTOR_HANDLE rtv_slot = views->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(plain, nullptr, rtv_slot);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_CREATERENDERTARGETVIEW_INVALIDDESC));
    keep_all();
    views->Release();
    plain->Release();
    keep_all();
    for (IUnknown* object : owned) {
        object->Release();
    }
}

void test_validation_targets() {
    World w;
    ID3D12GraphicsCommandList* list = w.list;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = 64;
    desc.Height = 64;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ID3D12Resource* target = nullptr;
    CHECK(w.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                            D3D12_RESOURCE_STATE_COMMON, nullptr,
                                            IID_PPV_ARGS(&target)) == S_OK);
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.NumDescriptors = 1;
    ID3D12DescriptorHeap* rtvs = nullptr;
    CHECK(w.device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&rtvs)) == S_OK);
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvs->GetCPUDescriptorHandleForHeapStart();
    w.device->CreateRenderTargetView(target, nullptr, rtv);
    CHECK(w.take().empty());

    list->SetGraphicsRootSignature(w.root);
    list->SetPipelineState(w.pso);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    w.bind_vertices();
    auto move = [&](UINT before, UINT after) {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = target;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = static_cast<D3D12_RESOURCE_STATES>(before);
        barrier.Transition.StateAfter = static_cast<D3D12_RESOURCE_STATES>(after);
        list->ResourceBarrier(1, &barrier);
    };

    // The target is in a state that cannot be drawn to. Setting it is fine, since the barrier may
    // still come; the draw is where it matters, and it is said once however many draws follow.
    move(D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    CHECK(w.take().empty());
    list->DrawInstanced(3, 1, 0, 0);
    list->DrawInstanced(3, 1, 0, 0);
    {
        const auto ids = w.take();
        CHECK(ids.size() == 1 && World::has(ids, D3D12_MESSAGE_ID_INVALID_SUBRESOURCE_STATE));
    }
    // Clearing it in that state is said at the clear.
    const float color[4] = {};
    list->ClearRenderTargetView(rtv, color, 0, nullptr);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_INVALID_SUBRESOURCE_STATE));

    // After the barrier it is right.
    move(D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_RENDER_TARGET);
    list->DrawInstanced(3, 1, 0, 0);
    list->ClearRenderTargetView(rtv, color, 0, nullptr);
    CHECK(w.take().empty());

    // A pipeline that writes another format than the target has is reported.
    D3D12_RESOURCE_DESC other = desc;
    other.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    ID3D12Resource* bgra = nullptr;
    CHECK(w.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &other,
                                            D3D12_RESOURCE_STATE_COMMON, nullptr,
                                            IID_PPV_ARGS(&bgra)) == S_OK);
    w.device->CreateRenderTargetView(bgra, nullptr, rtv);
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    list->DrawInstanced(3, 1, 0, 0);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_RENDER_TARGET_FORMAT_MISMATCH_PIPELINE_STATE));

    // A view this library cannot make is said at creation.
    D3D12_RESOURCE_DESC array = desc;
    array.DepthOrArraySize = 4;
    ID3D12Resource* layered = nullptr;
    CHECK(w.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &array,
                                            D3D12_RESOURCE_STATE_COMMON, nullptr,
                                            IID_PPV_ARGS(&layered)) == S_OK);
    D3D12_RENDER_TARGET_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
    view.Texture2DArray.ArraySize = 5; // more layers than the array has
    w.device->CreateRenderTargetView(layered, &view, rtv);
    CHECK(World::has(w.take(), D3D12_MESSAGE_ID_CREATERENDERTARGETVIEW_INVALIDDESC));

    layered->Release();
    bgra->Release();
    rtvs->Release();
    target->Release();
}
