#include "check.h"
#include "core/binding.h"
#include "shader/translate.h"
#include "tests.h"
#include "texarray_shaders.h"

// Arrays of textures that a shader indexes take consecutive texture slots from their first
// register.
void test_texture_arrays() {
    using me::shader::Stage;
    me::shader::Translation out;
    std::string error;

    // No upper bound: every slot from t1 up. A pixel shader may use all 128.
    CHECK(me::shader::dxil_to_msl(kTexArrayMany, kTexArrayManySize, Stage::Pixel, {}, {}, &out,
                                  &error));
    CHECK(out.textures.size() == 1 + (me::kMaxTextures - 1));
    CHECK(out.msl.find("array<texture2d<float>, 127> ") != std::string::npos);
    CHECK(out.msl.find("[[texture(1)]]") != std::string::npos);

    // An array of four.
    CHECK(me::shader::dxil_to_msl(kTexArrayFew, kTexArrayFewSize, Stage::Pixel, {}, {}, &out,
                                  &error));
    CHECK(out.textures.size() == 4 && out.textures.front() == 10 && out.textures.back() == 13);
    CHECK(out.msl.find("array<texture2d<float>, 4> ") != std::string::npos);

    // A compute shader keeps the top slots for its unordered access textures.
    CHECK(me::shader::dxil_to_msl(kTexArrayCS, kTexArrayCSSize, Stage::Compute, {}, {}, &out,
                                  &error));
    CHECK(out.textures.size() == me::kUavTextureBase - 1);
    CHECK(out.textures.back() == me::kUavTextureBase - 1);

    // A constant buffer the shader indexes dynamically is declared 64 KiB by the converter; it is
    // bound as a pointer, so that Metal does not ask the application's smaller buffer to be that
    // big.
    CHECK(me::shader::dxil_to_msl(kIndexedPS, kIndexedPSSize, Stage::Pixel, {}, {}, &out, &error));
    CHECK(out.msl.find("constant float4* ") != std::string::npos &&
          out.msl.find("_pointer [[buffer(18)]]") != std::string::npos);
}
