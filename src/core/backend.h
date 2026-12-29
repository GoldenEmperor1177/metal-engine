#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace me::backend {

// How a texture that is only partly backed by memory (a reserved resource in Direct3D 12, a sparse
// texture in Metal) is cut into tiles.
struct SparseLayout {
    uint32_t tile_width, tile_height, tile_depth; // texels in one tile
    uint32_t
        first_tail_mip; // the mip levels from this one on share one tile region; mip_levels if none
    uint64_t tail_bytes; // memory the tail needs
};

// A box of tiles inside one mip level and array slice, to be backed by memory or not.
struct TileRegion {
    uint32_t mip, slice;
    uint32_t x, y, z;              // first tile
    uint32_t width, height, depth; // tiles
    bool map;
};

class GpuTexture {
public:
    virtual ~GpuTexture() = default;
    // Not null for a texture made by create_sparse_texture.
    virtual const SparseLayout* sparse() const {
        return nullptr;
    }
    // The name a program gave the object, shown in Metal's debugging tools.
    virtual void set_label(const std::string&) {}
};

class GpuBuffer {
public:
    virtual ~GpuBuffer() = default;
    // CPU-visible contents. Apple GPUs share memory with the CPU, so every buffer is mapped.
    virtual void* data() = 0;
    virtual uint64_t size() const = 0;
    virtual void set_label(const std::string&) {}
};

// A block of memory that resources are placed in at offsets of the caller's choosing. Resources
// that overlap share memory.
class GpuHeap {
public:
    virtual ~GpuHeap() = default;
    virtual uint64_t size() const = 0;
};

class GpuPipeline {
public:
    virtual ~GpuPipeline() = default;
    // True for a pipeline whose shaders index the descriptor heaps.
    virtual bool uses_descriptor_heaps() const {
        return false;
    }
};

class GpuSampler {
public:
    virtual ~GpuSampler() = default;
};

// One slot of a shader-visible descriptor heap, as a shader that indexes the heap reads it.
struct HeapEntry {
    enum class Kind : uint8_t {
        None,
        Texture,
        Buffer,
        WritableBuffer,
        Sampler,
        WritableTexture,
        Constant
    };
    Kind kind = Kind::None;
    // Texture: the view's format, mips, layers, dimension (0 two-dimensional, 1 array, 2 cube,
    // 3 cube array, 4 multisampled, 6 one-dimensional, 7 one-dimensional array, 8 three-
    // dimensional) and component mapping, as in SetTexture. A typed buffer has dimension 5, its
    // format, and the buffer, offset and size below in place of a texture.
    std::shared_ptr<GpuTexture> texture;
    uint32_t format = 0;
    uint32_t first_mip = 0;
    uint32_t mip_count = 0;
    uint32_t first_layer = 0;
    uint32_t layer_count = 1;
    uint32_t dimension = 0;
    uint32_t swizzle = 0x1688;
    // Buffer: the buffer and the part of it the view covers.
    std::shared_ptr<GpuBuffer> buffer;
    uint64_t offset = 0;
    uint64_t size = 0;
    std::shared_ptr<GpuSampler> sampler;
};

// A heap's slots frozen when a list is submitted, laid out the way shaders read them.
class GpuDescriptorSnapshot {
public:
    virtual ~GpuDescriptorSnapshot() = default;
};

// One array of heap descriptors a shader reads and the Metal buffer slot it is bound to.
struct HeapArraySpec {
    enum class Kind : uint32_t {
        Texture,
        Buffer,
        WritableBuffer,
        Sampler,
        WritableTexture,
        Constant
    };
    Kind kind = Kind::Texture;
    uint32_t dimension = 0; // textures only
    uint32_t slot = 0;
};

class GpuFence {
public:
    virtual ~GpuFence() = default;
    virtual uint64_t completed_value() = 0;
    // Sets the fence value from the CPU.
    virtual void signal(uint64_t value) = 0;
    // Blocks until the fence reaches value or timeout_ms passes. Returns true if it was reached.
    virtual bool wait(uint64_t value, uint32_t timeout_ms) = 0;
    // Calls fn on a backend thread once the fence reaches value, at once if it already has.
    virtual void notify(uint64_t value, std::function<void()> fn) = 0;
};

struct ScissorRect {
    uint32_t x, y, width, height;
};

// Which mip level and array layers of a texture a render pass writes. More than one layer makes
// the pass layered: the vertex shader picks the layer with SV_RenderTargetArrayIndex, counted
// from the first. A clear covers all of them.
struct TargetSlice {
    uint32_t mip = 0;
    uint32_t layer = 0;
    uint32_t layer_count = 1;
    uint32_t format = 0; // DXGI_FORMAT the view draws in when it is not the texture's, or 0
};

struct ClearTarget {
    std::shared_ptr<GpuTexture> texture;
    float color[4];
    TargetSlice slice;
    std::vector<ScissorRect> rects = {}; // the parts to clear, or none for all of it
};

struct SetRenderTargets {
    std::vector<std::shared_ptr<GpuTexture>> colors;
    std::vector<TargetSlice> color_slices; // empty, or one per color: the first mip and layer
    std::shared_ptr<GpuTexture> depth;     // null when there is no depth target
    TargetSlice depth_slice;
};

struct ClearDepth {
    std::shared_ptr<GpuTexture> texture;
    float depth;
    uint8_t stencil;
    bool clear_depth;
    bool clear_stencil;
    TargetSlice slice;
    std::vector<ScissorRect> rects = {}; // as in ClearTarget
};

