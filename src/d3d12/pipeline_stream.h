#pragma once

#include <vector>

#include "d3d12/api.h"

namespace me::d3d12 {

// What a pipeline says about view instancing: how many views a draw is made for, and the render
// target array index each one goes to.
struct ViewInstancing {
    uint32_t count = 0;
    std::vector<uint32_t> layers;
    bool masking = false;
    // The stencil masks of the back face when they differ from the front face's. They travel here
    // because this is what a stream hands the pipeline besides its classic description.
    bool separate_stencil_masks = false;
    uint8_t back_stencil_read_mask = 0xff;
    uint8_t back_stencil_write_mask = 0xff;
};

// A pipeline state stream (ID3D12Device2::CreatePipelineState) turned into the classic
// descriptions. Only the one that matches the shader the stream names is filled in.
struct ParsedStream {
    bool compute = false;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC graphics = {};
    D3D12_COMPUTE_PIPELINE_STATE_DESC compute_desc = {};
    D3D12_SHADER_BYTECODE mesh = {}; // a mesh shader in place of the vertex shader
    D3D12_SHADER_BYTECODE amplification = {};
    // The newer rasterizer descriptions give the depth bias as a float, which the classic one
    // cannot hold. Set only for those.
    bool has_float_depth_bias = false;
    float float_depth_bias = 0.0f;
    ViewInstancing views;
};

// E_INVALIDARG for a stream that is cut short, names a subobject that does not exist or mixes
// graphics and compute; DXGI_ERROR_UNSUPPORTED for one that asks for something the engine cannot
// do.
HRESULT parse_pipeline_stream(const D3D12_PIPELINE_STATE_STREAM_DESC& stream, ParsedStream* out);

} // namespace me::d3d12
