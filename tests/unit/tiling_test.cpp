#include "check.h"
#include "d3d12/tiling.h"
#include "tests.h"

// A reserved texture's tiles are numbered mip by mip, the packed mips come last, and tiles that
// lie side by side are handed to the GPU as boxes.
void test_tiling() {
    using namespace me::d3d12;
    // 1024 x 1024 with 128 x 128 tiles: 8 x 8, 4 x 4 and 2 x 2 tiles, then a tail from mip 3.
    me::backend::SparseLayout layout{128, 128, 1, 3, 16384};
    const Tiling tiling = make_tiling(layout, 1024, 1024, 11);
    CHECK(tiling.standard_mips == 3);
    CHECK(tiling.start[0] == 0 && tiling.start[1] == 64 && tiling.start[2] == 80);
    CHECK(tiling.across[1] == 4 && tiling.down[2] == 2);
    CHECK(tiling.packed_tiles == 1);
    CHECK(tiling.total == 64 + 16 + 4 + 1);

    // All of mip 1 is one box; its first row of mip 0 plus the tail are two more.
    std::vector<TileAction> actions;
    for (uint32_t i = 64; i < 80; ++i) {
        actions.push_back({i, true});
    }
    for (uint32_t i = 0; i < 8; ++i) {
        actions.push_back({i, false});
    }
    actions.push_back({84, true});
    const auto regions = join_tiles(tiling, actions);
    CHECK(regions.size() == 3);
    bool box = false, row = false, tail = false;
    for (const auto& region : regions) {
        if (region.mip == 1 && region.map && region.width == 4 && region.height == 4) {
            box = true;
        }
        if (region.mip == 0 && !region.map && region.width == 8 && region.height == 1) {
            row = true;
        }
        if (region.mip == 3 && region.map) {
            tail = true;
        }
    }
    CHECK(box && row && tail);

    // No tail when every mip has tiles of its own.
    CHECK(make_tiling({128, 128, 1, 4, 0}, 1024, 1024, 4).packed_tiles == 0);
}
