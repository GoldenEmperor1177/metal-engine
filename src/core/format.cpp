#include "core/format.h"

namespace me {
namespace {

struct Entry {
    uint32_t first;
    uint32_t last;
    FormatInfo info;
};

// Values are DXGI_FORMAT enumerators; each row covers a run of consecutive formats of one size.
constexpr Entry kFormats[] = {
    {1, 4, {16, 1, 1}},   // R32G32B32A32 typeless, float, uint, sint
    {5, 8, {12, 1, 1}},   // R32G32B32
    {9, 14, {8, 1, 1}},   // R16G16B16A16 typeless, float, unorm, uint, snorm, sint
    {15, 18, {8, 1, 1}},  // R32G32
    {19, 22, {8, 1, 1}},  // R32G8X24 and its views
    {23, 27, {4, 1, 1}},  // R10G10B10A2, R11G11B10
    {28, 32, {4, 1, 1}},  // R8G8B8A8 typeless, unorm, srgb, uint, snorm, sint
    {33, 38, {4, 1, 1}},  // R16G16
    {39, 43, {4, 1, 1}},  // D32 and R32 variants
    {44, 47, {4, 1, 1}},  // R24G8 and its views
    {48, 52, {2, 1, 1}},  // R8G8
    {53, 59, {2, 1, 1}},  // R16 and D16
    {60, 65, {1, 1, 1}},  // R8 and A8
    {67, 67, {4, 1, 1}},  // R9G9B9E5
    {70, 72, {8, 4, 4}},  // BC1
    {73, 75, {16, 4, 4}}, // BC2
    {76, 78, {16, 4, 4}}, // BC3
    {79, 81, {8, 4, 4}},  // BC4
    {82, 84, {16, 4, 4}}, // BC5
    {85, 86, {2, 1, 1}},  // B5G6R5, B5G5R5A1
    {87, 93, {4, 1, 1}},  // B8G8R8A8 and B8G8R8X8 variants
    {94, 96, {16, 4, 4}}, // BC6H and the typeless form
    {97, 99, {16, 4, 4}}, // BC7
};

} // namespace

bool format_info(uint32_t dxgi_format, FormatInfo* info) {
    // R1_UNORM (66) packs eight texels to a byte, and R8G8_B8G8 and G8R8_G8B8 (68, 69) pack two
    // texels to four bytes. None has a row layout of this kind, so none is listed.
    for (const Entry& entry : kFormats) {
        if (dxgi_format >= entry.first && dxgi_format <= entry.last) {
            *info = entry.info;
            return true;
        }
    }
    return false;
}

uint32_t mip_chain_length(uint32_t width, uint32_t height, uint32_t depth) {
    uint32_t levels = 1;
    uint32_t largest = width > height ? width : height;
    largest = largest > depth ? largest : depth;
    for (uint32_t size = largest; size > 1; size >>= 1) {
        ++levels;
    }
    return levels;
}

bool is_depth_format(uint32_t dxgi_format) {
    return dxgi_format == 40 || dxgi_format == 55 || has_stencil(dxgi_format);
}

TexelClass texel_class(uint32_t f) {
    switch (f) {
    case 3:
    case 7:
    case 12:
    case 17:
    case 25:
    case 30:
    case 36:
    case 42:
    case 50:
    case 57:
    case 62:
        return TexelClass::Uint;
    case 4:
    case 8:
    case 14:
    case 18:
    case 32:
    case 38:
    case 43:
    case 52:
    case 59:
    case 64:
        return TexelClass::Sint;
    case 2:
    case 6:
    case 10:
    case 11:
    case 13:
    case 16:
    case 24:
    case 26:
    case 27:
    case 28:
    case 29:
    case 35:
    case 37:
    case 41:
    case 49:
    case 51:
    case 54:
    case 56:
    case 58:
    case 61:
    case 63:
    case 65:
    case 31:
    case 34:
    case 87:
    case 91:
        return TexelClass::Float;
    default:
        return TexelClass::None;
    }
}

uint32_t word_components(uint32_t f) {
    switch (f) {
    case 1:
    case 2:
    case 3:
    case 4:
        return 4;
    case 5:
    case 6:
    case 7:
    case 8:
        return 3;
    case 15:
    case 16:
    case 17:
    case 18:
        return 2;
    case 39:
    case 41:
    case 42:
    case 43:
        return 1;
    default:
        return 0;
    }
}

uint32_t storage_format(uint32_t f, bool depth) {
    if (depth) {
        switch (f) {
        case 19: // R32G8X24_TYPELESS
            return 20;
        case 39: // R32_TYPELESS
            return 40;
        case 44: // R24G8_TYPELESS
            return 45;
        case 53: // R16_TYPELESS
            return 55;
        default:
            return f;
        }
    }
    switch (f) {
    case 27: // R8G8B8A8_TYPELESS
        return 28;
    case 39: // R32_TYPELESS, as R32_FLOAT
        return 41;
    case 53: // R16_TYPELESS, as R16_UNORM
        return 56;
    case 90: // B8G8R8A8_TYPELESS
        return 87;
    default:
        return f;
    }
}

uint32_t depth_read_format(uint32_t depth_format) {
    switch (depth_format) {
    case 40: // D32_FLOAT, read as R32_FLOAT
        return 41;
    case 55: // D16_UNORM, read as R16_UNORM
        return 56;
    default:
        return 0;
    }
}

uint32_t typed_load_tier(uint32_t f) {
    switch (f) {
    case 26: // R11G11B10 float, through R32_UINT
    case 41: // R32 float, uint, sint
    case 42:
    case 43:
        return 1;
    case 2: // R32G32B32A32 float, uint, sint
    case 3:
    case 4:
    case 10: // R16G16B16A16 float, uint, sint
    case 12:
    case 14:
    case 28: // R8G8B8A8 unorm, uint, sint
    case 30:
    case 32:
    case 54: // R16 float, uint, sint
    case 57:
    case 59:
    case 61: // R8 unorm, uint, sint
    case 62:
    case 64:
        return 2;
    default:
        return 0;
    }
}

uint32_t srgb_format(uint32_t f) {
    return f == 28 ? 29 : (f == 87 ? 91 : 0);
}

bool has_stencil(uint32_t dxgi_format) {
    return dxgi_format == 20 || dxgi_format == 45;
}

} // namespace me
