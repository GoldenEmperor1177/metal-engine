// The CPU tessellator that stream output from a domain shader uses: what points an edge gets,
// that the triangles of a patch cover its domain exactly once, and which way they turn.
#include <cmath>
#include <map>

#include "check.h"
#include "shader/tessellator.h"
#include "tests.h"

namespace {

using me::shader::TessDomain;
using me::shader::TessFactors;
using me::shader::TessPatch;
using me::shader::TessPoint;
using me::shader::TessSpacing;

// Twice the signed area of a triangle in the (u, v) plane, counterclockwise positive.
double area2(const TessPoint& a, const TessPoint& b, const TessPoint& c) {
    return (double(b.u) - a.u) * (double(c.v) - a.v) - (double(c.u) - a.u) * (double(b.v) - a.v);
}

// The area of the domain: 1/2 for the triangle, 1 for the quad.
double domain_area(TessDomain domain) {
    return domain == TessDomain::Triangle ? 0.5 : 1.0;
}

struct Result {
    TessPatch patch;
    uint32_t triangles = 0;
    double covered = 0.0; // the sum of the unsigned areas
    double signed_sum = 0.0;
    bool all_positive = true; // no triangle turns the other way
    bool all_negative = true;
    bool in_range = true;
};

Result run(TessDomain domain, TessSpacing spacing, bool clockwise, const TessFactors& f) {
    Result r;
    r.triangles = me::shader::tessellate(domain, spacing, clockwise, f, &r.patch);
    CHECK(r.patch.indices.size() == size_t{r.triangles} * 3);
    for (const TessPoint& p : r.patch.points) {
        // A point lies in the domain: barycentric coordinates add to 1, a quad's are in 0 to 1.
        const bool inside = p.u >= -1e-6F && p.v >= -1e-6F && p.u <= 1.000001F && p.v <= 1.000001F;
        if (domain == TessDomain::Triangle) {
            r.in_range =
                r.in_range && inside && p.w >= -1e-6F && std::fabs(p.u + p.v + p.w - 1.0F) < 1e-5F;
        } else {
            r.in_range = r.in_range && inside && p.w == 0.0F;
        }
    }
    for (uint32_t t = 0; t < r.triangles; ++t) {
        const uint32_t a = r.patch.indices[size_t{t} * 3];
        const uint32_t b = r.patch.indices[size_t{t} * 3 + 1];
        const uint32_t c = r.patch.indices[size_t{t} * 3 + 2];
        CHECK(a < r.patch.points.size() && b < r.patch.points.size() && c < r.patch.points.size());
        const double s = area2(r.patch.points[a], r.patch.points[b], r.patch.points[c]) / 2;
        r.covered += std::fabs(s);
        r.signed_sum += s;
        r.all_positive = r.all_positive && s > -1e-9;
        r.all_negative = r.all_negative && s < 1e-9;
    }
    return r;
}

TessFactors uniform(float edge, float inside) {
    TessFactors f;
    for (float& e : f.edge) {
        e = edge;
    }
    f.inside[0] = f.inside[1] = inside;
    return f;
}

void check_covers(TessDomain domain, TessSpacing spacing, const TessFactors& f) {
    // Clockwise turns negative in the (u, v) plane with v up.
    const Result r = run(domain, spacing, true, f);
    CHECK(r.triangles > 0);
    CHECK(r.in_range);
    // The triangles together are the whole domain, and none overlaps another or turns over.
    CHECK(std::fabs(r.covered - domain_area(domain)) < 1e-4);
    CHECK(std::fabs(r.signed_sum + domain_area(domain)) < 1e-4);
    CHECK(r.all_negative);
    // The other winding is the same triangles turned over.
    const Result other = run(domain, spacing, false, f);
    CHECK(other.triangles == r.triangles);
    CHECK(other.all_positive);
    CHECK(std::fabs(other.signed_sum - domain_area(domain)) < 1e-4);
}

} // namespace