// Resolves a multisampled texture into a single-sample texture of the same size and format.
struct ResolveTexture {
    std::shared_ptr<GpuTexture> source;
    std::shared_ptr<GpuTexture> destination;
    uint32_t source_slice = 0;
    uint32_t destination_slice = 0;
    uint32_t destination_level = 0;
};

struct SetStencilReference {
    uint32_t value;
    uint32_t back_value; // for the back face; the same as value unless it is set apart
};

struct SetPipeline {
    std::shared_ptr<GpuPipeline> pipeline;
};

struct Viewport {
    float x, y, width, height, min_depth, max_depth;
};

struct SetViewport {
    float x, y, width, height, min_depth, max_depth;
    std::vector<Viewport> more = {}; // the second viewport on, for shaders that pick one
};

struct SetScissor {
    uint32_t x, y, width, height;
    std::vector<ScissorRect> more = {}; // the second rectangle on, one for each viewport
};

// Puts every piece of pipeline, binding and target state back to what a new list has.
struct ResetState {};

struct SetTopology {
    uint32_t d3d_topology; // D3D_PRIMITIVE_TOPOLOGY value
};

struct SetVertexBuffer {
    uint32_t slot;
    std::shared_ptr<GpuBuffer> buffer;
    uint64_t offset;
    uint32_t stride;
};

struct SetIndexBuffer {
    std::shared_ptr<GpuBuffer> buffer;
    uint64_t offset;
    bool wide; // 32-bit indices, otherwise 16-bit
};

struct CopyBuffer {
    std::shared_ptr<GpuBuffer> source;
    uint64_t source_offset;
    std::shared_ptr<GpuBuffer> destination;
    uint64_t destination_offset;
    uint64_t size;
};

// Copies rows of texels from a buffer into one mip level of one array layer of a texture.
struct CopyBufferToTexture {
    std::shared_ptr<GpuBuffer> buffer;
    uint64_t buffer_offset;
    uint32_t bytes_per_row;
    uint32_t rows; // rows of texels, or of blocks for a compressed format
    std::shared_ptr<GpuTexture> texture;
    uint32_t mip;
    uint32_t layer;
    uint32_t x, y, z;
    uint32_t width, height, depth;
    uint32_t image_rows = 0; // rows between depth slices in the buffer, or 0 for `rows`
};

// Copies rows of texels from one mip level of one array layer of a texture into a buffer.
struct CopyTextureToBuffer {
    std::shared_ptr<GpuTexture> texture;
    uint32_t mip;
    uint32_t layer;
    uint32_t x, y, z;
    uint32_t width, height, depth;
    std::shared_ptr<GpuBuffer> buffer;
    uint64_t buffer_offset;
    uint32_t bytes_per_row;
    uint32_t rows;           // rows of texels, or of blocks for a compressed format
    uint32_t image_rows = 0; // rows between depth slices in the buffer, or 0 for `rows`
};

// Copies a region of one mip level of one array layer of a texture into another texture of the
// same format and sample count.
struct CopyTexture {
    std::shared_ptr<GpuTexture> source;
    uint32_t source_mip;
    uint32_t source_layer;
    uint32_t source_x, source_y;
    uint32_t width, height;
    std::shared_ptr<GpuTexture> destination;
    uint32_t destination_mip;
    uint32_t destination_layer;
    uint32_t destination_x, destination_y;
    uint32_t source_z = 0, destination_z = 0, depth = 1; // three-dimensional textures
};

// Fills an unordered access view with one value. The four values are raw bits: floats for a float
// clear, integers for an integer clear. A buffer view is filled whole, a texture view over the
// given rectangles of its mip level, or the whole level when there are none.
// Writes the time, in nanoseconds on the clock of calibrate_clocks, at which the GPU finished the
// last piece of work recorded before this command, into slot `index` of `heap`, a buffer of eight
// bytes per slot. A GPU that cannot measure leaves the slot as it was.
// Names for ranges and points of a command list, shown by Metal's debugging tools. A pop with no
// push open is ignored, and what is still open when the work is handed to the GPU is closed.
struct PushMarker {
    std::string text;
};
struct PopMarker {};
struct InsertMarker {
    std::string text;
};

struct WriteTimestamp {
    std::shared_ptr<GpuBuffer> heap;
    uint32_t index;
};

// Copies `count` slots from `first` into `destination`. Timestamps written earlier in the same
// submission are in the slots by then.
struct ResolveTimestamps {
    std::shared_ptr<GpuBuffer> heap;
    uint32_t first;
    uint32_t count;
    std::shared_ptr<GpuBuffer> destination;
    uint64_t destination_offset;
};

struct ClearUnordered {
    struct Rect {
        uint32_t x, y, width, height;
    };
    std::shared_ptr<GpuBuffer> buffer;
    uint64_t buffer_offset = 0;
    uint64_t buffer_size = 0;
    uint32_t components = 1; // 32-bit components in one buffer element
    std::shared_ptr<GpuTexture> texture;
    uint32_t mip = 0;
    uint32_t first_layer = 0;
    uint32_t layer_count = 1;
    uint32_t texel_class = 0; // 1 float, 2 unsigned integer, 3 signed integer
    std::vector<Rect> rects;
    uint32_t values[4] = {};
};

