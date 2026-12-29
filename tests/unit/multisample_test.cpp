#include <dxgi1_4.h>

#include <cstring>

#include "check.h"
#include "compute_shaders.h"
#include "constbuffer_shaders.h"
#include "core/backend.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"
#include "triangle_shaders.h"

namespace {

template <typename T>
const T* find_command(const std::shared_ptr<const me::backend::CommandStream>& stream) {
    for (const auto& command : stream->commands) {
        if (const auto* found = std::get_if<T>(&command)) {
            return found;
        }
    }
    return nullptr;
}

D3D12_RESOURCE_DESC target_desc(UINT samples, DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM) {
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = 128;
    desc.Height = 64;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = format;
    desc.SampleDesc.Count = samples;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    return desc;
}

} // namespace

void test_multisampling() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);

    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    auto create = [&](const D3D12_RESOURCE_DESC& desc, ID3D12Resource** out) {
        return device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                               D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                               IID_PPV_ARGS(out));
    };

    // Creation: the sample count reaches the backend.
    ID3D12Resource* msaa = nullptr;
    CHECK(create(target_desc(4), &msaa) == S_OK);
    CHECK(fake_log().textures.back().sample_count == 4 && fake_log().textures.back().render_target);
    ID3D12Resource* single = nullptr;
    CHECK(create(target_desc(1), &single) == S_OK);
    CHECK(fake_log().textures.back().sample_count == 1);
    ID3D12Resource* msaa_depth = nullptr;
    D3D12_RESOURCE_DESC depth = target_desc(4, DXGI_FORMAT_D32_FLOAT);
    depth.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    CHECK(create(depth, &msaa_depth) == S_OK);

    // Bad counts, extra mips and missing target flags are refused.
    ID3D12Resource* rejected = nullptr;
    CHECK(create(target_desc(3), &rejected) == E_INVALIDARG);
    CHECK(create(target_desc(16), &rejected) == E_INVALIDARG);
    D3D12_RESOURCE_DESC mips = target_desc(4);
    mips.MipLevels = 2;
    CHECK(create(mips, &rejected) == E_INVALIDARG);
    mips.MipLevels = 0;
    CHECK(create(mips, &rejected) == E_INVALIDARG);
    D3D12_RESOURCE_DESC untargeted = target_desc(4);
    untargeted.Flags = D3D12_RESOURCE_FLAG_NONE;
    CHECK(create(untargeted, &rejected) == E_INVALIDARG);
    D3D12_RESOURCE_DESC poisoned = target_desc(4);
    poisoned.SampleDesc.Count = 0;
    CHECK(create(poisoned, &rejected) == E_INVALIDARG);
    CHECK(rejected == nullptr);

    // Support queries.
    D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS levels{};
    levels.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    levels.SampleCount = 4;
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &levels,
                                      sizeof(levels)) == S_OK &&
          levels.NumQualityLevels == 1);
    levels.SampleCount = 1;
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &levels,
                                      sizeof(levels)) == S_OK &&
          levels.NumQualityLevels == 1);
    levels.SampleCount = 3;
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &levels,
                                      sizeof(levels)) == S_OK &&
          levels.NumQualityLevels == 0);
    levels.SampleCount = 4;
    levels.Flags = D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_TILED_RESOURCE;
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &levels,
                                      sizeof(levels)) == S_OK &&
          levels.NumQualityLevels == 0);
    levels.Flags = D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE;
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &levels,
                                      sizeof(levels) - 1) == E_INVALIDARG);
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, nullptr,
                                      sizeof(levels)) == E_INVALIDARG);
    levels.Format = DXGI_FORMAT_UNKNOWN;
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &levels,
                                      sizeof(levels)) == E_INVALIDARG);
    levels.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    std::memset(&levels.Flags, 0xAB, sizeof(levels.Flags));
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &levels,
                                      sizeof(levels)) == E_INVALIDARG);

    // Pipelines carry the sample count and alpha to coverage.
    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) ==
          S_OK);
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)) == S_OK);
    const D3D12_INPUT_ELEMENT_DESC layout[] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
                                                D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                                               {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12,
                                                D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    pso.InputLayout = {layout, 2};
    pso.pRootSignature = root;
    pso.VS = {kTriangleVS, kTriangleVSSize};
    pso.PS = {kTrianglePS, kTrianglePSSize};
    pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso.SampleMask = UINT_MAX;
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets = 1;
    pso.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    pso.SampleDesc.Count = 4;
    pso.BlendState.AlphaToCoverageEnable = TRUE;
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pipeline)) == S_OK);
    CHECK(fake_log().pipelines.back().sample_count == 4 &&
          fake_log().pipelines.back().alpha_to_coverage);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC bad = pso;
    bad.SampleDesc.Count = 3;
    CHECK(device->CreateGraphicsPipelineState(&bad, IID_PPV_ARGS(&rejected)) == E_INVALIDARG);
    bad.SampleDesc.Count = 0;
    CHECK(device->CreateGraphicsPipelineState(&bad, IID_PPV_ARGS(&rejected)) == E_INVALIDARG);
    CHECK(rejected == nullptr);

    // Resolving.
    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == S_OK);
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         IID_PPV_ARGS(&allocator)) == S_OK);
    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&list)) == S_OK);
    auto execute = [&]() {
        CHECK(list->Close() == S_OK);
        queue->ExecuteCommandLists(1, reinterpret_cast<ID3D12CommandList* const*>(&list));
        auto stream = fake_log().executed.back();
        CHECK(list->Reset(allocator, nullptr) == S_OK);
        return stream;
    };
    list->ResolveSubresource(single, 0, msaa, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
    CHECK(find_command<me::backend::ResolveTexture>(execute()) != nullptr);
    list->ResolveSubresource(single, 0, msaa, 0, DXGI_FORMAT_UNKNOWN);
    CHECK(find_command<me::backend::ResolveTexture>(execute()) != nullptr);

    ID3D12Resource* other_size = nullptr;
    D3D12_RESOURCE_DESC small = target_desc(1);
    small.Width = 64;
    CHECK(create(small, &other_size) == S_OK);
    ID3D12Resource* other_format = nullptr;
    CHECK(create(target_desc(1, DXGI_FORMAT_B8G8R8A8_UNORM), &other_format) == S_OK);
    ID3D12Resource* msaa_two = nullptr;
    CHECK(create(target_desc(2), &msaa_two) == S_OK);
    auto ignored = [&](ID3D12Resource* to, UINT to_sub, ID3D12Resource* from, UINT from_sub,
                       DXGI_FORMAT format) {
        list->ResolveSubresource(to, to_sub, from, from_sub, format);
        const auto stream = execute();
        CHECK(find_command<me::backend::ResolveTexture>(stream) == nullptr);
    };
    ignored(single, 0, single, 0, DXGI_FORMAT_R8G8B8A8_UNORM); // source is not multisampled
    ignored(msaa_two, 0, msaa, 0, DXGI_FORMAT_R8G8B8A8_UNORM); // destination is multisampled
    ignored(other_size, 0, msaa, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
    ignored(other_format, 0, msaa, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
    ignored(single, 1, msaa, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
    ignored(single, 0, msaa, 1, DXGI_FORMAT_R8G8B8A8_UNORM);
    ignored(single, 0, msaa, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
    ignored(single, 0, nullptr, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
    ignored(nullptr, 0, msaa, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
    DXGI_FORMAT poisoned_format;
    std::memset(&poisoned_format, 0xAB, sizeof(poisoned_format));
    ignored(single, 0, msaa, 0, poisoned_format);

    // A multisampled texture can be read by shaders, as a multisampled view.
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 1;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* descriptors = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&descriptors)) == S_OK);
    device->CreateShaderResourceView(msaa, nullptr,
                                     descriptors->GetCPUDescriptorHandleForHeapStart());
    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors = 1;
    range.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    D3D12_ROOT_PARAMETER param{};
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    param.DescriptorTable = {1, &range};
    param.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC table_desc{};
    table_desc.NumParameters = 1;
    table_desc.pParameters = &param;
    ID3DBlob* table_blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&table_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &table_blob,
                                      nullptr) == S_OK);
    ID3D12RootSignature* table_root = nullptr;
    CHECK(device->CreateRootSignature(0, table_blob->GetBufferPointer(),
                                      table_blob->GetBufferSize(),
                                      IID_PPV_ARGS(&table_root)) == S_OK);
    ID3D12DescriptorHeap* heaps[] = {descriptors};
    list->SetGraphicsRootSignature(table_root);
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootDescriptorTable(0, descriptors->GetGPUDescriptorHandleForHeapStart());
    auto bound_stream = execute();
    const auto* bound = find_command<me::backend::SetTexture>(bound_stream);
    CHECK(bound != nullptr && bound->dimension == 4 && bound->mip_count == 1 && bound->format == 0);

    // The view bound for a description, or null when the description is refused.
    auto view_of = [&](ID3D12Resource* resource, DXGI_FORMAT format,
                       D3D12_SRV_DIMENSION dimension) {
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = format;
        view.ViewDimension = dimension;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if (dimension == D3D12_SRV_DIMENSION_TEXTURE2D) {
            view.Texture2D.MipLevels = 1;
        }
        device->CreateShaderResourceView(resource, &view,
                                         descriptors->GetCPUDescriptorHandleForHeapStart());
        list->SetGraphicsRootSignature(table_root);
        list->SetDescriptorHeaps(1, heaps);
        list->SetGraphicsRootDescriptorTable(0, descriptors->GetGPUDescriptorHandleForHeapStart());
        auto stream = execute();
        const auto* set = find_command<me::backend::SetTexture>(stream);
        return set == nullptr ? -1 : static_cast<int>(set->dimension);
    };
    // A 32-bit depth texture reads as float, multisampled or not.
    CHECK(view_of(msaa_depth, DXGI_FORMAT_R32_FLOAT, D3D12_SRV_DIMENSION_TEXTURE2DMS) == 4);
    CHECK(view_of(msaa, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_SRV_DIMENSION_TEXTURE2DMS) == 4);
    // The dimension has to match the sample count, and other formats are still refused.
    CHECK(view_of(msaa, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_SRV_DIMENSION_TEXTURE2D) == -1);
    CHECK(view_of(single, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_SRV_DIMENSION_TEXTURE2DMS) == -1);
    CHECK(view_of(single, DXGI_FORMAT_R32_FLOAT, D3D12_SRV_DIMENSION_TEXTURE2D) == -1);
    CHECK(view_of(msaa_depth, DXGI_FORMAT_R32_UINT, D3D12_SRV_DIMENSION_TEXTURE2DMS) == -1);

    CHECK(table_root->Release() == 0);
    CHECK(table_blob->Release() == 0);
    CHECK(descriptors->Release() == 0);
    CHECK(msaa_two->Release() == 0);
    CHECK(other_format->Release() == 0);
    CHECK(other_size->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(pipeline->Release() == 0);
    CHECK(root->Release() == 0);
    CHECK(blob->Release() == 0);
    CHECK(msaa_depth->Release() == 0);
    CHECK(single->Release() == 0);
    CHECK(msaa->Release() == 0);
    CHECK(device->Release() == 0);
}
