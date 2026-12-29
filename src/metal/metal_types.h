#pragma once

#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <vector>

#include "core/backend.h"

namespace me::metal {

// Metal reads its validation setting when it is first used, so the program has to ask for
// validation before that. Anything here that uses Metal notes it.
void note_metal_used();
bool metal_used();

class MetalTexture final : public backend::GpuTexture {
public:
    explicit MetalTexture(id<MTLTexture> texture) : texture(texture) {}
    MetalTexture(id<MTLTexture> texture, id<MTLHeap> heap, const backend::SparseLayout& layout)
        : texture(texture), sparse_heap(heap), layout(layout), is_sparse(true) {}
    const backend::SparseLayout* sparse() const override {
        return is_sparse ? &layout : nullptr;
    }
    void set_label(const std::string& label) override {
        @autoreleasepool {
            texture.label = [NSString stringWithUTF8String:label.c_str()];
        }
    }
    id<MTLTexture> texture;
    id<MTLHeap> sparse_heap = nil; // what a sparse texture's mapped tiles live in
    backend::SparseLayout layout{};
    bool is_sparse = false;
};

class MetalBuffer final : public backend::GpuBuffer {
public:
    explicit MetalBuffer(id<MTLBuffer> buffer) : buffer(buffer) {}

    void* data() override {
        return buffer.contents;
    }
    uint64_t size() const override {
        return buffer.length;
    }
    void set_label(const std::string& label) override {
        @autoreleasepool {
            buffer.label = [NSString stringWithUTF8String:label.c_str()];
        }
    }

    id<MTLBuffer> buffer;
};

// Metal heaps have one storage mode, so a D3D12 heap holds up to two: a CPU-visible one for buffers
// and a private one for textures, each made when first needed. Hazards are tracked, which Metal
// does not do for heaps unless asked.
class MetalHeap final : public backend::GpuHeap {
public:
    explicit MetalHeap(uint64_t bytes) : bytes(bytes) {}
    uint64_t size() const override {
        return bytes;
    }

