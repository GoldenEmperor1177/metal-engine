#include "d3d12/tiling.h"

#include <algorithm>
#include <map>
#include <tuple>

namespace me::d3d12 {

namespace {

uint32_t ceil_div(uint32_t value, uint32_t step) {
    return (value + step - 1) / step;
}

} // namespace

Tiling make_tiling(const backend::SparseLayout& layout, uint32_t width, uint32_t height,
                   uint32_t mips) {
    Tiling tiling;
    tiling.layout = layout;
    tiling.mips = mips;
    tiling.standard_mips = std::min(layout.first_tail_mip, mips);
    uint32_t next = 0;
    for (uint32_t mip = 0; mip < tiling.standard_mips; ++mip) {
        const uint32_t across = ceil_div(std::max(1u, width >> mip), layout.tile_width);
        const uint32_t down = ceil_div(std::max(1u, height >> mip), layout.tile_height);
        tiling.start.push_back(next);
        tiling.across.push_back(across);
        tiling.down.push_back(down);
        next += across * down;
    }
    if (tiling.standard_mips < mips) {
        tiling.packed_tiles =
            std::max<uint32_t>(1, static_cast<uint32_t>((layout.tail_bytes + 65535) / 65536));
    }
    tiling.total = next + tiling.packed_tiles;
    return tiling;
}

std::vector<backend::TileRegion> join_tiles(const Tiling& tiling,
                                            const std::vector<TileAction>& tiles) {
    std::vector<backend::TileRegion> out;
    // Each mip level's tiles by row, so that runs along a row and then rows can be joined.
    std::map<std::tuple<uint32_t, uint32_t, bool>, std::vector<uint32_t>> rows;
    bool tail_seen = false;
    bool tail_map = false;
    const uint32_t packed_start = tiling.total - tiling.packed_tiles;
    for (const TileAction& tile : tiles) {
        if (tile.index >= tiling.total) {
            continue;
        }
        if (tile.index >= packed_start) {
            tail_seen = true;
            tail_map = tile.map;
            continue;
        }
        uint32_t mip = 0;
        while (mip + 1 < tiling.standard_mips && tiling.start[mip + 1] <= tile.index) {
            ++mip;
        }
        const uint32_t within = tile.index - tiling.start[mip];
        rows[{mip, within / tiling.across[mip], tile.map}].push_back(within % tiling.across[mip]);
    }
    std::vector<backend::TileRegion> runs;
    for (auto& [key, columns] : rows) {
        std::sort(columns.begin(), columns.end());
        columns.erase(std::unique(columns.begin(), columns.end()), columns.end());
        const auto [mip, row, map] = key;
        for (size_t i = 0; i < columns.size();) {
            size_t j = i + 1;
            while (j < columns.size() && columns[j] == columns[j - 1] + 1) {
                ++j;
            }
            runs.push_back({mip, 0, columns[i], row, 0, static_cast<uint32_t>(j - i), 1, 1, map});
            i = j;
        }
    }
    // Rows with the same run, one below the other, become one box.
    for (const backend::TileRegion& run : runs) {
        bool joined = false;
        for (backend::TileRegion& box : out) {
            if (box.mip == run.mip && box.map == run.map && box.x == run.x &&
                box.width == run.width && box.y + box.height == run.y) {
                ++box.height;
                joined = true;
                break;
            }
        }
        if (!joined) {
            out.push_back(run);
        }
    }
    if (tail_seen) {
        out.push_back({tiling.layout.first_tail_mip, 0, 0, 0, 0, 1, 1, 1, tail_map});
    }
    return out;
}

} // namespace me::d3d12