// Binds a texture to a pixel or vertex stage slot. format 0 keeps the texture's own format.
struct SetTexture {
    uint32_t stages; // bit 0: vertex, bit 1: pixel, bit 2: compute, bit 3: geometry
    uint32_t slot;
    std::shared_ptr<GpuTexture> texture;
    uint32_t format;
    uint32_t first_mip;
    uint32_t mip_count;
    // Which layers of an array texture the view covers, and how the shader sees them.
    uint32_t first_layer = 0;
    uint32_t layer_count = 1;
    uint32_t dimension = 0; // 0 two-dimensional, 1 array, 2 cube, 3 cube array, 4 multisampled
    // A typed buffer: the buffer is read as texels of `format` (a DXGI_FORMAT) from offset, for
    // size bytes, and texture is null.
    std::shared_ptr<GpuBuffer> buffer;
    uint64_t buffer_offset = 0;
    uint64_t buffer_size = 0;
    // D3D12's component mapping: four 3-bit sources (0 to 3 a channel, 4 zero, 5 one) from the red
    // one up, and bit 12. 0x1688 is the identity.
    uint32_t swizzle = 0x1688;
};

struct SetConstantBuffer {
    uint32_t stages; // bit 0: vertex, bit 1: pixel, bit 2: compute, bit 3: geometry
    uint32_t slot;   // Metal buffer slot
    std::shared_ptr<GpuBuffer> buffer;
    uint64_t offset;
    // For an unordered access view with a counter: where its 32-bit count lives.
    std::shared_ptr<GpuBuffer> counter = nullptr;
    uint64_t counter_offset = 0;
};

// Binds a few bytes of constant data to a buffer slot, for root constants. The data is copied, so
// later changes to the list's root constants do not affect it. Size is a multiple of 16.
struct SetConstantBytes {
    uint32_t stages; // bit 0: vertex, bit 1: pixel, bit 2: compute, bit 3: geometry
    uint32_t slot;   // Metal buffer slot
    std::vector<uint8_t> data;
};

// A sampler from a descriptor heap. Filters are linear when set and point otherwise; address modes
// are D3D12_TEXTURE_ADDRESS_MODE values (1 wrap to 5 mirror once) and the comparison function a
// D3D12_COMPARISON_FUNC (1 never to 8 always).
struct SamplerDesc {
    bool min_linear = true;
    bool mag_linear = true;
    bool mip_linear = true;
    uint32_t address[3] = {1, 1, 1};
    bool anisotropic = false;
    uint32_t max_anisotropy = 1;
    bool compare = false;
    uint32_t compare_function = 8;
    float min_lod = 0.0f;
    float max_lod = 3.4028235e38f;
    uint32_t border = 0;   // 0 transparent black, 1 opaque black, 2 opaque white
    float lod_bias = 0.0f; // takes macOS 26
    // 0 averages the texels, 1 takes the least and 2 the greatest of each channel. Takes macOS 26.
    uint32_t reduction = 0;
};

struct SetSampler {
    uint32_t stages; // bit 0: vertex, bit 1: pixel, bit 2: compute, bit 3: geometry
    uint32_t slot;   // Metal sampler slot
    std::shared_ptr<GpuSampler> sampler;
};

struct Draw {
    uint32_t vertex_count, instance_count, first_vertex, first_instance;
};

struct SetBlendFactor {
    float color[4];
};

struct Dispatch {
    uint32_t x, y, z; // thread groups
};

// Where a buffer lies in the GPU virtual address space the program sees.
struct AddressRange {
    uint64_t address;
    uint64_t size;
    std::shared_ptr<GpuBuffer> buffer;
};

// A table of shader records a DispatchRays call reads: where it starts, and the distance between
// records. The buffer is the one the address pointed into.
struct ShaderTable {
    std::shared_ptr<GpuBuffer> buffer;
    uint64_t offset = 0;
    uint64_t stride = 0;
};

// Launches the ray tracing pipeline set with SetPipeline: one thread for each of width * height *
// depth, each starting the ray generation shader of the record in `raygen`.
struct DispatchRays {
    ShaderTable raygen, miss, hit, callable;
    uint32_t width = 0, height = 0, depth = 0;
    // The low 32 bits of the addresses of the heaps set, and the bytes of a slot in them, for the
    // handles of descriptor tables in shader records.
    uint32_t resource_heap_low = 0, sampler_heap_low = 0, descriptor_size = 0;
    // When the shaders read addresses from their records (root descriptors), every buffer of the
    // program, to turn those into the GPU's. Sorted by address.
    std::vector<AddressRange> ranges;
};

// Draws with a pipeline whose vertex stage is a mesh shader.
struct DispatchMesh {
    uint32_t x, y, z; // thread groups
};

struct DrawIndexed {
    uint32_t index_count, instance_count, first_index;
    int32_t base_vertex;
    uint32_t first_instance;
};