    uint64_t bytes;
    std::mutex mutex;
    id<MTLHeap> buffers = nil;
    id<MTLHeap> textures = nil;
};

class MetalSampler final : public backend::GpuSampler {
public:
    explicit MetalSampler(id<MTLSamplerState> sampler) : sampler(sampler) {}
    id<MTLSamplerState> sampler;
};

// A view of a texture as a shader is to read it: the format, mips, layers, kind and component
// mapping of a shader resource view. The texture itself when the view is all of it, as it is.
// A typed buffer as a texture that shares the buffer's memory. Returns nil, with a log line, when
// Metal cannot make it.
id<MTLTexture> make_typed_buffer_view(id<MTLBuffer> buffer, uint32_t format, uint64_t offset,
                                      uint64_t size);
id<MTLTexture> make_texture_view(id<MTLTexture> texture, uint32_t format, uint32_t first_mip,
                                 uint32_t mip_count, uint32_t first_layer, uint32_t layer_count,
                                 uint32_t dimension, uint32_t swizzle);

// The arrays of descriptors that shaders indexing a descriptor heap read, made from the heap's
// slots: one 8-byte entry per slot, each array built the first time a shader asks for it.
class MetalDescriptorSnapshot final : public backend::GpuDescriptorSnapshot {
public:
    struct Array {
        id<MTLBuffer> buffer = nil;
        // Everything the entries refer to, which the GPU has to be told to keep resident.
        std::vector<id<MTLResource>> resources;
        bool written = false; // some of them are written by the shader
    };
    MetalDescriptorSnapshot(id<MTLDevice> device, std::vector<backend::HeapEntry> entries)
        : device_(device), entries_(std::move(entries)) {}
    const Array& array(const backend::HeapArraySpec& spec);

private:
    id<MTLDevice> device_;
    std::vector<backend::HeapEntry> entries_;
    std::mutex mutex_;
    std::map<std::pair<uint32_t, uint32_t>, Array> built_;
};

// The extra states of a pipeline with a geometry shader; see shader/geometry.h.
struct MetalGeometry {
    id<MTLRenderPipelineState> capture = nil; // the vertex shader, writing to the scratch buffer
    MTLRenderPipelineDescriptor* capture_descriptor = nil;
    id<MTLComputePipelineState> kernel = nil; // the geometry shader
    // The stream output kernels: from captured vertices, to update the sizes, and from the
    // primitives a geometry shader made.
    id<MTLComputePipelineState> so_main = nil;
    id<MTLComputePipelineState> so_finish = nil;
    id<MTLComputePipelineState> so_gs = nil;
    id<MTLComputePipelineState> so_points = nil; // from the points of streams 1 to 3
    uint32_t stream_words[3] = {0, 0, 0};
    std::optional<backend::StreamOutputDesc> stream_output; // set when it is stream output
    std::vector<uint32_t> views;                            // buffer view registers of the kernel
    std::vector<backend::HeapArraySpec> heap;               // descriptor heap arrays it indexes
    uint32_t capture_words = 0;
    uint32_t input_vertices = 0;
    uint32_t output_kind = 0;
    uint32_t raster_stream = 0; // 1 to 3 when that stream is drawn
    bool conservative = false;  // the kernel widens triangles and reads the pixel size
    uint32_t max_vertices = 0;
    uint32_t max_primitives = 0;
    uint32_t record_words = 0;
    uint32_t invocations = 1;
};

// The compute side of a tessellated draw, with what the draw needs to size its buffers.
struct MetalTessellation {
    id<MTLFunction> vertex_function = nil; // the vertex shader as a kernel with stage input
    id<MTLComputePipelineState> hull = nil;
    // By index type and the strides of the vertex buffers, made when first needed.
    std::map<std::vector<uint32_t>, id<MTLComputePipelineState>> vertex_states;
    std::vector<backend::VertexAttribute> attributes;
    std::vector<backend::VertexBinding> bindings;
    uint32_t vertex_bytes = 0;
    uint32_t point_bytes = 0;
    uint32_t patch_bytes = 0;
    uint32_t output_points = 0;
    uint32_t domain = 1;
    NSUInteger hull_group = 1; // threads per group: a multiple of the control points made
    // Stream output from the domain shader (see shader/tessellator.h): the domain shader as a
    // kernel, the kernels that write the buffers from what it captured, and what the CPU
    // tessellator needs of the hull shader's settings.
    std::optional<backend::StreamOutputDesc> stream_output;
    id<MTLComputePipelineState> capture = nil;
    id<MTLComputePipelineState> so_main = nil;
    id<MTLComputePipelineState> so_finish = nil;
    uint32_t capture_words = 0;
    uint32_t spacing = 1;
    bool clockwise = true;
    bool point_mode = false;
    bool emulated = false;       // tessellated on the CPU and drawn from the captured vertices
    std::vector<uint32_t> table; // where the hull shader wrote each value the domain shader reads
};

class MetalPipeline final : public backend::GpuPipeline {
public:
    std::shared_ptr<MetalGeometry> geometry; // null for a pipeline without a geometry shader
    std::shared_ptr<MetalTessellation> tessellation; // null for one without tessellation
    // The vertex kernel of a tessellated pipeline for an index type: 0 none, 1 16-bit, 2 32-bit.
    id<MTLComputePipelineState> tess_vertex_state(uint32_t index_type,
                                                  const std::vector<uint32_t>& strides);
    bool mesh = false;                 // the vertex stage is a mesh shader
    std::vector<uint32_t> view_layers; // view instancing: the layer of each view; empty if none
    bool view_masking = false;
    bool object = false; // an amplification shader runs before it
    MTLSize object_threads{};
    std::vector<backend::HeapArraySpec> object_heap;
    std::vector<uint32_t> object_views;
    MTLSize mesh_threads{};
    // Direct3D 12 lets a pipeline name a depth format and then run with no depth target when
    // depth is off, and Metal does not. A pass with none gets this state, made when first needed.
    MTLRenderPipelineDescriptor* descriptor = nil;
    id<MTLDevice> device = nil;
    id<MTLRenderPipelineState> state_for(bool capture, bool has_depth);
    std::vector<backend::SetSampler> samplers; // its own static samplers
    id<MTLRenderPipelineState> state;
    std::vector<backend::HeapArraySpec> vertex_heap;
    std::vector<backend::HeapArraySpec> fragment_heap;
    bool uses_descriptor_heaps() const override {
        return !vertex_heap.empty() || !fragment_heap.empty() || !object_heap.empty();
    }
    MTLCullMode cull = MTLCullModeNone;
    MTLWinding winding = MTLWindingClockwise;
    MTLTriangleFillMode fill = MTLTriangleFillModeFill;
    float depth_bias = 0.0f;
    float depth_bias_slope = 0.0f;
    float depth_bias_clamp = 0.0f;
    MTLDepthClipMode depth_clip = MTLDepthClipModeClip;
    id<MTLDepthStencilState> depth_state = nil; // set when the pipeline has a depth target
    std::vector<uint32_t> vertex_views;         // buffer view registers, in slot order
    std::vector<uint32_t> fragment_views;
    std::vector<std::pair<uint32_t, uint32_t>> constant_bytes; // register, declared bytes

private:
    std::mutex mutex_;
    id<MTLRenderPipelineState> final_without_depth_ = nil;
    id<MTLRenderPipelineState> capture_without_depth_ = nil;
};

class MetalComputePipeline final : public backend::GpuPipeline {
public:
    std::vector<backend::SetSampler> samplers; // its own static samplers
    id<MTLComputePipelineState> state;
    MTLSize threads;
    std::vector<std::pair<uint32_t, uint32_t>> constant_bytes; // register, declared bytes
    uint32_t counters = 0; // bit N: the counter of register uN is read and written
    std::vector<uint32_t> views;
    uint32_t uav_loads = 0; // bit N: the shader loads from the texture or typed buffer at uN
    std::vector<backend::HeapArraySpec> heap;
    bool uses_descriptor_heaps() const override {
        return !heap.empty();
    }