void test_tessellator() {
    using me::shader::tess_edge_positions;

    // Whole factors cut an edge evenly: any for integer spacing, odd ones for odd spacing, even
    // ones for even spacing.
    {
        const auto integer = tess_edge_positions(4.0F, TessSpacing::Integer);
        CHECK(integer.size() == 5 && std::fabs(integer[1] - 0.25F) < 1e-6F && integer[4] == 1.0F);
        const auto odd = tess_edge_positions(5.0F, TessSpacing::FractionalOdd);
        CHECK(odd.size() == 6 && std::fabs(odd[1] - 0.2F) < 1e-6F);
        const auto even = tess_edge_positions(4.0F, TessSpacing::FractionalEven);
        CHECK(even.size() == 5 && std::fabs(even[1] - 0.25F) < 1e-6F);
    }
    // Integer spacing rounds up.
    CHECK(tess_edge_positions(2.1F, TessSpacing::Integer).size() == 4);
    CHECK(tess_edge_positions(0.2F, TessSpacing::Integer).size() == 2);
    CHECK(tess_edge_positions(1000.0F, TessSpacing::Integer).size() == 65);
    // Odd spacing has an odd number of segments, even an even number, never fewer than 1 or 2.
    CHECK(tess_edge_positions(1.0F, TessSpacing::FractionalOdd).size() == 2);
    CHECK(tess_edge_positions(1.5F, TessSpacing::FractionalOdd).size() == 4);
    CHECK(tess_edge_positions(3.0F, TessSpacing::FractionalOdd).size() == 4);
    CHECK(tess_edge_positions(0.5F, TessSpacing::FractionalEven).size() == 3);
    CHECK(tess_edge_positions(2.5F, TessSpacing::FractionalEven).size() == 5);
    CHECK(tess_edge_positions(100.0F, TessSpacing::FractionalEven).size() == 65);
    // The points of an edge are in order, mirror each other, and the new ones of a fractional
    // factor start in the middle.
    for (const TessSpacing s : {TessSpacing::FractionalOdd, TessSpacing::FractionalEven}) {
        for (int step = 0; step < 28; ++step) {
            const float f = 2.0F + 0.37F * static_cast<float>(step);
            const auto t = tess_edge_positions(f, s);
            CHECK(t.front() == 0.0F && t.back() == 1.0F);
            for (size_t i = 1; i < t.size(); ++i) {
                CHECK(t[i] >= t[i - 1]);
            }
            for (size_t i = 0; i < t.size(); ++i) {
                CHECK(std::fabs(t[i] + t[t.size() - 1 - i] - 1.0F) < 1e-5F);
            }
        }
    }
    {
        // A hair above 3 with odd spacing is the five-segment edge with its two new points at
        // the middle, and at 5 they are in their places.
        const auto near = tess_edge_positions(3.001F, TessSpacing::FractionalOdd);
        CHECK(near.size() == 6 && std::fabs(near[2] - 0.5F) < 1e-3F &&
              std::fabs(near[3] - 0.5F) < 1e-3F);
        const auto done = tess_edge_positions(5.0F, TessSpacing::FractionalOdd);
        CHECK(std::fabs(done[2] - 0.4F) < 1e-6F && std::fabs(done[3] - 0.6F) < 1e-6F);
        const auto even = tess_edge_positions(2.001F, TessSpacing::FractionalEven);
        CHECK(even.size() == 5 && std::fabs(even[1] - 0.5F) < 1e-3F);
    }

    // Whole patches, in every partitioning, with equal and with different factors.
    for (const TessSpacing spacing :
         {TessSpacing::Integer, TessSpacing::FractionalOdd, TessSpacing::FractionalEven}) {
        for (const TessDomain domain : {TessDomain::Triangle, TessDomain::Quad}) {
            for (const float edge : {1.0F, 2.0F, 3.0F, 4.0F, 5.0F, 7.5F, 16.0F, 33.0F, 64.0F}) {
                for (const float inside : {1.0F, 2.0F, 3.0F, 4.0F, 6.5F, 9.0F, 20.0F, 64.0F}) {
                    check_covers(domain, spacing, uniform(edge, inside));
                }
            }
            TessFactors f;
            f.edge[0] = 2.0F;
            f.edge[1] = 9.0F;
            f.edge[2] = 5.0F;
            f.edge[3] = 3.0F;
            f.inside[0] = 7.0F;
            f.inside[1] = 3.0F;
            check_covers(domain, spacing, f);
            f.inside[0] = 1.0F;
            f.inside[1] = 12.0F;
            check_covers(domain, spacing, f);
            f.inside[0] = 12.0F;
            f.inside[1] = 2.0F;
            check_covers(domain, spacing, f);
        }
    }

    // Counts that are known: a factor of one is one triangle (two for a quad); an integer factor
    // of two is a centre point and a ring of six; of three is a ring of nine with a triangle
    // inside.
    CHECK(run(TessDomain::Triangle, TessSpacing::Integer, true, uniform(1, 1)).triangles == 1);
    CHECK(run(TessDomain::Quad, TessSpacing::Integer, true, uniform(1, 1)).triangles == 2);
    CHECK(run(TessDomain::Triangle, TessSpacing::Integer, true, uniform(2, 2)).triangles == 6);
    CHECK(run(TessDomain::Triangle, TessSpacing::Integer, true, uniform(3, 3)).triangles == 13);
    CHECK(run(TessDomain::Quad, TessSpacing::Integer, true, uniform(4, 4)).triangles == 32);
    CHECK(run(TessDomain::Quad, TessSpacing::Integer, true, uniform(2, 2)).triangles == 8);

    // A patch with a factor that is zero, negative or not a number is culled, in either kind.
    for (const float bad : {0.0F, -1.0F, std::nanf("")}) {
        for (int k = 0; k < 6; ++k) {
            TessFactors f = uniform(4, 4);
            if (k < 4) {
                f.edge[k] = bad;
            } else {
                f.inside[k - 4] = bad;
            }
            TessPatch patch;
            const bool triangle_only = k == 3 || k == 5; // a factor a triangle does not have
            CHECK(me::shader::tessellate(TessDomain::Quad, TessSpacing::Integer, true, f, &patch) ==
                  0);
            patch = {};
            const uint32_t made =
                me::shader::tessellate(TessDomain::Triangle, TessSpacing::Integer, true, f, &patch);
            CHECK(triangle_only ? made > 0 : made == 0);
        }
    }

    // Isolines: edge[0] lines at v of 0 up to 1 (not 1), each of edge[1] segments along u.
    {
        TessFactors f;
        f.edge[0] = 3.0F;
        f.edge[1] = 4.0F;
        TessPatch lines;
        CHECK(me::shader::tessellate(TessDomain::Isoline, TessSpacing::Integer, true, f, &lines) ==
              12);
        CHECK(lines.points.size() == 15 && lines.indices.size() == 24);
        for (const TessPoint& p : lines.points) {
            CHECK(p.u >= 0.0F && p.u <= 1.0F && p.v >= 0.0F && p.v < 0.99F && p.w == 0.0F);
        }
        for (size_t i = 0; i < lines.indices.size(); i += 2) {
            const TessPoint& a = lines.points[lines.indices[i]];
            const TessPoint& b = lines.points[lines.indices[i + 1]];
            CHECK(a.v == b.v && std::fabs(b.u - a.u - 0.25F) < 1e-6F);
        }
        f.edge[1] = 0.0F;
        TessPatch none;
        CHECK(me::shader::tessellate(TessDomain::Isoline, TessSpacing::Integer, true, f, &none) ==
              0);
    }

    // Indices are relative to the points a patch added, so patches can be joined.
    {
        TessPatch both;
        const uint32_t first = me::shader::tessellate(TessDomain::Triangle, TessSpacing::Integer,
                                                      true, uniform(2, 2), &both);
        const size_t points_before = both.points.size();
        const uint32_t second = me::shader::tessellate(TessDomain::Quad, TessSpacing::Integer, true,
                                                       uniform(2, 2), &both);
        CHECK(first == 6 && second == 8);
        CHECK(both.indices.size() == size_t{first + second} * 3);
        for (size_t i = size_t{first} * 3; i < both.indices.size(); ++i) {
            CHECK(both.indices[i] < both.points.size() - points_before);
        }
    }
}
