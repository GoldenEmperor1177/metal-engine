#pragma once

#include <cstdint>

namespace me {

// How a DXGI format is laid out in memory. Block-compressed formats store one block per
// block_width by block_height texels; every other format has 1 by 1 blocks.
struct FormatInfo {
    uint32_t bytes_per_block;
    uint32_t block_width;
    uint32_t block_height;
};

// Returns false for a format that is unknown or has no plain memory layout here.
bool format_info(uint32_t dxgi_format, FormatInfo* info);

// Depth formats a texture or a pipeline can use: D16, D32, D32 with stencil, and D24 with stencil,
// which Apple GPUs store as D32 with stencil.
bool is_depth_format(uint32_t dxgi_format);
bool has_stencil(uint32_t dxgi_format);

// What a texel of a format holds, which decides how a clear value is written to it.
enum class TexelClass { None, Float, Uint, Sint };
// Float covers float, unorm and snorm formats. None is anything a clear cannot target.
TexelClass texel_class(uint32_t dxgi_format);

// For formats of whole 32-bit components (R32, R32G32, R32G32B32, R32G32B32A32 in any type): how
// many components a texel has, otherwise 0.
uint32_t word_components(uint32_t dxgi_format);

// The concrete format a typeless texture is stored in: a depth format when the texture is a depth
// target, otherwise the normalized color format. Any other format comes back unchanged.
uint32_t storage_format(uint32_t dxgi_format, bool depth);

// The format a shader reads a depth texture of this storage format through, or 0 when its depth
// cannot be read.
uint32_t depth_read_format(uint32_t depth_format);

// The sRGB form of a color storage format, or 0 when it has none here.
uint32_t srgb_format(uint32_t dxgi_format);

// The Metal read-write tier a format needs for a shader to load through a typed UAV: 1 for the
// three R32 formats, 2 for the formats D3D12 groups as additional typed load formats (the two sets
// are the same), and 0 when neither promises it. R11G11B10 needs tier 1: it is loaded through an
// R32_UINT view and unpacked in the shader.
uint32_t typed_load_tier(uint32_t dxgi_format);

// The number of mip levels in a full chain, down to a single texel.
uint32_t mip_chain_length(uint32_t width, uint32_t height, uint32_t depth = 1);

} // namespace me
