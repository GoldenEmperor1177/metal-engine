#include "shader/tessellator.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace me::shader {

namespace {

constexpr float kMaxFactor = 64.0F;

// The factor as the partitioning uses it: whole for integer spacing, and inside the range the
// spacing allows (1 to 63 for odd, 2 to 64 for even).
float clamp_factor(float factor, TessSpacing spacing) {
    switch (spacing) {
    case TessSpacing::Integer:
        return std::min(std::ceil(std::max(factor, 1.0F)), kMaxFactor);
    case TessSpacing::FractionalOdd:
        return std::min(std::max(factor, 1.0F), kMaxFactor - 1.0F);
    case TessSpacing::FractionalEven:
        return std::min(std::max(factor, 2.0F), kMaxFactor);
    }
    return 1.0F;
}

// The number of segments an edge of this (already clamped) factor has: the factor itself for
// integer spacing, the next whole number of the right parity above it for the others.
uint32_t segments_of(float factor, TessSpacing spacing) {
    auto n = static_cast<uint32_t>(std::ceil(factor));
    if ((spacing == TessSpacing::FractionalOdd && n % 2 == 0) ||
        (spacing == TessSpacing::FractionalEven && n % 2 == 1)) {
        ++n;
    }
    return std::max(n, 1U);
}

// Triangles are built turning the same way, which is the order the loops below walk the rings in:
// counterclockwise with u to the right and v up. Output that is clockwise in that picture, which is
// what output_topology("triangle_cw") gives (checked against the winding Metal draws the same
// patch with, in samples/tessstream), swaps two vertices of every triangle.
class Builder {
public:
    Builder(bool flip, TessPatch* patch)
        : flip_(flip), patch_(patch), first_(patch->points.size()) {}