// Runs commands whose arguments the GPU reads from a buffer. The argument layouts are those of
// D3D12_DRAW_ARGUMENTS, D3D12_DRAW_INDEXED_ARGUMENTS and D3D12_DISPATCH_ARGUMENTS, which Metal
// shares. With a count buffer, only that many of the commands run, up to max_count.
// A command may also set root arguments before it draws or dispatches. Each one takes its values
// from the command's bytes: root constants are copied as they are, and a constant buffer view is a
// GPU virtual address whose contents are read from the buffer it points into.
struct IndirectPiece {
    uint32_t offset; // bytes from the start of a command
    uint32_t bytes;  // constants: bytes the command supplies
    uint32_t dest;   // constants: where in the block of root constants they go
};
struct IndirectBinding {
    // A vertex or index buffer view is 16 bytes in a command (address, size, stride or format), and
    // a root shader resource or unordered access view 8 (an address); those need the CPU to read
    // the command, so such a call waits for the GPU.
    enum class Kind : uint32_t { Constants, ConstantBuffer, VertexBuffer, IndexBuffer, RootView };
    Kind kind;
    uint32_t stages; // bit 0: vertex, bit 1: pixel, bit 2: compute, bit 3: geometry
    uint32_t slot;   // Metal buffer slot
    uint32_t reg;    // constant buffer register, to look up how many bytes a shader declares
    std::vector<IndirectPiece> pieces; // a constant buffer view has one, whose bytes are unused
    std::vector<uint8_t> block;        // constants: the whole block's values before the command
};

struct ExecuteIndirect {
    enum class Kind : uint32_t { Draw, DrawIndexed, Dispatch, DispatchMesh, DispatchRays };
    Kind kind;
    uint32_t stride; // bytes from one command's arguments to the next
    uint32_t max_count;
    std::shared_ptr<GpuBuffer> arguments;
    uint64_t offset;
    std::shared_ptr<GpuBuffer> count = nullptr;
    uint64_t count_offset = 0;
    // Root arguments each command sets first, and where the draw or dispatch arguments lie in a
    // command. The ranges are the buffers a constant buffer view may point into, by address.
    std::vector<IndirectBinding> bindings;
    uint32_t draw_offset = 0;
    std::vector<AddressRange> ranges;
    // For a ray dispatch, as in DispatchRays.
    uint32_t resource_heap_low = 0, sampler_heap_low = 0, descriptor_size = 0;
};

// Makes the arrays the shaders that index the descriptor heaps read from these two heaps' contents:
// the CBV/SRV/UAV heap's and the sampler heap's. Either may be null.
struct SetDescriptorHeaps {
    std::shared_ptr<GpuDescriptorSnapshot> resources;
    std::shared_ptr<GpuDescriptorSnapshot> samplers;
};

// Counts the samples that pass the tests into the 8-byte slot `index` of `slots` until
// EndOcclusion; with `binary`, the slot says only whether there were any.
struct BeginOcclusion {
    std::shared_ptr<GpuBuffer> slots;
    uint32_t index;
    bool binary;
};
struct EndOcclusion {};

// The draws and dispatches that follow run while the 64-bit value at `offset` of `buffer` is zero
// (`run_when_zero`) or is not zero; otherwise they do nothing. A null buffer ends it.
struct SetPredication {
    std::shared_ptr<GpuBuffer> buffer;
    uint64_t offset;
    bool run_when_zero;
};

// Ray tracing acceleration structures. The program names one by the address of the buffer range it
// keeps it in; the backend makes the real one and remembers which range it stands for.
struct AccelGeometry {
    bool boxes = false; // axis-aligned boxes for an intersection shader, else triangles
    bool opaque = false;
    bool no_duplicate_any_hit = false;
    // Triangles: `vertex_count` vertices of a DXGI format, `vertex_stride` bytes apart; indices of
    // `index_bytes` each (0 for none); and an optional 3 by 4 row-major float transform.
    std::shared_ptr<GpuBuffer> vertices;
    uint64_t vertex_offset = 0;
    uint32_t vertex_stride = 0;
    uint32_t vertex_format = 0;
    uint32_t vertex_count = 0;
    std::shared_ptr<GpuBuffer> indices;
    uint64_t index_offset = 0;
    uint32_t index_bytes = 0;
    uint32_t index_count = 0;
    std::shared_ptr<GpuBuffer> transform;
    uint64_t transform_offset = 0;
    // Boxes: `box_count` of six floats (minimum, then maximum), `box_stride` bytes apart.
    std::shared_ptr<GpuBuffer> box_data;
    uint64_t box_offset = 0;
    uint64_t box_stride = 0;
    uint32_t box_count = 0;
};

struct AccelBuildDesc {
    bool top_level = false;
    uint32_t flags = 0;                    // D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS
    std::vector<AccelGeometry> geometries; // bottom level
    // Top level: `instance_count` D3D12_RAYTRACING_INSTANCE_DESC, each naming its bottom level
    // structure by address.
    std::shared_ptr<GpuBuffer> instances;
    uint64_t instance_offset = 0;
    uint32_t instance_count = 0;
    // The buffer holds the addresses of the instances, not the instances.
    bool instance_pointers = false;
};

struct AccelSizes {
    uint64_t result = 0;
    uint64_t scratch = 0;
    uint64_t update_scratch = 0;
};

struct BuildAccel {
    AccelBuildDesc desc;
    std::shared_ptr<GpuBuffer> destination;
    uint64_t destination_offset = 0;
    uint64_t destination_address = 0;
    // An update reads the structure it replaces.
    bool update = false;
    std::shared_ptr<GpuBuffer> source;
    uint64_t source_offset = 0;
    std::shared_ptr<GpuBuffer> scratch;
    uint64_t scratch_offset = 0;
    // When the instances are given by address: the buffers they may lie in.
    std::vector<AddressRange> ranges;
};