    // The pipeline that takes the views in the mask as packed R11G11B10, built on first use. Nil
    // when it cannot be built.
    id<MTLComputePipelineState> packed_state(uint32_t packed);

    id<MTLDevice> device;
    std::string entry;
    std::function<bool(uint32_t, std::string*, std::string*)> repack;

private:
    std::mutex mutex_; // two queues may dispatch the same pipeline
    std::map<uint32_t, id<MTLComputePipelineState>> packed_;
};

class MetalFence final : public backend::GpuFence {
public:
    MetalFence(id<MTLDevice> device, uint64_t initial_value);

    uint64_t completed_value() override;
    void signal(uint64_t value) override;
    bool wait(uint64_t value, uint32_t timeout_ms) override;
    void notify(uint64_t value, std::function<void()> fn) override;

    id<MTLSharedEvent> event;

private:
    MTLSharedEventListener* listener_;
};

// Something done on the CPU when a command buffer has finished, because that is when the GPU's
// clock readings can be read: a reading goes into a query heap, and a range of a query heap is
// copied to where a program asked for it.
struct TimedOp {
    enum class Kind { Reading, Copy } kind = Kind::Reading;
    id<MTLBuffer> heap = nil;
    uint64_t sample = 0;         // Reading: the number of the last sample of the work before it
    uint32_t start = UINT32_MAX; // Reading: the slot with the start of the submission
    uint32_t index = 0;          // Reading: the slot of the heap to write
    id<MTLBuffer> to = nil;      // Copy: the destination
    uint64_t first = 0;          // Copy: the first slot
    uint64_t count = 0;          // Copy: how many slots
    uint64_t offset = 0;         // Copy: byte offset in the destination
};

// How many samples the GPU's clock is read into before the slots are used again.
constexpr uint32_t kSampleRing = 4096;

// Which command buffers with such work have been handed over and which are done, so that a copy
// sees the readings of the buffers before it and a fence is signaled after both.
struct TimedState {
    std::mutex mutex;
    std::condition_variable changed;
    uint64_t submitted = 0;
    uint64_t processed = 0;
    id<MTLCounterSampleBuffer> samples = nil;
    // The number of the next sample to take; it is kept in slot number % kSampleRing.
    std::atomic<uint64_t> next_sample{0};
    // What has been reported so far. Command buffers are settled one at a time and in order, so
    // only the buffer being settled uses these: the first sample not yet looked at, and the latest
    // time seen.
    uint64_t scanned = 0;
    uint64_t latest = 0;

