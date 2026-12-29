// The output signature of a shader, read from a DXIL or a DXBC container, and the stream output
// declarations that are made from it.
#include <cstddef>

#include "check.h"
#include "shader/signature.h"
#include "streamout_shaders.h"
#include "tests.h"

namespace dxbc_data {
#include "streamout_dxbc_shaders.h"
} // namespace dxbc_data

namespace {

void check_signature(const unsigned char* bytes, size_t size) {
    std::vector<me::shader::SignatureElement> elements;
    CHECK(me::shader::output_signature(bytes, size, &elements));
    CHECK(elements.size() == 3);
    bool position = false, color = false, tex = false;
    for (const auto& e : elements) {
        if (e.semantic == "SV_Position") {
            position = e.system_value == 1 && e.reg == 0 && e.mask == 0xf;
        } else if (e.semantic == "COLOR") {
            color = e.semantic_index == 0 && e.reg == 1 && e.mask == 0xf;
        } else if (e.semantic == "TEXCOORD") {
            tex = e.semantic_index == 0 && e.reg == 2 && e.mask == 0x3;
        }
    }
    CHECK(position && color && tex);
}

} // namespace

void test_signature() {
    check_signature(kStreamOutVS, kStreamOutVSSize);
    check_signature(dxbc_data::kStreamOutVS, dxbc_data::kStreamOutVSSize);
    // Containers cut before their part table ends, and damaged ones, are refused.
    std::vector<me::shader::SignatureElement> elements;
    for (size_t cut : {size_t{0}, size_t{4}, size_t{31}, size_t{40}}) {
        CHECK(!me::shader::output_signature(kStreamOutVS, cut, &elements));
    }
    std::vector<unsigned char> damaged(kStreamOutVS, kStreamOutVS + kStreamOutVSSize);
    damaged[28] = 0xff; // a part count past the end
    damaged[29] = 0xff;
    CHECK(!me::shader::output_signature(damaged.data(), damaged.size(), &elements));
    const unsigned char junk[40] = {};
    CHECK(!me::shader::output_signature(junk, sizeof(junk), &elements));
}
