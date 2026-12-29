#pragma once

// Logic operations on render targets. Metal has no logic ops in its blend state, so a pixel shader
// that has them is rewritten to read the target it writes (framebuffer fetch, which Apple GPUs
// have), apply the operation to the bits of the two values and write the result.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace me::shader {

struct LogicOpTarget {
    uint32_t target = 0; // the render target the shader writes it to
    uint32_t op = 0;     // D3D12_LOGIC_OP
    // 0: a normalized float target, whose values are turned to integers of `max` as the hardware
    // stores them; 1: unsigned integers; 2: signed integers.
    uint32_t kind = 0;
    uint32_t max[4] = {255, 255, 255, 255}; // the largest value of each channel's bits
};

// Wraps the entry point of a pixel shader's SPIR-V. False, with an error, when the shader is not
// what this knows how to change.
bool apply_logic_ops(const uint32_t* words, size_t count, const std::vector<LogicOpTarget>& targets,
                     std::vector<uint32_t>* out, std::string* error);

} // namespace me::shader