    void wait_until_processed(uint64_t through) {
        std::unique_lock lock(mutex);
        changed.wait(lock, [&] { return processed >= through; });
    }
};

class MetalQueue final : public backend::GpuQueue {
public:
    // removed is where a failed command buffer leaves the DXGI error code for the device.
    MetalQueue(id<MTLDevice> device, std::shared_ptr<std::atomic<uint32_t>> removed);

    void execute(const std::vector<std::shared_ptr<const backend::CommandStream>>& lists) override;
    void signal(backend::GpuFence& fence, uint64_t value) override;
    void wait(backend::GpuFence& fence, uint64_t value) override;
    void update_tile_mappings(backend::GpuTexture& texture,
                              const std::vector<backend::TileRegion>& regions) override;
    bool calibrate_clocks(uint64_t* gpu, uint64_t* cpu) override;
    void set_label(const std::string& label) override {
        @autoreleasepool {
            queue.label = [NSString stringWithUTF8String:label.c_str()];
        }
    }

    id<MTLCommandQueue> queue;
    // Where the GPU's clock is read for timestamps, or nil when this GPU cannot. Slots are used in
    // turn and read by the CPU when their command buffer has finished, so they are free again long
    // before the ring comes round.
    id<MTLCounterSampleBuffer> samples = nil;
    std::shared_ptr<TimedState> timed = std::make_shared<TimedState>();
    id<MTLBuffer> scratch = nil; // what a timestamp's tiny copy writes to
    uint64_t take_sample() {
        return timed->next_sample.fetch_add(1);
    }
    // Once a program has used timestamps on this queue, every submission is timed, so that a
    // timestamp can report when the work before it, in earlier submissions too, ended.
    std::atomic<bool> timestamps_used{false};
    std::shared_ptr<std::atomic<uint32_t>> removed;
    // The latest sample that marks the end of a batch of work, if one is recent enough to be read.
    bool latest_end(uint64_t* sample);
    void remember_end(uint64_t sample);
    // Commits a buffer and records it so work_done() can wait for everything committed so far.
    // With `after`, the CPU does those things once the buffer has finished, in submission order.
    // `in_order` also makes it count among the buffers that are settled in order, even without
    // work.
    void commit(id<MTLCommandBuffer> buffer, std::vector<TimedOp> after = {},
                bool in_order = false);
    void work_done();

private:
    std::mutex mutex_;
    id<MTLDevice> device_;
    id<MTLSharedEvent> progress_;
    uint64_t submitted_ = 0;
    std::optional<uint64_t> latest_end_; // guarded by mutex_
};

// The name of a layer that is on no screen.
static NSString* const kOffscreenLayer = @"metal-engine-offscreen";

// The layer registered for a window handle, or nil.
CAMetalLayer* layer_for_window(uint32_t handle);
// The size in pixels of the window behind a layer: the view's, or the offscreen size.
CGSize window_size(CAMetalLayer* layer);

MTLPixelFormat pixel_format(uint32_t dxgi_format);
MTLVertexFormat vertex_format(uint32_t dxgi_format);

std::shared_ptr<backend::GpuPipeline>
make_pipeline(id<MTLDevice> device, const backend::RenderPipelineDesc& desc, std::string* error);

std::shared_ptr<backend::GpuPipeline>
make_compute_pipeline(id<MTLDevice> device, const backend::ComputePipelineDesc& desc,
                      std::string* error);

std::unique_ptr<backend::GpuSwapChain> make_swapchain(id<MTLDevice> device,
                                                      const backend::SwapChainDesc& desc);

} // namespace me::metal
