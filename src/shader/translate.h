#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "shader/geometry.h"
#include "shader/logicop.h"

namespace me::shader {

// VertexCapture is a vertex shader that writes its outputs to the geometry scratch buffer, and
// Geometry a geometry shader turned into a compute kernel; see geometry.h.
// TessVertex, Hull and Domain are the stages of a tessellated draw; see tessellation.h.
// DomainCapture is a domain shader run as a compute kernel that writes its outputs for every point
// a CPU tessellator made, for stream output; see geometry.h.
enum class Stage {
    Vertex,
    Pixel,
    Compute,
    VertexCapture,
    Geometry,
    Mesh,
    Amplification,
    TessVertex,
    Hull,
    Domain,
    DomainCapture
};

// Where a vertex shader input, named by its HLSL semantic, goes in the Metal vertex descriptor.
// Metal's binding slots have no register spaces. A root signature gives what it declares outside
// space 0 a register of space 0 that nothing else uses; the converter renames the shader's
// bindings the same way. kind is 'b', 't', 'u' or 's'.
struct RegisterMove {
    char kind;
    uint32_t space, first, count; // the registers as declared
    uint32_t to;                  // the space 0 register the first one becomes
};

struct VertexInput {
    std::string semantic;
    uint32_t semantic_index;
    uint32_t location;
};

enum class FilterMode : uint8_t { Point, Linear };
enum class AddressMode : uint8_t { Repeat, MirroredRepeat, ClampToEdge, ClampToBorder, MirrorOnce };
enum class BorderColor : uint8_t { TransparentBlack, OpaqueBlack, OpaqueWhite };

// A sampler declared in the root signature, compiled into the shader as a constant sampler.
struct StaticSampler {
    uint32_t register_index;
    uint32_t register_space;
    FilterMode min_filter;
    FilterMode mag_filter;
    FilterMode mip_filter;
    AddressMode address_u;
    AddressMode address_v;
    AddressMode address_w;
    bool anisotropic;
    uint32_t max_anisotropy;
    bool compare;
    uint32_t compare_function; // D3D12_COMPARISON_FUNC value, 1 (never) to 8 (always)
    float min_lod;
    float max_lod;
    BorderColor border;
};

// A shader that indexes the descriptor heaps (shader model 6.6, ResourceDescriptorHeap[i]) finds
// each class of descriptor in an array of its own, one 8-byte entry per heap slot: a texture's or a
// sampler's GPU id, or a buffer's GPU address. The runtime fills the arrays from the heap and binds
// each to the Metal buffer slot named here.
enum class HeapKind : uint32_t {
    Texture,         // texture ids; `dimension` says which kind of texture the shader reads
    Buffer,          // addresses of structured and raw buffers the shader reads
    WritableBuffer,  // addresses of the ones it writes
    Sampler,         // sampler ids
    WritableTexture, // texture ids of the textures and typed buffers it writes
    Constant         // addresses of constant buffers
};
struct HeapArray {
    HeapKind kind;
    // Textures: 0 two-dimensional, 1 array, 2 cube, 3 cube array, 4 multisampled, 5 typed buffer.
    uint32_t dimension;
    uint32_t slot; // the Metal buffer slot
};

// One value passed between the stages of a tessellated draw, in the record the producing stage
// writes: kind 0 float, 1 unsigned, 2 signed; offset in bytes from the start of the record.
struct TessAttribute {
    uint32_t location;
    uint32_t kind;
    uint32_t components;
    uint32_t offset;
};

// What a tessellated draw needs to know of the stages' interfaces and settings.
struct TessInfo {
    // 1 triangles, 2 quads, 3 isolines; 0 when the shader does not say.
    uint32_t domain = 0;
    uint32_t spacing = 0; // 1 integer, 2 fractional odd, 3 fractional even
    uint32_t order = 0;   // 1 clockwise triangles, 2 counterclockwise
    uint32_t output_vertices = 0;
    bool point_mode = false;    // the tessellator makes points rather than triangles
    bool reads_factors = false; // a domain shader that reads the tessellation factors
    // Per control point: what a vertex shader writes, what a hull shader reads and writes, and what
    // a domain shader reads. And what a hull shader writes per patch, and a domain shader reads.
    std::vector<TessAttribute> points;
    uint32_t point_bytes = 0;
    std::vector<TessAttribute> inputs; // of a hull shader
    uint32_t input_bytes = 0;
    std::vector<TessAttribute> patch;
    uint32_t patch_bytes = 0;
};

struct Translation {
    std::string msl;
    std::vector<HeapArray> heap_arrays;
    std::string entry;
    // Registers of the resources the shader reads. Register bN is Metal buffer slot
    // kConstantBufferBase + N, tN is texture slot N and sN is sampler slot N.
    std::vector<uint32_t> constant_buffers;
    std::vector<uint32_t> constant_buffer_bytes; // what each of them declares, in the same order
    std::vector<uint32_t> textures;
    std::vector<uint32_t> samplers;
    // Registers of the structured and raw buffers read through tN, ascending. The one at index i
    // is in Metal buffer slot kBufferViewBase + i.
    std::vector<uint32_t> buffer_views;
    std::vector<uint32_t> unordered_access_views; // buffers, compute shaders only
    std::vector<uint32_t> uav_textures;           // two-dimensional textures, compute shaders only
    std::vector<uint32_t> uav_counters;           // registers whose counter the shader uses
    uint32_t uav_loads = 0;                       // bit N: the shader loads from texture uN
    uint32_t threads[3] = {0, 0, 0};              // thread group size of a compute shader
    CaptureInfo capture;                          // of a VertexCapture or DomainCapture shader
    GeometryInfo geometry;                        // of a Geometry shader
    TessInfo tess;                                // of a TessVertex, Hull or Domain shader
    // Of a ray tracing kernel: it reads addresses from shader records, so a launch has to give it
    // the table that turns the program's addresses into the GPU's.
    bool ray_addresses = false;
};

// Converts a DXIL shader to Metal Shading Language. Returns false and fills error on failure.
// Bit N of packed_uavs says the texture or typed buffer at uN holds R11G11B10 floats, which Metal
// cannot load and store through one binding: the shader then expects an R32_UINT view of it and
// packs and unpacks the texels itself. A pixel shader writes only the samples in sample_mask. A
// Geometry shader reads vertices of geometry_input_words words, which its VertexCapture shader
// reported. For a TessVertex shader the same argument says how the draw is indexed: 0 not, 1 with
// 16-bit indices, 2 with 32-bit ones. A pixel shader applies a logic operation to the targets in
// logic_ops, which it reads back as it writes them (see logicop.h).
bool dxil_to_msl(const void* dxil, size_t size, Stage stage,
                 const std::vector<VertexInput>& vertex_inputs,
                 const std::vector<StaticSampler>& static_samplers, Translation* out,
                 std::string* error, uint32_t packed_uavs = 0, uint32_t sample_mask = 0xffffffff,
                 uint32_t geometry_input_words = 0, const std::vector<RegisterMove>& moves = {},
                 uint32_t view_instances = 0, bool dual_source = false,
                 const std::vector<LogicOpTarget>& logic_ops = {});

// How the translation cache has done: lookups served, lookups that had to convert, entries held
// and the bytes they use. The cache is shared by every device in the process.
struct CacheStats {
    uint64_t hits;
    uint64_t misses;
    size_t entries;
    size_t bytes;
};
CacheStats translation_cache_stats();
void clear_translation_cache();

} // namespace me::shader
