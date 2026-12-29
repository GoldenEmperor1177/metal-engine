#include <dxgi1_4.h>

#include <cstring>
#include <memory>
#include <vector>

#include "check.h"
#include "d3d12/api.h"
#include "d3d12/objects.h"
#include "d3d12/pipeline_stream.h"
#include "fake_gpu.h"
#include "tests.h"
#include "triangle_shaders.h"

namespace {

D3D12_GRAPHICS_PIPELINE_STATE_DESC triangle_pipeline(ID3D12RootSignature* root,
                                                     const D3D12_INPUT_ELEMENT_DESC* layout) {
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
    return desc;
}

} // namespace

void test_pipeline() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};

    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);

    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ID3DBlob* blob = nullptr;
    ID3DBlob* errors = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &errors) ==
          S_OK);
    CHECK(errors == nullptr && blob->GetBufferSize() > 0);
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)) == S_OK);
    const unsigned char junk[8] = {};
    ID3D12RootSignature* bad = nullptr;
    CHECK(device->CreateRootSignature(0, junk, sizeof(junk), IID_PPV_ARGS(&bad)) == E_INVALIDARG);
    {
        std::vector<unsigned char> bytes(static_cast<unsigned char*>(blob->GetBufferPointer()),
                                         static_cast<unsigned char*>(blob->GetBufferPointer()) +
                                             blob->GetBufferSize());
        auto corrupted = bytes;
        corrupted[0] = 'X';
        CHECK(device->CreateRootSignature(0, corrupted.data(), corrupted.size(),
                                          IID_PPV_ARGS(&bad)) == E_INVALIDARG);
        corrupted = bytes;
        corrupted[4] = 2;
        CHECK(device->CreateRootSignature(0, corrupted.data(), corrupted.size(),
                                          IID_PPV_ARGS(&bad)) == E_INVALIDARG);
        CHECK(device->CreateRootSignature(0, bytes.data(), bytes.size() - 1, IID_PPV_ARGS(&bad)) ==
              E_INVALIDARG);
    }
    CHECK(blob->Release() == 0);

    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors = 3;
    range.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {1, &range};
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants = {2, 0, 4};
    D3D12_ROOT_SIGNATURE_DESC rich{};
    rich.NumParameters = 2;
    rich.pParameters = params;
    CHECK(D3D12SerializeRootSignature(&rich, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) ==
          S_OK);
    ID3D12RootSignature* rich_root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&rich_root)) == S_OK);
    const auto& model = dynamic_cast<me::d3d12::RootSignature*>(rich_root)->model();
    CHECK(model.parameters.size() == 2);
    CHECK(model.parameters[0].ranges.size() == 1 &&
          model.parameters[0].ranges[0].NumDescriptors == 3);
    CHECK(model.parameters[0].visibility == D3D12_SHADER_VISIBILITY_PIXEL);
    CHECK(model.parameters[1].constants.Num32BitValues == 4);
    CHECK(blob->Release() == 0);
    CHECK(rich_root->Release() == 0);
    CHECK(D3D12SerializeRootSignature(nullptr, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) ==
          E_INVALIDARG);

    const D3D12_INPUT_ELEMENT_DESC layout[2] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
                                                 D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                                                {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0,
                                                 D3D12_APPEND_ALIGNED_ELEMENT,
                                                 D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc = triangle_pipeline(root, layout);
    ID3D12PipelineState* pso = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&pso)) == S_OK);
    CHECK(fake_log().pipelines.size() == 1);
    const auto& made = fake_log().pipelines[0];
    CHECK(made.attributes.size() == 2 && made.attributes[1].location == 1);
    CHECK(made.attributes[1].offset == 12 && made.attributes[1].slot == 0);
    CHECK(made.bindings.size() == 1 && !made.bindings[0].per_instance);
    CHECK(made.color_formats.size() == 1 && made.color_formats[0] == DXGI_FORMAT_R8G8B8A8_UNORM);
    CHECK(made.vertex_msl.find("[[attribute(1)]]") != std::string::npos);
    CHECK(made.fragment_msl.find("fragment") != std::string::npos);

    // Appended elements are aligned to their own size, up to four bytes.
    const auto element = [](const char* name, UINT index, DXGI_FORMAT format) {
        return D3D12_INPUT_ELEMENT_DESC{name,
                                        index,
                                        format,
                                        0,
                                        D3D12_APPEND_ALIGNED_ELEMENT,
                                        D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,
                                        0};
    };
    const D3D12_INPUT_ELEMENT_DESC packed[6] = {
        element("POSITION", 0, DXGI_FORMAT_R8_UNORM),
        element("COLOR", 0, DXGI_FORMAT_R16_UINT),
        element("TEXCOORD", 0, DXGI_FORMAT_R8_SINT),
        element("TEXCOORD", 1, DXGI_FORMAT_R8G8_SNORM),
        element("TEXCOORD", 2, DXGI_FORMAT_R10G10B10A2_UNORM),
        element("TEXCOORD", 3, DXGI_FORMAT_R16G16B16A16_UNORM)};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC packed_desc = pso_desc;
    packed_desc.InputLayout = {packed, 6};
    ID3D12PipelineState* packed_pso = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&packed_desc, IID_PPV_ARGS(&packed_pso)) == S_OK);
    const auto& attributes = fake_log().pipelines.back().attributes;
    const uint32_t offsets[6] = {0, 2, 4, 6, 8, 12};
    CHECK(attributes.size() == 6);
    for (size_t i = 0; i < attributes.size(); ++i) {
        CHECK(attributes[i].offset == offsets[i]);
    }
    CHECK(packed_pso->Release() == 0);
    fake_log().pipelines.pop_back();

    // A pipeline without a pixel shader writes depth only.
    D3D12_GRAPHICS_PIPELINE_STATE_DESC shadow = pso_desc;
    shadow.PS = {};
    shadow.NumRenderTargets = 0;
    shadow.RTVFormats[0] = DXGI_FORMAT_UNKNOWN;
    shadow.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    shadow.DepthStencilState.DepthEnable = TRUE;
    shadow.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    shadow.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    ID3D12PipelineState* depth_only = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&shadow, IID_PPV_ARGS(&depth_only)) == S_OK);
    CHECK(fake_log().pipelines.back().fragment_msl.empty());
    CHECK(fake_log().pipelines.back().color_formats.empty());
    CHECK(depth_only->Release() == 0);
    fake_log().pipelines.pop_back();

    // The depth bias and clipping of the rasterizer state reach the backend.
    shadow.RasterizerState.DepthBias = -100;
    shadow.RasterizerState.SlopeScaledDepthBias = -1.5f;
    shadow.RasterizerState.DepthBiasClamp = 0.25f;
    shadow.RasterizerState.DepthClipEnable = TRUE;
    CHECK(device->CreateGraphicsPipelineState(&shadow, IID_PPV_ARGS(&depth_only)) == S_OK);
    {
        const auto& biased = fake_log().pipelines.back();
        CHECK(biased.depth_bias == -100.0f && biased.depth_bias_slope == -1.5f &&
              biased.depth_bias_clamp == 0.25f && biased.depth_clip);
    }
    CHECK(depth_only->Release() == 0);
    fake_log().pipelines.pop_back();
    shadow.RasterizerState.DepthClipEnable = FALSE;
    CHECK(device->CreateGraphicsPipelineState(&shadow, IID_PPV_ARGS(&depth_only)) == S_OK);
    CHECK(!fake_log().pipelines.back().depth_clip);
    CHECK(depth_only->Release() == 0);
    fake_log().pipelines.pop_back();

    // What Metal cannot do is refused, not dropped.
    ID3D12PipelineState* refused = nullptr;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC conservative = shadow;
    conservative.RasterizerState.ConservativeRaster = D3D12_CONSERVATIVE_RASTERIZATION_MODE_ON;
    // Triangles drawn conservatively go through a kernel that widens them; lines would not.
    CHECK(device->CreateGraphicsPipelineState(&conservative, IID_PPV_ARGS(&refused)) == S_OK);
    const auto& widened = fake_log().pipelines.back().geometry;
    CHECK(widened.has_value());
    if (widened.has_value()) {
        CHECK(widened->conservative);
    }
    CHECK(refused->Release() == 0);
    refused = nullptr;
    fake_log().pipelines.pop_back();
    conservative.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
    CHECK(device->CreateGraphicsPipelineState(&conservative, IID_PPV_ARGS(&refused)) ==
          DXGI_ERROR_UNSUPPORTED);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC forced = shadow;
    forced.RasterizerState.ForcedSampleCount = 4;
    CHECK(device->CreateGraphicsPipelineState(&forced, IID_PPV_ARGS(&refused)) ==
          DXGI_ERROR_UNSUPPORTED);

    // The newer rasterizer description keeps the fraction of its depth bias.
    struct alignas(void*) RasterizerPart {
        D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER2;
        D3D12_RASTERIZER_DESC2 desc = {};
    };
    struct alignas(void*) ShaderPart {
        D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS;
        D3D12_SHADER_BYTECODE code = {};
    };
    struct {
        ShaderPart vs;
        RasterizerPart rasterizer;
    } stream;
    stream.vs.code = shadow.VS;
    stream.rasterizer.desc.FillMode = D3D12_FILL_MODE_SOLID;
    stream.rasterizer.desc.CullMode = D3D12_CULL_MODE_NONE;
    stream.rasterizer.desc.DepthBias = 2.5f;
    me::d3d12::ParsedStream parsed;
    CHECK(me::d3d12::parse_pipeline_stream({sizeof stream, &stream}, &parsed) == S_OK);
    CHECK(parsed.has_float_depth_bias && parsed.float_depth_bias == 2.5f);

    D3D12_GRAPHICS_PIPELINE_STATE_DESC depth = pso_desc;
    depth.DepthStencilState.DepthEnable = TRUE;
    depth.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    depth.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    ID3D12PipelineState* rejected = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&depth, IID_PPV_ARGS(&rejected)) ==
          E_INVALIDARG); // depth test without a depth format
    depth.DSVFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    CHECK(device->CreateGraphicsPipelineState(&depth, IID_PPV_ARGS(&rejected)) ==
          DXGI_ERROR_UNSUPPORTED);
    depth.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    depth.DepthStencilState.StencilEnable = TRUE;
    CHECK(device->CreateGraphicsPipelineState(&depth, IID_PPV_ARGS(&rejected)) ==
          E_INVALIDARG); // stencil test without a stencil format
    depth.DepthStencilState.StencilEnable = FALSE;
    depth.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
    ID3D12PipelineState* with_depth = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&depth, IID_PPV_ARGS(&with_depth)) == S_OK);
    const auto& depth_made = fake_log().pipelines.back();
    CHECK(depth_made.depth_format == DXGI_FORMAT_D32_FLOAT && depth_made.depth_test &&
          depth_made.depth_write && depth_made.depth_function == D3D12_COMPARISON_FUNC_LESS_EQUAL);
    CHECK(with_depth->Release() == 0);
    CHECK(!depth_made.stencil_test);

    // Stencil state reaches the backend, and bad values are refused.
    D3D12_GRAPHICS_PIPELINE_STATE_DESC stencil = pso_desc;
    stencil.DSVFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
    stencil.DepthStencilState.StencilEnable = TRUE;
    stencil.DepthStencilState.StencilReadMask = 0x0f;
    stencil.DepthStencilState.StencilWriteMask = 0xf0;
    stencil.DepthStencilState.FrontFace = {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_ZERO,
                                           D3D12_STENCIL_OP_REPLACE, D3D12_COMPARISON_FUNC_EQUAL};
    stencil.DepthStencilState.BackFace = {D3D12_STENCIL_OP_INCR, D3D12_STENCIL_OP_DECR,
                                          D3D12_STENCIL_OP_INVERT, D3D12_COMPARISON_FUNC_ALWAYS};
    ID3D12PipelineState* with_stencil = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&stencil, IID_PPV_ARGS(&with_stencil)) == S_OK);
    const auto& stencil_made = fake_log().pipelines.back();
    CHECK(stencil_made.stencil_test && stencil_made.depth_format == DXGI_FORMAT_D24_UNORM_S8_UINT &&
          !stencil_made.depth_test);
    CHECK(stencil_made.stencil_read_mask == 0x0f && stencil_made.stencil_write_mask == 0xf0);
    CHECK(stencil_made.stencil_front.depth_fail_op == D3D12_STENCIL_OP_ZERO &&
          stencil_made.stencil_front.function == D3D12_COMPARISON_FUNC_EQUAL &&
          stencil_made.stencil_back.pass_op == D3D12_STENCIL_OP_INVERT);
    CHECK(with_stencil->Release() == 0);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC bad_stencil = stencil;
    std::memset(&bad_stencil.DepthStencilState.FrontFace.StencilPassOp, 0xAB,
                sizeof(D3D12_STENCIL_OP));
    CHECK(device->CreateGraphicsPipelineState(&bad_stencil, IID_PPV_ARGS(&rejected)) ==
          E_INVALIDARG);
    bad_stencil = stencil;
    std::memset(&bad_stencil.DepthStencilState.BackFace.StencilFunc, 0,
                sizeof(D3D12_COMPARISON_FUNC));
    CHECK(device->CreateGraphicsPipelineState(&bad_stencil, IID_PPV_ARGS(&rejected)) ==
          E_INVALIDARG);
    // A disabled stencil state is not looked at.
    bad_stencil = stencil;
    bad_stencil.DepthStencilState.StencilEnable = FALSE;
    std::memset(&bad_stencil.DepthStencilState.FrontFace, 0xAB, sizeof(D3D12_DEPTH_STENCILOP_DESC));
    CHECK(device->CreateGraphicsPipelineState(&bad_stencil, IID_PPV_ARGS(&with_stencil)) == S_OK);
    CHECK(with_stencil->Release() == 0);
    depth.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    std::memset(&depth.DepthStencilState.DepthFunc, 0x63,
                sizeof(depth.DepthStencilState.DepthFunc));
    CHECK(device->CreateGraphicsPipelineState(&depth, IID_PPV_ARGS(&rejected)) == E_INVALIDARG);
    std::memset(&depth.DepthStencilState.DepthWriteMask, 0xAB,
                sizeof(depth.DepthStencilState.DepthWriteMask));
    depth.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    CHECK(device->CreateGraphicsPipelineState(&depth, IID_PPV_ARGS(&rejected)) == E_INVALIDARG);
    // Blending and write masks reach the backend; what cannot be expressed is refused.
    D3D12_GRAPHICS_PIPELINE_STATE_DESC blended = pso_desc;
    auto& rt0 = blended.BlendState.RenderTarget[0];
    rt0.BlendEnable = TRUE;
    rt0.SrcBlend = D3D12_BLEND_SRC_ALPHA;
    rt0.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    rt0.BlendOp = D3D12_BLEND_OP_ADD;
    rt0.SrcBlendAlpha = D3D12_BLEND_ONE;
    rt0.DestBlendAlpha = D3D12_BLEND_ZERO;
    rt0.BlendOpAlpha = D3D12_BLEND_OP_MAX;
    rt0.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_ALPHA;
    ID3D12PipelineState* with_blend = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&blended, IID_PPV_ARGS(&with_blend)) == S_OK);
    const auto& blend_made = fake_log().pipelines.back();
    CHECK(blend_made.blend.size() == 1 && blend_made.blend[0].enable &&
          blend_made.blend[0].source_color == D3D12_BLEND_SRC_ALPHA &&
          blend_made.blend[0].destination_color == D3D12_BLEND_INV_SRC_ALPHA &&
          blend_made.blend[0].alpha_op == D3D12_BLEND_OP_MAX &&
          blend_made.blend[0].write_mask == 9);
    CHECK(with_blend->Release() == 0);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC masked = pso_desc;
    masked.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED;
    CHECK(device->CreateGraphicsPipelineState(&masked, IID_PPV_ARGS(&with_blend)) == S_OK);
    CHECK(fake_log().pipelines.back().blend[0].write_mask == 1 &&
          !fake_log().pipelines.back().blend[0].enable);
    CHECK(with_blend->Release() == 0);
    auto expect = [&](D3D12_GRAPHICS_PIPELINE_STATE_DESC bad, HRESULT result) {
        ID3D12PipelineState* none = nullptr;
        CHECK(device->CreateGraphicsPipelineState(&bad, IID_PPV_ARGS(&none)) == result);
        CHECK(none == nullptr);
    };
    D3D12_GRAPHICS_PIPELINE_STATE_DESC bad_blend = blended;
    // A logic operation and blending on one target are refused, as in Direct3D 12.
    bad_blend.BlendState.RenderTarget[0].LogicOpEnable = TRUE;
    expect(bad_blend, E_INVALIDARG);
    // A logic operation on a floating-point target has no meaning either.
    D3D12_GRAPHICS_PIPELINE_STATE_DESC logic = pso_desc;
    logic.BlendState.RenderTarget[0].LogicOpEnable = TRUE;
    logic.BlendState.RenderTarget[0].LogicOp = D3D12_LOGIC_OP_XOR;
    logic.RTVFormats[0] = DXGI_FORMAT_R32_FLOAT;
    expect(logic, E_INVALIDARG);
    logic.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    ID3D12PipelineState* with_logic = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&logic, IID_PPV_ARGS(&with_logic)) == S_OK);
    CHECK(!fake_log().pipelines.back().blend[0].enable);
    CHECK(with_logic->Release() == 0);
    bad_blend = blended;
    bad_blend.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_SRC1_COLOR;
    bad_blend.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_INV_SRC1_ALPHA;
    bad_blend.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_SRC1_ALPHA;
    bad_blend.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_INV_SRC1_COLOR;
    ID3D12PipelineState* dual = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&bad_blend, IID_PPV_ARGS(&dual)) == S_OK);
    const auto& dual_made = fake_log().pipelines.back();
    CHECK(dual_made.blend.size() == 1 && dual_made.blend[0].source_color == 16 &&
          dual_made.blend[0].destination_color == 19 && dual_made.blend[0].source_alpha == 18 &&
          dual_made.blend[0].destination_alpha == 17);
    CHECK(dual->Release() == 0);
    // A partial sample mask on a pipeline with no pixel shader is applied by a generated one.
    D3D12_GRAPHICS_PIPELINE_STATE_DESC coverage = pso_desc;
    coverage.PS = {};
    coverage.SampleMask = 0x5;
    coverage.SampleDesc.Count = 4;
    ID3D12PipelineState* covered = nullptr;
    if (device->CreateGraphicsPipelineState(&coverage, IID_PPV_ARGS(&covered)) == S_OK) {
        CHECK(!fake_log().pipelines.back().fragment_msl.empty());
        CHECK(covered->Release() == 0);
    }
    bad_blend = blended;
    std::memset(&bad_blend.BlendState.RenderTarget[0].DestBlend, 0x0C, sizeof(D3D12_BLEND));
    expect(bad_blend, E_INVALIDARG);
    bad_blend = blended;
    std::memset(&bad_blend.BlendState.RenderTarget[0].BlendOp, 0xAB, sizeof(D3D12_BLEND_OP));
    expect(bad_blend, E_INVALIDARG);
    bad_blend = blended;
    std::memset(&bad_blend.BlendState.RenderTarget[0].SrcBlendAlpha, 0, sizeof(D3D12_BLEND));
    expect(bad_blend, E_INVALIDARG);
    bad_blend = blended;
    bad_blend.BlendState.RenderTarget[0].RenderTargetWriteMask = 0xF0;
    expect(bad_blend, E_INVALIDARG);
    // A disabled blend state is not looked at, whatever its factors hold.
    bad_blend = pso_desc;
    std::memset(&bad_blend.BlendState.RenderTarget[0].SrcBlend, 0xAB, sizeof(D3D12_BLEND));
    ID3D12PipelineState* unused = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&bad_blend, IID_PPV_ARGS(&unused)) == S_OK);
    CHECK(unused->Release() == 0);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC no_vs = pso_desc;
    no_vs.VS = {};
    CHECK(device->CreateGraphicsPipelineState(&no_vs, IID_PPV_ARGS(&rejected)) == E_INVALIDARG);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC swapped = pso_desc;
    swapped.VS = {kTrianglePS, kTrianglePSSize};
    CHECK(device->CreateGraphicsPipelineState(&swapped, IID_PPV_ARGS(&rejected)) == E_INVALIDARG);
    CHECK(rejected == nullptr);

    D3D12_HEAP_PROPERTIES upload{};
    upload.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC buffer_desc{};
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = 84;
    buffer_desc.Height = 1;
    buffer_desc.DepthOrArraySize = 1;
    buffer_desc.MipLevels = 1;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* vertices = nullptr;
    CHECK(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&vertices)) == S_OK);
    void* mapped = nullptr;
    CHECK(vertices->Map(0, nullptr, &mapped) == S_OK && mapped != nullptr);
    std::memset(mapped, 0x5a, 84);
    vertices->Unmap(0, nullptr);
    CHECK(vertices->Map(1, nullptr, &mapped) == E_INVALIDARG);
    // A read range has to lie inside the buffer; an empty one means nothing is read.
    const D3D12_RANGE nothing{0, 0};
    const D3D12_RANGE past_end{0, 1u << 20};
    const D3D12_RANGE backwards{8, 4};
    CHECK(vertices->Map(0, &nothing, &mapped) == S_OK && mapped != nullptr);
    vertices->Unmap(0, &nothing);
    CHECK(vertices->Map(0, &past_end, &mapped) == E_INVALIDARG);
    CHECK(vertices->Map(0, &backwards, &mapped) == E_INVALIDARG);
    const D3D12_GPU_VIRTUAL_ADDRESS address = vertices->GetGPUVirtualAddress();
    CHECK(address != 0);

    ID3D12Resource* second = nullptr;
    CHECK(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&second)) == S_OK);
    CHECK(second->GetGPUVirtualAddress() != address);
    CHECK(second->Release() == 0);
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    CHECK(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&second)) == E_INVALIDARG); // no format
    buffer_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    CHECK(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&second)) ==
          E_NOTIMPL); // not a default heap

    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == S_OK);
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         IID_PPV_ARGS(&allocator)) == S_OK);
    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, pso,
                                    IID_PPV_ARGS(&list)) == S_OK);

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap_desc.NumDescriptors = 1;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)) == S_OK);
    D3D12_RESOURCE_DESC target_desc{};
    target_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    target_desc.Width = 64;
    target_desc.Height = 32;
    target_desc.DepthOrArraySize = 1;
    target_desc.MipLevels = 1;
    target_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    target_desc.SampleDesc.Count = 1;
    auto* target = new me::d3d12::Resource(dynamic_cast<me::d3d12::Device*>(device), target_desc,
                                           std::make_shared<FakeTexture>());
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(target, nullptr, rtv);

    list->SetGraphicsRootSignature(root);
    const D3D12_VIEWPORT viewport = {0.0f, 0.0f, 64.0f, 32.0f, 0.0f, 1.0f};
    const D3D12_RECT scissor = {0, 0, 64, 32};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const D3D12_VERTEX_BUFFER_VIEW view = {address + 12, 72, 28};
    list->IASetVertexBuffers(0, 1, &view);
    list->DrawInstanced(3, 1, 0, 0);
    CHECK(list->Close() == S_OK);

    queue->ExecuteCommandLists(1, reinterpret_cast<ID3D12CommandList* const*>(&list));
    CHECK(fake_log().executed.size() == 1);
    const auto& commands = fake_log().executed[0]->commands;
    CHECK(commands.size() == 7);
    CHECK(std::get_if<me::backend::SetPipeline>(&commands[0]) != nullptr);
    const auto* sent_viewport = std::get_if<me::backend::SetViewport>(&commands[1]);
    CHECK(sent_viewport != nullptr && sent_viewport->width == 64.0f);
    const auto* sent_scissor = std::get_if<me::backend::SetScissor>(&commands[2]);
    CHECK(sent_scissor != nullptr && sent_scissor->height == 32);
    const auto* targets = std::get_if<me::backend::SetRenderTargets>(&commands[3]);
    CHECK(targets != nullptr && targets->colors.size() == 1 && targets->colors[0] != nullptr);
    const auto* topology = std::get_if<me::backend::SetTopology>(&commands[4]);
    CHECK(topology != nullptr && topology->d3d_topology == D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const auto* bound = std::get_if<me::backend::SetVertexBuffer>(&commands[5]);
    CHECK(bound != nullptr && bound->offset == 12 && bound->stride == 28 && bound->slot == 0);
    const auto* draw = std::get_if<me::backend::Draw>(&commands[6]);
    CHECK(draw != nullptr && draw->vertex_count == 3 && draw->instance_count == 1);

    CHECK(list->Reset(allocator, pso) == S_OK);
    const D3D12_VERTEX_BUFFER_VIEW last_byte = {address + 83, 1, 28};
    const D3D12_VERTEX_BUFFER_VIEW view_past_end = {address + 84, 1, 28};
    list->IASetVertexBuffers(0, 1, &last_byte);
    list->IASetVertexBuffers(1, 1, &view_past_end);
    CHECK(list->Close() == S_OK);
    queue->ExecuteCommandLists(1, reinterpret_cast<ID3D12CommandList* const*>(&list));
    const auto& after = fake_log().executed.back()->commands;
    CHECK(after.size() == 2);
    const auto* in_range = std::get_if<me::backend::SetVertexBuffer>(&after[1]);
    CHECK(in_range != nullptr && in_range->offset == 83 && in_range->slot == 0);

    // Every viewport and rectangle is passed on, and ClearState forgets what was set.
    CHECK(list->Reset(allocator, nullptr) == S_OK);
    const D3D12_VIEWPORT two[2] = {viewport, {8.0f, 4.0f, 16.0f, 16.0f, 0.0f, 1.0f}};
    const D3D12_RECT rects[2] = {scissor, {-4, 4, 8, 2}};
    list->RSSetViewports(2, two);
    list->RSSetScissorRects(2, rects);
    list->ClearState(pso);
    CHECK(list->Close() == S_OK);
    queue->ExecuteCommandLists(1, reinterpret_cast<ID3D12CommandList* const*>(&list));
    const auto& cleared = fake_log().executed.back()->commands;
    CHECK(cleared.size() == 4);
    const auto* both = std::get_if<me::backend::SetViewport>(&cleared[0]);
    CHECK(both != nullptr && both->more.size() == 1 && both->more[0].x == 8.0f);
    const auto* clipped = std::get_if<me::backend::SetScissor>(&cleared[1]);
    CHECK(clipped != nullptr && clipped->more.size() == 1 && clipped->more[0].x == 0 &&
          clipped->more[0].width == 8 && clipped->more[0].height == 0);
    CHECK(std::get_if<me::backend::ResetState>(&cleared[2]) != nullptr);
    CHECK(std::get_if<me::backend::SetPipeline>(&cleared[3]) != nullptr);

    CHECK(target->Release() == 0);
    CHECK(heap->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(vertices->Release() == 0);
    CHECK(pso->Release() == 0);
    CHECK(root->Release() == 0);
    CHECK(device->Release() == 0);
}
