// Hull and domain shaders: how the three stages of a tessellated draw are converted and linked, and
// how a pipeline with them reaches the backend.
#include <dxgi1_4.h>

#include <cstring>
#include <memory>
#include <vector>

#include "check.h"
#include "core/binding.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "shader/geometry.h"
#include "shader/translate.h"
#include "tessellation_shaders.h"
#include "tests.h"

void test_tessellation() {
    using me::shader::Stage;
    std::string error;
    const std::vector<me::shader::VertexInput> inputs = {
        {"POSITION", 0, 0}, {"COLOR", 0, 1}, {"OFFSET", 0, 2}};

    // The vertex shader runs as a kernel with stage input that writes a record per vertex.
    me::shader::Translation vertex;
    CHECK(me::shader::dxil_to_msl(kTessVS, kTessVSSize, Stage::TessVertex, inputs, {}, &vertex,
                                  &error));
    CHECK(vertex.msl.find("kernel void main0") != std::string::npos &&
          vertex.msl.find("[[stage_in]]") != std::string::npos);
    CHECK(vertex.msl.find("[[buffer(" + std::to_string(me::kTessOutputBuffer) + ")]]") !=
          std::string::npos);
    CHECK(vertex.tess.point_bytes == 32 && vertex.tess.points.size() == 2 &&
          vertex.tess.points[1].location == 1 && vertex.tess.points[1].offset == 16);

    // The hull shader reads those records and writes control points and factors.
    me::shader::Translation hull;
    CHECK(me::shader::dxil_to_msl(kTessHS, kTessHSSize, Stage::Hull, {}, {}, &hull, &error));
    CHECK(hull.msl.find("kernel void main0") != std::string::npos);
    CHECK(hull.tess.domain == 1 && hull.tess.spacing == 1 && hull.tess.order == 1 &&
          hull.tess.output_vertices == 3);
    CHECK(hull.tess.input_bytes == vertex.tess.point_bytes && hull.tess.point_bytes == 32 &&
          hull.tess.patch_bytes == 0);

    // The domain shader is a post-tessellation vertex function; the draw says how many control
    // points its patch has.
    me::shader::Translation domain;
    CHECK(me::shader::dxil_to_msl(kTessDS, kTessDSSize, Stage::Domain, {}, {}, &domain, &error));
    CHECK(domain.msl.find("[[ patch(triangle, 0) ]] vertex") != std::string::npos);
    CHECK(domain.tess.points.size() == 2);

    // For stream output the domain shader is a compute kernel over the points of a tessellator
    // that runs on the CPU: it reads the hull shader's records and the point, and captures what
    // it makes, a record of 4 words of position and 4 for every register (here 1 is the last: 12).
    me::shader::Translation capture;
    CHECK(me::shader::dxil_to_msl(kTessDS, kTessDSSize, Stage::DomainCapture, {}, {}, &capture,
                                  &error));
    CHECK(capture.msl.find("kernel void main0") != std::string::npos &&
          capture.msl.find("[[patch(") == std::string::npos &&
          capture.msl.find("[[ patch(") == std::string::npos);
    CHECK(capture.msl.find("[[buffer(" + std::to_string(me::shader::kGeometryBuffer) + ")]]") !=
              std::string::npos &&
          capture.msl.find("[[buffer(" + std::to_string(me::kTessOutputBuffer) + ")]]") !=
              std::string::npos);
    CHECK(capture.capture.position && capture.capture.record_words == 12 &&
          capture.capture.varyings.size() == 1 && capture.capture.varyings[0].location == 1);
    // Only a domain shader is taken for one.
    CHECK(!me::shader::dxil_to_msl(kTessHS, kTessHSSize, Stage::DomainCapture, {}, {}, &capture,
                                   &error));

    // The quad patch makes a value of its own, and cuts with fractional spacing.
    me::shader::Translation quad_hull;
    CHECK(me::shader::dxil_to_msl(kTessQuadHS, kTessQuadHSSize, Stage::Hull, {}, {}, &quad_hull,
                                  &error));
    CHECK(quad_hull.tess.domain == 2 && quad_hull.tess.spacing == 3 &&
          quad_hull.tess.output_vertices == 4 && quad_hull.tess.patch.size() == 1 &&
          quad_hull.tess.patch_bytes == 4);

    // A shader is not taken for another stage.
    CHECK(!me::shader::dxil_to_msl(kTessHS, kTessHSSize, Stage::Domain, {}, {}, &domain, &error));
    CHECK(!me::shader::dxil_to_msl(kTessVS, kTessVSSize, Stage::Hull, {}, {}, &hull, &error));

    // A pipeline with both reaches the backend as one description.
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);
    D3D12_ROOT_PARAMETER parameter{};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameter.Constants.Num32BitValues = 4;
    parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_HULL;
    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &parameter;
    root_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ID3DBlob* blob = nullptr;
    ID3DBlob* errors = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &errors) ==
          S_OK);
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)) == S_OK);
    const D3D12_INPUT_ELEMENT_DESC layout[] = {{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
                                                D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                                               {"COLOR", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12,
                                                D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                                               {"OFFSET", 0, DXGI_FORMAT_R32G32_FLOAT, 1, 0,
                                                D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1}};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = root;
    desc.VS = {kTessVS, kTessVSSize};
    desc.HS = {kTessHS, kTessHSSize};
    desc.DS = {kTessDS, kTessDSSize};
    desc.PS = {kTessPS, kTessPSSize};
    desc.InputLayout = {layout, 3};
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    desc.SampleMask = UINT_MAX;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pipeline)) == S_OK);
    CHECK(fake_log().pipelines.size() == 1);
    const auto& made = fake_log().pipelines[0];
    CHECK(made.tessellation.has_value());
    const auto& t = *made.tessellation;
    CHECK(t.output_points == 3 && t.domain == 1 && t.spacing == 1 && t.clockwise);
    CHECK(t.vertex_bytes == 32 && t.point_bytes == 32 && t.patch_bytes == 0);
    CHECK(t.point_values.size() == 2 && t.point_values[0].offset == 0 &&
          t.point_values[1].offset == 16 && t.patch_values.empty());
    // The domain shader is the pipeline's vertex function, with its patch size filled in.
    CHECK(made.vertex_msl.find("patch(triangle, 3)") != std::string::npos);
    CHECK(t.vertex_msl.find("kernel void main0") != std::string::npos &&
          t.hull_msl.find("kernel void main0") != std::string::npos);
    CHECK(t.vertex_msl.find("[[grid_size]]") == std::string::npos);
    CHECK(made.attributes.size() == 3 && made.bindings.size() == 2 && !made.fragment_msl.empty());

    // A pipeline with a quad patch and a value of its own.
    D3D12_GRAPHICS_PIPELINE_STATE_DESC quad = desc;
    quad.HS = {kTessQuadHS, kTessQuadHSSize};
    quad.DS = {kTessQuadDS, kTessQuadDSSize};
    ID3D12PipelineState* quad_pipeline = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&quad, IID_PPV_ARGS(&quad_pipeline)) == S_OK);
    const auto& quad_pipeline_desc = fake_log().pipelines[1];
    const auto* quad_ptr =
        quad_pipeline_desc.tessellation ? &*quad_pipeline_desc.tessellation : nullptr;
    CHECK(quad_ptr != nullptr);
    const auto& quad_made = *quad_ptr;
    CHECK(quad_made.output_points == 4 && quad_made.domain == 2 && quad_made.spacing == 3 &&
          quad_made.patch_bytes == 4 && quad_made.patch_values.size() == 1);
    CHECK(fake_log().pipelines[1].vertex_msl.find("patch(quad, 4)") != std::string::npos);

    // The pairing rules: both shaders or neither, and a patch topology goes with them.
    ID3D12PipelineState* refused = nullptr;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC half = desc;
    half.DS = {};
    CHECK(device->CreateGraphicsPipelineState(&half, IID_PPV_ARGS(&refused)) == E_INVALIDARG);
    half = desc;
    half.HS = {};
    CHECK(device->CreateGraphicsPipelineState(&half, IID_PPV_ARGS(&refused)) == E_INVALIDARG);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC triangles = desc;
    triangles.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    CHECK(device->CreateGraphicsPipelineState(&triangles, IID_PPV_ARGS(&refused)) == E_INVALIDARG);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC plain = desc;
    plain.HS = {};
    plain.DS = {};
    CHECK(device->CreateGraphicsPipelineState(&plain, IID_PPV_ARGS(&refused)) == E_INVALIDARG);
    CHECK(refused == nullptr);

    // A hull stage constant reaches the backend for the hull stage alone.
    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == S_OK);
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         IID_PPV_ARGS(&allocator)) == S_OK);
    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, pipeline,
                                    IID_PPV_ARGS(&list)) == S_OK);
    list->SetGraphicsRootSignature(root);
    const float factors[4] = {4.0f, 0.0f, 0.0f, 0.0f};
    list->SetGraphicsRoot32BitConstants(0, 4, factors, 0);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST);
    list->DrawInstanced(3, 1, 0, 0);
    CHECK(list->Close() == S_OK);
    queue->ExecuteCommandLists(1, reinterpret_cast<ID3D12CommandList* const*>(&list));
    const auto stream = fake_log().executed.back();
    bool bound = false;
    bool topology = false;
    for (const auto& command : stream->commands) {
        if (const auto* bytes = std::get_if<me::backend::SetConstantBytes>(&command)) {
            bound = bound || bytes->stages == 32;
        }
        if (const auto* set = std::get_if<me::backend::SetTopology>(&command)) {
            topology = topology || set->d3d_topology == 35;
        }
    }
    CHECK(bound && topology);

    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(quad_pipeline->Release() == 0);
    CHECK(pipeline->Release() == 0);
    CHECK(root->Release() == 0);
    CHECK(blob->Release() == 0);
    CHECK(device->Release() == 0);
}
