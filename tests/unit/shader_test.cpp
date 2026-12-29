#include <string>

#include "check.h"
#include "constbuffer_shaders.h"
#include "groupshared_shaders.h"
#include "highviews_shaders.h"
#include "many_views_shaders.h"
#include "narrow_output_shaders.h"
#include "shader/translate.h"
#include "tests.h"
#include "triangle_shaders.h"

void test_shader() {
    const std::vector<me::shader::VertexInput> inputs = {{"POSITION", 0, 0}, {"COLOR", 0, 1}};
    me::shader::Translation vs;
    std::string error;
    CHECK(me::shader::dxil_to_msl(kTriangleVS, kTriangleVSSize, me::shader::Stage::Vertex, inputs,
                                  {}, &vs, &error));
    CHECK(vs.msl.find("vertex main0_out main0") != std::string::npos);
    CHECK(vs.msl.find("[[attribute(0)]]") != std::string::npos);
    CHECK(vs.msl.find("[[attribute(1)]]") != std::string::npos);
    CHECK(vs.entry == "main0");

    me::shader::Translation ps;
    CHECK(me::shader::dxil_to_msl(kTrianglePS, kTrianglePSSize, me::shader::Stage::Pixel, {}, {},
                                  &ps, &error));
    CHECK(ps.msl.find("fragment main0_out main0") != std::string::npos);

    CHECK(!me::shader::dxil_to_msl(kTrianglePS, kTrianglePSSize, me::shader::Stage::Vertex, {}, {},
                                   &ps, &error));
    CHECK(!error.empty());
    const unsigned char junk[16] = {};
    CHECK(!me::shader::dxil_to_msl(junk, sizeof(junk), me::shader::Stage::Pixel, {}, {}, &ps,
                                   &error));

    me::shader::Translation cb;
    CHECK(me::shader::dxil_to_msl(kConstBufferVS, kConstBufferVSSize, me::shader::Stage::Vertex,
                                  inputs, {}, &cb, &error));
    CHECK(cb.constant_buffers == std::vector<uint32_t>{0});
    CHECK(cb.msl.find("[[buffer(16)]]") != std::string::npos);
    CHECK(vs.constant_buffers.empty());

    me::shader::Translation cb_ps;
    CHECK(me::shader::dxil_to_msl(kConstBufferPS, kConstBufferPSSize, me::shader::Stage::Pixel, {},
                                  {}, &cb_ps, &error));
    CHECK(cb_ps.constant_buffers.empty());

    // Metal wants four components for every color target.
    me::shader::Translation narrow;
    CHECK(me::shader::dxil_to_msl(kNarrowOutputPS, kNarrowOutputPSSize, me::shader::Stage::Pixel,
                                  {}, {}, &narrow, &error));
    const size_t outputs = narrow.msl.find("struct main0_out");
    CHECK(outputs != std::string::npos);
    const std::string members =
        narrow.msl.substr(outputs, narrow.msl.find("};", outputs) - outputs);
    CHECK(members.find("float4 ") != std::string::npos);
    CHECK(members.find("float3 ") == std::string::npos);
    CHECK(members.find("float ") == std::string::npos);
    CHECK(members.find("[[color(0)]]") != std::string::npos);
    CHECK(members.find("[[color(1)]]") != std::string::npos);

    // Buffer views take the six slots from 25 in register order, whatever their registers are.
    me::shader::Translation high;
    CHECK(me::shader::dxil_to_msl(kHighCS, kHighCSSize, me::shader::Stage::Compute, {}, {}, &high,
                                  &error));
    CHECK((high.buffer_views == std::vector<uint32_t>{6, 14, 20}));
    for (const char* slot : {"[[buffer(25)]]", "[[buffer(26)]]", "[[buffer(27)]]"}) {
        CHECK(high.msl.find(slot) != std::string::npos);
    }
    CHECK(high.msl.find("[[buffer(28)]]") == std::string::npos);
    me::shader::Translation refused;
    CHECK(!me::shader::dxil_to_msl(kSevenViewsCS, kSevenViewsCSSize, me::shader::Stage::Compute, {},
                                   {}, &refused, &error));
    CHECK(error.find("more than 6 buffer views") != std::string::npos);
    CHECK(!me::shader::dxil_to_msl(kFarViewCS, kFarViewCSSize, me::shader::Stage::Compute, {}, {},
                                   &refused, &error));
    CHECK(error.find("t64 buffer") != std::string::npos);

    // A store through a pointer cast must address the array element, not dereference it.
    me::shader::Translation shared;
    CHECK(me::shader::dxil_to_msl(kGroupSharedCS, kGroupSharedCSSize, me::shader::Stage::Compute,
                                  {}, {}, &shared, &error));
    CHECK(shared.msl.find("threadgroup") != std::string::npos);
    CHECK(shared.msl.find("    *_") == std::string::npos);
}
