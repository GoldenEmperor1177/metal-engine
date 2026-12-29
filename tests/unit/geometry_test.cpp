#include <dxgi1_4.h>

#include <cstring>
#include <memory>
#include <vector>

#include "check.h"
#include "core/binding.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "geometry_shaders.h"
#include "shader/translate.h"
#include "tests.h"

// A geometry shader runs as a vertex shader that captures its outputs, a compute kernel and a
// passthrough vertex shader.
void test_geometry_shaders() {
    using me::shader::Stage;
    me::shader::Translation vertex;
    me::shader::Translation kernel;
    std::string error;
    const std::vector<me::shader::VertexInput> inputs = {{"POSITION", 0, 0}, {"COLOR", 0, 1}};

    // The vertex shader writes SV_Position (row 0) and COLOR (row 1, so location 1) for every
    // vertex.
    CHECK(me::shader::dxil_to_msl(kGeometryVS, kGeometryVSSize, Stage::VertexCapture, inputs, {},
                                  &vertex, &error));
    CHECK(vertex.capture.position && vertex.capture.record_words == 12);
    CHECK(vertex.capture.varyings.size() == 1 && vertex.capture.varyings[0].location == 1 &&
          vertex.capture.varyings[0].components == 4);
    CHECK(vertex.msl.find("vertex void main0") != std::string::npos);
    CHECK(vertex.msl.find("[[buffer(" + std::to_string(me::shader::kGeometryBuffer) + ")]]") !=
          std::string::npos);

    // The geometry shader takes points and gives up to eight vertices of a triangle strip.
    CHECK(me::shader::dxil_to_msl(kGeometryGS, kGeometryGSSize, Stage::Geometry, {}, {}, &kernel,
                                  &error, 0, 0xffffffff, vertex.capture.record_words));
    CHECK(kernel.geometry.input_vertices == 1 && kernel.geometry.output_kind == 2 &&
          kernel.geometry.max_vertices == 8 && kernel.geometry.max_primitives == 6);
    CHECK(kernel.geometry.position && kernel.geometry.record_words == 16);
    CHECK(kernel.msl.find("kernel void main0") != std::string::npos);
    CHECK(kernel.threads[0] == 64 && kernel.threads[1] == 1 && kernel.threads[2] == 1);

    // The vertex shader's record is the one the kernel was told about: too small a one is refused.
    CHECK(!me::shader::dxil_to_msl(kGeometryGS, kGeometryGSSize, Stage::Geometry, {}, {}, &kernel,
                                   &error, 0, 0xffffffff, 4));
    // And a shader that is not a geometry shader is not taken for one.
    CHECK(!me::shader::dxil_to_msl(kGeometryVS, kGeometryVSSize, Stage::Geometry, {}, {}, &kernel,
                                   &error, 0, 0xffffffff, 12));

    const std::string passthrough = me::shader::passthrough_vertex_source(kernel.geometry);
    CHECK(passthrough.find("[[user(locn1)]]") != std::string::npos &&
          passthrough.find("[[user(locn2)]]") != std::string::npos);

    // Damaged SPIR-V is refused, not followed.
    std::vector<uint32_t> out;
    me::shader::CaptureInfo capture;
    me::shader::GeometryInfo geometry;
    const uint32_t junk[6] = {0x07230203, 0x10600, 0, 4, 0, 0xffff0001};
    CHECK(!me::shader::capture_vertex_outputs(junk, 6, &out, &capture, &error));
    CHECK(!me::shader::geometry_to_compute(junk, 6, 8, &out, &geometry, &error));
    CHECK(!me::shader::capture_vertex_outputs(junk, 2, &out, &capture, &error));

    // A pipeline with a geometry shader reaches the backend as one description.
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);
    D3D12_ROOT_PARAMETER parameter{};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameter.Constants.Num32BitValues = 4;
    parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_GEOMETRY;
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
    const D3D12_INPUT_ELEMENT_DESC layout[] = {{"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0,
                                                D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                                               {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 8,
                                                D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = root;
    desc.VS = {kGeometryVS, kGeometryVSSize};
    desc.GS = {kGeometryGS, kGeometryGSSize};
    desc.PS = {kGeometryPS, kGeometryPSSize};
    desc.InputLayout = {layout, 2};
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    desc.SampleMask = UINT_MAX;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pipeline)) == S_OK);
    CHECK(fake_log().pipelines.size() == 1);
    const auto& made = fake_log().pipelines[0];
    CHECK(made.geometry.has_value() && made.geometry->input_vertices == 1 &&
          made.geometry->output_kind == 2 && made.geometry->max_vertices == 8 &&
          made.geometry->capture_words == 12 && made.geometry->record_words == 16);
    CHECK(made.vertex_msl.find("vertex void main0") != std::string::npos);
    CHECK(!made.fragment_msl.empty());

    // Hull and domain shaders and stream output stay unsupported.
    D3D12_GRAPHICS_PIPELINE_STATE_DESC streamed = desc;
    D3D12_SO_DECLARATION_ENTRY entry{0, "POSITION", 0, 0, 4, 0};
    streamed.StreamOutput.pSODeclaration = &entry;
    streamed.StreamOutput.NumEntries = 1;
    ID3D12PipelineState* none = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&streamed, IID_PPV_ARGS(&none)) != S_OK);

    pipeline->Release();
    root->Release();
    blob->Release();
    device->Release();
}