    uint32_t point(float u, float v, float w) {
        patch_->points.push_back({u, v, w});
        return static_cast<uint32_t>(patch_->points.size() - 1 - first_);
    }
    // Indices are relative to the first point this patch added.
    void triangle(uint32_t a, uint32_t b, uint32_t c) {
        if (flip_) {
            std::swap(b, c);
        }
        patch_->indices.push_back(a);
        patch_->indices.push_back(b);
        patch_->indices.push_back(c);
        ++triangles_;
    }
    uint32_t triangles() const {
        return triangles_;
    }

private:
    bool flip_;
    TessPatch* patch_;
    size_t first_;
    uint32_t triangles_ = 0;
};

// One polyline for every side of a ring, each from one corner to the next, corners included.
using Sides = std::array<std::vector<uint32_t>, 4>;

// Fills the triangles between two rings that are walked the same way, side by side. Along a side
// the outer polyline has m segments and the inner n; the next point to take is the one that is
// less far along, so any two counts give a band with no gap, and an inner side of a single point
// makes a fan.
void stitch(Builder* b, const Sides& outer, const Sides& inner, size_t sides) {
    for (size_t s = 0; s < sides; ++s) {
        const std::vector<uint32_t>& o = outer[s];
        const std::vector<uint32_t>& in = inner[s];
        const size_t m = o.size() - 1;
        const size_t n = in.size() - 1;
        size_t i = 0;
        size_t j = 0;
        while (i < m || j < n) {
            if (j == n || (i < m && (i + 1) * n <= (j + 1) * m)) {
                b->triangle(o[i], o[i + 1], in[j]);
                ++i;
            } else {
                b->triangle(in[j + 1], in[j], o[i]);
                ++j;
            }
        }
    }
}

// The side of a ring: its corners, and the points between them at the given fractions.
std::vector<uint32_t> side_of(Builder* b, const TessPoint& from, const TessPoint& to,
                              uint32_t start, uint32_t end, const std::vector<float>& positions) {
    std::vector<uint32_t> side{start};
    for (size_t k = 1; k + 1 < positions.size(); ++k) {
        const float t = positions[k];
        side.push_back(b->point(from.u + t * (to.u - from.u), from.v + t * (to.v - from.v),
                                from.w + t * (to.w - from.w)));
    }
    side.push_back(end);
    return side;
}

uint32_t tessellate_triangle(TessSpacing spacing, const TessFactors& f, Builder* b) {
    static constexpr TessPoint kCorner[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    // Side s runs from corner s to corner s + 1. The edge factors name the edges by the
    // coordinate that is zero along them: edge 0 is u = 0, from corner 1 to corner 2.
    static constexpr int kEdgeOfSide[3] = {2, 0, 1};
    uint32_t corner[3];
    for (int k = 0; k < 3; ++k) {
        corner[k] = b->point(kCorner[k].u, kCorner[k].v, kCorner[k].w);
    }
    Sides outer;
    bool all_whole = true;
    for (int s = 0; s < 3; ++s) {
        const std::vector<float> t = tess_edge_positions(f.edge[kEdgeOfSide[s]], spacing);
        all_whole = all_whole && t.size() == 2;
        outer[s] = side_of(b, kCorner[s], kCorner[(s + 1) % 3], corner[s], corner[(s + 1) % 3], t);
    }
    const float inside = clamp_factor(f.inside[0], spacing);
    const uint32_t n = segments_of(inside, spacing);
    if (n == 1 && all_whole) {
        b->triangle(corner[0], corner[1], corner[2]);
        return b->triangles();
    }
    Sides previous = outer;
    for (uint32_t r = 1;; ++r) {
        // Each ring has two segments fewer on a side than the one outside it, down to a single
        // point or a triangle; a factor of one has no ring and collapses to the middle.
        const int segments = n == 1 ? 0 : static_cast<int>(n) - 2 * static_cast<int>(r);
        if (segments < 0) {
            break;
        }
        Sides ring;
        if (segments == 0) {
            const uint32_t center = b->point(1.0F / 3, 1.0F / 3, 1.0F / 3);
            for (int s = 0; s < 3; ++s) {
                ring[s] = {center};
            }
            stitch(b, previous, ring, 3);
            break;
        }
        const float scale = static_cast<float>(segments) / static_cast<float>(n);
        TessPoint at[3];
        uint32_t index[3];
        for (int k = 0; k < 3; ++k) {
            at[k] = {1.0F / 3 + scale * (kCorner[k].u - 1.0F / 3),
                     1.0F / 3 + scale * (kCorner[k].v - 1.0F / 3),
                     1.0F / 3 + scale * (kCorner[k].w - 1.0F / 3)};
            index[k] = b->point(at[k].u, at[k].v, at[k].w);
        }
        const std::vector<float> t =
            tess_edge_positions(inside - 2.0F * static_cast<float>(r), spacing);
        for (int s = 0; s < 3; ++s) {
            ring[s] = side_of(b, at[s], at[(s + 1) % 3], index[s], index[(s + 1) % 3], t);
        }
        stitch(b, previous, ring, 3);
        if (segments == 1) {
            b->triangle(index[0], index[1], index[2]);
            break;
        }
        previous = ring;
    }
    return b->triangles();
}

uint32_t tessellate_quad(TessSpacing spacing, const TessFactors& f, Builder* b) {
    static constexpr TessPoint kCorner[4] = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}};
    // The ring runs bottom (v = 0), right (u = 1), top (v = 1), left (u = 0); the edge factors
    // are numbered u = 0, v = 0, u = 1, v = 1.
    static constexpr int kEdgeOfSide[4] = {1, 2, 3, 0};
    uint32_t corner[4];
    for (int k = 0; k < 4; ++k) {
        corner[k] = b->point(kCorner[k].u, kCorner[k].v, 0);
    }
    Sides outer;
    bool all_whole = true;
    for (int s = 0; s < 4; ++s) {
        const std::vector<float> t = tess_edge_positions(f.edge[kEdgeOfSide[s]], spacing);
        all_whole = all_whole && t.size() == 2;
        outer[s] = side_of(b, kCorner[s], kCorner[(s + 1) % 4], corner[s], corner[(s + 1) % 4], t);
    }
    const std::vector<float> tu = tess_edge_positions(f.inside[0], spacing);
    const std::vector<float> tv = tess_edge_positions(f.inside[1], spacing);
    const size_t nu = tu.size() - 1;
    const size_t nv = tv.size() - 1;
    if (nu == 1 && nv == 1 && all_whole) {
        b->triangle(corner[0], corner[1], corner[2]);
        b->triangle(corner[0], corner[2], corner[3]);
        return b->triangles();
    }
    Sides ring;
    if (nu >= 2 && nv >= 2) {
        // The inside is a grid of the points between the first and last position on each axis.
        std::vector<uint32_t> grid((nu - 1) * (nv - 1));
        const auto at = [&](size_t a, size_t c) -> uint32_t& {
            return grid[(c - 1) * (nu - 1) + a - 1];
        };
        for (size_t c = 1; c < nv; ++c) {
            for (size_t a = 1; a < nu; ++a) {
                at(a, c) = b->point(tu[a], tv[c], 0);
            }
        }
        for (size_t c = 1; c + 1 < nv; ++c) {
            for (size_t a = 1; a + 1 < nu; ++a) {
                b->triangle(at(a, c), at(a + 1, c), at(a + 1, c + 1));
                b->triangle(at(a, c), at(a + 1, c + 1), at(a, c + 1));
            }
        }
        for (size_t a = 1; a < nu; ++a) {
            ring[0].push_back(at(a, 1));
            ring[2].push_back(at(nu - a, nv - 1));
        }
        for (size_t c = 1; c < nv; ++c) {
            ring[1].push_back(at(nu - 1, c));
            ring[3].push_back(at(1, nv - c));
        }
    } else {
        // Nothing lies inside: the ring is the middle, and the outer ring fans to it.
        const uint32_t center = b->point(0.5F, 0.5F, 0);
        for (int s = 0; s < 4; ++s) {
            ring[s] = {center};
        }
    }
    stitch(b, outer, ring, 4);
    return b->triangles();
}