// Where a stream output buffer is: the buffer range written, and the 64-bit count of bytes in it,
// which each draw reads and adds to. A null filled buffer stands for a count that is always zero.
struct StreamOutputTarget {
    std::shared_ptr<GpuBuffer> buffer;
    uint64_t offset = 0;
    uint64_t size = 0;
    std::shared_ptr<GpuBuffer> filled;
    uint64_t filled_offset = 0;
};
// Counts, in the 16 bytes at `index` of `slots`, the primitives the stream output draws write
// (first word) and would have written had there been room (second) until EndStreamOutputQuery.
struct BeginStreamOutputQuery {
    std::shared_ptr<GpuBuffer> slots;
    uint32_t index;
    uint32_t stream = 0; // whose output it counts: a geometry shader has four
};
// Pipeline statistics: the draws and dispatches between Begin and End are counted, as far as the
// program's own arguments say (vertices and primitives the input assembler reads, vertex shader
// and compute shader invocations), and the result of `bytes` bytes goes to slot `index`. Metal
// counts nothing of the kind, so the other fields stay zero.
struct BeginStatistics {
    std::shared_ptr<GpuBuffer> slots;
    uint32_t index;
    uint32_t bytes;
};
struct EndStatistics {};

struct EndStreamOutputQuery {
    uint32_t stream = 0;
};

// With view instancing and masking, a draw makes only the views whose bit is set.
struct SetViewInstanceMask {
    uint32_t mask;
};

// Sets the stream output targets from `first_slot` on; a null buffer unbinds a slot.
struct SetStreamOutputTargets {
    uint32_t first_slot = 0;
    std::vector<StreamOutputTarget> targets;
};

// Copies a structure: mode 0 clone, 1 compact, 3 serialize, 4 deserialize (the numbers of
// D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE).
struct CopyAccel {
    std::shared_ptr<GpuBuffer> destination;
    uint64_t destination_offset = 0;
    uint64_t destination_address = 0;
    std::shared_ptr<GpuBuffer> source;
    uint64_t source_offset = 0;
    uint32_t mode = 0;
};

// Writes the size in bytes of the structure at `source` to the 8 bytes at `destination`, or with
// `serialization` the two 64-bit values of the serialization information: the bytes its serialized
// form takes and how many bottom level structure pointers follow its header.
struct WriteAccelSize {
    bool serialization = false;
    std::shared_ptr<GpuBuffer> source;
    uint64_t source_offset = 0;
    std::shared_ptr<GpuBuffer> destination;
    uint64_t destination_offset = 0;
};

using Command =
    std::variant<SetDescriptorHeaps, ClearTarget, ClearDepth, SetRenderTargets, SetPipeline,
                 SetViewport, SetScissor, SetTopology, SetVertexBuffer, SetIndexBuffer,
                 SetConstantBuffer, SetTexture, CopyBuffer, CopyBufferToTexture, Draw, DrawIndexed,
                 Dispatch, SetBlendFactor, SetStencilReference, ResolveTexture, SetConstantBytes,
                 SetSampler, CopyTextureToBuffer, CopyTexture, ClearUnordered, ExecuteIndirect,
                 WriteTimestamp, ResolveTimestamps, BeginOcclusion, EndOcclusion, SetPredication,
                 PushMarker, PopMarker, InsertMarker, ResetState, DispatchMesh, BuildAccel,
                 CopyAccel, WriteAccelSize, SetStreamOutputTargets, BeginStatistics, EndStatistics,
                 BeginStreamOutputQuery, EndStreamOutputQuery, SetViewInstanceMask, DispatchRays>;

// Commands that run just before commands[position] of the list they belong to.
struct Insertion {
    size_t position = 0;
    std::vector<Command> commands;
};

struct CommandStream {
    std::vector<Command> commands;
    bool has_timestamps = false; // holds a WriteTimestamp, so the GPU's clock has to be read
    // A list whose descriptor tables are read at submission is the recorded list plus the commands
    // those tables turn into. `base` is the recorded list, shared and never copied, and
    // `insertions` are sorted by position. Such a stream has no commands of its own.
    std::shared_ptr<const CommandStream> base;
    std::vector<Insertion> insertions;
};

// Calls visit(command) for every command of the stream in order, insertions included.
template <class Visit> void for_each_command(const CommandStream& stream, Visit&& visit) {
    const CommandStream& body = stream.base ? *stream.base : stream;
    size_t next = 0;
    for (size_t i = 0; i <= body.commands.size(); ++i) {
        while (next < stream.insertions.size() && stream.insertions[next].position == i) {
            for (const Command& command : stream.insertions[next++].commands) {
                visit(command);
            }
        }
        if (i < body.commands.size()) {
            visit(body.commands[i]);
        }
    }
}

// The stream as one flat list, for code that wants to look at every command.
inline std::shared_ptr<const CommandStream> flatten(std::shared_ptr<const CommandStream> stream) {
    if (!stream->base) {
        return stream;
    }
    auto flat = std::make_shared<CommandStream>();
    flat->has_timestamps = stream->has_timestamps;
    for_each_command(*stream, [&](const Command& command) { flat->commands.push_back(command); });
    return flat;
}

class GpuQueue {
public:
    virtual ~GpuQueue() = default;
    virtual void execute(const std::vector<std::shared_ptr<const CommandStream>>& lists) = 0;
    virtual void signal(GpuFence& fence, uint64_t value) = 0;
    virtual void wait(GpuFence& fence, uint64_t value) = 0;
    virtual void set_label(const std::string&) {}
    // Backs the tiles of a sparse texture with memory, or takes it away, in the order of this
    // queue's other work.
    virtual void update_tile_mappings(GpuTexture&, const std::vector<TileRegion>&) {}
    // The GPU clock and the CPU clock read at the same moment, both in nanoseconds. False when the
    // GPU clock cannot be read.
    virtual bool calibrate_clocks(uint64_t* gpu, uint64_t* cpu) = 0;
};

