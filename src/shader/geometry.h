#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace me::shader {

// Metal has no geometry stage, so a draw with a geometry shader runs as three steps that share one
// scratch buffer. The vertex shader runs with rasterization off and writes what it outputs for
// every vertex ("capture"). The geometry shader runs as a compute kernel with one thread per input
// primitive, reads the captured vertices of its primitive, and writes the vertices and indices of
// what it emits. A passthrough vertex shader then draws those indices.
//
// The scratch buffer is an array of 32-bit words in this layout, bound at Metal buffer slot
// kGeometryBuffer for all three steps:
//   words 0 to kGeometryHeaderWords - 1: the header, written by the host (see GeometryHeader);
//   from kGeometryHeaderWords: the captured vertices, vertex_count * instances records of
//     CaptureInfo::record_words words each;
//   at out_vertex_base: record 0, which is never drawn, then the vertices the kernel emits, each a
//     record of GeometryInfo::record_words words;
//   at out_index_base: the indices of the primitives the kernel emits, and a few spare words that
//     take the writes of what the kernel drops.
// A record holds the position in words 0 to 3 and the varying at location L in words 4 + 4 * L to
// 7 + 4 * L, every component a 32-bit word of its own.
inline constexpr uint32_t kGeometrySet = 7;     // descriptor set the rewritten shaders declare
inline constexpr uint32_t kGeometryBuffer = 30; // Metal buffer slot of the scratch buffer: the
                                                // last of the 31 a stage has, so only a sixth
                                                // buffer view could want it
inline constexpr uint32_t kGeometryHeaderWords = 16;
inline constexpr uint32_t kGeometrySpareWords = 4;

enum GeometryHeader : uint32_t {
    kHeaderVertexCount = 0,   // vertices the draw has per instance
    kHeaderPrimitives = 1,    // input primitives per instance
    kHeaderStrip = 2,         // 0 for a list, 1 for a strip, 2 for a triangle strip with adjacency
    kHeaderOutVertexBase = 4, // word where the emitted vertices start
    kHeaderOutIndexBase = 5,  // word where the emitted indices start
    kHeaderInstances = 6,     // instances the draw has
    kHeaderIndexBase = 7,     // word where a copy of the draw's indices starts, 0 when not indexed
    kHeaderIndexWide = 8,     // 1 when those indices are 32-bit, 0 when 16-bit
    // Streams 1 to 3 of a geometry shader (point lists): the word where the vertices of stream
    // 1 + n start, and the word where its counts start. See GeometryInfo::streams.
    kHeaderStreamVertices = 9, // to 11
    kHeaderStreamCounts = 12,  // to 14
};

// One interpolated value between the stages.
struct Varying {
    uint32_t location;
    uint32_t components; // 1 to 4
    uint32_t kind;       // 0 float, 1 unsigned integer, 2 signed integer
};

struct CaptureInfo {
    uint32_t record_words = 4;
    bool position = false;
    std::vector<Varying> varyings;
};

// A stream of a geometry shader other than stream 0, which is the one that is drawn. D3D12
// allows several streams only as point lists. Each emits records of `record_words` words, with
// the layout of the capture record, into a region of the scratch buffer at the word the header
// names: (primitives * max_vertices + 1) records, the last one taking what does not fit. A region
// of one word for each input primitive holds how many vertices that primitive emitted.
struct StreamInfo {
    uint32_t record_words = 0;   // 0 when the shader does not use the stream
    uint32_t first_location = 0; // the converter's location of the stream's first register
    bool position = false;
    std::vector<Varying> varyings;
};

struct GeometryInfo {
    uint32_t input_vertices = 0; // per primitive: 1, 2 or 3
    uint32_t output_kind = 0;    // 0 points, 1 line strips, 2 triangle strips
    uint32_t max_vertices = 0;   // per input primitive
    uint32_t max_primitives = 0; // what the vertices of one input primitive can make
    uint32_t invocations = 1;    // [instance(n)]: threads for every input primitive
    uint32_t record_words = 4;   // of an emitted vertex
    int32_t layer_word = -1;     // where the record has SV_RenderTargetArrayIndex, or -1
    int32_t viewport_word = -1;  // and SV_ViewportArrayIndex
    bool position = false;
    std::vector<Varying> varyings; // what the kernel writes
    StreamInfo streams[3];         // streams 1 to 3
};

// Turns a vertex shader into one that writes its outputs to the scratch buffer instead of
// returning them. SPIR-V in, SPIR-V out.
bool capture_vertex_outputs(const uint32_t* words, size_t count, std::vector<uint32_t>* out,
                            CaptureInfo* info, std::string* error);

// Turns a geometry shader into a compute kernel. input_record_words is the record size the
// vertex shader's capture used.
bool geometry_to_compute(const uint32_t* words, size_t count, uint32_t input_record_words,
                         std::vector<uint32_t>* out, GeometryInfo* info, std::string* error);

