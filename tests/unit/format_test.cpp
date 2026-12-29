#include <directx/dxgiformat.h>

#include "check.h"
#include "core/format.h"
#include "tests.h"

void test_formats() {
    me::FormatInfo info{};
    CHECK(me::format_info(DXGI_FORMAT_R8G8B8A8_UNORM, &info));
    CHECK(info.bytes_per_block == 4 && info.block_width == 1 && info.block_height == 1);
    CHECK(me::format_info(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, &info) && info.bytes_per_block == 4);
    CHECK(me::format_info(DXGI_FORMAT_B8G8R8A8_UNORM, &info) && info.bytes_per_block == 4);
    CHECK(me::format_info(DXGI_FORMAT_R32G32B32A32_FLOAT, &info) && info.bytes_per_block == 16);
    CHECK(me::format_info(DXGI_FORMAT_R32G32B32_FLOAT, &info) && info.bytes_per_block == 12);
    CHECK(me::format_info(DXGI_FORMAT_R16G16B16A16_FLOAT, &info) && info.bytes_per_block == 8);
    CHECK(me::format_info(DXGI_FORMAT_R16_FLOAT, &info) && info.bytes_per_block == 2);
    CHECK(me::format_info(DXGI_FORMAT_R8_UNORM, &info) && info.bytes_per_block == 1);
    CHECK(me::format_info(DXGI_FORMAT_D32_FLOAT, &info) && info.bytes_per_block == 4);
    CHECK(me::format_info(DXGI_FORMAT_BC1_UNORM, &info));
    CHECK(info.bytes_per_block == 8 && info.block_width == 4 && info.block_height == 4);
    CHECK(me::format_info(DXGI_FORMAT_BC3_UNORM_SRGB, &info) && info.bytes_per_block == 16);
    CHECK(me::format_info(DXGI_FORMAT_BC7_UNORM, &info) && info.bytes_per_block == 16);

    CHECK(!me::format_info(DXGI_FORMAT_UNKNOWN, &info));
    CHECK(!me::format_info(DXGI_FORMAT_R1_UNORM, &info));
    CHECK(!me::format_info(68, &info));
    CHECK(!me::format_info(100, &info));
    CHECK(!me::format_info(0xABABABAB, &info));

    // Depth formats: D16, D32 and the two with stencil. Only the last two have a stencil plane.
    CHECK(me::is_depth_format(DXGI_FORMAT_D32_FLOAT) && me::is_depth_format(DXGI_FORMAT_D16_UNORM));
    CHECK(me::is_depth_format(DXGI_FORMAT_D24_UNORM_S8_UINT) &&
          me::is_depth_format(DXGI_FORMAT_D32_FLOAT_S8X24_UINT));
    CHECK(!me::is_depth_format(DXGI_FORMAT_R32_FLOAT) && !me::is_depth_format(0) &&
          !me::is_depth_format(0xFFFFFFFFu));
    CHECK(me::has_stencil(DXGI_FORMAT_D24_UNORM_S8_UINT) &&
          me::has_stencil(DXGI_FORMAT_D32_FLOAT_S8X24_UINT));
    CHECK(!me::has_stencil(DXGI_FORMAT_D32_FLOAT) && !me::has_stencil(DXGI_FORMAT_D16_UNORM));
}