struct SwapChainDesc {
    uint32_t width;
    uint32_t height;
    uint32_t buffer_count;
    uint32_t format; // DXGI_FORMAT value
    uint32_t window; // handle from the window helper
};

class GpuSwapChain {
public:
    virtual ~GpuSwapChain() = default;
    virtual uint32_t width() const = 0;
    virtual uint32_t height() const = 0;
    virtual uint32_t buffer_count() const = 0;
    virtual std::shared_ptr<GpuTexture> buffer(uint32_t index) = 0;
    virtual uint32_t current_index() const = 0;
    virtual void present(GpuQueue& queue) = 0;
    // Whether the next presents wait for the display's refresh.
    virtual void set_vsync(bool) {}
    virtual bool save_png(uint32_t index, const std::string& path) = 0;
    // Replaces the buffers with new ones. A width or height of 0 takes the size of the window, a
    // count of 0 keeps the count, and a format of 0 keeps the format. False leaves it unchanged.
    virtual bool resize(uint32_t width, uint32_t height, uint32_t buffer_count,
                        uint32_t format) = 0;
};

struct TextureDesc {
    uint32_t width;
    uint32_t height;
    uint32_t array_layers;
    uint32_t mip_levels;
    uint32_t format; // DXGI_FORMAT value
    bool render_target;
    uint32_t sample_count = 1;
    bool shader_write = false; // the texture is an unordered access view target
    bool reinterpret = false;  // views may use another format of the same layout
    // 0 two-dimensional, 1 one-dimensional (array_layers are its array slices), 2 three-dimensional
    // (depth is its depth, and it has one layer).
    uint32_t kind = 0;
    uint32_t depth = 1;
};

struct VertexAttribute {
    uint32_t location;
    uint32_t format; // DXGI_FORMAT value
    uint32_t offset;
    uint32_t slot;
};

struct VertexBinding {
    uint32_t slot;
    bool per_instance;
    uint32_t step_rate;
};

// Blending of one render target. Factors and operations are D3D12_BLEND and D3D12_BLEND_OP values.
struct BlendTarget {
    bool enable = false;
    uint32_t source_color = 2;      // one
    uint32_t destination_color = 1; // zero
    uint32_t color_op = 1;          // add
    uint32_t source_alpha = 2;
    uint32_t destination_alpha = 1;
    uint32_t alpha_op = 1;
    uint32_t write_mask = 15; // D3D12_COLOR_WRITE_ENABLE bits, red in bit 0
};

// Stencil behavior of one face. Operations are D3D12_STENCIL_OP values (1 keep to 8 decrement) and
// the function is a D3D12_COMPARISON_FUNC.
struct StencilFace {
    uint32_t fail_op = 1;
    uint32_t depth_fail_op = 1;
    uint32_t pass_op = 1;
    uint32_t function = 8; // always
};

// A geometry shader, run as the steps described in shader/geometry.h. The pipeline's vertex
// shader is then the one that captures its outputs, and the pixel shader reads what the kernel
// emitted through the passthrough vertex shader.
// What a draw writes to the stream output buffers, after the vertex shader. Each entry copies
// `components` 32-bit words of a captured vertex record, from word `source_word`, to byte
// `dest_offset` of the vertex's place in the buffer of its slot.
struct StreamOutputEntry {
    uint32_t slot;
    uint32_t dest_offset;
    uint32_t source_word;
    uint32_t components;
    uint32_t stream = 0; // of a geometry shader
};
struct StreamOutputDesc {
    std::vector<StreamOutputEntry> entries;
    uint32_t strides[4] = {0, 0, 0, 0}; // bytes from one vertex to the next, per slot
    bool rasterize = false;             // the primitives are drawn too, by the pixel shader
};

struct GeometryStageDesc {
    // Set when the pipeline streams out. With no geometry shader, kernel_msl is empty and the
    // kernels of shader/geometry.h write the buffers from what the vertex shader captured.
    std::optional<StreamOutputDesc> stream_output;
    // The vertex shader that captures, when the pipeline's own vertex_msl is the one that draws.
    std::string capture_msl;
    std::string capture_entry;
    std::string kernel_msl;
    std::string kernel_entry;
    std::vector<uint32_t> views;     // registers of the buffer views the kernel reads
    std::vector<HeapArraySpec> heap; // the descriptor heap arrays the kernel indexes
    std::string passthrough_msl;
    std::string passthrough_entry;
    uint32_t capture_words = 0;  // per vertex the vertex shader captures
    uint32_t input_vertices = 0; // per input primitive
    uint32_t output_kind = 0;    // 0 points, 1 lines, 2 triangles
    uint32_t max_vertices = 0;   // per input primitive
    uint32_t max_primitives = 0;
    uint32_t record_words = 0;            // per vertex the kernel emits
    uint32_t invocations = 1;             // threads for every input primitive
    uint32_t stream_words[3] = {0, 0, 0}; // record size of streams 1 to 3, 0 when unused
    uint32_t raster_stream = 0;           // 1 to 3 when that stream is drawn instead of stream 0
    bool conservative = false;            // the kernel makes the triangles larger by half a pixel
};