// Stream output from a domain shader. Metal runs its own tessellator to draw and hands out
// neither the points nor the triangles it makes, so the draw tessellates on the CPU (see
// tessellator.h) and runs the domain shader as a compute kernel with a thread for every point.
// The scratch buffer then has the layout of a captured vertex shader's: the header, and from
// word kGeometryHeaderWords one record of CaptureInfo::record_words words for every point, so the
// stream output kernels below read it as they do a vertex shader's, with the triangles the
// tessellator made as the indices of an indexed draw. What the kernel needs besides is in
// header words that a vertex shader's capture leaves free:
enum DomainHeader : uint32_t {
    kHeaderDomainPoints = 1,        // word where the points start: patch, u, v, w for each
    kHeaderDomainTable = 2,         // word where the table of offsets starts
    kHeaderDomainPointWords = 3,    // words in a control point record the hull shader wrote
    kHeaderDomainPatchWords = 9,    // words in a patch record (4 is where a passthrough reads)
    kHeaderDomainControlPoints = 5, // control points the hull shader makes for a patch
    kHeaderDomainFactors = 6,       // word where the factors start: 4 outer then 2 inner per patch
};
// The table has a word for every location of the control point values, then one for every
// location of the patch values: where the hull shader wrote that value, in words from the start
// of its record.
inline constexpr uint32_t kDomainTableLocations = 32;
inline constexpr uint32_t kDomainTableWords = 2 * kDomainTableLocations;
// The descriptor sets of the two buffers the hull shader wrote, bound at kTessOutputBuffer and
// kTessPatchBuffer; the scratch buffer is at kGeometrySet as before.
inline constexpr uint32_t kDomainPointsSet = 8;
inline constexpr uint32_t kDomainPatchSet = 9;

// Turns a domain shader into a compute kernel that writes its outputs for every point. SPIR-V in,
// SPIR-V out. Refuses a shader that reads a built-in value of the control points.
bool domain_capture(const uint32_t* words, size_t count, std::vector<uint32_t>* out,
                    CaptureInfo* info, std::string* error);

// The Metal source of the vertex shader that draws what the kernel emitted: it reads the vertex
// the index names from the scratch buffer. Every varying is a user attribute named after its
// location, as the converted pixel shader reads it.
std::string passthrough_vertex_source(const GeometryInfo& info);

// The same for a stream 1 to 3 that is rasterized: a vertex shader that draws the points of that
// stream, one for each slot the kernel could have written, and puts the ones it did not write
// outside the clip volume.
std::string raster_stream_vertex_source(const GeometryInfo& info, uint32_t stream);

// Stream output with no geometry shader: the same three steps with a kernel of our own for the
// second. One thread takes an input primitive, finds the vertices the vertex shader captured for
// it, and writes the words each entry asks for to the buffers of the stream output slots. A second
// kernel, of one thread, then adds the bytes written to each buffer's filled size.
inline constexpr uint32_t kStreamOutputTargetBuffer = 0;  // four buffers, slots 0 to 3
inline constexpr uint32_t kStreamOutputFilledBuffer = 4;  // four, slots 4 to 7: 64-bit counts
inline constexpr uint32_t kStreamOutputParamsBuffer = 8;  // StreamOutputParams, as bytes
inline constexpr uint32_t kStreamOutputEntriesBuffer = 9; // StreamOutputEntry records, as bytes
inline constexpr uint32_t kStreamOutputStatsBuffer = 10;  // two 64-bit counts, when has_stats
// A kernel for a stream other than 0: one thread goes through the input primitives in order and
// writes the points each emitted. params.vertices is 1, params.total the input primitives,
// capture_words the record size of the stream, and params.pad the stream's number from 1.

struct StreamOutputParams {
    uint32_t vertices;     // per input primitive
    uint32_t strip;        // 1 when the primitives are a strip
    uint32_t per_instance; // input primitives per instance
    uint32_t total;        // input primitives in all
    uint32_t entry_count;
    uint32_t capture_words; // per captured vertex record
    uint32_t strides[4];
    uint32_t sizes[4];      // bytes of each buffer, clamped to 32 bits
    uint32_t has_filled[4]; // 1 when the slot has a filled size to read and update
    uint32_t has_stats;     // 1 when a statistics query is counting
    uint32_t pad;
};
static_assert(sizeof(StreamOutputParams) == 80, "the kernel declares the same layout");

std::string stream_output_source();

// Conservative rasterization of triangles, which Metal does not have: a compute kernel that takes
// the triangles a vertex shader captured and writes each larger by half a pixel's diagonal, as a
// geometry shader would, for the passthrough vertex shader to draw. Every value of the new corners
// is the same combination of the old ones, in clip space, so the interpolation stays perspective
// correct; integer values come from the first vertex. The kernel reads the half pixel size in
// normalized device units (1 / width, 1 / height) at buffer kConservativeParamsBuffer.
inline constexpr uint32_t kConservativeParamsBuffer = 29;
std::string conservative_kernel_source(const CaptureInfo& capture);
inline constexpr const char* kStreamOutputEntry = "so_main";
inline constexpr const char* kStreamOutputFinishEntry = "so_finish";
// For what a geometry shader emitted: one thread walks the primitives in order.
inline constexpr const char* kStreamOutputGeometryEntry = "so_gs";
inline constexpr const char* kStreamOutputPointsEntry = "so_points";

} // namespace me::shader
