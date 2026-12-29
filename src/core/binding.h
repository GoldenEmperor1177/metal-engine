#pragma once

#include <cstdint>

namespace me {

// How D3D12 registers map onto Metal argument slots. Metal has 31 buffer slots per stage. Vertex
// buffers use slots 0 to 15 and constant buffer register bN uses kConstantBufferBase + N, in every
// stage. The structured and raw buffers a shader reads through tN take the six slots from
// kBufferViewBase, in register order, so that any six registers fit. The command stream names them
// kBufferViewSlot + N; the backend moves each to the shader's slot when it draws or dispatches.
inline constexpr uint32_t kConstantBufferBase = 16;
inline constexpr uint32_t kMaxConstantBuffers = 9;
inline constexpr uint32_t kBufferViewBase = 25;
inline constexpr uint32_t kMaxBufferViews = 6; // in one shader
inline constexpr uint32_t kBufferViewRegisters = 64;
inline constexpr uint32_t kBufferViewSlot = 64;

// Texture register tN is Metal texture slot N, and sampler register sN is sampler slot N.
// Compute shaders have no vertex buffers, so an unordered access view of register uN uses buffer
// slot N, and constant buffers keep their slots above it.
inline constexpr uint32_t kMaxUnorderedAccessViews = 16;
// Metal has 128 texture slots per stage on Apple silicon and 96 on some other GPUs, which is as few
// as it gets. A compute shader's top eight below 96 are for unordered access views, so its shader
// resource textures end at kUavTextureBase.
inline constexpr uint32_t kMaxTextures = 128;
inline constexpr uint32_t kMaxSamplers = 16; // Metal has 16 sampler slots per stage
// The hidden counter of unordered access register uN uses buffer slot kUavCounterTop - N. All 31
// buffer slots are taken, so a shader that also has a buffer view in that slot is refused.
inline constexpr uint32_t kUavCounterTop = kMaxUnorderedAccessViews - 1;
// A texture unordered access view of register uN is Metal texture slot kUavTextureBase + N, above
// the slots of the shader resource textures. Only compute shaders use them so far.
inline constexpr uint32_t kUavTextureBase = 88;
inline constexpr uint32_t kMaxUavTextures = 8;

// A tessellated draw runs its vertex shader and its hull shader as compute kernels and its domain
// shader as the post-tessellation vertex function. They hand data on in buffers at these slots,
// which are the ones the buffer views would take, so those stages have no buffer views.
inline constexpr uint32_t kTessParamsBuffer = 30; // vertex count, instance count, ...
inline constexpr uint32_t kTessOutputBuffer = 29; // what the vertex or hull shader writes per point
inline constexpr uint32_t kTessPatchBuffer = 28;  // what the hull shader writes per patch
inline constexpr uint32_t kTessFactorBuffer = 27; // the tessellation factors of every patch
inline constexpr uint32_t kTessInputBuffer = 26;  // what the hull shader reads: the vertex output
inline constexpr uint32_t kTessIndexBuffer = 25;  // the indices of an indexed draw

// A pipeline with view instancing draws once for each view, and the shader reads which view it is
// from four bytes at this slot of the vertex and pixel stages: the view number in the low 16 bits
// and the render target array index of the view in the high 16.
inline constexpr uint32_t kViewInstanceBuffer = 30;
// With a geometry shader the scratch buffer has slot 30, so the vertex shader that captures and the
// geometry shader read the same four bytes from this one.
inline constexpr uint32_t kGeometryViewInstanceBuffer = 29;
// The arguments of a DispatchRays call: the shader tables and the size of the launch.
inline constexpr uint32_t kRayTracingBuffer = 30;

// What the ray tracing kernel reads there. Addresses are the ones the GPU uses, not the
// application's virtual ones.
struct RayTracingArguments {
    uint64_t raygen_record;
    uint64_t miss_table;
    uint64_t hit_table;
    uint64_t callable_table;
    uint32_t miss_stride;
    uint32_t hit_stride;
    uint32_t callable_stride;
    uint32_t address_count; // entries in address_table
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint32_t reserved1;
    uint64_t scene_table; // one 32-bit hit group offset for each instance of the scene
    // For the addresses in shader records: for each buffer of the program, the address the program
    // knows it by, its size and the address the GPU reads it at, in order of the first.
    uint64_t address_table;
    // For the descriptor tables of local root signatures: the low 32 bits of the address of the
    // start of the heaps set (a handle in a record is such an address), and the bytes of a slot.
    uint32_t resource_heap_low;
    uint32_t sampler_heap_low;
    uint32_t descriptor_size;
    uint32_t reserved2;
};
static_assert(sizeof(RayTracingArguments) == 96, "the kernel reads this layout");

} // namespace me