// A value one tessellation stage hands to the next: kind 0 float, 1 unsigned, 2 signed, the number
// of components, and where it lies in the record, in bytes.
struct TessValue {
    uint32_t location;
    uint32_t kind;
    uint32_t components;
    uint32_t offset;
};

// A pipeline with a hull and a domain shader. The vertex shader and the hull shader run as compute
// kernels; the pipeline's own vertex_msl is the domain shader, Metal's post-tessellation vertex
// function. The vertex kernel writes a record of vertex_bytes for every vertex the draw has, the
// hull kernel one of point_bytes for every control point it makes and one of patch_bytes for every
// patch, and the tessellation factors of every patch.
struct TessellationDesc {
    std::string vertex_msl;
    std::string vertex_entry;
    std::string hull_msl;
    std::string hull_entry;
    uint32_t vertex_bytes = 0;
    uint32_t point_bytes = 0;
    uint32_t patch_bytes = 0;
    uint32_t output_points = 0; // control points the hull shader makes for a patch
    uint32_t domain = 1;        // 1 triangles, 2 quads, 3 isolines
    uint32_t spacing = 1;       // 1 integer, 2 fractional odd, 3 fractional even
    bool clockwise = true;      // the order of the triangles it makes
    // What the domain shader reads: its control point values and its patch values, with the
    // offsets the hull shader wrote them at.
    std::vector<TessValue> point_values;
    std::vector<TessValue> patch_values;
    // Set when the pipeline streams out the domain shader's vertices. The domain shader is then
    // also given as a kernel (capture_msl) that writes capture_words words for every point, and a
    // draw waits for the hull shader, tessellates on the CPU and writes the buffers from there.
    std::optional<StreamOutputDesc> stream_output;
    std::string capture_msl;
    std::string capture_entry;
    uint32_t capture_words = 0;
    // Isolines: Metal has none, so the lines are drawn from the captured vertices by this vertex
    // shader, with the pipeline's pixel shader.
    std::string passthrough_msl;
    std::string passthrough_entry;
    bool point_mode = false; // the tessellator makes points: not supported with stream output
};

struct RenderPipelineDesc {
    // With view instancing, a draw is made once for each of these: the render target array index
    // of the view. Empty for an ordinary pipeline.
    std::vector<uint32_t> view_layers;
    bool view_masking = false; // SetViewInstanceMask picks which views are drawn
    std::optional<GeometryStageDesc> geometry;
    std::optional<TessellationDesc> tessellation;
    // vertex_msl is a mesh shader, run in groups of this many threads. Its bindings are the
    // vertex stage's.
    bool mesh = false;
    uint32_t mesh_threads[3] = {0, 0, 0};
    // The amplification shader that runs before it, empty when there is none. Its bindings are
    // those of stage bit 16.
    std::string object_msl;
    std::string object_entry;
    uint32_t object_threads[3] = {0, 0, 0};
    std::vector<HeapArraySpec> object_heap;
    std::vector<uint32_t> object_views;
    // Static samplers that a constant in the shader cannot express, bound with the pipeline.
    std::vector<SetSampler> samplers;
    std::string vertex_msl;
    std::string vertex_entry;
    std::string fragment_msl;
    std::string fragment_entry;
    // Registers of the buffer views each shader reads; index i is in slot kBufferViewBase + i.
    std::vector<uint32_t> vertex_views;
    std::vector<uint32_t> fragment_views;
    // The bytes the shaders declare for each constant buffer register they read: the most of the
    // two.
    std::vector<std::pair<uint32_t, uint32_t>> constant_bytes;
    // The descriptor heap arrays each shader indexes.
    std::vector<HeapArraySpec> vertex_heap;
    std::vector<HeapArraySpec> fragment_heap;
    std::vector<VertexAttribute> attributes;
    std::vector<VertexBinding> bindings;
    // D3D12_PRIMITIVE_TOPOLOGY_TYPE. Metal needs it when the vertex shader picks a render target
    // layer, because the layer is written per primitive.
    uint32_t topology_type = 0;
    std::vector<uint32_t> color_formats; // DXGI_FORMAT values
    std::vector<BlendTarget> blend;      // one per color format
    uint32_t sample_count = 1;
    uint32_t depth_format = 0; // DXGI_FORMAT, 0 when the pass has no depth target
    bool depth_test = false;
    bool depth_write = false;
    uint32_t depth_function = 2; // D3D12_COMPARISON_FUNC, less
    bool alpha_to_coverage = false;
    bool stencil_test = false;
    uint8_t stencil_read_mask = 0xff;
    uint8_t stencil_write_mask = 0xff;
    // The masks of the back face, which Direct3D 12 may set apart from the front face's.
    uint8_t stencil_back_read_mask = 0xff;
    uint8_t stencil_back_write_mask = 0xff;
    StencilFace stencil_front;
    StencilFace stencil_back;
    uint32_t cull_mode = 1; // D3D12_CULL_MODE
    bool front_counter_clockwise = false;
    bool wireframe = false;
    // The depth bias of D3D12_RASTERIZER_DESC: a multiple of the depth format's smallest step, a
    // multiple of the primitive's depth slope, and the most the two together may move the depth
    // (0 for no limit).
    float depth_bias = 0.0f;
    float depth_bias_slope = 0.0f;
    float depth_bias_clamp = 0.0f;
    bool depth_clip = true; // off: depths outside the viewport's range are clamped to it
};

