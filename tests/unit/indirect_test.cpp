#include <dxgi1_4.h>

#include <cstdlib>
#include <cstring>

#include "check.h"
#include "core/backend.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

void test_execute_indirect() {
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
    auto execute = [&] {
        CHECK(list->Close() == S_OK);
        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        auto stream = fake_log().executed.back();
        CHECK(list->Reset(allocator, nullptr) == S_OK);
        return stream;
    };

    // Signatures of one draw or dispatch argument are made; anything else is refused.
    D3D12_INDIRECT_ARGUMENT_DESC arguments[2] = {};
    arguments[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
    arguments[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
    D3D12_COMMAND_SIGNATURE_DESC desc{};
    desc.ByteStride = 16;
    desc.NumArgumentDescs = 1;
    desc.pArgumentDescs = arguments;
    ID3D12CommandSignature* draws = nullptr;
    CHECK(device->CreateCommandSignature(&desc, nullptr, IID_PPV_ARGS(&draws)) == S_OK);
    ID3D12CommandSignature* refused = nullptr;
    desc.ByteStride = 12; // too small for a draw
    CHECK(device->CreateCommandSignature(&desc, nullptr, IID_PPV_ARGS(&refused)) == E_INVALIDARG);
    desc.ByteStride = 18; // not a multiple of four
    CHECK(device->CreateCommandSignature(&desc, nullptr, IID_PPV_ARGS(&refused)) == E_INVALIDARG);
    desc.ByteStride = 32;
    desc.NumArgumentDescs = 2; // nothing may follow the draw
    CHECK(device->CreateCommandSignature(&desc, nullptr, IID_PPV_ARGS(&refused)) == E_INVALIDARG);
    desc.NumArgumentDescs = 0;
    CHECK(device->CreateCommandSignature(&desc, nullptr, IID_PPV_ARGS(&refused)) == E_INVALIDARG);
    desc.NumArgumentDescs = 1;
    // Root arguments need the root signature they are for.
    arguments[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
    CHECK(device->CreateCommandSignature(&desc, nullptr, IID_PPV_ARGS(&refused)) == E_INVALIDARG);
    // A root view needs the root signature it is for, like the other root arguments.
    arguments[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW;
    CHECK(device->CreateCommandSignature(&desc, nullptr, IID_PPV_ARGS(&refused)) == E_INVALIDARG);
    // A vertex buffer view, then a draw: a command is 16 + 16 bytes.
    {
        D3D12_INDIRECT_ARGUMENT_DESC pair[2] = {};
        pair[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW;
        pair[0].VertexBuffer.Slot = 1;
        pair[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
        D3D12_COMMAND_SIGNATURE_DESC with_view{};
        with_view.ByteStride = 32;
        with_view.NumArgumentDescs = 2;
        with_view.pArgumentDescs = pair;
        ID3D12CommandSignature* viewed = nullptr;
        CHECK(device->CreateCommandSignature(&with_view, nullptr, IID_PPV_ARGS(&viewed)) == S_OK);
        viewed->Release();
        pair[0].VertexBuffer.Slot = 32; // there are 32 slots, 0 to 31
        CHECK(device->CreateCommandSignature(&with_view, nullptr, IID_PPV_ARGS(&refused)) ==
              E_INVALIDARG);
        pair[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW;
        pair[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
        with_view.ByteStride = 36;
        CHECK(device->CreateCommandSignature(&with_view, nullptr, IID_PPV_ARGS(&viewed)) == S_OK);
        viewed->Release();
    }
    CHECK(device->CreateCommandSignature(nullptr, nullptr, IID_PPV_ARGS(&refused)) == E_INVALIDARG);
    CHECK(refused == nullptr);

    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC buffer_desc{};
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = 64;
    buffer_desc.Height = 1;
    buffer_desc.DepthOrArraySize = 1;
    buffer_desc.MipLevels = 1;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* buffer = nullptr;
    CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&buffer)) == S_OK);

    // Four 16 byte commands fill the buffer exactly; a count may sit in the last four bytes.
    list->ExecuteIndirect(draws, 4, buffer, 0, nullptr, 0);
    list->ExecuteIndirect(draws, 2, buffer, 16, buffer, 60);
    auto stream = execute();
    CHECK(stream->commands.size() == 2);
    const auto& first = std::get<me::backend::ExecuteIndirect>(stream->commands[0]);
    CHECK(first.kind == me::backend::ExecuteIndirect::Kind::Draw && first.stride == 16 &&
          first.max_count == 4 && first.offset == 0 && first.count == nullptr);
    const auto& second = std::get<me::backend::ExecuteIndirect>(stream->commands[1]);
    CHECK(second.offset == 16 && second.count != nullptr && second.count_offset == 60);

    // Ignored: commands past the end, a huge count that would overflow a smaller type, a
    // misaligned offset, no commands, no signature, no arguments, and a bad count offset.
    list->ExecuteIndirect(draws, 5, buffer, 0, nullptr, 0);
    list->ExecuteIndirect(draws, 4, buffer, 4, nullptr, 0);
    list->ExecuteIndirect(draws, UINT_MAX, buffer, 0, nullptr, 0);
    list->ExecuteIndirect(draws, 1, buffer, 2, nullptr, 0);
    list->ExecuteIndirect(draws, 1, buffer, UINT64_MAX - 3, nullptr, 0);
    list->ExecuteIndirect(draws, 0, buffer, 0, nullptr, 0);
    list->ExecuteIndirect(nullptr, 1, buffer, 0, nullptr, 0);
    list->ExecuteIndirect(draws, 1, nullptr, 0, nullptr, 0);
    list->ExecuteIndirect(draws, 1, buffer, 0, buffer, 64);
    list->ExecuteIndirect(draws, 1, buffer, 0, buffer, 2);
    CHECK(execute()->commands.empty());

    // Root constants and a constant buffer view set before each draw.
    D3D12_ROOT_PARAMETER params[2] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[0].Descriptor.ShaderRegister = 0;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants.ShaderRegister = 1;
    params[1].Constants.Num32BitValues = 4;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.NumParameters = 2;
    root_desc.pParameters = params;
    ID3DBlob* blob = nullptr;
    ID3D12RootSignature* root = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) ==
          S_OK);
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)) == S_OK);
    CHECK(blob->Release() == 0);
    D3D12_INDIRECT_ARGUMENT_DESC rooted[3] = {};
    rooted[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW;
    rooted[0].ConstantBufferView.RootParameterIndex = 0;
    rooted[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
    rooted[1].Constant.RootParameterIndex = 1;
    rooted[1].Constant.DestOffsetIn32BitValues = 1;
    rooted[1].Constant.Num32BitValuesToSet = 2;
    rooted[2].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
    desc.pArgumentDescs = rooted;
    desc.NumArgumentDescs = 3;
    desc.ByteStride = 8 + 8 + 16; // an address, two constants, a draw
    ID3D12CommandSignature* rooted_signature = nullptr;
    CHECK(device->CreateCommandSignature(&desc, root, IID_PPV_ARGS(&rooted_signature)) == S_OK);
    desc.ByteStride = 24; // too small for what each command holds
    CHECK(device->CreateCommandSignature(&desc, root, IID_PPV_ARGS(&refused)) == E_INVALIDARG);
    // Root shader resource and unordered access views in a command: an address each.
    {
        D3D12_ROOT_PARAMETER views[2] = {};
        views[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        views[0].Descriptor.ShaderRegister = 0;
        views[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        views[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        views[1].Descriptor.ShaderRegister = 1;
        views[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        D3D12_ROOT_SIGNATURE_DESC view_root_desc{};
        view_root_desc.NumParameters = 2;
        view_root_desc.pParameters = views;
        ID3DBlob* view_blob = nullptr;
        ID3D12RootSignature* view_root = nullptr;
        CHECK(D3D12SerializeRootSignature(&view_root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0,
                                          &view_blob, nullptr) == S_OK);
        CHECK(device->CreateRootSignature(0, view_blob->GetBufferPointer(),
                                          view_blob->GetBufferSize(),
                                          IID_PPV_ARGS(&view_root)) == S_OK);
        view_blob->Release();
        D3D12_INDIRECT_ARGUMENT_DESC pair[2] = {};
        pair[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW;
        pair[0].ShaderResourceView.RootParameterIndex = 0;
        pair[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
        D3D12_COMMAND_SIGNATURE_DESC with_view{};
        with_view.ByteStride = 8 + 12;
        with_view.NumArgumentDescs = 2;
        with_view.pArgumentDescs = pair;
        ID3D12CommandSignature* viewed = nullptr;
        CHECK(device->CreateCommandSignature(&with_view, view_root, IID_PPV_ARGS(&viewed)) == S_OK);
        viewed->Release();
        pair[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW;
        pair[0].UnorderedAccessView.RootParameterIndex = 1;
        CHECK(device->CreateCommandSignature(&with_view, view_root, IID_PPV_ARGS(&viewed)) == S_OK);
        viewed->Release();
        // The view has to be of the kind of the root parameter it names.
        pair[0].UnorderedAccessView.RootParameterIndex = 0;
        CHECK(device->CreateCommandSignature(&with_view, view_root, IID_PPV_ARGS(&refused)) ==
              E_INVALIDARG);
        view_root->Release();
    }
    // The wrong kind of root parameter, a constant block that is too small, a missing parameter.
    rooted[0].ConstantBufferView.RootParameterIndex = 1;
    desc.ByteStride = 32;
    CHECK(device->CreateCommandSignature(&desc, root, IID_PPV_ARGS(&refused)) == E_INVALIDARG);
    rooted[0].ConstantBufferView.RootParameterIndex = 0;
    rooted[1].Constant.Num32BitValuesToSet = 4;
    CHECK(device->CreateCommandSignature(&desc, root, IID_PPV_ARGS(&refused)) == E_INVALIDARG);
    rooted[1].Constant.Num32BitValuesToSet = 2;
    rooted[1].Constant.RootParameterIndex = 7;
    CHECK(device->CreateCommandSignature(&desc, root, IID_PPV_ARGS(&refused)) == E_INVALIDARG);

    list->SetGraphicsRootSignature(root);
    const UINT shadow[4] = {7, 8, 9, 10};
    list->SetGraphicsRoot32BitConstants(1, 4, shadow, 0);
    list->ExecuteIndirect(rooted_signature, 2, buffer, 0, nullptr, 0);
    // The last command's draw has to fit: two commands of 32 bytes do not fit in 64 after 40.
    list->ExecuteIndirect(rooted_signature, 2, buffer, 40, nullptr, 0);
    auto rooted_stream = execute();
    const auto& with_roots = [&]() -> const me::backend::ExecuteIndirect& {
        for (const auto& command : rooted_stream->commands) {
            if (const auto* found = std::get_if<me::backend::ExecuteIndirect>(&command)) {
                return *found;
            }
        }
        std::abort();
    }();
    CHECK(with_roots.kind == me::backend::ExecuteIndirect::Kind::Draw && with_roots.stride == 32 &&
          with_roots.draw_offset == 16 && with_roots.bindings.size() == 2);
    const auto& view = with_roots.bindings[0];
    CHECK(view.kind == me::backend::IndirectBinding::Kind::ConstantBuffer && view.stages == 1 &&
          view.reg == 0 && view.pieces.size() == 1 && view.pieces[0].offset == 0);
    const auto& constants = with_roots.bindings[1];
    CHECK(constants.kind == me::backend::IndirectBinding::Kind::Constants &&
          constants.stages == 123 && constants.pieces.size() == 1 &&
          constants.pieces[0].offset == 8 && constants.pieces[0].bytes == 8 &&
          constants.pieces[0].dest == 4 && constants.block.size() == 16);
    // The values of the block the commands do not set are the ones the list had.
    uint32_t first_word = 0;
    std::memcpy(&first_word, constants.block.data(), 4);
    CHECK(first_word == 7);
    CHECK(rooted_signature->Release() == 0);
    CHECK(root->Release() == 0);

    CHECK(buffer->Release() == 0);
    CHECK(draws->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(device->Release() == 0);
}
