#pragma once

// What the front ends (DXIL and DXBC) tell the SPIR-V to Metal step about a shader: the resources
// it uses, under the descriptor set numbers both front ends agree on.
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "shader/raytracing.h"
#include "shader/translate.h"

namespace me::shader::internal {

// Descriptor sets of the heap arrays: textures by dimension from kHeapTextureSet, then one each.
// The converter makes argument buffers of sets below 16 only, so the wrapped arrays, those that
// are read, come first.
constexpr uint32_t kHeapConstantSet = 8;
constexpr uint32_t kHeapTextureSet = 9; // to 14, given to the dimensions a shader reads in turn
constexpr uint32_t kHeapBufferSet = 15;
constexpr uint32_t kHeapWritableBufferSet = 16;
constexpr uint32_t kHeapSamplerSet = 17;
constexpr uint32_t kHeapWritableTextureSet = 18; // two-dimensional
constexpr uint32_t kHeapWritableTexelSet = 19;   // typed buffers
constexpr uint32_t kHeapUnboundedConstantSet = 20;
constexpr uint32_t kHeapWritableArraySet = 21; // two-dimensional arrays
constexpr uint32_t kHeapTypedBuffer = 5;       // the dimension code of a typed buffer
constexpr uint32_t kViewInstanceSet = 22;      // the view number and layer of a draw
constexpr uint32_t kRayTracingSet = 23;        // the arguments of a ray tracing dispatch

// Each resource class has its own descriptor set, so a texture and a constant buffer that share a
// register number do not collide: constant buffers are set 0, textures set 1 and samplers set 2.
constexpr uint32_t kTextureSet = 1;
constexpr uint32_t kSamplerSet = 2;
constexpr uint32_t kUavSet = 3;
constexpr uint32_t kBufferViewSet = 4;
constexpr uint32_t kUavTextureSet = 5;
constexpr uint32_t kUavCounterSet = 6;

struct ResourceUse {
    std::set<uint32_t> heap_textures;               // dimensions
    std::map<uint32_t, uint32_t> heap_texture_sets; // the set each of them has
    bool heap_constants = false;
    bool heap_buffers = false;
    bool heap_writable_buffers = false;
    bool heap_samplers = false;
    std::set<uint32_t> heap_writable_textures; // dimensions
    bool unbounded_constant_buffers = false;
    bool ray_tracing = false;     // reads an acceleration structure
    bool view_instancing = false; // the view number and layer offset come from a buffer
    bool dual_source = false;     // a pixel shader whose target 1 is the second blend source
    std::vector<LogicOpTarget> logic_ops; // the targets a pixel shader combines with a logic op
    bool ray_tracing_arguments = false;   // the kernel of a DispatchRays call: see raytracing.h
    // The ranges of the descriptor tables of a ray tracing shader's local root signature: what it
    // reads there it reads through the descriptor heaps.
    std::vector<RtTableRange> local_tables;
    std::set<uint32_t> constant_buffers;
    std::set<uint32_t> textures;
    std::map<uint32_t, uint32_t> texture_arrays; // first register of an array of textures, length
    std::map<uint32_t, uint32_t> constant_buffer_arrays; // first register of an array, length
    std::map<uint32_t, uint32_t> sampler_arrays;         // likewise
    std::map<uint32_t, uint32_t> buffer_view_arrays;     // likewise, of buffers read by tN
    std::map<uint32_t, uint32_t> uav_arrays;             // likewise, of buffers written by uN
    std::set<uint32_t> buffer_views;
    std::set<uint32_t> samplers;
    std::set<uint32_t> unordered_access_views;
    std::set<uint32_t> uav_textures;
    std::set<uint32_t> uav_counters;
    // What the shader uses and this version cannot bind, for the error message.
    std::set<std::string> refused;
    const std::vector<RegisterMove>* moves = nullptr;
};

// The second half of a conversion: SPIR-V to Metal Shading Language, with the resource slots of the
// Metal side. The shader's SPIR-V, what it uses, and the pipeline's inputs go in; the translation
// comes out. Returns false with an error message when the shader cannot be bound.
bool finish_msl(const uint32_t* spirv_words, size_t spirv_count, ResourceUse& use, Stage stage,
                const std::vector<StaticSampler>& static_samplers, Translation* out,
                std::string* error, uint32_t packed_uavs, uint32_t sample_mask,
                uint32_t geometry_input_words);

// Runs a conversion on a large stack and turns an exception, such as the allocation a damaged
// shader asks for that cannot be made, into a failure with a message.
bool run_guarded(const std::function<void()>& job, std::string* error);

// One entry point of a DXIL library (a ray tracing shader) converted to SPIR-V, with the resources
// it uses added to `use`.
bool library_entry_to_spirv(const void* dxil, size_t size, const std::string& entry,
                            const std::vector<RtLocalParameter>& record, ResourceUse& use,
                            std::vector<uint32_t>* spirv_out, std::string* error);

// Shader model 5 shaders: whether the bytes are a DXBC container with such a program, and the
// conversion of one up to the same point the DXIL front end reaches.
bool looks_like_dxbc(const void* data, size_t size);
bool convert_dxbc(const void* data, size_t size, Stage stage,
                  const std::vector<VertexInput>& vertex_inputs,
                  const std::vector<StaticSampler>& static_samplers, Translation* out,
                  std::string* error, uint32_t packed_uavs, uint32_t sample_mask,
                  uint32_t geometry_input_words, const std::vector<RegisterMove>& moves,
                  bool dual_source = false, const std::vector<LogicOpTarget>& logic_ops = {});

} // namespace me::shader::internal
