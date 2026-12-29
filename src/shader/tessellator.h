#pragma once

#include <cstdint>
#include <vector>

namespace me::shader {

// A fixed-function tessellator for the triangle and quad domains, run on the CPU. Metal runs its
// own tessellator for drawing and does not hand out what it made, so stream output from a domain
// shader needs the points and triangles in hand: the draw waits for the hull shader, tessellates
// every patch here, and runs the domain shader as a compute kernel over the points.
//
// The shape follows Direct3D 11's: the outer ring of a patch has the points its edge factors give;
// inside it lie rings (triangles) or a grid (quads) from the inside factors, and the bands between
// them are stitched. Where a factor is fractional, the points that the next whole factor adds
// start at the middle of the edge and move out to their places as the factor grows. The order of
// the points and the exact positions of fractional ones are not specified by Direct3D 12 beyond
// that, and hardware differs.

enum class TessDomain : uint32_t { Triangle = 1, Quad = 2, Isoline = 3 };
enum class TessSpacing : uint32_t { Integer = 1, FractionalOdd = 2, FractionalEven = 3 };

// The factors a hull shader wrote, in the order of SV_TessFactor and SV_InsideTessFactor: a
// triangle has three edges and one inside, a quad four edges and two inside, and a set of isolines
// two edges: edge[0] the number of lines, edge[1] the segments of each.
struct TessFactors {
    float edge[4] = {1, 1, 1, 1};
    float inside[2] = {1, 1};
};

// A place in the domain: (u, v, w) of a triangle, (u, v) of a quad with w 0.
struct TessPoint {
    float u, v, w;
};

struct TessPatch {
    std::vector<TessPoint> points;
    std::vector<uint32_t> indices; // triangles, three to each (lines, two to each), into points
};

// The positions along one edge of the given factor, from 0 to 1: segments + 1 values.
std::vector<float> tess_edge_positions(float factor, TessSpacing spacing);

// Appends the points and triangles of a patch to `out`; indices are relative to the start of
// out->points as it is when called. `clockwise` is the winding Direct3D's output_topology names,
// seen in the domain with u to the right and v up. A patch with a factor that is not above zero
// (or is not a number) is culled, and nothing is added. Returns the number of triangles (or lines)
// added.
uint32_t tessellate(TessDomain domain, TessSpacing spacing, bool clockwise,
                    const TessFactors& factors, TessPatch* out);

} // namespace me::shader