struct ComputePipelineDesc {
    std::vector<SetSampler> samplers;                          // as in RenderPipelineDesc
    std::vector<std::pair<uint32_t, uint32_t>> constant_bytes; // as in RenderPipelineDesc
    std::string msl;
    std::string entry;
    uint32_t threads[3];             // thread group size
    uint32_t counters = 0;           // bit N: the shader uses the counter of register uN
    std::vector<uint32_t> views;     // buffer view registers, as in RenderPipelineDesc
    std::vector<HeapArraySpec> heap; // the descriptor heap arrays the shader indexes
    uint32_t uav_loads = 0; // bit N: the shader loads from the texture or typed buffer at uN
    // The same shader with the views named by the mask taken as R32_UINT holding R11G11B10 texels,
    // for the backend to build when such a view is bound where the shader loads.
    std::function<bool(uint32_t packed, std::string* msl, std::string* error)> repack;
};

// A GPU as seen by the translation layers. Implemented by the Metal backend.
// A display as the system describes it.
struct DisplayMode {
    uint32_t width, height;
    uint32_t refresh_millihertz;
};

struct DisplayInfo {
    std::string name;
    int x, y, width, height; // its place on the desktop, in points
    std::vector<DisplayMode> modes;
};

class GpuDevice {
public:
    virtual ~GpuDevice() = default;
    virtual std::string name() const = 0;
    // The displays this GPU drives, the main one first. Empty without a desktop session.
    virtual std::vector<DisplayInfo> displays() const {
        return {};
    }
    virtual uint64_t registry_id() const = 0;
    // Whether textures of this DXGI format can be multisampled with this many samples.
    virtual bool supports_sample_count(uint32_t format, uint32_t sample_count) = 0;
    // Which texture formats a shader can both load and store: 0, 1 or 2, as Metal's tiers are.
    virtual uint32_t read_write_tier() const = 0;
    virtual uint64_t recommended_max_working_set() const = 0;
    virtual uint64_t current_allocated_size() const = 0;
    // Whether the GPU orders the fragments of a pixel that write one resource (raster order
    // groups), which is what a rasterizer ordered view asks for.
    virtual bool supports_raster_order() const {
        return false;
    }
    // Whether create_sparse_texture can work on this GPU.
    virtual bool supports_sparse_textures() const {
        return false;
    }
    virtual bool supports_raytracing() const {
        return false;
    }
    // The sizes a structure of this description needs, or false when the description is not valid.
    virtual bool accel_sizes(const AccelBuildDesc&, AccelSizes*) {
        return false;
    }
    virtual bool supports_mesh_shaders() const {
        return false;
    }
    // A 2D or 3D texture with no memory behind it until update_tile_mappings gives it some.
    // Returns null when the GPU or the description does not allow it.
    virtual std::shared_ptr<GpuTexture> create_sparse_texture(const TextureDesc&) {
        return nullptr;
    }
    // 0 while the GPU is working. Once a submission has failed, the DXGI error that says why
    // (device hung, removed or reset), and it stays that way.
    virtual uint32_t removed_reason() const {
        return 0;
    }
    // True for a GPU that favours low power over speed, such as a laptop's integrated one.
    virtual bool low_power() const {
        return false;
    }
    // How many threads of a thread group run in step: the width of a wave. Apple GPUs run 32.
    virtual uint32_t simd_width() const {
        return 32;
    }
    virtual std::unique_ptr<GpuQueue> create_queue() = 0;
    virtual std::shared_ptr<GpuFence> create_fence(uint64_t initial_value) = 0;
    virtual std::shared_ptr<GpuBuffer> create_buffer(uint64_t size) = 0;
    virtual std::shared_ptr<GpuSampler> create_sampler(const SamplerDesc& desc) = 0;
    // Freezes the entries into what shaders that index the heaps read.
    virtual std::shared_ptr<GpuDescriptorSnapshot>
    create_descriptor_snapshot(std::vector<HeapEntry> entries) = 0;
    // Returns null when the format or size is not supported.
    virtual std::shared_ptr<GpuTexture> create_texture(const TextureDesc& desc) = 0;
    // Placed resources. The offset and size have been checked against the heap; both return null
    // when the GPU cannot make the resource. texture_size is 0 for an unsupported description.
    virtual std::shared_ptr<GpuHeap> create_heap(uint64_t size) = 0;
    virtual std::shared_ptr<GpuBuffer> create_placed_buffer(GpuHeap& heap, uint64_t offset,
                                                            uint64_t size) = 0;
    virtual std::shared_ptr<GpuTexture> create_placed_texture(GpuHeap& heap, uint64_t offset,
                                                              const TextureDesc& desc) = 0;
    virtual uint64_t texture_size(const TextureDesc& desc) = 0;
    // Returns null on failure and describes the problem in error.
    virtual std::shared_ptr<GpuPipeline> create_render_pipeline(const RenderPipelineDesc& desc,
                                                                std::string* error) = 0;
    virtual std::shared_ptr<GpuPipeline> create_compute_pipeline(const ComputePipelineDesc& desc,
                                                                 std::string* error) = 0;
    // Returns null when the window handle or the format is not supported.
    virtual std::unique_ptr<GpuSwapChain> create_swapchain(const SwapChainDesc& desc) = 0;
};

// Every GPU in the system, the default one first. Empty when there is none.
std::vector<std::shared_ptr<GpuDevice>> enumerate_devices();

// Turns on the platform's own API validation for devices made from now on. False when it is too
// late because the platform has already been used, in which case nothing changes.
bool enable_validation();

} // namespace me::backend
