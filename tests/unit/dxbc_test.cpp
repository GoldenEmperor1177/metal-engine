// Shader model 5 (DXBC) shaders through the same translator as DXIL: every stage, the resources
// each reports, and the refusals. The shaders are the DXBC versions of the samples', compiled with
// Microsoft's compiler.
#include <cstddef>
#include <string>

#include "check.h"
#include "shader/translate.h"
#include "tests.h"

// The DXBC headers use the same names as the DXIL ones, so they live in a namespace of their own.
namespace dxbc_data {
#include "atomics_dxbc_shaders.h"
#include "compute_dxbc_shaders.h"
#include "constbuffer_dxbc_shaders.h"
#include "geometry_dxbc_shaders.h"
#include "groupshared_dxbc_shaders.h"
#include "tessellation_dxbc_shaders.h"
#include "texture_dxbc_shaders.h"
#include "triangle_dxbc_shaders.h"
#include "typedbuffer_dxbc_shaders.h"
#include "uavcounter_dxbc_shaders.h"
} // namespace dxbc_data

void test_dxbc() {
    using me::shader::Stage;
    using me::shader::Translation;
    namespace d = dxbc_data;
    const std::vector<me::shader::VertexInput> inputs = {{"POSITION", 0, 0}, {"COLOR", 0, 1}};
    std::string error;

    // Vertex and pixel shaders; the input layout names the attributes by semantic.
    Translation vs;
    CHECK(me::shader::dxil_to_msl(d::kTriangleVS, d::kTriangleVSSize, Stage::Vertex, inputs, {},
                                  &vs, &error));
    CHECK(vs.msl.find("vertex main0_out main0") != std::string::npos);
    CHECK(vs.msl.find("[[attribute(0)]]") != std::string::npos);
    CHECK(vs.msl.find("[[attribute(1)]]") != std::string::npos);
    // The same shader with the two attributes in the other order: the locations follow the layout.
    Translation swapped;
    const std::vector<me::shader::VertexInput> reversed = {{"POSITION", 0, 1}, {"COLOR", 0, 0}};
    CHECK(me::shader::dxil_to_msl(d::kTriangleVS, d::kTriangleVSSize, Stage::Vertex, reversed, {},
                                  &swapped, &error));
    CHECK(swapped.msl != vs.msl);
    // An attribute the layout does not have reads zero; the shader still converts.
    Translation partial;
    CHECK(me::shader::dxil_to_msl(d::kTriangleVS, d::kTriangleVSSize, Stage::Vertex,
                                  {{"POSITION", 0, 0}}, {}, &partial, &error));
    Translation ps;
    CHECK(me::shader::dxil_to_msl(d::kTrianglePS, d::kTrianglePSSize, Stage::Pixel, {}, {}, &ps,
                                  &error));
    CHECK(ps.msl.find("fragment main0_out main0") != std::string::npos);
    CHECK(ps.msl.find("[[color(0)]]") != std::string::npos);

    // A shader for another stage than it was given for is refused, and so is a damaged container.
    CHECK(!me::shader::dxil_to_msl(d::kTrianglePS, d::kTrianglePSSize, Stage::Vertex, {}, {}, &ps,
                                   &error));
    CHECK(error.find("different stage") != std::string::npos);
    CHECK(!me::shader::dxil_to_msl(d::kTrianglePS, d::kTrianglePSSize, Stage::Mesh, {}, {}, &ps,
                                   &error));
    std::vector<unsigned char> damaged(d::kTrianglePS, d::kTrianglePS + d::kTrianglePSSize);
    damaged.resize(damaged.size() / 2);
    CHECK(!me::shader::dxil_to_msl(damaged.data(), damaged.size(), Stage::Pixel, {}, {}, &ps,
                                   &error));

    // Resources: a constant buffer, a texture with its sampler.
    Translation cb;
    CHECK(me::shader::dxil_to_msl(d::kConstBufferVS, d::kConstBufferVSSize, Stage::Vertex, inputs,
                                  {}, &cb, &error));
    CHECK(cb.constant_buffers == std::vector<uint32_t>{0});
    CHECK(cb.msl.find("[[buffer(16)]]") != std::string::npos);
    Translation texture;
    CHECK(me::shader::dxil_to_msl(d::kTexturePS, d::kTexturePSSize, Stage::Pixel, {}, {}, &texture,
                                  &error));
    CHECK(texture.textures == std::vector<uint32_t>{0});
    CHECK(texture.samplers == std::vector<uint32_t>{0});
    CHECK(texture.msl.find("texture2d<float>") != std::string::npos);

    // Compute: a structured buffer in, one out, a constant buffer, and a group size.
    Translation compute;
    CHECK(me::shader::dxil_to_msl(d::kComputeCS, d::kComputeCSSize, Stage::Compute, {}, {},
                                  &compute, &error));
    CHECK(compute.threads[0] == 64 && compute.threads[1] == 1 && compute.threads[2] == 1);
    CHECK(compute.buffer_views == std::vector<uint32_t>{0});
    CHECK(compute.unordered_access_views == std::vector<uint32_t>{0});
    CHECK(compute.constant_buffers == std::vector<uint32_t>{0});
    CHECK(compute.msl.find("kernel void main0") != std::string::npos);
    // Group shared memory, which the converter clears at the start.
    Translation shared;
    CHECK(me::shader::dxil_to_msl(d::kGroupSharedCS, d::kGroupSharedCSSize, Stage::Compute, {}, {},
                                  &shared, &error));
    CHECK(shared.msl.find("threadgroup") != std::string::npos);
    CHECK(shared.msl.find("gl_WorkGroupSize") == std::string::npos);
    Translation atomics;
    CHECK(me::shader::dxil_to_msl(d::kAtomicsCS, d::kAtomicsCSSize, Stage::Compute, {}, {},
                                  &atomics, &error));
    CHECK(atomics.msl.find("atomic") != std::string::npos);
    // A counter on an unordered access view gets a slot of its own.
    Translation fill;
    CHECK(me::shader::dxil_to_msl(d::kUavCounterFill, d::kUavCounterFillSize, Stage::Compute, {},
                                  {}, &fill, &error));
    CHECK(fill.uav_counters.size() == 1);
    Translation typed;
    CHECK(me::shader::dxil_to_msl(d::kTypedBufferCS, d::kTypedBufferCSSize, Stage::Compute, {}, {},
                                  &typed, &error));
    CHECK(!typed.msl.empty());

    // Geometry: the vertex shader that captures its outputs, the geometry shader as a kernel, and
    // a pixel shader whose inputs have the same types as what the kernel writes.
    const std::vector<me::shader::VertexInput> points = {
        {"POSITION", 0, 0}, {"COLOR", 0, 1}, {"SIZE", 0, 2}};
    Translation capture;
    CHECK(me::shader::dxil_to_msl(d::kGeometryVS, d::kGeometryVSSize, Stage::VertexCapture, points,
                                  {}, &capture, &error));
    Translation geometry;
    CHECK(me::shader::dxil_to_msl(d::kGeometryGS, d::kGeometryGSSize, Stage::Geometry, {}, {},
                                  &geometry, &error, 0, 0xffffffff, capture.capture.record_words));
    CHECK(geometry.geometry.varyings.size() == 2);
    CHECK(geometry.geometry.varyings[0].components == 4);
    CHECK(geometry.geometry.varyings[1].components == 2);
    Translation geometry_ps;
    CHECK(me::shader::dxil_to_msl(d::kGeometryPS, d::kGeometryPSSize, Stage::Pixel, {}, {},
                                  &geometry_ps, &error));
    CHECK(geometry_ps.msl.find("float4 m_") != std::string::npos);

    // Tessellation: the vertex shader, and hull and domain shaders for both domains.
    const std::vector<me::shader::VertexInput> patch_inputs = {{"POSITION", 0, 0}, {"COLOR", 0, 1}};
    Translation tess_vs, tess_hs, tess_ds, quad_hs, quad_ds;
    CHECK(me::shader::dxil_to_msl(d::kTessVS, d::kTessVSSize, Stage::TessVertex, patch_inputs, {},
                                  &tess_vs, &error));
    CHECK(
        me::shader::dxil_to_msl(d::kTessHS, d::kTessHSSize, Stage::Hull, {}, {}, &tess_hs, &error));
    CHECK(me::shader::dxil_to_msl(d::kTessDS, d::kTessDSSize, Stage::Domain, {}, {}, &tess_ds,
                                  &error));
    CHECK(me::shader::dxil_to_msl(d::kTessQuadHS, d::kTessQuadHSSize, Stage::Hull, {}, {}, &quad_hs,
                                  &error));
    CHECK(me::shader::dxil_to_msl(d::kTessQuadDS, d::kTessQuadDSSize, Stage::Domain, {}, {},
                                  &quad_ds, &error));
    CHECK(tess_hs.tess.domain == 1 && tess_hs.tess.spacing == 1 &&
          tess_hs.tess.output_vertices == 3);
    CHECK(quad_hs.tess.domain == 2 && quad_hs.tess.spacing == 3 &&
          quad_hs.tess.output_vertices == 4);
    CHECK(tess_vs.tess.point_bytes == tess_hs.tess.input_bytes);
    CHECK(tess_hs.tess.point_bytes == tess_ds.tess.point_bytes);
    CHECK(tess_hs.tess.patch_bytes == tess_ds.tess.patch_bytes);
    CHECK(quad_hs.tess.patch_bytes == quad_ds.tess.patch_bytes);

    // The translations are cached like DXIL ones.
    const auto before = me::shader::translation_cache_stats();
    Translation again;
    CHECK(me::shader::dxil_to_msl(d::kTriangleVS, d::kTriangleVSSize, Stage::Vertex, inputs, {},
                                  &again, &error));
    CHECK(me::shader::translation_cache_stats().hits == before.hits + 1);
    CHECK(again.msl == vs.msl);
}
