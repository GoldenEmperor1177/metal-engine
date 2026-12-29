#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace me::shader {

// One element of a shader's output signature, as the compiler wrote it into the container.
struct SignatureElement {
    std::string semantic;
    uint32_t semantic_index = 0;
    uint32_t system_value = 0; // D3D_NAME: 0 none, 1 position
    uint32_t reg = 0;
    uint32_t mask = 0; // components the register holds for this element, bit 0 being x
    uint32_t stream = 0;
};

// Reads the output signature of a DXIL or DXBC container: the OSGN, OSG1 or OSG5 part. Returns
// false when there is none or it is damaged.
bool output_signature(const void* container, size_t size, std::vector<SignatureElement>* out);

} // namespace me::shader