// Isolines: edge[0] lines at v = 0 and up to but not including 1, each cut into edge[1] segments
// along u, a line a pair of indices.
uint32_t tessellate_isolines(TessSpacing spacing, const TessFactors& f, TessPatch* out) {
    const std::vector<float> v = tess_edge_positions(f.edge[0], spacing);
    const std::vector<float> u = tess_edge_positions(f.edge[1], spacing);
    const auto first = static_cast<uint32_t>(out->points.size());
    uint32_t lines = 0;
    for (size_t line = 0; line + 1 < v.size(); ++line) {
        const auto start = static_cast<uint32_t>(out->points.size()) - first;
        for (const float t : u) {
            out->points.push_back({t, v[line], 0.0F});
        }
        for (uint32_t k = 0; k + 1 < u.size(); ++k) {
            out->indices.push_back(start + k);
            out->indices.push_back(start + k + 1);
            ++lines;
        }
    }
    return lines;
}

} // namespace

std::vector<float> tess_edge_positions(float factor, TessSpacing spacing) {
    const float f = clamp_factor(factor, spacing);
    const uint32_t n = segments_of(f, spacing);
    // How far the factor is from the pattern with two segments fewer to this one: 1 when it is
    // this one's.
    float alpha = 1.0F;
    uint32_t lower = 0;
    if (spacing != TessSpacing::Integer && n > (spacing == TessSpacing::FractionalOdd ? 1U : 2U)) {
        lower = n - 2;
        alpha = (f - static_cast<float>(lower)) / 2.0F;
    }
    std::vector<float> t(n + 1);
    for (uint32_t i = 0; i <= n; ++i) {
        const uint32_t j = std::min(i, n - i);
        const float whole = static_cast<float>(j) / static_cast<float>(n);
        float place = whole;
        if (lower != 0 && alpha < 1.0F) {
            // The points the pattern gains start at the middle and move out.
            const bool kept =
                spacing == TessSpacing::FractionalOdd ? j <= (lower - 1) / 2 : j < lower / 2;
            const float before = kept ? static_cast<float>(j) / static_cast<float>(lower) : 0.5F;
            place = before + alpha * (whole - before);
        }
        t[i] = i <= n - i ? place : 1.0F - place;
    }
    t[0] = 0.0F;
    t[n] = 1.0F;
    return t;
}

uint32_t tessellate(TessDomain domain, TessSpacing spacing, bool clockwise,
                    const TessFactors& factors, TessPatch* out) {
    const int edges = domain == TessDomain::Triangle ? 3 : domain == TessDomain::Quad ? 4 : 2;
    const int inside = domain == TessDomain::Triangle ? 1 : domain == TessDomain::Quad ? 2 : 0;
    for (int k = 0; k < edges; ++k) {
        if (!(factors.edge[k] > 0.0F)) {
            return 0;
        }
    }
    for (int k = 0; k < inside; ++k) {
        if (!(factors.inside[k] > 0.0F)) {
            return 0;
        }
    }
    if (domain == TessDomain::Isoline) {
        return tessellate_isolines(spacing, factors, out);
    }
    Builder builder(clockwise, out);
    return domain == TessDomain::Triangle ? tessellate_triangle(spacing, factors, &builder)
                                          : tessellate_quad(spacing, factors, &builder);
}

} // namespace me::shader
