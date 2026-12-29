#pragma once

#include <cstdint>
#include <vector>

#include "core/backend.h"

namespace me::d3d12 {

// How a reserved 2D texture is cut into 64 KiB tiles, the way Direct3D 12 numbers them: the tiles
// of each standard mip level in turn (rows of tiles, left to right), then those of the packed mips
// that share one region.
struct Tiling {
    backend::SparseLayout layout{};
    uint32_t standard_mips = 0; // mip levels with tiles of their own
    uint32_t mips = 0;
    uint32_t packed_tiles = 0; // 0 when no mip is packed
    uint32_t total = 0;
    std::vector<uint32_t> start;  // first tile index of each standard mip
    std::vector<uint32_t> across; // tiles across each standard mip
    std::vector<uint32_t> down;   // tiles down each standard mip
};

Tiling make_tiling(const backend::SparseLayout& layout, uint32_t width, uint32_t height,
                   uint32_t mips);

// One tile named by its index, with what is to be done to it.
struct TileAction {
    uint32_t index;
    bool map;
};

// Joins tiles that lie side by side into boxes; the order of the list does not matter to the GPU.
std::vector<backend::TileRegion> join_tiles(const Tiling& tiling,
                                            const std::vector<TileAction>& tiles);

} // namespace me::d3d12
