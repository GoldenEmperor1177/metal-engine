#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include <directx/dxgiformat.h>

#include "core/binding.h"
#include "core/format.h"
#include "core/log.h"
#include "metal/accel.h"
#include "metal/metal_types.h"
#include "shader/geometry.h"
#include "shader/tessellator.h"

namespace me::metal {

MetalFence::MetalFence(id<MTLDevice> device, uint64_t initial_value) {
    @autoreleasepool {
        event = [device newSharedEvent];
        event.signaledValue = initial_value;
        listener_ = [[MTLSharedEventListener alloc]
            initWithDispatchQueue:dispatch_queue_create("metal-engine.fence",
                                                        DISPATCH_QUEUE_SERIAL)];
    }
}

uint64_t MetalFence::completed_value() {
    @autoreleasepool {
        return event.signaledValue;
    }
}

void MetalFence::signal(uint64_t value) {
    @autoreleasepool {
        event.signaledValue = value;
    }
}

bool MetalFence::wait(uint64_t value, uint32_t timeout_ms) {
    @autoreleasepool {
        const uint64_t ms = timeout_ms == UINT32_MAX ? UINT64_MAX : timeout_ms;
        return [event waitUntilSignaledValue:value timeoutMS:ms];
    }
}

void MetalFence::notify(uint64_t value, std::function<void()> fn) {
    @autoreleasepool {
        auto callback = std::make_shared<std::function<void()>>(std::move(fn));
        [event notifyListener:listener_
                      atValue:value
                        block:^(id<MTLSharedEvent>, uint64_t) {
                          (*callback)();
                        }];
    }
}

// The buffer the GPU's clock is read into, or nil when the GPU cannot read its clock between
// pieces of work. Apple GPUs can only do it where a pass starts or ends.
static id<MTLCounterSampleBuffer> make_timestamp_samples(id<MTLDevice> device, uint32_t count) {
    if (![device supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary]) {
        return nil;
    }
    for (id<MTLCounterSet> set in device.counterSets) {
        if (![set.name isEqualToString:MTLCommonCounterSetTimestamp]) {
            continue;
        }
        MTLCounterSampleBufferDescriptor* descriptor =
            [[MTLCounterSampleBufferDescriptor alloc] init];
        descriptor.counterSet = set;
        descriptor.sampleCount = count;
        descriptor.storageMode = MTLStorageModeShared;
        NSError* failure = nil;
        id<MTLCounterSampleBuffer> samples = [device newCounterSampleBufferWithDescriptor:descriptor
                                                                                    error:&failure];
        if (samples == nil) {
            me::log("timestamps are not measured: " +
                    std::string(failure.localizedDescription.UTF8String));
        }
        return samples;
    }
    return nil;
}

MetalQueue::MetalQueue(id<MTLDevice> device, std::shared_ptr<std::atomic<uint32_t>> removed_flag)
    : removed(std::move(removed_flag)) {
    @autoreleasepool {
        device_ = device;
        queue = [device newCommandQueue];
        progress_ = [device newSharedEvent];
        samples = make_timestamp_samples(device, kSampleRing);
        if (samples != nil) {
            scratch = [device newBufferWithLength:16 options:MTLResourceStorageModePrivate];
        }
        if (scratch == nil) {
            samples = nil;
        }
        timed->samples = samples;
    }
}

bool MetalQueue::calibrate_clocks(uint64_t* gpu, uint64_t* cpu) {
    @autoreleasepool {
        MTLTimestamp cpu_time = 0;
        MTLTimestamp gpu_time = 0;
        [device_ sampleTimestamps:&cpu_time gpuTimestamp:&gpu_time];
        *gpu = gpu_time;
        // Metal's CPU time stops while the Mac sleeps; std::chrono::steady_clock does not.
        const auto steady = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch());
        *cpu = cpu_time +
               (static_cast<uint64_t>(steady.count()) - clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
        return samples != nil;
    }
}

namespace {

// The latest time in `count` slots that do not run past the end of the ring, or 0.
uint64_t latest_in(id<MTLCounterSampleBuffer> samples, uint32_t first, uint32_t count) {
    NSData* data = [samples resolveCounterRange:NSMakeRange(first, count)];
    const auto* results = static_cast<const MTLCounterResultTimestamp*>(data.bytes);
    uint64_t latest = 0;
    for (size_t i = 0; i < data.length / sizeof(MTLCounterResultTimestamp); ++i) {
        if (results[i].timestamp != MTLCounterErrorValue) {
            latest = std::max<uint64_t>(latest, results[i].timestamp);
        }
    }
    return latest;
}

// Takes in every sample up to and including `through`. A GPU runs passes that do not depend on one
// another side by side, so the pass encoded last need not be the one that ends last, and the time
// after some work is the latest end of all of it.
void take_in(TimedState& state, uint64_t through) {
    // A slot that has been handed out again since no longer holds its sample.
    const uint64_t taken = state.next_sample.load();
    uint64_t next = std::max(state.scanned, taken > kSampleRing ? taken - kSampleRing : 0);
    while (next <= through) {
        const uint32_t slot = static_cast<uint32_t>(next % kSampleRing);
        const uint32_t count =
            static_cast<uint32_t>(std::min<uint64_t>(through - next + 1, kSampleRing - slot));
        state.latest = std::max(state.latest, latest_in(state.samples, slot, count));
        next += count;
    }
    state.scanned = next;
}

// Runs on a Metal thread when a command buffer with timestamps has finished.
void settle_timed(const std::shared_ptr<TimedState>& state, uint64_t sequence,
                  const std::vector<TimedOp>& ops, bool finished) {
    @autoreleasepool {
        state->wait_until_processed(sequence - 1);
        for (const TimedOp& op : ops) {
            if (op.kind == TimedOp::Kind::Reading) {
                if ((uint64_t{op.index} + 1) * 8 <= op.heap.length) {
                    // When the GPU reached it: after all the work before it, not before the
                    // submission began, and never earlier than a time already reported.
                    uint64_t value = 0;
                    if (finished) {
                        take_in(*state, op.sample);
                        if (op.start != UINT32_MAX) {
                            state->latest =
                                std::max(state->latest, latest_in(state->samples, op.start, 1));
                        }
                        value = state->latest;
                    }
                    std::memcpy(static_cast<char*>(op.heap.contents) + uint64_t{op.index} * 8,
                                &value, 8);
                }
            } else if ((op.first + op.count) * 8 <= op.heap.length &&
                       op.offset + op.count * 8 <= op.to.length) {
                std::memcpy(static_cast<char*>(op.to.contents) + op.offset,
                            static_cast<const char*>(op.heap.contents) + op.first * 8,
                            op.count * 8);
            }
        }
        std::lock_guard lock(state->mutex);
        state->processed = sequence;
        state->changed.notify_all();
    }
}

} // namespace

bool MetalQueue::latest_end(uint64_t* sample) {
    std::lock_guard lock(mutex_);
    // Samples come round after kSampleRing of them, and a lot of margin is kept.
    if (!latest_end_ || timed->next_sample.load() - *latest_end_ > kSampleRing - 1000) {
        return false;
    }
    *sample = *latest_end_;
    return true;
}

// The DXGI error a failed command buffer stands for. The first failure is the one kept.
static uint32_t removal_code(NSError* error) {
    constexpr uint32_t kHung = 0x887A0006;
    constexpr uint32_t kRemoved = 0x887A0005;
    constexpr uint32_t kReset = 0x887A0007;
    if (error == nil || ![error.domain isEqualToString:MTLCommandBufferErrorDomain]) {
        return kReset;
    }
    switch (static_cast<MTLCommandBufferError>(error.code)) {
    case MTLCommandBufferErrorTimeout:
    case MTLCommandBufferErrorPageFault:
    case MTLCommandBufferErrorOutOfMemory:
    case MTLCommandBufferErrorInvalidResource:
    case MTLCommandBufferErrorStackOverflow:
        return kHung;
    case MTLCommandBufferErrorAccessRevoked:
    case MTLCommandBufferErrorNotPermitted:
#if !TARGET_CPU_ARM64
    case MTLCommandBufferErrorDeviceRemoved:
#endif
        return kRemoved;
    default:
        return kReset;
    }
}

void MetalQueue::remember_end(uint64_t sample) {
    std::lock_guard lock(mutex_);
    latest_end_ = sample;
}

void MetalQueue::commit(id<MTLCommandBuffer> buffer, std::vector<TimedOp> after, bool in_order) {
    @autoreleasepool {
        std::lock_guard lock(mutex_);
        if (in_order || !after.empty()) {
            uint64_t sequence;
            {
                std::lock_guard timed_lock(timed->mutex);
                sequence = ++timed->submitted;
            }
            auto state = timed;
            auto ops = std::make_shared<std::vector<TimedOp>>(std::move(after));
            [buffer addCompletedHandler:^(id<MTLCommandBuffer> done) {
              settle_timed(state, sequence, *ops, done.status == MTLCommandBufferStatusCompleted);
            }];
        }
        if (removed != nullptr) {
            auto flag = removed;
            [buffer addCompletedHandler:^(id<MTLCommandBuffer> done) {
              if (done.status == MTLCommandBufferStatusError) {
                  me::log("a command buffer failed: " +
                          std::string(done.error.localizedDescription.UTF8String));
                  uint32_t expected = 0;
                  flag->compare_exchange_strong(expected, removal_code(done.error));
              }
            }];
        }
        [buffer encodeSignalEvent:progress_ value:++submitted_];
        [buffer commit];
    }
}

void MetalQueue::work_done() {
    @autoreleasepool {
        uint64_t target;
        {
            std::lock_guard lock(mutex_);
            target = submitted_;
        }
        [progress_ waitUntilSignaledValue:target timeoutMS:UINT64_MAX];
    }
}

namespace {

MTLPrimitiveType primitive_type(uint32_t d3d_topology) {
    switch (d3d_topology) {
    case 1:
        return MTLPrimitiveTypePoint;
    case 2:
        return MTLPrimitiveTypeLine;
    case 3:
        return MTLPrimitiveTypeLineStrip;
    case 5:
        return MTLPrimitiveTypeTriangleStrip;
    default:
        return MTLPrimitiveTypeTriangle;
    }
}

// A clear of part of a target is a triangle over the whole of it, cut down by the scissor.
const char* const kRectClearSource = R"(
#include <metal_stdlib>
using namespace metal;
vertex float4 rect_vertex(uint id [[vertex_id]], constant float& depth [[buffer(0)]]) {
    return float4((id & 1) != 0 ? 3.0 : -1.0, (id & 2) != 0 ? 3.0 : -1.0, depth, 1.0);
}
fragment float4 rect_float(constant float4& c [[buffer(0)]]) { return c; }
fragment uint4 rect_uint(constant float4& c [[buffer(0)]]) { return uint4(max(c, 0.0)); }
fragment int4 rect_sint(constant float4& c [[buffer(0)]]) { return int4(c); }
)";

NSString* rect_fragment(MTLPixelFormat format) {
    switch (format) {
    case MTLPixelFormatR8Uint:
    case MTLPixelFormatRG8Uint:
    case MTLPixelFormatRGBA8Uint:
    case MTLPixelFormatR16Uint:
    case MTLPixelFormatRG16Uint:
    case MTLPixelFormatRGBA16Uint:
    case MTLPixelFormatR32Uint:
    case MTLPixelFormatRG32Uint:
    case MTLPixelFormatRGBA32Uint:
    case MTLPixelFormatRGB10A2Uint:
        return @"rect_uint";
    case MTLPixelFormatR8Sint:
    case MTLPixelFormatRG8Sint:
    case MTLPixelFormatRGBA8Sint:
    case MTLPixelFormatR16Sint:
    case MTLPixelFormatRG16Sint:
    case MTLPixelFormatRGBA16Sint:
    case MTLPixelFormatR32Sint:
    case MTLPixelFormatRG32Sint:
    case MTLPixelFormatRGBA32Sint:
        return @"rect_sint";
    default:
        return @"rect_float";
    }
}

// The pipeline that clears rectangles of a color target, or of a depth target when color is
// invalid. Made once per device, format and sample count.
id<MTLRenderPipelineState> rect_clear_pipeline(id<MTLDevice> device, id<MTLTexture> target,
                                               bool color) {
    static std::mutex mutex;
    static std::map<std::tuple<void*, NSUInteger, NSUInteger>, id<MTLRenderPipelineState>> cache;
    std::lock_guard lock(mutex);
    const auto key =
        std::make_tuple((__bridge void*)device, static_cast<NSUInteger>(target.pixelFormat),
                        static_cast<NSUInteger>(target.sampleCount));
    const auto found = cache.find(key);
    if (found != cache.end()) {
        return found->second;
    }
    NSError* failure = nil;
    id<MTLLibrary> library =
        [device newLibraryWithSource:[NSString stringWithUTF8String:kRectClearSource]
                             options:nil
                               error:&failure];
    id<MTLRenderPipelineState> state = nil;
    if (library != nil) {
        MTLRenderPipelineDescriptor* descriptor = [[MTLRenderPipelineDescriptor alloc] init];
        descriptor.vertexFunction = [library newFunctionWithName:@"rect_vertex"];
        descriptor.rasterSampleCount = target.sampleCount;
        if (color) {
            descriptor.fragmentFunction =
                [library newFunctionWithName:rect_fragment(target.pixelFormat)];
            descriptor.colorAttachments[0].pixelFormat = target.pixelFormat;
        } else {
            descriptor.depthAttachmentPixelFormat = target.pixelFormat;
            if (target.pixelFormat == MTLPixelFormatDepth32Float_Stencil8) {
                descriptor.stencilAttachmentPixelFormat = target.pixelFormat;
            }
        }
        state = [device newRenderPipelineStateWithDescriptor:descriptor error:&failure];
    }
    if (state == nil) {
        me::log("the pipeline for clearing rectangles could not be made: " +
                std::string(failure.localizedDescription.UTF8String));
    }
    cache.emplace(key, state);
    return state;
}

// The kernels that fill unordered access views. They are compiled once per device, the first time a
// clear needs them. A texture is always viewed as an array of one mip level, so one kernel per
// texel class covers every case.
const char* const kClearSource = R"(
#include <metal_stdlib>
using namespace metal;
struct BufferArgs { uint words; uint components; uint4 value; };
struct TextureArgs { uint2 origin; uint2 size; uint4 value; };
kernel void clear_buffer(device uint* dst [[buffer(0)]], constant BufferArgs& a [[buffer(1)]],
                         uint i [[thread_position_in_grid]]) {
    if (i < a.words) { dst[i] = a.value[i % a.components]; }
}
// Copies command arguments, writing zeros for the commands past the count, which then do nothing.
struct GateArgs { uint commands; uint words; uint stride; };
kernel void gate_arguments(const device uint* source [[buffer(0)]],
                           device uint* result [[buffer(1)]],
                           const device uint* count [[buffer(2)]],
                           constant GateArgs& a [[buffer(3)]], uint i [[thread_position_in_grid]]) {
    const uint command = i / a.words;
    if (command < a.commands) {
        result[i] = command < count[0] ? source[command * a.stride + i % a.words] : 0;
    }
}
// Reads the commands of an ExecuteIndirect whose commands also set root arguments. For every command
// it copies the draw or dispatch arguments into a compact array (zeros past the count, which then do
// nothing) and writes the root arguments into a slot of the staging buffer: root constants as they
// are, and the contents of the buffer a constant buffer view points into. A view holds a GPU virtual
// address as the program knows it; `ranges` maps those to the real ones.
struct GatherRange { ulong base; ulong size; ulong real; };
struct GatherOp { uint kind; uint src; uint dst; uint bytes; uint init; };
struct GatherArgs { uint commands; uint stride; uint draw; uint draw_words; uint slot_bytes;
                    uint ops; uint ranges; uint counted; };
kernel void gather_commands(const device uint* source [[buffer(0)]],
                            device uchar* staging [[buffer(1)]], device uint* draws [[buffer(2)]],
                            const device uint* count [[buffer(3)]],
                            constant GatherArgs& a [[buffer(4)]],
                            constant GatherOp* ops [[buffer(5)]],
                            const device GatherRange* ranges [[buffer(6)]],
                            const device uchar* initial [[buffer(7)]],
                            uint c [[thread_position_in_grid]]) {
    if (c >= a.commands) { return; }
    const bool live = a.counted == 0 || c < count[0];
    const device uint* command = source + c * a.stride;
    for (uint w = 0; w < a.draw_words; ++w) {
        draws[c * a.draw_words + w] = live ? command[a.draw + w] : 0;
    }
    if (!live) { return; }
    device uchar* slot = staging + ulong(c) * a.slot_bytes;
    for (uint k = 0; k < a.ops; ++k) {
        const GatherOp op = ops[k];
        if (op.kind == 0) {
            for (uint b = 0; b < op.bytes; ++b) { slot[op.dst + b] = initial[op.init + b]; }
        } else if (op.kind == 1) {
            const device uchar* from = reinterpret_cast<const device uchar*>(command + op.src);
            for (uint b = 0; b < op.bytes; ++b) { slot[op.dst + b] = from[b]; }
        } else {
            const ulong va = ulong(command[op.src]) | (ulong(command[op.src + 1]) << 32);
            uint lo = 0, hi = a.ranges;
            while (lo < hi) {
                const uint mid = (lo + hi) / 2;
                if (ranges[mid].base <= va) { lo = mid + 1; } else { hi = mid; }
            }
            ulong available = 0;
            const device uchar* from = nullptr;
            if (lo > 0 && va - ranges[lo - 1].base < ranges[lo - 1].size) {
                const ulong into = va - ranges[lo - 1].base;
                available = ranges[lo - 1].size - into;
                from = reinterpret_cast<const device uchar*>(ranges[lo - 1].real + into);
            }
            for (uint b = 0; b < op.bytes; ++b) { slot[op.dst + b] = b < available ? from[b] : 0; }
        }
    }
}
// Copies draw or dispatch arguments, or zeros when the predicate says to skip them.
struct PredicateArgs { uint words; uint when_zero; };
kernel void predicate_arguments(constant uint* source [[buffer(0)]], device uint* result [[buffer(1)]],
                                const device uint2* value [[buffer(2)]],
                                constant PredicateArgs& a [[buffer(3)]],
                                uint i [[thread_position_in_grid]]) {
    if (i < a.words) {
        const bool zero = value[0].x == 0 && value[0].y == 0;
        result[i] = (zero == (a.when_zero != 0)) ? source[i] : 0;
    }
}
kernel void clear_float(texture2d_array<float, access::write> t [[texture(0)]],
                        constant TextureArgs& a [[buffer(0)]], uint3 p [[thread_position_in_grid]]) {
    if (p.x < a.size.x && p.y < a.size.y) { t.write(as_type<float4>(a.value), a.origin + p.xy, p.z); }
}
kernel void clear_uint(texture2d_array<uint, access::write> t [[texture(0)]],
                       constant TextureArgs& a [[buffer(0)]], uint3 p [[thread_position_in_grid]]) {
    if (p.x < a.size.x && p.y < a.size.y) { t.write(a.value, a.origin + p.xy, p.z); }
}
kernel void clear_sint(texture2d_array<int, access::write> t [[texture(0)]],
                       constant TextureArgs& a [[buffer(0)]], uint3 p [[thread_position_in_grid]]) {
    if (p.x < a.size.x && p.y < a.size.y) { t.write(as_type<int4>(a.value), a.origin + p.xy, p.z); }
}
kernel void clear3_float(texture3d<float, access::write> t [[texture(0)]],
                         constant TextureArgs& a [[buffer(0)]], uint3 p [[thread_position_in_grid]]) {
    if (p.x < a.size.x && p.y < a.size.y) { t.write(as_type<float4>(a.value), uint3(a.origin + p.xy, p.z)); }
}
kernel void clear3_uint(texture3d<uint, access::write> t [[texture(0)]],
                        constant TextureArgs& a [[buffer(0)]], uint3 p [[thread_position_in_grid]]) {
    if (p.x < a.size.x && p.y < a.size.y) { t.write(a.value, uint3(a.origin + p.xy, p.z)); }
}
kernel void clear3_sint(texture3d<int, access::write> t [[texture(0)]],
                        constant TextureArgs& a [[buffer(0)]], uint3 p [[thread_position_in_grid]]) {
    if (p.x < a.size.x && p.y < a.size.y) { t.write(as_type<int4>(a.value), uint3(a.origin + p.xy, p.z)); }
}
kernel void clear1_float(texture1d_array<float, access::write> t [[texture(0)]],
                         constant TextureArgs& a [[buffer(0)]], uint3 p [[thread_position_in_grid]]) {
    if (p.x < a.size.x) { t.write(as_type<float4>(a.value), a.origin.x + p.x, p.z); }
}
kernel void clear1_uint(texture1d_array<uint, access::write> t [[texture(0)]],
                        constant TextureArgs& a [[buffer(0)]], uint3 p [[thread_position_in_grid]]) {
    if (p.x < a.size.x) { t.write(a.value, a.origin.x + p.x, p.z); }
}
kernel void clear1_sint(texture1d_array<int, access::write> t [[texture(0)]],
                        constant TextureArgs& a [[buffer(0)]], uint3 p [[thread_position_in_grid]]) {
    if (p.x < a.size.x) { t.write(as_type<int4>(a.value), a.origin.x + p.x, p.z); }
}
)";

struct ClearKernels {
    id<MTLComputePipelineState> buffer = nil;
    id<MTLComputePipelineState> gate = nil;
    id<MTLComputePipelineState> gather = nil;
    id<MTLComputePipelineState> predicate = nil;
    id<MTLComputePipelineState> by_class[4] = {nil, nil, nil, nil}; // 1 float, 2 uint, 3 sint
    id<MTLComputePipelineState> volume[4] = {nil, nil, nil, nil};
    id<MTLComputePipelineState> line[4] = {nil, nil, nil, nil};
};

const ClearKernels* clear_kernels(id<MTLDevice> device) {
    static std::mutex mutex;
    static std::map<void*, ClearKernels> cache;
    std::lock_guard lock(mutex);
    void* key = (__bridge void*)device;
    auto found = cache.find(key);
    if (found != cache.end()) {
        return &found->second;
    }
    NSError* failure = nil;
    id<MTLLibrary> library =
        [device newLibraryWithSource:[NSString stringWithUTF8String:kClearSource]
                             options:nil
                               error:&failure];
    if (library == nil) {
        me::log("the unordered access clear kernels did not compile: " +
                std::string(failure.localizedDescription.UTF8String));
        return nullptr;
    }
    auto make = [&](NSString* name) -> id<MTLComputePipelineState> {
        id<MTLFunction> function = [library newFunctionWithName:name];
        return function == nil
                   ? nil
                   : [device newComputePipelineStateWithFunction:function error:&failure];
    };
    ClearKernels kernels;
    kernels.buffer = make(@"clear_buffer");
    kernels.gate = make(@"gate_arguments");
    kernels.gather = make(@"gather_commands");
    kernels.predicate = make(@"predicate_arguments");
    kernels.by_class[1] = make(@"clear_float");
    kernels.by_class[2] = make(@"clear_uint");
    kernels.by_class[3] = make(@"clear_sint");
    kernels.volume[1] = make(@"clear3_float");
    kernels.volume[2] = make(@"clear3_uint");
    kernels.volume[3] = make(@"clear3_sint");
    kernels.line[1] = make(@"clear1_float");
    kernels.line[2] = make(@"clear1_uint");
    kernels.line[3] = make(@"clear1_sint");
    return &cache.emplace(key, kernels).first->second;
}

// The command buffers a submission is encoded into. In a submission with timestamps every batch of
// work records the time it ended, a timestamp reports the end of the last batch before it, and the
// readings are put into their query heaps by the CPU when the command buffer has finished. Nothing
// waits on that: the GPU carries on with the next work.
struct Submission {
    // So many samples are taken in one command buffer before it is handed over and another started,
    // so that the ring of samples cannot come round to one that has not been read.
    static constexpr uint32_t kSamplesPerBuffer = 3000;
    static constexpr uint32_t kNone = UINT32_MAX;

    MetalQueue* queue;
    id<MTLCommandBuffer> buffer;
    std::vector<TimedOp> ops;
    bool timed = false; // some list holds a timestamp, so every batch of work is timed at its end
    uint32_t start = kNone;     // where the start of the submission is recorded
    bool start_written = false; // an encoder has been given it
    bool has_last = false;      // there is a sample that marks the end of the latest batch of work
    uint64_t last = 0;  // its number: the end of the latest batch, in this submission or before it
    uint32_t taken = 0; // samples taken in this command buffer

    // Names a program gave to stretches of its commands. They become debug groups on the command
    // buffer, so Metal's tools show them around the work. A group is opened and closed between
    // encoders, when the next one is made, which keeps them balanced without splitting any pass,
    // and a group cannot run over from one command buffer into the next, so those are closed and
    // opened again where a buffer ends.
    struct MarkerOp {
        enum class Kind { Push, Pop, Insert } kind;
        std::string text;
    };
    std::vector<MarkerOp> pending_markers{};
    std::vector<std::string> open_groups{};

    void flush_markers() {
        for (const MarkerOp& op : pending_markers) {
            if (op.kind == MarkerOp::Kind::Pop) {
                if (!open_groups.empty()) {
                    open_groups.pop_back();
                    [buffer popDebugGroup];
                }
                continue;
            }
            [buffer pushDebugGroup:[NSString stringWithUTF8String:op.text.c_str()]];
            if (op.kind == MarkerOp::Kind::Push) {
                open_groups.push_back(op.text);
            } else {
                [buffer popDebugGroup];
            }
        }
        pending_markers.clear();
    }
    void close_groups() {
        for (size_t i = 0; i < open_groups.size(); ++i) {
            [buffer popDebugGroup];
        }
    }
    void reopen_groups() {
        for (const std::string& name : open_groups) {
            [buffer pushDebugGroup:[NSString stringWithUTF8String:name.c_str()]];
        }
    }

    // A place for the end of the next batch of work to be timed. No encoder may be open, because a
    // long run of work starts a new command buffer here.
    uint64_t take_sample() {
        if (taken >= kSamplesPerBuffer) {
            flush_markers();
            close_groups();
            queue->commit(buffer, std::move(ops), true);
            ops.clear();
            buffer = [queue->queue commandBuffer];
            reopen_groups();
            taken = 0;
        }
        ++taken;
        last = queue->take_sample();
        has_last = true;
        return last;
    }
    // The start of the submission is recorded by its first encoder.
    uint32_t take_start_sample() {
        if (!timed || start_written) {
            return kNone;
        }
        start_written = true;
        return start;
    }
    uint32_t take_end_sample() {
        return timed ? static_cast<uint32_t>(take_sample() % kSampleRing) : kNone;
    }

    // Hands over what has been encoded and waits for the GPU to run it, then goes on in a new
    // command buffer. No encoder may be open.
    void settle() {
        flush_markers();
        close_groups();
        queue->commit(buffer, std::move(ops), true);
        ops.clear();
        [buffer waitUntilCompleted];
        buffer = [queue->queue commandBuffer];
        reopen_groups();
        taken = 0;
    }

    void finish() {
        flush_markers();
        if (timed && has_last) {
            queue->remember_end(last);
        }
        if (timed && !start_written && !ops.empty()) {
            // Only timestamps and copies were recorded: time the start of the submission here. An
            // empty pass is not timed, so it copies a few bytes.
            MTLBlitPassDescriptor* descriptor = [MTLBlitPassDescriptor blitPassDescriptor];
            descriptor.sampleBufferAttachments[0].sampleBuffer = queue->samples;
            descriptor.sampleBufferAttachments[0].startOfEncoderSampleIndex = start;
            descriptor.sampleBufferAttachments[0].endOfEncoderSampleIndex = MTLCounterDontSample;
            id<MTLBlitCommandEncoder> blit = [buffer blitCommandEncoderWithDescriptor:descriptor];
            [blit fillBuffer:queue->scratch range:NSMakeRange(0, 4) value:0];
            [blit endEncoding];
        }
        close_groups();
        queue->commit(buffer, std::move(ops), timed);
    }
};

// Replays one command list. A D3D12 list sets state and clears outside any pass; Metal needs
// the targets when a pass starts, so passes begin on the first draw and end when the targets
// change or a clear needs its own pass.
class Replay {
public:
    explicit Replay(Submission& submission) : submission_(submission) {}

    void run(const backend::CommandStream& stream) {
        backend::for_each_command(stream, [this](const backend::Command& command) {
            std::visit([this](const auto& c) { apply(c); }, command);
        });
        end_pass();
    }

private:
    // The encoders. In a submission with timestamps each one records the time its work ended, which
    // is what a timestamp that follows it reports.
    id<MTLRenderCommandEncoder> make_render(MTLRenderPassDescriptor* descriptor) {
        submission_.flush_markers();
        const uint32_t sample = submission_.take_end_sample();
        if (sample != Submission::kNone) {
            descriptor.sampleBufferAttachments[0].sampleBuffer = submission_.queue->samples;
            // The last thing a pass does is shade fragments.
            auto* attachment = descriptor.sampleBufferAttachments[0];
            const uint32_t start = submission_.take_start_sample();
            attachment.startOfVertexSampleIndex =
                start == Submission::kNone ? MTLCounterDontSample : start;
            attachment.endOfVertexSampleIndex = MTLCounterDontSample;
            attachment.startOfFragmentSampleIndex = MTLCounterDontSample;
            attachment.endOfFragmentSampleIndex = sample;
        }
        return [submission_.buffer renderCommandEncoderWithDescriptor:descriptor];
    }

    id<MTLComputeCommandEncoder> make_compute() {
        submission_.flush_markers();
        const uint32_t sample = submission_.take_end_sample();
        if (sample == Submission::kNone) {
            return [submission_.buffer computeCommandEncoder];
        }
        MTLComputePassDescriptor* descriptor = [MTLComputePassDescriptor computePassDescriptor];
        descriptor.sampleBufferAttachments[0].sampleBuffer = submission_.queue->samples;
        const uint32_t start = submission_.take_start_sample();
        descriptor.sampleBufferAttachments[0].startOfEncoderSampleIndex =
            start == Submission::kNone ? MTLCounterDontSample : start;
        descriptor.sampleBufferAttachments[0].endOfEncoderSampleIndex = sample;
        return [submission_.buffer computeCommandEncoderWithDescriptor:descriptor];
    }

    id<MTLBlitCommandEncoder> make_blit() {
        submission_.flush_markers();
        const uint32_t sample = submission_.take_end_sample();
        if (sample == Submission::kNone) {
            return [submission_.buffer blitCommandEncoder];
        }
        MTLBlitPassDescriptor* descriptor = [MTLBlitPassDescriptor blitPassDescriptor];
        descriptor.sampleBufferAttachments[0].sampleBuffer = submission_.queue->samples;
        const uint32_t start = submission_.take_start_sample();
        descriptor.sampleBufferAttachments[0].startOfEncoderSampleIndex =
            start == Submission::kNone ? MTLCounterDontSample : start;
        descriptor.sampleBufferAttachments[0].endOfEncoderSampleIndex = sample;
        return [submission_.buffer blitCommandEncoderWithDescriptor:descriptor];
    }

    void end_pass() {
        if (encoder_ != nil) {
            [encoder_ endEncoding];
            encoder_ = nil;
        }
        end_compute();
    }

    void end_compute() {
        if (compute_ != nil) {
            [compute_ endEncoding];
            compute_ = nil;
        }
    }

    // Compute work needs its own encoder, opened on the first dispatch after other work.
    id<MTLComputeCommandEncoder> compute() {
        if (compute_ != nil) {
            return compute_;
        }
        if (encoder_ != nil) {
            [encoder_ endEncoding];
            encoder_ = nil;
        }
        compute_ = make_compute();
        auto* p = static_cast<MetalComputePipeline*>(compute_pipeline_.get());
        [compute_ setComputePipelineState:p->state];
        for (const auto& [key, binding] : constant_buffers_) {
            if ((binding.stages & 4) != 0) {
                apply_compute_buffer(binding);
            }
        }
        for (const auto& [key, bytes] : constant_bytes_) {
            if ((bytes.stages & 4) != 0) {
                apply_compute_bytes(bytes);
            }
        }
        for (const auto& [key, binding] : samplers_) {
            if ((binding.stages & 4) != 0) {
                [compute_ setSamplerState:static_cast<MetalSampler*>(binding.sampler.get())->sampler
                                  atIndex:binding.slot];
            }
        }
        for (const auto& [key, binding] : textures_) {
            if ((binding.stages & 4) != 0) {
                apply_texture(binding);
            }
        }
        bind_compute_heaps();
        bind_compute_own_samplers();
        return compute_;
    }

    void bind_compute_own_samplers() {
        auto* p = static_cast<MetalComputePipeline*>(compute_pipeline_.get());
        for (const backend::SetSampler& own : p->samplers) {
            [compute_ setSamplerState:static_cast<MetalSampler*>(own.sampler.get())->sampler
                              atIndex:own.slot];
        }
    }

    // Points a render pass attachment at a slice of a texture. A layered pass (more than one
    // layer) gets a view of just those layers, attached from its first, and the pass is told how
    // many layers it has.
    static void attach(MTLRenderPassAttachmentDescriptor* attachment, id<MTLTexture> texture,
                       const backend::TargetSlice& slice, MTLRenderPassDescriptor* pass) {
        // A view in another format of the same texture, such as the sRGB one of a typeless
        // texture, is drawn through a texture view.
        MTLPixelFormat view_pixels = texture.pixelFormat;
        if (slice.format != 0) {
            const MTLPixelFormat wanted = pixel_format(slice.format);
            if (wanted != MTLPixelFormatInvalid) {
                view_pixels = wanted;
            }
        }
        if (view_pixels != texture.pixelFormat && texture.textureType != MTLTextureType3D &&
            slice.layer_count <= 1) {
            id<MTLTexture> view =
                [texture newTextureViewWithPixelFormat:view_pixels
                                           textureType:texture.textureType
                                                levels:NSMakeRange(slice.mip, 1)
                                                slices:NSMakeRange(slice.layer, 1)];
            attachment.texture = view;
            attachment.level = 0;
            attachment.slice = 0;
        } else if (texture.textureType == MTLTextureType3D) {
            // A volume is drawn into one depth plane at a time.
            attachment.texture = texture;
            attachment.level = slice.mip;
            attachment.slice = 0;
            attachment.depthPlane = slice.layer;
        } else if (slice.layer_count > 1) {
            id<MTLTexture> view =
                [texture newTextureViewWithPixelFormat:view_pixels
                                           textureType:MTLTextureType2DArray
                                                levels:NSMakeRange(slice.mip, 1)
                                                slices:NSMakeRange(slice.layer, slice.layer_count)];
            attachment.texture = view;
            attachment.level = 0;
            attachment.slice = 0;
            pass.renderTargetArrayLength = slice.layer_count;
        } else {
            attachment.texture = texture;
            attachment.level = slice.mip;
            attachment.slice = slice.layer;
        }
    }

    id<MTLRenderCommandEncoder> pass() {
        if (encoder_ != nil) {
            return encoder_;
        }
        end_compute();
        MTLRenderPassDescriptor* descriptor = [MTLRenderPassDescriptor renderPassDescriptor];
        for (size_t i = 0; i < targets_.size(); ++i) {
            if (targets_[i] == nullptr) {
                continue;
            }
            const backend::TargetSlice slice =
                i < target_slices_.size() ? target_slices_[i] : backend::TargetSlice{};
            attach(descriptor.colorAttachments[i],
                   static_cast<MetalTexture*>(targets_[i].get())->texture, slice, descriptor);
            descriptor.colorAttachments[i].loadAction = MTLLoadActionLoad;
            descriptor.colorAttachments[i].storeAction = MTLStoreActionStore;
        }
        if (depth_ != nullptr) {
            id<MTLTexture> depth = static_cast<MetalTexture*>(depth_.get())->texture;
            attach(descriptor.depthAttachment, depth, depth_slice_, descriptor);
            descriptor.depthAttachment.loadAction = MTLLoadActionLoad;
            descriptor.depthAttachment.storeAction = MTLStoreActionStore;
            if (has_stencil_plane(depth)) {
                attach(descriptor.stencilAttachment, depth, depth_slice_, descriptor);
                descriptor.stencilAttachment.loadAction = MTLLoadActionLoad;
                descriptor.stencilAttachment.storeAction = MTLStoreActionStore;
            }
        }
        if (visibility_ != nullptr) {
            descriptor.visibilityResultBuffer =
                static_cast<MetalBuffer*>(visibility_.get())->buffer;
        }
        if (!has_target()) {
            // Stream output draws with nothing to draw into; Metal wants to be told the size.
            descriptor.renderTargetWidth = 1;
            descriptor.renderTargetHeight = 1;
            descriptor.defaultRasterSampleCount = 1;
        }
        encoder_ = make_render(descriptor);
        if (query_) {
            [encoder_ setVisibilityResultMode:query_->binary ? MTLVisibilityResultModeBoolean
                                                             : MTLVisibilityResultModeCounting
                                       offset:query_->offset];
        }
        pipeline_changed_ = pipeline_ != nullptr;
        apply_blend_factor(); // Metal starts a pass with zero, Direct3D 12 a list with one
        [encoder_ setStencilFrontReferenceValue:stencil_reference_
                             backReferenceValue:stencil_back_reference_];
        if (viewport_) {
            apply_viewport();
        }
        if (scissor_) {
            apply_scissor();
        }
        for (const auto& [slot, binding] : vertex_buffers_) {
            apply_vertex_buffer(binding);
        }
        for (const auto& [key, binding] : constant_buffers_) {
            apply_constant_buffer(binding);
        }
        for (const auto& [key, bytes] : constant_bytes_) {
            apply_constant_bytes(bytes);
        }
        for (const auto& [key, binding] : samplers_) {
            apply_sampler(binding);
        }
        for (const auto& [key, binding] : textures_) {
            apply_texture(binding);
        }
        return encoder_;
    }

    // A mesh shader takes the vertex shader's place, with Metal's own binding points for it. What
    // is bound for that stage goes to both, so a change of pipeline needs nothing bound again.
    void vertex_buffer(id<MTLRenderCommandEncoder> encoder, id<MTLBuffer> buffer, uint64_t offset,
                       NSUInteger slot) {
        [encoder setVertexBuffer:buffer offset:offset atIndex:slot];
        if (@available(macOS 13.0, *)) {
            if ([encoder.device supportsFamily:MTLGPUFamilyMetal3]) {
                [encoder setMeshBuffer:buffer offset:offset atIndex:slot];
            }
        }
    }
    void vertex_bytes(id<MTLRenderCommandEncoder> encoder, const void* data, size_t size,
                      NSUInteger slot) {
        [encoder setVertexBytes:data length:size atIndex:slot];
        if (@available(macOS 13.0, *)) {
            if ([encoder.device supportsFamily:MTLGPUFamilyMetal3]) {
                [encoder setMeshBytes:data length:size atIndex:slot];
            }
        }
    }
    void vertex_texture(id<MTLRenderCommandEncoder> encoder, id<MTLTexture> texture,
                        NSUInteger slot) {
        [encoder setVertexTexture:texture atIndex:slot];
        if (@available(macOS 13.0, *)) {
            if ([encoder.device supportsFamily:MTLGPUFamilyMetal3]) {
                [encoder setMeshTexture:texture atIndex:slot];
            }
        }
    }
    void vertex_sampler(id<MTLRenderCommandEncoder> encoder, id<MTLSamplerState> sampler,
                        NSUInteger slot) {
        [encoder setVertexSamplerState:sampler atIndex:slot];
        if (@available(macOS 13.0, *)) {
            if ([encoder.device supportsFamily:MTLGPUFamilyMetal3]) {
                [encoder setMeshSamplerState:sampler atIndex:slot];
            }
        }
    }

    // Calls set for the object stage, where the GPU has one.
    template <typename Set> void object_stage(id<MTLRenderCommandEncoder> encoder, Set set) {
        if (@available(macOS 13.0, *)) {
            if ([encoder.device supportsFamily:MTLGPUFamilyMetal3]) {
                set();
            }
        }
    }

    void apply_pipeline() {
        auto* p = static_cast<MetalPipeline*>(pipeline_.get());
        pipeline_changed_ = false;
        [encoder_ setRenderPipelineState:p->state_for(false, depth_ != nullptr)];
        [encoder_ setCullMode:p->cull];
        [encoder_ setFrontFacingWinding:p->winding];
        [encoder_ setTriangleFillMode:p->fill];
        [encoder_ setDepthBias:p->depth_bias
                    slopeScale:p->depth_bias_slope
                         clamp:p->depth_bias_clamp];
        [encoder_ setDepthClipMode:p->depth_clip];
        for (const backend::SetSampler& own : p->samplers) {
            id<MTLSamplerState> sampler = static_cast<MetalSampler*>(own.sampler.get())->sampler;
            if ((own.stages & (1 | 64)) != 0) {
                vertex_sampler(encoder_, sampler, own.slot);
            }
            if ((own.stages & 16) != 0) {
                object_stage(encoder_,
                             [&] { [encoder_ setObjectSamplerState:sampler atIndex:own.slot]; });
            }
            if ((own.stages & 2) != 0) {
                [encoder_ setFragmentSamplerState:sampler atIndex:own.slot];
            }
        }
        if (p->depth_state != nil) {
            [encoder_ setDepthStencilState:p->depth_state];
        }
        bind_render_heaps();
    }

    void apply_viewport() {
        if (viewport_->more.empty()) {
            [encoder_ setViewport:MTLViewport{viewport_->x, viewport_->y, viewport_->width,
                                              viewport_->height, viewport_->min_depth,
                                              viewport_->max_depth}];
            return;
        }
        std::vector<MTLViewport> all = {{viewport_->x, viewport_->y, viewport_->width,
                                         viewport_->height, viewport_->min_depth,
                                         viewport_->max_depth}};
        for (const backend::Viewport& v : viewport_->more) {
            all.push_back({v.x, v.y, v.width, v.height, v.min_depth, v.max_depth});
        }
        [encoder_ setViewports:all.data() count:all.size()];
    }

    void apply_scissor() {
        const MTLSize target = target_extent();
        if (target.width == 0) {
            return;
        }
        const auto clipped = [&](uint32_t left, uint32_t top, uint32_t width, uint32_t height) {
            const NSUInteger x = std::min<NSUInteger>(left, target.width);
            const NSUInteger y = std::min<NSUInteger>(top, target.height);
            const NSUInteger w = std::min<NSUInteger>(width, target.width - x);
            const NSUInteger h = std::min<NSUInteger>(height, target.height - y);
            return MTLScissorRect{x, y, w, h};
        };
        const MTLScissorRect first =
            clipped(scissor_->x, scissor_->y, scissor_->width, scissor_->height);
        if (scissor_->more.empty()) {
            [encoder_ setScissorRect:first];
            return;
        }
        std::vector<MTLScissorRect> all = {first};
        for (const backend::ScissorRect& r : scissor_->more) {
            all.push_back(clipped(r.x, r.y, r.width, r.height));
        }
        [encoder_ setScissorRects:all.data() count:all.size()];
    }

    void apply_vertex_buffer(const backend::SetVertexBuffer& binding) {
        if (pipeline_ != nullptr && static_cast<MetalPipeline*>(pipeline_.get())->tessellation) {
            return; // the vertex shader of a tessellated draw is a kernel, which takes them itself
        }
        [encoder_ setVertexBuffer:static_cast<MetalBuffer*>(binding.buffer.get())->buffer
                           offset:binding.offset
                  attributeStride:binding.stride
                          atIndex:binding.slot];
    }

    void apply_constant_buffer(const backend::SetConstantBuffer& binding) {
        if (binding.slot >= kBufferViewSlot) {
            return; // bound by bind_views once the pipeline is known
        }
        id<MTLBuffer> buffer = static_cast<MetalBuffer*>(binding.buffer.get())->buffer;
        if ((binding.stages & (1 | 64)) != 0) { // the domain shader is the vertex function
            vertex_buffer(encoder_, buffer, binding.offset, binding.slot);
        }
        if ((binding.stages & 16) != 0) {
            object_stage(encoder_, [&] {
                [encoder_ setObjectBuffer:buffer offset:binding.offset atIndex:binding.slot];
            });
        }
        if ((binding.stages & 2) != 0) {
            [encoder_ setFragmentBuffer:buffer offset:binding.offset atIndex:binding.slot];
        }
        // Unordered access views of the mesh (128) and amplification (256) shaders.
        if ((binding.stages & 128) != 0) {
            object_stage(encoder_, [&] {
                [encoder_ setMeshBuffer:buffer offset:binding.offset atIndex:binding.slot];
            });
        }
        if ((binding.stages & 256) != 0) {
            object_stage(encoder_, [&] {
                [encoder_ setObjectBuffer:buffer offset:binding.offset atIndex:binding.slot];
            });
        }
    }

    void apply_constant_bytes(const backend::SetConstantBytes& bytes) {
        if ((bytes.stages & (1 | 64)) != 0) {
            vertex_bytes(encoder_, bytes.data.data(), bytes.data.size(), bytes.slot);
        }
        if ((bytes.stages & 16) != 0) {
            object_stage(encoder_, [&] {
                [encoder_ setObjectBytes:bytes.data.data()
                                  length:bytes.data.size()
                                 atIndex:bytes.slot];
            });
        }
        if ((bytes.stages & 2) != 0) {
            [encoder_ setFragmentBytes:bytes.data.data()
                                length:bytes.data.size()
                               atIndex:bytes.slot];
        }
    }

    void apply_compute_bytes(const backend::SetConstantBytes& bytes) {
        [compute_ setBytes:bytes.data.data() length:bytes.data.size() atIndex:bytes.slot];
    }

    void apply_sampler(const backend::SetSampler& binding) {
        id<MTLSamplerState> state = static_cast<MetalSampler*>(binding.sampler.get())->sampler;
        if ((binding.stages & (1 | 64)) != 0) {
            vertex_sampler(encoder_, state, binding.slot);
        }
        if ((binding.stages & 16) != 0) {
            object_stage(encoder_,
                         [&] { [encoder_ setObjectSamplerState:state atIndex:binding.slot]; });
        }
        if ((binding.stages & 2) != 0) {
            [encoder_ setFragmentSamplerState:state atIndex:binding.slot];
        }
    }

    // A shader resource view of an acceleration structure is a root view or a table entry that
    // points at the buffer range the structure was built into; this finds the structure and gives
    // the stage's slot to it. The bottom level structures a top level one reads from must be
    // resident for the pass.
    bool bind_acceleration_structure(const backend::SetConstantBuffer& binding, uint32_t stage,
                                     NSUInteger slot) {
        metal::AccelEntry entry;
        if (!metal::AccelRegistry::instance().find(
                static_cast<MetalBuffer*>(binding.buffer.get())->buffer, binding.offset, &entry)) {
            return false;
        }
        if (stage == 1 || stage == 2) {
            const bool vertex = stage == 1;
            if (vertex) {
                [encoder_ setVertexAccelerationStructure:entry.structure atBufferIndex:slot];
            } else {
                [encoder_ setFragmentAccelerationStructure:entry.structure atBufferIndex:slot];
            }
            const MTLRenderStages stages = vertex ? MTLRenderStageVertex : MTLRenderStageFragment;
            [encoder_ useResource:entry.structure usage:MTLResourceUsageRead stages:stages];
            for (id<MTLAccelerationStructure> child : entry.children) {
                [encoder_ useResource:child usage:MTLResourceUsageRead stages:stages];
            }
        } else if (stage == 4 || stage == 8) {
            [compute_ setAccelerationStructure:entry.structure atBufferIndex:slot];
            if (entry.hit_offsets != nil) {
                scene_hit_offsets_ = entry.hit_offsets;
            }
            for (id<MTLAccelerationStructure> child : entry.children) {
                [compute_ useResource:child usage:MTLResourceUsageRead];
            }
        }
        return true;
    }

    // Puts the buffer views a shader reads into its slots. A register with nothing bound gets no
    // buffer, so that a slot never keeps the view of an earlier pipeline.
    template <typename Set>
    void bind_views(const std::vector<uint32_t>& registers, uint32_t stage, Set set) {
        for (size_t i = 0; i < registers.size(); ++i) {
            const auto found =
                constant_buffers_.find(key_of(kBufferViewSlot + registers[i], stage));
            const bool bound = found != constant_buffers_.end();
            if (bound && bind_acceleration_structure(found->second, stage, kBufferViewBase + i)) {
                continue; // what the register holds is an acceleration structure, not a buffer
            }
            set(bound ? static_cast<MetalBuffer*>(found->second.buffer.get())->buffer : nil,
                bound ? found->second.offset : 0, kBufferViewBase + i);
        }
    }

    // The render encoder, ready for a draw.
    id<MTLRenderCommandEncoder> draw_pass() {
        id<MTLRenderCommandEncoder> encoder = pass();
        if (pipeline_changed_) {
            apply_pipeline();
        }
        auto* pipeline = static_cast<MetalPipeline*>(pipeline_.get());
        bind_views(pipeline->vertex_views, 1,
                   [this, encoder](id<MTLBuffer> buffer, uint64_t offset, NSUInteger slot) {
                       vertex_buffer(encoder, buffer, offset, slot);
                   });
        if (pipeline->object) {
            object_stage(encoder, [&] {
                bind_views(pipeline->object_views, 16,
                           [encoder](id<MTLBuffer> buffer, uint64_t offset, NSUInteger slot) {
                               [encoder setObjectBuffer:buffer offset:offset atIndex:slot];
                           });
            });
        }
        bind_views(pipeline->fragment_views, 2,
                   [encoder](id<MTLBuffer> buffer, uint64_t offset, NSUInteger slot) {
                       [encoder setFragmentBuffer:buffer offset:offset atIndex:slot];
                   });
        return encoder;
    }

    void apply_compute_buffer(const backend::SetConstantBuffer& binding) {
        if (binding.slot >= kBufferViewSlot) {
            return;
        }
        [compute_ setBuffer:static_cast<MetalBuffer*>(binding.buffer.get())->buffer
                     offset:binding.offset
                    atIndex:binding.slot];
    }

    void apply_texture(const backend::SetTexture& binding) {
        id<MTLTexture> texture = nil;
        if (binding.buffer != nullptr) {
            texture =
                make_typed_buffer_view(static_cast<MetalBuffer*>(binding.buffer.get())->buffer,
                                       binding.format, binding.buffer_offset, binding.buffer_size);
            if (texture == nil) {
                return;
            }
            bind_texture(binding, texture);
            return;
        }
        texture = make_texture_view(static_cast<MetalTexture*>(binding.texture.get())->texture,
                                    binding.format, binding.first_mip, binding.mip_count,
                                    binding.first_layer, binding.layer_count, binding.dimension,
                                    binding.swizzle);
        bind_texture(binding, texture);
    }

    void bind_texture(const backend::SetTexture& binding, id<MTLTexture> texture) {
        if ((binding.stages & (1 | 64)) != 0) {
            vertex_texture(encoder_, texture, binding.slot);
        }
        if ((binding.stages & 16) != 0) {
            object_stage(encoder_,
                         [&] { [encoder_ setObjectTexture:texture atIndex:binding.slot]; });
        }
        if ((binding.stages & 2) != 0) {
            [encoder_ setFragmentTexture:texture atIndex:binding.slot];
        }
        if ((binding.stages & 128) != 0) {
            object_stage(encoder_, [&] { [encoder_ setMeshTexture:texture atIndex:binding.slot]; });
        }
        if ((binding.stages & 256) != 0) {
            object_stage(encoder_,
                         [&] { [encoder_ setObjectTexture:texture atIndex:binding.slot]; });
        }
        if ((binding.stages & 4) != 0 && compute_ != nil) {
            [compute_ setTexture:texture atIndex:binding.slot];
        }
    }

    // A pass can draw into color targets, a depth target or both.
    bool has_target() const {
        return first_target() != nil || depth_ != nullptr;
    }

    // True when the pipeline only writes stream output, which needs no target to draw into.
    bool streams_out() const {
        if (pipeline_ == nullptr) {
            return false;
        }
        const auto* pipeline = static_cast<const MetalPipeline*>(pipeline_.get());
        return (pipeline->geometry != nullptr && pipeline->geometry->stream_output.has_value()) ||
               (pipeline->tessellation != nullptr &&
                pipeline->tessellation->stream_output.has_value());
    }

    // The size of the mip level being rendered to.
    MTLSize target_extent() const {
        id<MTLTexture> texture = nil;
        uint32_t mip = 0;
        for (size_t i = 0; i < targets_.size() && texture == nil; ++i) {
            if (targets_[i] != nullptr) {
                texture = static_cast<MetalTexture*>(targets_[i].get())->texture;
                mip = i < target_slices_.size() ? target_slices_[i].mip : 0;
            }
        }
        if (texture == nil && depth_ != nullptr) {
            texture = static_cast<MetalTexture*>(depth_.get())->texture;
            mip = depth_slice_.mip;
        }
        if (texture == nil) {
            return MTLSizeMake(0, 0, 0);
        }
        return MTLSizeMake(std::max<NSUInteger>(1, texture.width >> mip),
                           std::max<NSUInteger>(1, texture.height >> mip), 1);
    }

    id<MTLTexture> first_target() const {
        for (const auto& t : targets_) {
            if (t != nullptr) {
                return static_cast<MetalTexture*>(t.get())->texture;
            }
        }
        return nil;
    }

    static void draw_rects(id<MTLRenderCommandEncoder> encoder, id<MTLTexture> target,
                           NSUInteger level, const std::vector<backend::ScissorRect>& rects) {
        const NSUInteger width = std::max<NSUInteger>(target.width >> level, 1);
        const NSUInteger height = std::max<NSUInteger>(target.height >> level, 1);
        for (const backend::ScissorRect& r : rects) {
            if (r.x >= width || r.y >= height) {
                continue;
            }
            [encoder
                setScissorRect:MTLScissorRect{r.x, r.y, std::min<NSUInteger>(r.width, width - r.x),
                                              std::min<NSUInteger>(r.height, height - r.y)}];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        }
    }

    void apply(const backend::ClearTarget& clear) {
        end_pass();
        auto* target = static_cast<MetalTexture*>(clear.texture.get());
        // A view in another format, such as the sRGB one of a typeless texture, clears through a
        // texture view: the color is converted to the view's format when it is stored.
        id<MTLTexture> clear_texture = target->texture;
        if (clear.slice.format != 0) {
            const MTLPixelFormat wanted = pixel_format(clear.slice.format);
            if (wanted != MTLPixelFormatInvalid && wanted != clear_texture.pixelFormat &&
                clear_texture.textureType != MTLTextureType3D) {
                clear_texture = [clear_texture
                    newTextureViewWithPixelFormat:wanted
                                      textureType:clear_texture.textureType
                                           levels:NSMakeRange(0, clear_texture.mipmapLevelCount)
                                           slices:NSMakeRange(0, clear_texture.arrayLength)];
            }
        }
        // One pass per layer: a clear covers every layer of the view.
        for (uint32_t i = 0; i < std::max<uint32_t>(clear.slice.layer_count, 1); ++i) {
            MTLRenderPassDescriptor* descriptor = [MTLRenderPassDescriptor renderPassDescriptor];
            descriptor.colorAttachments[0].texture = clear_texture;
            descriptor.colorAttachments[0].level = clear.slice.mip;
            if (target->texture.textureType == MTLTextureType3D) {
                descriptor.colorAttachments[0].depthPlane = clear.slice.layer + i;
            } else {
                descriptor.colorAttachments[0].slice = clear.slice.layer + i;
            }
            descriptor.colorAttachments[0].loadAction =
                clear.rects.empty() ? MTLLoadActionClear : MTLLoadActionLoad;
            descriptor.colorAttachments[0].storeAction = MTLStoreActionStore;
            descriptor.colorAttachments[0].clearColor =
                MTLClearColorMake(clear.color[0], clear.color[1], clear.color[2], clear.color[3]);
            id<MTLRenderCommandEncoder> pass = make_render(descriptor);
            id<MTLRenderPipelineState> fill =
                clear.rects.empty()
                    ? nil
                    : rect_clear_pipeline([submission_.buffer device], clear_texture, true);
            if (fill != nil) {
                const float depth = 0.0f;
                [pass setRenderPipelineState:fill];
                [pass setVertexBytes:&depth length:sizeof depth atIndex:0];
                [pass setFragmentBytes:clear.color length:sizeof clear.color atIndex:0];
                draw_rects(pass, clear_texture, clear.slice.mip, clear.rects);
            }
            [pass endEncoding];
        }
    }

    void apply(const backend::ClearDepth& clear) {
        end_pass();
        id<MTLTexture> depth = static_cast<MetalTexture*>(clear.texture.get())->texture;
        for (uint32_t i = 0; i < std::max<uint32_t>(clear.slice.layer_count, 1); ++i) {
            MTLRenderPassDescriptor* descriptor = [MTLRenderPassDescriptor renderPassDescriptor];
            descriptor.depthAttachment.texture = depth;
            descriptor.depthAttachment.level = clear.slice.mip;
            descriptor.depthAttachment.slice = clear.slice.layer + i;
            const bool whole = clear.rects.empty();
            descriptor.depthAttachment.loadAction =
                clear.clear_depth && whole ? MTLLoadActionClear : MTLLoadActionLoad;
            descriptor.depthAttachment.storeAction = MTLStoreActionStore;
            descriptor.depthAttachment.clearDepth = clear.depth;
            if (has_stencil_plane(depth)) {
                descriptor.stencilAttachment.texture = depth;
                descriptor.stencilAttachment.level = clear.slice.mip;
                descriptor.stencilAttachment.slice = clear.slice.layer + i;
                descriptor.stencilAttachment.loadAction =
                    clear.clear_stencil && whole ? MTLLoadActionClear : MTLLoadActionLoad;
                descriptor.stencilAttachment.storeAction = MTLStoreActionStore;
                descriptor.stencilAttachment.clearStencil = clear.stencil;
            }
            id<MTLRenderCommandEncoder> pass = make_render(descriptor);
            id<MTLRenderPipelineState> fill =
                whole ? nil : rect_clear_pipeline([submission_.buffer device], depth, false);
            if (fill != nil) {
                MTLDepthStencilDescriptor* writes = [[MTLDepthStencilDescriptor alloc] init];
                writes.depthCompareFunction = MTLCompareFunctionAlways;
                writes.depthWriteEnabled = clear.clear_depth;
                if (clear.clear_stencil && has_stencil_plane(depth)) {
                    MTLStencilDescriptor* replace = [[MTLStencilDescriptor alloc] init];
                    replace.stencilCompareFunction = MTLCompareFunctionAlways;
                    replace.depthStencilPassOperation = MTLStencilOperationReplace;
                    writes.frontFaceStencil = replace;
                    writes.backFaceStencil = replace;
                }
                [pass setRenderPipelineState:fill];
                [pass setDepthStencilState:[[submission_.buffer device]
                                               newDepthStencilStateWithDescriptor:writes]];
                [pass setStencilReferenceValue:clear.stencil];
                [pass setVertexBytes:&clear.depth length:sizeof clear.depth atIndex:0];
                draw_rects(pass, depth, clear.slice.mip, clear.rects);
            }
            [pass endEncoding];
        }
    }

    void apply(const backend::SetRenderTargets& set) {
        end_pass();
        targets_ = set.colors;
        target_slices_ = set.color_slices;
        depth_ = set.depth;
        depth_slice_ = set.depth_slice;
    }

    // A render pass without draws whose only job is to resolve the samples.
    void apply(const backend::ResolveTexture& resolve) {
        end_pass();
        MTLRenderPassDescriptor* descriptor = [MTLRenderPassDescriptor renderPassDescriptor];
        descriptor.colorAttachments[0].texture =
            static_cast<MetalTexture*>(resolve.source.get())->texture;
        descriptor.colorAttachments[0].slice = resolve.source_slice;
        descriptor.colorAttachments[0].resolveTexture =
            static_cast<MetalTexture*>(resolve.destination.get())->texture;
        descriptor.colorAttachments[0].resolveSlice = resolve.destination_slice;
        descriptor.colorAttachments[0].resolveLevel = resolve.destination_level;
        descriptor.colorAttachments[0].loadAction = MTLLoadActionLoad;
        descriptor.colorAttachments[0].storeAction = MTLStoreActionStoreAndMultisampleResolve;
        [make_render(descriptor) endEncoding];
    }

    void apply(const backend::SetStencilReference& set) {
        stencil_reference_ = set.value;
        stencil_back_reference_ = set.back_value;
        if (encoder_ != nil) {
            [encoder_ setStencilFrontReferenceValue:stencil_reference_
                                 backReferenceValue:stencil_back_reference_];
        }
    }

    static bool has_stencil_plane(id<MTLTexture> texture) {
        return texture.pixelFormat == MTLPixelFormatDepth32Float_Stencil8;
    }

    void apply(const backend::SetIndexBuffer& set) {
        index_buffer_ = set;
    }

    // A pipeline with a mesh shader is drawn with DispatchMesh only.
    bool vertex_draw_refused() {
        if (!static_cast<MetalPipeline*>(pipeline_.get())->mesh) {
            return false;
        }
        me::log("a vertex draw with a mesh shader pipeline does nothing");
        return true;
    }

    // The root arguments one command of an ExecuteIndirect sets, read by the CPU from the
    // arguments `at` bytes into the buffer: root constants are copied into their block, and a
    // constant buffer view is a GPU address that names a buffer of the program.
    void set_indirect_bindings(const backend::ExecuteIndirect& execute, id<MTLBuffer> arguments,
                               uint64_t at) {
        const auto* base = static_cast<const uint8_t*>(arguments.contents);
        for (const backend::IndirectBinding& binding : execute.bindings) {
            if (binding.kind == backend::IndirectBinding::Kind::Constants) {
                backend::SetConstantBytes set{binding.stages, binding.slot, binding.block};
                for (const backend::IndirectPiece& piece : binding.pieces) {
                    if (at + piece.offset + piece.bytes <= arguments.length &&
                        uint64_t{piece.dest} + piece.bytes <= set.data.size()) {
                        std::memcpy(set.data.data() + piece.dest, base + at + piece.offset,
                                    piece.bytes);
                    }
                }
                apply(set);
                continue;
            }
            uint64_t address = 0;
            if (binding.pieces.empty() || at + binding.pieces[0].offset + 8 > arguments.length) {
                continue;
            }
            std::memcpy(&address, base + at + binding.pieces[0].offset, 8);
            const bool is_vertex = binding.kind == backend::IndirectBinding::Kind::VertexBuffer;
            const bool is_index = binding.kind == backend::IndirectBinding::Kind::IndexBuffer;
            if ((is_vertex || is_index) && at + binding.pieces[0].offset + 16 > arguments.length) {
                continue;
            }
            for (const backend::AddressRange& range : execute.ranges) {
                if (address >= range.address && address - range.address < range.size) {
                    if (is_vertex || is_index) {
                        // The rest of the view: its size, then the stride or the index format.
                        uint32_t rest[2];
                        std::memcpy(rest, base + at + binding.pieces[0].offset + 8, 8);
                        if (is_vertex) {
                            apply(backend::SetVertexBuffer{binding.slot, range.buffer,
                                                           address - range.address, rest[1]});
                        } else {
                            apply(backend::SetIndexBuffer{range.buffer, address - range.address,
                                                          rest[1] == DXGI_FORMAT_R32_UINT});
                        }
                        break;
                    }
                    apply(backend::SetConstantBuffer{binding.stages, binding.slot, range.buffer,
                                                     address - range.address});
                    break;
                }
            }
        }
    }

    // Draws whose arguments the GPU writes cannot size the scratch memory of a geometry shader or a
    // tessellated draw, which is allocated as the draw is encoded. So everything recorded before
    // them runs to its end first, the CPU reads the arguments, and each command is encoded as a
    // direct draw. It costs a wait for the GPU. Returns whether the command was handled here.
    bool indirect_by_waiting(const backend::ExecuteIndirect& execute) {
        using Kind = backend::ExecuteIndirect::Kind;
        const bool dispatch = execute.kind == Kind::Dispatch;
        if (dispatch ? compute_pipeline_ == nullptr
                     : pipeline_ == nullptr ||
                           (execute.kind != Kind::Draw && execute.kind != Kind::DrawIndexed)) {
            return false;
        }
        auto* pipeline = static_cast<MetalPipeline*>(pipeline_.get());
        bool sets_views = false;
        for (const backend::IndirectBinding& binding : execute.bindings) {
            sets_views = sets_views ||
                         binding.kind == backend::IndirectBinding::Kind::VertexBuffer ||
                         binding.kind == backend::IndirectBinding::Kind::IndexBuffer ||
                         binding.kind == backend::IndirectBinding::Kind::RootView;
        }
        if (dispatch ? !sets_views
                     : pipeline->geometry == nullptr && pipeline->tessellation == nullptr &&
                           !sets_views) {
            return false;
        }
        const uint32_t words = dispatch ? 3 : execute.kind == Kind::Draw ? 4 : 5;
        end_pass();
        submission_.settle();
        id<MTLBuffer> arguments = static_cast<MetalBuffer*>(execute.arguments.get())->buffer;
        if (arguments.contents == nullptr) {
            me::log("an indirect draw with a geometry or tessellation shader needs arguments the "
                    "CPU can read");
            return true;
        }
        uint32_t count = execute.max_count;
        if (execute.count != nullptr) {
            id<MTLBuffer> counts = static_cast<MetalBuffer*>(execute.count.get())->buffer;
            if (counts.contents == nullptr || execute.count_offset + 4 > counts.length) {
                return true;
            }
            uint32_t actual;
            std::memcpy(&actual,
                        static_cast<const uint8_t*>(counts.contents) + execute.count_offset, 4);
            count = std::min(count, actual);
        }
        for (uint32_t i = 0; i < count; ++i) {
            const uint64_t command = execute.offset + uint64_t{i} * execute.stride;
            const uint64_t at = command + execute.draw_offset;
            if (at + uint64_t{words} * 4 > arguments.length) {
                break;
            }
            set_indirect_bindings(execute, arguments, command);
            uint32_t v[5] = {};
            std::memcpy(v, static_cast<const uint8_t*>(arguments.contents) + at, words * 4);
            if (dispatch) {
                apply(backend::Dispatch{v[0], v[1], v[2]});
            } else if (execute.kind == Kind::Draw) {
                apply(backend::Draw{v[0], v[1], v[2], v[3]});
            } else {
                apply(backend::DrawIndexed{v[0], v[1], v[2], static_cast<int32_t>(v[3]), v[4]});
            }
        }
        return true;
    }

    // A ray dispatch whose description the GPU writes: the CPU reads it once what came before has
    // run, finds the tables by address, and launches each as a direct dispatch.
    void indirect_rays(const backend::ExecuteIndirect& execute) {
        if (compute_pipeline_ == nullptr) {
            return;
        }
        end_pass();
        submission_.settle();
        id<MTLBuffer> arguments = static_cast<MetalBuffer*>(execute.arguments.get())->buffer;
        if (arguments.contents == nullptr) {
            me::log("an indirect ray dispatch needs arguments the CPU can read");
            return;
        }
        uint32_t count = execute.max_count;
        if (execute.count != nullptr) {
            id<MTLBuffer> counts = static_cast<MetalBuffer*>(execute.count.get())->buffer;
            if (counts.contents == nullptr || execute.count_offset + 4 > counts.length) {
                return;
            }
            uint32_t actual;
            std::memcpy(&actual,
                        static_cast<const uint8_t*>(counts.contents) + execute.count_offset, 4);
            count = std::min(count, actual);
        }
        // D3D12_DISPATCH_RAYS_DESC: the ray generation record's address and size, then three
        // tables (address, size, stride), then the size of the launch.
        struct Description {
            uint64_t raygen_address, raygen_size;
            uint64_t miss_address, miss_size, miss_stride;
            uint64_t hit_address, hit_size, hit_stride;
            uint64_t callable_address, callable_size, callable_stride;
            uint32_t width, height, depth;
        };
        for (uint32_t i = 0; i < count; ++i) {
            const uint64_t command = execute.offset + uint64_t{i} * execute.stride;
            const uint64_t at = command + execute.draw_offset;
            if (at + 100 > arguments.length) {
                break;
            }
            set_indirect_bindings(execute, arguments, command);
            Description d{};
            std::memcpy(&d, static_cast<const uint8_t*>(arguments.contents) + at, 100);
            backend::DispatchRays rays;
            rays.width = d.width;
            rays.height = d.height;
            rays.depth = d.depth;
            rays.ranges = execute.ranges;
            rays.resource_heap_low = execute.resource_heap_low;
            rays.sampler_heap_low = execute.sampler_heap_low;
            rays.descriptor_size = execute.descriptor_size;
            const auto resolve = [&](uint64_t address, uint64_t stride, backend::ShaderTable* t) {
                if (address == 0) {
                    return true;
                }
                for (const backend::AddressRange& range : execute.ranges) {
                    if (address >= range.address && address - range.address < range.size) {
                        t->buffer = range.buffer;
                        t->offset = address - range.address;
                        t->stride = stride;
                        return true;
                    }
                }
                return false;
            };
            if (d.width == 0 || d.height == 0 || d.depth == 0 ||
                !resolve(d.raygen_address, 0, &rays.raygen) ||
                !resolve(d.miss_address, d.miss_stride, &rays.miss) ||
                !resolve(d.hit_address, d.hit_stride, &rays.hit) ||
                !resolve(d.callable_address, d.callable_stride, &rays.callable)) {
                me::log("an indirect ray dispatch names a table outside the program's buffers");
                continue;
            }
            apply(rays);
        }
    }

    // A mesh dispatch whose arguments the GPU reads.
    void dispatch_mesh_indirect(id<MTLBuffer> arguments, uint64_t offset) {
        auto* p = static_cast<MetalPipeline*>(pipeline_.get());
        if (p == nullptr || !p->mesh || !has_target()) {
            return;
        }
        if (@available(macOS 13.0, *)) {
            [draw_pass() drawMeshThreadgroupsWithIndirectBuffer:arguments
                                           indirectBufferOffset:offset
                                    threadsPerObjectThreadgroup:p->object ? p->object_threads
                                                                          : MTLSizeMake(1, 1, 1)
                                      threadsPerMeshThreadgroup:p->mesh_threads];
        }
    }

    void apply(const backend::DrawIndexed& draw) {
        count_draw(draw.index_count, draw.instance_count);
        if (pipeline_ == nullptr || (!has_target() && !streams_out()) || !index_buffer_ ||
            vertex_draw_refused()) {
            return;
        }
        if (static_cast<MetalPipeline*>(pipeline_.get())->tessellation != nullptr) {
            draw_tessellated(draw.index_count, draw.instance_count, 0, draw.first_instance, &draw);
            return;
        }
        if (patch_points_ != 0) {
            me::log("a patch list is drawn with a pipeline that has no hull and domain shaders");
            return;
        }
        if (static_cast<MetalPipeline*>(pipeline_.get())->geometry != nullptr) {
            draw_geometry(draw.index_count, draw.instance_count, 0, draw.first_instance, &draw);
            return;
        }
        const NSUInteger size = index_buffer_->wide ? 4 : 2;
        if (!static_cast<MetalPipeline*>(pipeline_.get())->view_layers.empty() && !predicate_) {
            for_each_view([&](id<MTLRenderCommandEncoder> encoder) {
                [encoder
                    drawIndexedPrimitives:topology_
                               indexCount:draw.index_count
                                indexType:index_buffer_->wide ? MTLIndexTypeUInt32
                                                              : MTLIndexTypeUInt16
                              indexBuffer:static_cast<MetalBuffer*>(index_buffer_->buffer.get())
                                              ->buffer
                        indexBufferOffset:index_buffer_->offset + draw.first_index * size
                            instanceCount:draw.instance_count
                               baseVertex:draw.base_vertex
                             baseInstance:draw.first_instance];
            });
            return;
        }
        if (predicate_) {
            const uint32_t words[5] = {draw.index_count, draw.instance_count, draw.first_index,
                                       static_cast<uint32_t>(draw.base_vertex),
                                       draw.first_instance};
            id<MTLBuffer> arguments = predicated_arguments(words, 5);
            if (arguments != nil) {
                [draw_pass()
                    drawIndexedPrimitives:topology_
                                indexType:index_buffer_->wide ? MTLIndexTypeUInt32
                                                              : MTLIndexTypeUInt16
                              indexBuffer:static_cast<MetalBuffer*>(index_buffer_->buffer.get())
                                              ->buffer
                        indexBufferOffset:index_buffer_->offset
                           indirectBuffer:arguments
                     indirectBufferOffset:0];
            }
            return;
        }
        [draw_pass()
            drawIndexedPrimitives:topology_
                       indexCount:draw.index_count
                        indexType:index_buffer_->wide ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16
                      indexBuffer:static_cast<MetalBuffer*>(index_buffer_->buffer.get())->buffer
                indexBufferOffset:index_buffer_->offset + draw.first_index * size
                    instanceCount:draw.instance_count
                       baseVertex:draw.base_vertex
                     baseInstance:draw.first_instance];
    }

    // Binds the arrays a shader that indexes the descriptor heaps reads, and tells the GPU to keep
    // what they point at resident.
    template <typename Bind, typename Use>
    void bind_heap_arrays(const std::vector<backend::HeapArraySpec>& specs, Bind bind, Use use) {
        for (const backend::HeapArraySpec& spec : specs) {
            const auto& snapshot = spec.kind == backend::HeapArraySpec::Kind::Sampler
                                       ? heaps_.samplers
                                       : heaps_.resources;
            if (snapshot == nullptr) {
                continue;
            }
            const auto& array = static_cast<MetalDescriptorSnapshot*>(snapshot.get())->array(spec);
            bind(array.buffer, spec.slot);
            if (!array.resources.empty()) {
                use(array);
            }
        }
    }

    MTLRenderStages vertex_stages() {
        if (@available(macOS 13.0, *)) {
            if (static_cast<MetalPipeline*>(pipeline_.get())->mesh) {
                return MTLRenderStageMesh;
            }
        }
        return MTLRenderStageVertex;
    }

    void bind_render_heaps() {
        auto* p = static_cast<MetalPipeline*>(pipeline_.get());
        if (p == nullptr || encoder_ == nil ||
            (p->vertex_heap.empty() && p->fragment_heap.empty() && p->object_heap.empty())) {
            return;
        }
        const auto use = [this](MTLRenderStages stages) {
            return [this, stages](const MetalDescriptorSnapshot::Array& array) {
                [encoder_ useResources:array.resources.data()
                                 count:array.resources.size()
                                 usage:MTLResourceUsageRead |
                                       (array.written ? MTLResourceUsageWrite : 0)stages:stages];
            };
        };
        bind_heap_arrays(
            p->vertex_heap,
            [this](id<MTLBuffer> buffer, uint32_t slot) {
                vertex_buffer(encoder_, buffer, 0, slot);
            },
            use(vertex_stages()));
        bind_heap_arrays(
            p->fragment_heap,
            [this](id<MTLBuffer> buffer, uint32_t slot) {
                [encoder_ setFragmentBuffer:buffer offset:0 atIndex:slot];
            },
            use(MTLRenderStageFragment));
        if (p->object) {
            object_stage(encoder_, [&] {
                bind_heap_arrays(
                    p->object_heap,
                    [this](id<MTLBuffer> buffer, NSUInteger slot) {
                        [encoder_ setObjectBuffer:buffer offset:0 atIndex:slot];
                    },
                    use(MTLRenderStageObject));
            });
        }
    }

    void bind_compute_heaps() {
        auto* p = static_cast<MetalComputePipeline*>(compute_pipeline_.get());
        if (p == nullptr || compute_ == nil || p->heap.empty()) {
            return;
        }
        bind_heap_arrays(
            p->heap,
            [this](id<MTLBuffer> buffer, uint32_t slot) {
                [compute_ setBuffer:buffer offset:0 atIndex:slot];
            },
            [this](const MetalDescriptorSnapshot::Array& array) {
                [compute_ useResources:array.resources.data()
                                 count:array.resources.size()
                                 usage:MTLResourceUsageRead |
                                       (array.written ? MTLResourceUsageWrite : 0)];
            });
    }

    void apply(const backend::SetDescriptorHeaps& set) {
        heaps_ = set;
        if (encoder_ != nil && !pipeline_changed_) {
            bind_render_heaps();
        }
        bind_compute_heaps();
    }

    void apply(const backend::SetPipeline& set) {
        if (dynamic_cast<MetalComputePipeline*>(set.pipeline.get()) != nullptr) {
            compute_pipeline_ = set.pipeline;
            if (compute_ != nil) {
                [compute_ setComputePipelineState:static_cast<MetalComputePipeline*>(
                                                      compute_pipeline_.get())
                                                      ->state];
                bind_compute_heaps();
                bind_compute_own_samplers();
            }
            return;
        }
        // Applied at the next draw: the render targets may change first, and Metal checks a
        // pipeline against the pass it is set in.
        pipeline_ = set.pipeline;
        pipeline_changed_ = true;
    }

    void apply(const backend::SetBlendFactor& set) {
        blend_factor_ = set;
        if (encoder_ != nil) {
            apply_blend_factor();
        }
    }

    void apply_blend_factor() {
        [encoder_ setBlendColorRed:blend_factor_.color[0]
                             green:blend_factor_.color[1]
                              blue:blend_factor_.color[2]
                             alpha:blend_factor_.color[3]];
    }

    // Of the registers in the mask, those with an R11G11B10 view bound.
    uint32_t packed_views(uint32_t loads) const {
        uint32_t packed = 0;
        for (uint32_t reg = 0; reg < kMaxUavTextures; ++reg) {
            if ((loads & (1U << reg)) == 0) {
                continue;
            }
            const auto found = textures_.find(key_of(kUavTextureBase + reg, 4));
            if (found == textures_.end()) {
                continue;
            }
            const backend::SetTexture& binding = found->second;
            const bool r11g11b10 =
                binding.format == DXGI_FORMAT_R11G11B10_FLOAT ||
                (binding.format == 0 && binding.buffer == nullptr &&
                 static_cast<MetalTexture*>(binding.texture.get())->texture.pixelFormat ==
                     MTLPixelFormatRG11B10Float);
            if (r11g11b10) {
                packed |= 1U << reg;
            }
        }
        return packed;
    }

    // Binds those views as R32_UINT for a repacked shader, or as themselves again.
    void bind_packed(uint32_t packed, bool as_words) {
        for (uint32_t reg = 0; reg < kMaxUavTextures; ++reg) {
            if ((packed & (1U << reg)) != 0) {
                backend::SetTexture binding = textures_.at(key_of(kUavTextureBase + reg, 4));
                if (as_words) {
                    binding.format = DXGI_FORMAT_R32_UINT;
                }
                apply_texture(binding);
            }
        }
    }

    // Runs a dispatch with the counters the shader uses bound around it. The function gets the
    // encoder and the thread group size.
    template <typename Run> void run_dispatch(Run run) {
        if (compute_pipeline_ == nullptr) {
            return;
        }
        auto* pipeline = static_cast<MetalComputePipeline*>(compute_pipeline_.get());
        // Every counter the shader uses has to be bound, or it would write through nothing.
        for (uint32_t reg = 0; reg <= kUavCounterTop; ++reg) {
            if ((pipeline->counters & (1U << reg)) == 0) {
                continue;
            }
            const auto found = constant_buffers_.find(key_of(reg, 4));
            if (found == constant_buffers_.end() || found->second.counter == nullptr) {
                me::log("a dispatch was skipped: no counter is bound for register u" +
                        std::to_string(reg));
                return;
            }
        }
        // Views the shader loads from that Metal cannot load and store in their own format.
        const uint32_t packed = packed_views(pipeline->uav_loads);
        id<MTLComputePipelineState> packed_state = nil;
        if (packed != 0) {
            packed_state = pipeline->packed_state(packed);
            if (packed_state == nil) {
                return;
            }
        }
        id<MTLComputeCommandEncoder> encoder = compute();
        if (packed_state != nil) {
            [encoder setComputePipelineState:packed_state];
            bind_packed(packed, true);
        }
        bind_views(pipeline->views, 4,
                   [encoder](id<MTLBuffer> buffer, uint64_t offset, NSUInteger slot) {
                       [encoder setBuffer:buffer offset:offset atIndex:slot];
                   });
        // Counters borrow a buffer slot for this dispatch only.
        for (uint32_t reg = 0; reg <= kUavCounterTop; ++reg) {
            if ((pipeline->counters & (1U << reg)) != 0) {
                const auto& binding = constant_buffers_.at(key_of(reg, 4));
                [encoder setBuffer:static_cast<MetalBuffer*>(binding.counter.get())->buffer
                            offset:binding.counter_offset
                           atIndex:kUavCounterTop - reg];
            }
        }
        run(encoder, pipeline->threads);
        for (uint32_t reg = 0; reg <= kUavCounterTop; ++reg) {
            if ((pipeline->counters & (1U << reg)) != 0) {
                const auto found = constant_buffers_.find(key_of(kUavCounterTop - reg, 4));
                if (found != constant_buffers_.end()) {
                    apply_compute_buffer(found->second);
                }
            }
        }
        // The next dispatch may use another shader, which sees these views as they are.
        if (packed_state != nil) {
            bind_packed(packed, false);
            [encoder setComputePipelineState:pipeline->state];
        }
    }

    void apply(const backend::Dispatch& dispatch) {
        if (stats_slots_ != nullptr && compute_pipeline_ != nullptr) {
            const MTLSize group =
                static_cast<MetalComputePipeline*>(compute_pipeline_.get())->threads;
            stats_[10] += uint64_t{dispatch.x} * dispatch.y * dispatch.z * group.width *
                          group.height * group.depth; // CSInvocations
        }
        if (predicate_) {
            if (compute_pipeline_ == nullptr) {
                return;
            }
            const uint32_t words[3] = {dispatch.x, dispatch.y, dispatch.z};
            id<MTLBuffer> arguments = predicated_arguments(words, 3);
            if (arguments != nil) {
                run_dispatch([&](id<MTLComputeCommandEncoder> encoder, MTLSize threads) {
                    [encoder dispatchThreadgroupsWithIndirectBuffer:arguments
                                               indirectBufferOffset:0
                                              threadsPerThreadgroup:threads];
                });
            }
            return;
        }
        run_dispatch([&](id<MTLComputeCommandEncoder> encoder, MTLSize threads) {
            [encoder dispatchThreadgroups:MTLSizeMake(dispatch.x, dispatch.y, dispatch.z)
                    threadsPerThreadgroup:threads];
        });
    }

    // A ray tracing launch: the kernel of the pipeline, started for every ray generation shader
    // the launch asks for, with the shader tables' addresses and the size of the launch.
    void apply(const backend::DispatchRays& rays) {
        if (compute_pipeline_ == nullptr) {
            return;
        }
        RayTracingArguments args{};
        const auto address_of = [](const backend::ShaderTable& table) -> uint64_t {
            return table.buffer == nullptr
                       ? 0
                       : static_cast<MetalBuffer*>(table.buffer.get())->buffer.gpuAddress +
                             table.offset;
        };
        args.raygen_record = address_of(rays.raygen);
        args.miss_table = address_of(rays.miss);
        args.hit_table = address_of(rays.hit);
        args.callable_table = address_of(rays.callable);
        args.miss_stride = static_cast<uint32_t>(rays.miss.stride);
        args.hit_stride = static_cast<uint32_t>(rays.hit.stride);
        args.callable_stride = static_cast<uint32_t>(rays.callable.stride);
        args.width = rays.width;
        args.height = rays.height;
        args.depth = rays.depth;
        args.resource_heap_low = rays.resource_heap_low;
        args.sampler_heap_low = rays.sampler_heap_low;
        args.descriptor_size = rays.descriptor_size;
        run_dispatch([&](id<MTLComputeCommandEncoder> encoder, MTLSize threads) {
            // A launch with no top level structure bound has no hit group offsets to read; no ray
            // can hit anything, so what the address points at is never read.
            if (scene_hit_offsets_ != nil) {
                args.scene_table = scene_hit_offsets_.gpuAddress;
                [encoder useResource:scene_hit_offsets_ usage:MTLResourceUsageRead];
            }
            // Root descriptors in the records are addresses of the program's: the kernel finds the
            // buffer each is in, and the GPU's address of it, in this table, and the buffers have
            // to be resident for it to read or write them.
            if (!rays.ranges.empty()) {
                struct Entry {
                    uint64_t address, size, real;
                };
                std::vector<Entry> entries;
                for (const backend::AddressRange& range : rays.ranges) {
                    id<MTLBuffer> buffer =
                        range.buffer == nullptr
                            ? nil
                            : static_cast<MetalBuffer*>(range.buffer.get())->buffer;
                    if (buffer == nil) {
                        continue;
                    }
                    entries.push_back({range.address, range.size, buffer.gpuAddress});
                    [encoder useResource:buffer usage:MTLResourceUsageRead | MTLResourceUsageWrite];
                }
                if (!entries.empty()) {
                    id<MTLBuffer> table = [[submission_.buffer device]
                        newBufferWithBytes:entries.data()
                                    length:entries.size() * sizeof(Entry)
                                   options:MTLResourceStorageModeShared];
                    [encoder useResource:table usage:MTLResourceUsageRead];
                    args.address_count = static_cast<uint32_t>(entries.size());
                    args.address_table = table.gpuAddress;
                }
            }
            for (const backend::ShaderTable* table :
                 {&rays.raygen, &rays.miss, &rays.hit, &rays.callable}) {
                if (table->buffer != nullptr) {
                    [encoder useResource:static_cast<MetalBuffer*>(table->buffer.get())->buffer
                                   usage:MTLResourceUsageRead];
                }
            }
            // A buffer and not bytes: the kernel's compiler cannot tell that it never writes to
            // this one, and Metal refuses to bind bytes to a binding that could be written.
            [encoder setBuffer:[[submission_.buffer device]
                                   newBufferWithBytes:&args
                                               length:sizeof args
                                              options:MTLResourceStorageModeShared]
                        offset:0
                       atIndex:kRayTracingBuffer];
            const auto groups = [](uint32_t count, NSUInteger per_group) {
                return (count + per_group - 1) / per_group;
            };
            [encoder dispatchThreadgroups:MTLSizeMake(groups(rays.width, threads.width),
                                                      groups(rays.height, threads.height),
                                                      groups(rays.depth, threads.depth))
                    threadsPerThreadgroup:threads];
        });
    }

    // With a count buffer, the arguments are first copied with the commands past the count zeroed.
    // Returns the buffer to read from and updates the offset and stride to match, or nil.
    id<MTLBuffer> counted_arguments(const backend::ExecuteIndirect& execute, uint32_t words,
                                    uint64_t* offset, uint32_t* stride) {
        const ClearKernels* kernels = clear_kernels([submission_.buffer device]);
        if (kernels == nullptr || kernels->gate == nil) {
            return nil;
        }
        const uint64_t total = uint64_t{execute.max_count} * words;
        id<MTLBuffer> result =
            [[submission_.buffer device] newBufferWithLength:total * 4
                                                     options:MTLResourceStorageModePrivate];
        if (result == nil) {
            return nil;
        }
        end_pass();
        id<MTLComputeCommandEncoder> encoder = make_compute();
        [encoder setComputePipelineState:kernels->gate];
        [encoder setBuffer:static_cast<MetalBuffer*>(execute.arguments.get())->buffer
                    offset:execute.offset
                   atIndex:0];
        [encoder setBuffer:result offset:0 atIndex:1];
        [encoder setBuffer:static_cast<MetalBuffer*>(execute.count.get())->buffer
                    offset:execute.count_offset
                   atIndex:2];
        const uint32_t args[3] = {execute.max_count, words, execute.stride / 4};
        [encoder setBytes:args length:sizeof args atIndex:3];
        [encoder dispatchThreads:MTLSizeMake(total, 1, 1)
            threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
        [encoder endEncoding];
        *offset = 0;
        *stride = words * 4;
        return result;
    }

    // An ExecuteIndirect whose commands set root arguments first. A compute pass gathers the
    // arguments of every command (see gather_commands), then each command binds its slot of the
    // staging buffer and runs its indirect draw or dispatch.
    void apply_bound(const backend::ExecuteIndirect& execute, uint32_t words) {
        using Kind = backend::ExecuteIndirect::Kind;
        const bool compute = execute.kind == Kind::Dispatch;
        const ClearKernels* kernels = clear_kernels([submission_.buffer device]);
        if (kernels == nullptr || kernels->gather == nil) {
            return;
        }
        const auto& declared =
            compute ? static_cast<MetalComputePipeline*>(compute_pipeline_.get())->constant_bytes
                    : static_cast<MetalPipeline*>(pipeline_.get())->constant_bytes;
        struct Op {
            uint32_t kind, src, dst, bytes, init;
        };
        std::vector<Op> ops;
        std::vector<uint8_t> initial(16, 0);
        std::vector<uint32_t> where(execute.bindings.size(), 0);
        uint32_t slot_bytes = 0;
        for (size_t k = 0; k < execute.bindings.size(); ++k) {
            const auto& binding = execute.bindings[k];
            uint32_t extent = 16;
            if (binding.kind == backend::IndirectBinding::Kind::Constants) {
                extent = static_cast<uint32_t>(binding.block.size());
                const uint32_t init = static_cast<uint32_t>(initial.size());
                initial.insert(initial.end(), binding.block.begin(), binding.block.end());
                ops.push_back({0, 0, slot_bytes, extent, init});
                for (const auto& piece : binding.pieces) {
                    ops.push_back({1, piece.offset / 4, slot_bytes + piece.dest, piece.bytes, 0});
                }
            } else {
                for (const auto& [reg, bytes] : declared) {
                    if (reg == binding.reg) {
                        extent = std::max(extent, (bytes + 15) / 16 * 16);
                    }
                }
                ops.push_back({2, binding.pieces.empty() ? 0 : binding.pieces[0].offset / 4,
                               slot_bytes, extent, 0});
            }
            where[k] = slot_bytes;
            slot_bytes += (extent + 255) / 256 * 256;
        }
        id<MTLDevice> device = [submission_.buffer device];
        const uint64_t staged = uint64_t{execute.max_count} * slot_bytes;
        id<MTLBuffer> staging = [device newBufferWithLength:staged
                                                    options:MTLResourceStorageModePrivate];
        id<MTLBuffer> draws = [device newBufferWithLength:uint64_t{execute.max_count} * words * 4
                                                  options:MTLResourceStorageModePrivate];
        struct Range {
            uint64_t base, size, real;
        };
        std::vector<Range> ranges;
        for (const auto& range : execute.ranges) {
            ranges.push_back({range.address, range.size,
                              static_cast<MetalBuffer*>(range.buffer.get())->buffer.gpuAddress});
        }
        if (ranges.empty()) {
            ranges.push_back({0, 0, 0});
        }
        if (staging == nil || draws == nil) {
            return;
        }
        id<MTLBuffer> source = static_cast<MetalBuffer*>(execute.arguments.get())->buffer;
        id<MTLBuffer> count = execute.count != nullptr
                                  ? static_cast<MetalBuffer*>(execute.count.get())->buffer
                                  : staging;
        const uint32_t args[8] = {execute.max_count,
                                  execute.stride / 4,
                                  execute.draw_offset / 4,
                                  words,
                                  slot_bytes,
                                  static_cast<uint32_t>(ops.size()),
                                  static_cast<uint32_t>(execute.ranges.size()),
                                  execute.count != nullptr ? 1u : 0u};
        end_pass();
        id<MTLComputeCommandEncoder> encoder = make_compute();
        [encoder setComputePipelineState:kernels->gather];
        [encoder setBuffer:source offset:execute.offset atIndex:0];
        [encoder setBuffer:staging offset:0 atIndex:1];
        [encoder setBuffer:draws offset:0 atIndex:2];
        [encoder setBuffer:count
                    offset:execute.count != nullptr ? execute.count_offset : 0
                   atIndex:3];
        [encoder setBytes:args length:sizeof args atIndex:4];
        // These can be larger than setBytes takes.
        const auto upload = [&](const void* data, size_t size, NSUInteger index) {
            [encoder setBuffer:[device newBufferWithBytes:data
                                                   length:size
                                                  options:MTLResourceStorageModeShared]
                        offset:0
                       atIndex:index];
        };
        upload(ops.data(), ops.size() * sizeof(Op), 5);
        upload(ranges.data(), ranges.size() * sizeof(Range), 6);
        upload(initial.data(), initial.size(), 7);
        for (const auto& range : execute.ranges) {
            [encoder useResource:static_cast<MetalBuffer*>(range.buffer.get())->buffer
                           usage:MTLResourceUsageRead];
        }
        [encoder dispatchThreads:MTLSizeMake(execute.max_count, 1, 1)
            threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
        [encoder endEncoding];

        for (uint32_t i = 0; i < execute.max_count; ++i) {
            const uint64_t at = uint64_t{i} * words * 4;
            const auto bind = [&](size_t k) { return uint64_t{i} * slot_bytes + where[k]; };
            if (compute) {
                run_dispatch([&](id<MTLComputeCommandEncoder> pass, MTLSize threads) {
                    for (size_t k = 0; k < execute.bindings.size(); ++k) {
                        [pass setBuffer:staging offset:bind(k) atIndex:execute.bindings[k].slot];
                    }
                    [pass dispatchThreadgroupsWithIndirectBuffer:draws
                                            indirectBufferOffset:at
                                           threadsPerThreadgroup:threads];
                });
                continue;
            }
            id<MTLRenderCommandEncoder> pass = draw_pass();
            for (size_t k = 0; k < execute.bindings.size(); ++k) {
                const auto& binding = execute.bindings[k];
                if ((binding.stages & 1) != 0) {
                    [pass setVertexBuffer:staging offset:bind(k) atIndex:binding.slot];
                }
                if ((binding.stages & 2) != 0) {
                    [pass setFragmentBuffer:staging offset:bind(k) atIndex:binding.slot];
                }
                if ((binding.stages & 128) != 0) {
                    object_stage(pass, [&] {
                        [pass setMeshBuffer:staging offset:bind(k) atIndex:binding.slot];
                    });
                }
                if ((binding.stages & 256) != 0) {
                    object_stage(pass, [&] {
                        [pass setObjectBuffer:staging offset:bind(k) atIndex:binding.slot];
                    });
                }
            }
            if (execute.kind == Kind::DispatchMesh) {
                dispatch_mesh_indirect(draws, at);
            } else if (execute.kind == Kind::Draw) {
                [pass drawPrimitives:topology_ indirectBuffer:draws indirectBufferOffset:at];
            } else {
                const MTLIndexType type =
                    index_buffer_->wide ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16;
                [pass drawIndexedPrimitives:topology_
                                  indexType:type
                                indexBuffer:static_cast<MetalBuffer*>(index_buffer_->buffer.get())
                                                ->buffer
                          indexBufferOffset:index_buffer_->offset
                             indirectBuffer:draws
                       indirectBufferOffset:at];
            }
        }
    }

    void apply(const backend::ExecuteIndirect& execute) {
        using Kind = backend::ExecuteIndirect::Kind;
        if (execute.kind == Kind::DispatchRays) {
            indirect_rays(execute);
            return;
        }
        const bool draws = execute.kind != Kind::Dispatch;
        if (draws ? pipeline_ == nullptr || !has_target() : compute_pipeline_ == nullptr) {
            return;
        }
        const bool mesh = execute.kind == Kind::DispatchMesh;
        bool sets_views = false;
        for (const backend::IndirectBinding& binding : execute.bindings) {
            sets_views = sets_views ||
                         binding.kind == backend::IndirectBinding::Kind::VertexBuffer ||
                         binding.kind == backend::IndirectBinding::Kind::IndexBuffer ||
                         binding.kind == backend::IndirectBinding::Kind::RootView;
        }
        if ((execute.kind == Kind::DrawIndexed && !index_buffer_ && !sets_views) ||
            (draws && !mesh && vertex_draw_refused())) {
            return;
        }
        if (((draws && !mesh) || !draws) && indirect_by_waiting(execute)) {
            return;
        }
        uint32_t words = 3;
        if (execute.kind == Kind::Draw) {
            words = 4;
        } else if (execute.kind == Kind::DrawIndexed) {
            words = 5;
        }
        if (!execute.bindings.empty()) {
            apply_bound(execute, words);
            return;
        }
        uint64_t offset = execute.offset;
        uint32_t stride = execute.stride;
        id<MTLBuffer> arguments = static_cast<MetalBuffer*>(execute.arguments.get())->buffer;
        if (execute.count != nullptr) {
            arguments = counted_arguments(execute, words, &offset, &stride);
            if (arguments == nil) {
                return;
            }
        }
        for (uint32_t i = 0; i < execute.max_count; ++i) {
            const uint64_t at = offset + uint64_t{i} * stride;
            if (execute.kind == Kind::DispatchMesh) {
                dispatch_mesh_indirect(arguments, at);
            } else if (execute.kind == Kind::Draw) {
                [draw_pass() drawPrimitives:topology_
                             indirectBuffer:arguments
                       indirectBufferOffset:at];
            } else if (execute.kind == Kind::DrawIndexed) {
                const MTLIndexType type =
                    index_buffer_->wide ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16;
                id<MTLBuffer> indices =
                    static_cast<MetalBuffer*>(index_buffer_->buffer.get())->buffer;
                [draw_pass() drawIndexedPrimitives:topology_
                                         indexType:type
                                       indexBuffer:indices
                                 indexBufferOffset:index_buffer_->offset
                                    indirectBuffer:arguments
                              indirectBufferOffset:at];
            } else {
                run_dispatch([&](id<MTLComputeCommandEncoder> encoder, MTLSize threads) {
                    [encoder dispatchThreadgroupsWithIndirectBuffer:arguments
                                               indirectBufferOffset:at
                                              threadsPerThreadgroup:threads];
                });
            }
        }
    }

    void apply(const backend::ResetState&) {
        end_pass();
        predicate_.reset();
        query_.reset();
        targets_.clear();
        target_slices_.clear();
        depth_.reset();
        depth_slice_ = {};
        index_buffer_.reset();
        so_targets_ = {};
        for (auto& query : so_queries_) {
            query.slots.reset();
        }
        view_mask_ = 0xffffffff;
        pipeline_.reset();
        compute_pipeline_.reset();
        pipeline_changed_ = false;
        blend_factor_ = kWhite;
        stencil_reference_ = 0;
        stencil_back_reference_ = 0;
        viewport_.reset();
        scissor_.reset();
        topology_ = MTLPrimitiveTypeTriangle;
        patch_points_ = 0;
        vertex_buffers_.clear();
        constant_buffers_.clear();
        constant_bytes_.clear();
        samplers_.clear();
        textures_.clear();
        heaps_ = {};
    }

    void apply(const backend::SetViewport& set) {
        viewport_ = set;
        if (encoder_ != nil) {
            apply_viewport();
        }
    }

    void apply(const backend::SetScissor& set) {
        scissor_ = set;
        if (encoder_ != nil) {
            apply_scissor();
        }
    }

    void apply(const backend::SetTopology& set) {
        topology_ = primitive_type(set.d3d_topology);
        d3d_topology_ = set.d3d_topology;
        patch_points_ =
            set.d3d_topology >= 33 && set.d3d_topology <= 64 ? set.d3d_topology - 32 : 0;
    }

    void apply(const backend::SetVertexBuffer& set) {
        vertex_buffers_[set.slot] = set;
        if (encoder_ != nil) {
            apply_vertex_buffer(set);
        }
    }

    // Bindings are kept per stage, so a later binding of one stage replaces an earlier one that
    // covered several, and the order is the same when a pass restarts and they are applied again.
    template <typename Binding, typename Fn> static void per_stage(const Binding& set, Fn&& fn) {
        for (const uint32_t stage : {1u, 2u, 4u, 8u, 16u, 32u, 64u, 128u, 256u}) {
            if ((set.stages & stage) != 0) {
                Binding one = set;
                one.stages = stage;
                fn(one);
            }
        }
    }

    static uint32_t key_of(uint32_t slot, uint32_t stage) {
        return slot | (stage << 8);
    }

    void apply(const backend::SetSampler& set) {
        per_stage(set, [this](const backend::SetSampler& one) {
            samplers_[key_of(one.slot, one.stages)] = one;
            if (encoder_ != nil) {
                apply_sampler(one);
            }
            if (compute_ != nil && one.stages == 4) {
                [compute_ setSamplerState:static_cast<MetalSampler*>(one.sampler.get())->sampler
                                  atIndex:one.slot];
            }
        });
    }

    void apply(const backend::SetConstantBytes& set) {
        per_stage(set, [this](const backend::SetConstantBytes& one) {
            const uint32_t key = key_of(one.slot, one.stages);
            constant_buffers_.erase(key);
            constant_bytes_[key] = one;
            if (encoder_ != nil) {
                apply_constant_bytes(one);
            }
            if (compute_ != nil && one.stages == 4) {
                apply_compute_bytes(one);
            }
        });
    }

    void apply(const backend::SetConstantBuffer& set) {
        per_stage(set, [this](const backend::SetConstantBuffer& one) {
            const uint32_t key = key_of(one.slot, one.stages);
            constant_bytes_.erase(key);
            constant_buffers_[key] = one;
            if (encoder_ != nil) {
                apply_constant_buffer(one);
            }
            if (compute_ != nil && one.stages == 4) {
                apply_compute_buffer(one);
            }
        });
    }

    void apply(const backend::SetTexture& set) {
        per_stage(set, [this](const backend::SetTexture& one) {
            textures_[key_of(one.slot, one.stages)] = one;
            if (encoder_ != nil || compute_ != nil) {
                apply_texture(one);
            }
        });
    }

    void apply(const backend::SetViewInstanceMask& set) {
        view_mask_ = set.mask;
    }

    // Draws a pipeline with view instancing: the draw once for each view that is on, with the view
    // number and the layer of the view in the buffer both its shaders read.
    template <typename Draw> void for_each_view(const Draw& draw) {
        auto* pipeline = static_cast<MetalPipeline*>(pipeline_.get());
        id<MTLRenderCommandEncoder> encoder = draw_pass();
        for (uint32_t view = 0; view < pipeline->view_layers.size(); ++view) {
            if (pipeline->view_masking && ((view_mask_ >> view) & 1) == 0) {
                continue;
            }
            const uint32_t value = (pipeline->view_layers[view] << 16) | view;
            [encoder setVertexBytes:&value length:sizeof(value) atIndex:kViewInstanceBuffer];
            [encoder setFragmentBytes:&value length:sizeof(value) atIndex:kViewInstanceBuffer];
            draw(encoder);
        }
    }

    void apply(const backend::BeginStreamOutputQuery& begin) {
        end_pass();
        // A query starts at zero.
        id<MTLBlitCommandEncoder> blit = make_blit();
        [blit fillBuffer:static_cast<MetalBuffer*>(begin.slots.get())->buffer
                   range:NSMakeRange(uint64_t{begin.index} * 16, 16)
                   value:0];
        [blit endEncoding];
        if (begin.stream < 4) {
            so_queries_[begin.stream] = {begin.slots, begin.index};
        }
    }

    void apply(const backend::EndStreamOutputQuery& end) {
        if (end.stream < 4) {
            so_queries_[end.stream].slots.reset();
        }
    }

    void apply(const backend::SetStreamOutputTargets& set) {
        for (size_t i = 0; i < set.targets.size() && set.first_slot + i < so_targets_.size(); ++i) {
            so_targets_[set.first_slot + i] = set.targets[i];
        }
    }

    void apply(const backend::BuildAccel& build) {
        end_pass();
        std::string error;
        if (!metal::accel_build(submission_.buffer.device, submission_.buffer, build, &error)) {
            me::log("an acceleration structure was not built: " + error);
        }
    }

    void apply(const backend::CopyAccel& copy) {
        end_pass();
        std::string error;
        if (!metal::accel_copy(submission_.buffer.device, submission_.buffer, copy, &error)) {
            me::log("an acceleration structure was not copied: " + error);
        }
    }

    void apply(const backend::WriteAccelSize& write) {
        end_pass();
        std::string error;
        if (!metal::accel_write_size(submission_.buffer.device, submission_.buffer, write,
                                     &error)) {
            me::log("an acceleration structure size was not written: " + error);
        }
    }

    void apply(const backend::CopyBuffer& copy) {
        end_pass();
        id<MTLBlitCommandEncoder> blit = make_blit();
        [blit copyFromBuffer:static_cast<MetalBuffer*>(copy.source.get())->buffer
                 sourceOffset:copy.source_offset
                     toBuffer:static_cast<MetalBuffer*>(copy.destination.get())->buffer
            destinationOffset:copy.destination_offset
                         size:copy.size];
        [blit endEncoding];
    }

    void apply(const backend::CopyTextureToBuffer& copy) {
        end_pass();
        id<MTLBlitCommandEncoder> blit = make_blit();
        [blit copyFromTexture:static_cast<MetalTexture*>(copy.texture.get())->texture
                         sourceSlice:copy.layer
                         sourceLevel:copy.mip
                        sourceOrigin:MTLOriginMake(copy.x, copy.y, copy.z)
                          sourceSize:MTLSizeMake(copy.width, copy.height, copy.depth)
                            toBuffer:static_cast<MetalBuffer*>(copy.buffer.get())->buffer
                   destinationOffset:copy.buffer_offset
              destinationBytesPerRow:copy.bytes_per_row
            destinationBytesPerImage:uint64_t{copy.bytes_per_row} *
                                     (copy.image_rows != 0 ? copy.image_rows : copy.rows)];
        [blit endEncoding];
    }

    void apply(const backend::CopyTexture& copy) {
        end_pass();
        id<MTLBlitCommandEncoder> blit = make_blit();
        [blit copyFromTexture:static_cast<MetalTexture*>(copy.source.get())->texture
                  sourceSlice:copy.source_layer
                  sourceLevel:copy.source_mip
                 sourceOrigin:MTLOriginMake(copy.source_x, copy.source_y, copy.source_z)
                   sourceSize:MTLSizeMake(copy.width, copy.height, copy.depth)
                    toTexture:static_cast<MetalTexture*>(copy.destination.get())->texture
             destinationSlice:copy.destination_layer
             destinationLevel:copy.destination_mip
            destinationOrigin:MTLOriginMake(copy.destination_x, copy.destination_y,
                                            copy.destination_z)];
        [blit endEncoding];
    }

    void apply(const backend::ClearUnordered& clear) {
        end_pass();
        const ClearKernels* kernels = clear_kernels([submission_.buffer device]);
        if (kernels == nullptr) {
            return;
        }
        const MTLTextureType clear_type =
            clear.buffer != nullptr
                ? MTLTextureType2D
                : static_cast<MetalTexture*>(clear.texture.get())->texture.textureType;
        const bool clear_volume = clear_type == MTLTextureType3D;
        const bool clear_line =
            clear_type == MTLTextureType1D || clear_type == MTLTextureType1DArray;
        id<MTLComputePipelineState> state = clear.buffer != nullptr ? kernels->buffer
                                            : clear_volume ? kernels->volume[clear.texel_class % 4]
                                            : clear_line ? kernels->line[clear.texel_class % 4]
                                                         : kernels->by_class[clear.texel_class % 4];
        if (state == nil) {
            return;
        }
        id<MTLComputeCommandEncoder> encoder = make_compute();
        [encoder setComputePipelineState:state];
        if (clear.buffer != nullptr) {
            struct {
                uint32_t words, components, pad[2];
                uint32_t value[4];
            } args = {static_cast<uint32_t>(clear.buffer_size / 4), clear.components, {}, {}};
            std::copy(clear.values, clear.values + 4, args.value);
            [encoder setBuffer:static_cast<MetalBuffer*>(clear.buffer.get())->buffer
                        offset:clear.buffer_offset
                       atIndex:0];
            [encoder setBytes:&args length:sizeof args atIndex:1];
            if (args.words != 0) {
                [encoder dispatchThreads:MTLSizeMake(args.words, 1, 1)
                    threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
            }
        } else {
            id<MTLTexture> base = static_cast<MetalTexture*>(clear.texture.get())->texture;
            id<MTLTexture> view =
                [base newTextureViewWithPixelFormat:base.pixelFormat
                                        textureType:clear_volume ? MTLTextureType3D
                                                    : clear_line ? MTLTextureType1DArray
                                                                 : MTLTextureType2DArray
                                             levels:NSMakeRange(clear.mip, 1)
                                             slices:clear_volume ? NSMakeRange(0, 1)
                                                                 : NSMakeRange(clear.first_layer,
                                                                               clear.layer_count)];
            const NSUInteger width = std::max<NSUInteger>(1, base.width >> clear.mip);
            const NSUInteger height = std::max<NSUInteger>(1, base.height >> clear.mip);
            const NSUInteger slices =
                clear_volume ? std::max<NSUInteger>(1, base.depth >> clear.mip) : clear.layer_count;
            std::vector<backend::ClearUnordered::Rect> rects = clear.rects;
            if (rects.empty()) {
                rects.push_back(
                    {0, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(height)});
            }
            [encoder setTexture:view atIndex:0];
            for (const auto& rect : rects) {
                struct {
                    uint32_t origin[2], size[2], value[4];
                } args = {{rect.x, rect.y}, {rect.width, rect.height}, {}};
                std::copy(clear.values, clear.values + 4, args.value);
                if (rect.width == 0 || rect.height == 0 || slices == 0) {
                    continue;
                }
                [encoder setBytes:&args length:sizeof args atIndex:0];
                [encoder dispatchThreads:MTLSizeMake(rect.width, rect.height, slices)
                    threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
            }
        }
        [encoder endEncoding];
    }

    void apply(const backend::CopyBufferToTexture& copy) {
        end_pass();
        id<MTLBlitCommandEncoder> blit = make_blit();
        [blit copyFromBuffer:static_cast<MetalBuffer*>(copy.buffer.get())->buffer
                   sourceOffset:copy.buffer_offset
              sourceBytesPerRow:copy.bytes_per_row
            sourceBytesPerImage:uint64_t{copy.bytes_per_row} *
                                (copy.image_rows != 0 ? copy.image_rows : copy.rows)
                     sourceSize:MTLSizeMake(copy.width, copy.height, copy.depth)
                      toTexture:static_cast<MetalTexture*>(copy.texture.get())->texture
               destinationSlice:copy.layer
               destinationLevel:copy.mip
              destinationOrigin:MTLOriginMake(copy.x, copy.y, copy.z)];
        [blit endEncoding];
    }

    void apply(const backend::PushMarker& marker) {
        submission_.pending_markers.push_back({Submission::MarkerOp::Kind::Push, marker.text});
    }
    void apply(const backend::PopMarker&) {
        submission_.pending_markers.push_back({Submission::MarkerOp::Kind::Pop, {}});
    }
    void apply(const backend::InsertMarker& marker) {
        submission_.pending_markers.push_back({Submission::MarkerOp::Kind::Insert, marker.text});
    }

    void apply(const backend::WriteTimestamp& write) {
        MetalQueue* queue = submission_.queue;
        if (queue->samples == nil) {
            return;
        }
        // The work before the timestamp ends here, so that its end is what the timestamp reports.
        end_pass();
        if (!submission_.has_last) {
            // Nothing has run on this queue yet: read the clock as a tiny pass starts. An empty
            // pass is not timed, so it copies a few bytes.
            MTLBlitPassDescriptor* descriptor = [MTLBlitPassDescriptor blitPassDescriptor];
            const uint32_t sample = static_cast<uint32_t>(submission_.take_sample() % kSampleRing);
            descriptor.sampleBufferAttachments[0].sampleBuffer = queue->samples;
            descriptor.sampleBufferAttachments[0].startOfEncoderSampleIndex = sample;
            descriptor.sampleBufferAttachments[0].endOfEncoderSampleIndex = MTLCounterDontSample;
            id<MTLBlitCommandEncoder> blit =
                [submission_.buffer blitCommandEncoderWithDescriptor:descriptor];
            [blit fillBuffer:queue->scratch range:NSMakeRange(0, 4) value:0];
            [blit endEncoding];
        }
        TimedOp op;
        op.heap = static_cast<MetalBuffer*>(write.heap.get())->buffer;
        op.sample = submission_.last;
        op.start = submission_.start;
        op.index = write.index;
        submission_.ops.push_back(op);
    }

    // The readings are in the heap once the command buffer has finished, and the copy is made then.
    // Without a clock to read the heap holds zeros and the copy is an ordinary one.
    void apply(const backend::ResolveTimestamps& resolve) {
        end_pass();
        id<MTLBuffer> heap = static_cast<MetalBuffer*>(resolve.heap.get())->buffer;
        id<MTLBuffer> destination = static_cast<MetalBuffer*>(resolve.destination.get())->buffer;
        if (submission_.queue->samples != nil) {
            TimedOp op;
            op.kind = TimedOp::Kind::Copy;
            op.heap = heap;
            op.to = destination;
            op.first = resolve.first;
            op.count = resolve.count;
            op.offset = resolve.destination_offset;
            submission_.ops.push_back(op);
            return;
        }
        id<MTLBlitCommandEncoder> blit = make_blit();
        [blit copyFromBuffer:heap
                 sourceOffset:uint64_t{resolve.first} * sizeof(uint64_t)
                     toBuffer:destination
            destinationOffset:resolve.destination_offset
                         size:uint64_t{resolve.count} * sizeof(uint64_t)];
        [blit endEncoding];
    }

    // The arguments of a draw or dispatch, as they are when the predicate lets it run and zeros
    // when not, made by a one-thread kernel: Metal has nothing like predication. Nil when it
    // cannot.
    id<MTLBuffer> predicated_arguments(const uint32_t* words, uint32_t count) {
        const ClearKernels* kernels = clear_kernels([submission_.buffer device]);
        if (kernels == nullptr || kernels->predicate == nil) {
            return nil;
        }
        id<MTLBuffer> result =
            [[submission_.buffer device] newBufferWithLength:count * 4
                                                     options:MTLResourceStorageModePrivate];
        if (result == nil) {
            return nil;
        }
        end_pass();
        id<MTLComputeCommandEncoder> encoder = make_compute();
        [encoder setComputePipelineState:kernels->predicate];
        [encoder setBytes:words length:count * 4 atIndex:0];
        [encoder setBuffer:result offset:0 atIndex:1];
        [encoder setBuffer:static_cast<MetalBuffer*>(predicate_->buffer.get())->buffer
                    offset:predicate_->offset
                   atIndex:2];
        const uint32_t args[2] = {count, predicate_->run_when_zero ? 1u : 0u};
        [encoder setBytes:args length:sizeof args atIndex:3];
        [encoder dispatchThreads:MTLSizeMake(count, 1, 1)
            threadsPerThreadgroup:MTLSizeMake(count, 1, 1)];
        [encoder endEncoding];
        return result;
    }

    // Whether the predicate says to skip a draw, read by the CPU once the work before it has run.
    // A draw that streams out waits for the GPU anyway, and its kernels cannot be predicated.
    // A predicate the CPU cannot read skips nothing.
    bool predicate_skips() {
        end_pass();
        submission_.settle();
        id<MTLBuffer> buffer = static_cast<MetalBuffer*>(predicate_->buffer.get())->buffer;
        if (buffer.contents == nullptr || predicate_->offset + 8 > buffer.length) {
            return false;
        }
        uint32_t value[2];
        std::memcpy(value, static_cast<const uint8_t*>(buffer.contents) + predicate_->offset, 8);
        const bool zero = value[0] == 0 && value[1] == 0;
        return zero != predicate_->run_when_zero;
    }

    void apply(const backend::SetPredication& set) {
        if (set.buffer == nullptr) {
            predicate_.reset();
        } else {
            predicate_ = set;
        }
    }

    void apply(const backend::BeginOcclusion& begin) {
        // A pass has one result buffer, so a query in another heap starts a new pass.
        if (visibility_ != begin.slots) {
            end_pass();
            visibility_ = begin.slots;
        }
        query_ = {begin.index * 8ull, begin.binary};
        if (encoder_ != nil) {
            [encoder_ setVisibilityResultMode:begin.binary ? MTLVisibilityResultModeBoolean
                                                           : MTLVisibilityResultModeCounting
                                       offset:query_->offset];
        }
    }

    void apply(const backend::EndOcclusion&) {
        query_.reset();
        if (encoder_ != nil) {
            [encoder_ setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:0];
        }
    }

    // The draw itself, for a pipeline that streams out and also draws the vertices it streams.
    void draw_captured_vertices(uint32_t positions, uint32_t instance_count, uint32_t first_vertex,
                                uint32_t first_instance, const backend::DrawIndexed* indexed) {
        id<MTLRenderCommandEncoder> encoder = draw_pass();
        if (indexed != nullptr) {
            const NSUInteger size = index_buffer_->wide ? 4 : 2;
            [encoder
                drawIndexedPrimitives:topology_
                           indexCount:positions
                            indexType:index_buffer_->wide ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16
                          indexBuffer:static_cast<MetalBuffer*>(index_buffer_->buffer.get())->buffer
                    indexBufferOffset:index_buffer_->offset + indexed->first_index * size
                        instanceCount:instance_count
                           baseVertex:indexed->base_vertex
                         baseInstance:first_instance];
        } else {
            [encoder drawPrimitives:topology_
                        vertexStart:first_vertex
                        vertexCount:positions
                      instanceCount:instance_count
                       baseInstance:first_instance];
        }
    }

    // Binds the stream output buffers and the table of what goes into them to a kernel, and fills
    // in what the kernels need to know about them. Returns false when nothing is to be written.
    bool bind_stream_output(id<MTLComputeCommandEncoder> kernel,
                            const backend::StreamOutputDesc& so, shader::StreamOutputParams* params,
                            uint32_t stream = 0) {
        // The buffers a stream writes are those its entries name.
        uint32_t slot_mask = 0;
        for (const backend::StreamOutputEntry& entry : so.entries) {
            if (entry.stream == stream) {
                slot_mask |= 1U << entry.slot;
            }
        }
        id<MTLDevice> device = [submission_.buffer device];
        // A slot with nothing bound still needs a buffer at its index for Metal's validation.
        id<MTLBuffer> unused = [device newBufferWithLength:16 options:MTLResourceStorageModeShared];
        if (unused == nil) {
            return false;
        }
        std::memset(unused.contents, 0, 16);
        bool bound[4] = {false, false, false, false};
        for (uint32_t slot = 0; slot < 4; ++slot) {
            const backend::StreamOutputTarget& target = so_targets_[slot];
            id<MTLBuffer> buffer = nil;
            id<MTLBuffer> filled = nil;
            if ((slot_mask & (1U << slot)) != 0 && so.strides[slot] != 0 &&
                target.buffer != nullptr) {
                bound[slot] = true;
                buffer = static_cast<MetalBuffer*>(target.buffer.get())->buffer;
                params->strides[slot] = so.strides[slot];
                params->sizes[slot] = static_cast<uint32_t>(
                    std::min<uint64_t>(target.size, std::numeric_limits<uint32_t>::max()));
                if (target.filled != nullptr) {
                    filled = static_cast<MetalBuffer*>(target.filled.get())->buffer;
                    params->has_filled[slot] = 1;
                }
            }
            [kernel setBuffer:buffer != nil ? buffer : unused
                       offset:buffer != nil ? target.offset : 0
                      atIndex:shader::kStreamOutputTargetBuffer + slot];
            [kernel setBuffer:filled != nil ? filled : unused
                       offset:filled != nil ? target.filled_offset : 0
                      atIndex:shader::kStreamOutputFilledBuffer + slot];
        }
        // What the draw writes is counted by the query that is open, if there is one.
        if (stream < 4 && so_queries_[stream].slots != nullptr) {
            params->has_stats = 1;
            [kernel setBuffer:static_cast<MetalBuffer*>(so_queries_[stream].slots.get())->buffer
                       offset:uint64_t{so_queries_[stream].index} * 16
                      atIndex:shader::kStreamOutputStatsBuffer];
        } else {
            [kernel setBuffer:unused offset:0 atIndex:shader::kStreamOutputStatsBuffer];
        }
        // An entry for a slot with no buffer is dropped.
        std::vector<backend::StreamOutputEntry> entries;
        for (const backend::StreamOutputEntry& entry : so.entries) {
            if (entry.stream == stream && bound[entry.slot]) {
                entries.push_back(entry);
            }
        }
        if (entries.empty()) {
            return false;
        }
        params->entry_count = static_cast<uint32_t>(entries.size());
        [kernel setBytes:params length:sizeof(*params) atIndex:shader::kStreamOutputParamsBuffer];
        [kernel setBytes:entries.data()
                  length:entries.size() * sizeof(backend::StreamOutputEntry)
                 atIndex:shader::kStreamOutputEntriesBuffer];
        return true;
    }

    // Writes what the vertex shader captured to the stream output buffers, and adds the bytes
    // written to each buffer's filled size. Ends the encoder.
    void stream_out(id<MTLComputeCommandEncoder> kernel, id<MTLComputePipelineState> so_main,
                    id<MTLComputePipelineState> so_finish, const backend::StreamOutputDesc& so,
                    uint32_t capture_words, uint64_t total, uint64_t per_instance,
                    uint32_t vertices, bool strip) {
        shader::StreamOutputParams params{};
        params.vertices = vertices;
        params.strip = strip ? 1 : 0;
        params.per_instance = static_cast<uint32_t>(per_instance);
        params.total = static_cast<uint32_t>(total);
        params.capture_words = capture_words;
        [kernel setComputePipelineState:so_main];
        if (!bind_stream_output(kernel, so, &params)) {
            [kernel endEncoding];
            return;
        }
        const NSUInteger group = std::min<NSUInteger>(64, so_main.maxTotalThreadsPerThreadgroup);
        if (total != 0) {
            [kernel dispatchThreads:MTLSizeMake(total, 1, 1)
                threadsPerThreadgroup:MTLSizeMake(group, 1, 1)];
        }
        // The sizes are read by the kernel above and written by the one below.
        [kernel memoryBarrierWithScope:MTLBarrierScopeBuffers];
        [kernel setComputePipelineState:so_finish];
        [kernel dispatchThreads:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
        [kernel endEncoding];
    }

    // The same for the primitives a geometry shader made: `slots` of `size` indices each, and
    // records of `record_words` words. One thread, so that they go in the order they were made.
    void stream_out_geometry(id<MTLComputeCommandEncoder> kernel, const MetalGeometry& g,
                             uint64_t slots, uint32_t size) {
        shader::StreamOutputParams params{};
        params.vertices = size;
        params.total = static_cast<uint32_t>(slots);
        params.capture_words = g.record_words;
        [kernel setComputePipelineState:g.so_gs];
        if (bind_stream_output(kernel, *g.stream_output, &params)) {
            [kernel dispatchThreads:MTLSizeMake(1, 1, 1)
                threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
        }
        [kernel endEncoding];
    }

    // The points a geometry shader emitted on stream 1 to 3, written to the buffers its entries
    // name. `slots` is the number of input primitives.
    void stream_out_points(id<MTLComputeCommandEncoder> kernel, const MetalGeometry& g,
                           uint64_t slots, uint32_t stream) {
        shader::StreamOutputParams params{};
        params.vertices = 1;
        params.total = static_cast<uint32_t>(slots);
        params.per_instance = g.max_vertices;
        params.capture_words = g.stream_words[stream - 1];
        params.pad = stream;
        [kernel setComputePipelineState:g.so_points];
        if (bind_stream_output(kernel, *g.stream_output, &params, stream)) {
            [kernel dispatchThreads:MTLSizeMake(1, 1, 1)
                threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
        }
        [kernel endEncoding];
    }

    // Runs a draw of a pipeline with a geometry shader as the steps of shader/geometry.h.
    // `positions` is the number of vertices the draw names: its vertex count, or its index count
    // when `indexed` is given.
    // With view instancing the whole draw is made once for each view, the view number and layer in
    // the four bytes the vertex shader that captures, the geometry shader and the pixel shader
    // read.
    void draw_geometry(uint32_t positions, uint32_t instance_count, uint32_t first_vertex,
                       uint32_t first_instance, const backend::DrawIndexed* indexed) {
        auto* pipeline = static_cast<MetalPipeline*>(pipeline_.get());
        if (pipeline->view_layers.empty()) {
            draw_geometry_view(positions, instance_count, first_vertex, first_instance, indexed);
            return;
        }
        for (uint32_t view = 0; view < pipeline->view_layers.size(); ++view) {
            if (pipeline->view_masking && ((view_mask_ >> view) & 1) == 0) {
                continue;
            }
            geometry_view_ = (pipeline->view_layers[view] << 16) | view;
            geometry_view_set_ = true;
            draw_geometry_view(positions, instance_count, first_vertex, first_instance, indexed);
        }
        geometry_view_set_ = false;
    }

    uint32_t geometry_view_ = 0;
    bool geometry_view_set_ = false;

    void draw_geometry_view(uint32_t positions, uint32_t instance_count, uint32_t first_vertex,
                            uint32_t first_instance, const backend::DrawIndexed* indexed) {
        auto* pipeline = static_cast<MetalPipeline*>(pipeline_.get());
        const MetalGeometry& g = *pipeline->geometry;
        // How the vertices of the draw make up the primitives the shader takes.
        uint32_t vertices = 0;
        bool strip = false;
        bool strip_adjacent = false;
        switch (topology_) {
        case MTLPrimitiveTypePoint:
            vertices = 1;
            break;
        case MTLPrimitiveTypeLine:
            vertices = 2;
            break;
        case MTLPrimitiveTypeLineStrip:
            vertices = 2;
            strip = true;
            break;
        case MTLPrimitiveTypeTriangle:
            vertices = 3;
            break;
        case MTLPrimitiveTypeTriangleStrip:
            vertices = 3;
            strip = true;
            break;
        }
        // Lines and triangles with adjacency: four and six vertices for a primitive.
        switch (d3d_topology_) {
        case 10: // line list with adjacency
            vertices = 4;
            strip = false;
            break;
        case 11: // line strip with adjacency
            vertices = 4;
            strip = true;
            break;
        case 12: // triangle list with adjacency
            vertices = 6;
            strip = false;
            break;
        case 13: // triangle strip with adjacency: 2 * (n + 2) vertices make n triangles
            vertices = 6;
            strip = true;
            strip_adjacent = true;
            break;
        default:
            break;
        }
        if (vertices != g.input_vertices) {
            me::log("a draw with a geometry shader has a topology that is not the one the shader "
                    "takes");
            return;
        }
        const uint64_t per_instance =
            strip_adjacent ? (positions >= 6 ? (uint64_t{positions} - 4) / 2 : 0)
            : strip        ? (positions >= vertices ? positions - vertices + 1 : 0)
                           : positions / vertices;
        const uint64_t instances = instance_count;
        // An indexed draw captures one record for each index value it can name, so the kernel
        // finds a vertex by its index. 16-bit indices name at most 65536; 32-bit ones are read.
        uint64_t slots = positions;
        uint64_t index_bytes = 0;
        id<MTLBuffer> index_source = nil;
        if (indexed != nullptr) {
            const bool wide = index_buffer_->wide;
            index_source = static_cast<MetalBuffer*>(index_buffer_->buffer.get())->buffer;
            index_bytes = uint64_t{positions} * (wide ? 4 : 2);
            const uint64_t start =
                index_buffer_->offset + uint64_t{indexed->first_index} * (wide ? 4 : 2);
            if (start + index_bytes > index_source.length) {
                me::log("an indexed draw with a geometry shader reads past its index buffer");
                return;
            }
            slots = 65536;
            if (wide) {
                const void* contents = index_source.contents;
                if (contents == nullptr) {
                    me::log(
                        "an indexed draw with a geometry shader needs indices the CPU can read");
                    return;
                }
                const auto* list = reinterpret_cast<const uint32_t*>(
                    static_cast<const uint8_t*>(contents) + start);
                uint32_t largest = 0;
                for (uint32_t i = 0; i < positions; ++i) {
                    largest = std::max(largest, list[i]);
                }
                slots = uint64_t{largest} + 1;
            }
        }
        const uint64_t total = per_instance * instances;
        if (total == 0) {
            return;
        }
        // A geometry shader with [instance(n)] runs n threads for every input primitive.
        const uint64_t threads = total * std::max<uint32_t>(g.invocations, 1);
        const uint64_t primitive_size = g.output_kind + 1;
        const uint64_t capture_words = slots * instances * g.capture_words;
        const uint64_t out_vertex_base = shader::kGeometryHeaderWords + capture_words;
        const uint64_t out_index_base =
            out_vertex_base + (1 + threads * g.max_vertices) * g.record_words;
        const uint64_t index_copy_base = out_index_base +
                                         threads * g.max_primitives * primitive_size +
                                         shader::kGeometrySpareWords;
        // The regions of streams 1 to 3: a count for every input primitive, then the records,
        // with one more than every primitive can emit for what does not fit.
        uint64_t words = index_copy_base + (index_bytes + 3) / 4;
        uint64_t stream_counts[3] = {}, stream_records[3] = {};
        for (uint32_t k = 0; k < 3; ++k) {
            if (g.stream_words[k] == 0) {
                continue;
            }
            stream_counts[k] = words;
            words += threads;
            stream_records[k] = words;
            words += (threads * g.max_vertices + 1) * g.stream_words[k];
        }
        if (words * 4 > (uint64_t{1} << 30)) {
            me::log("a draw with a geometry shader needs more than a gigabyte of scratch memory");
            return;
        }
        id<MTLDevice> device = [submission_.buffer device];
        id<MTLBuffer> scratch = [device newBufferWithLength:words * 4
                                                    options:MTLResourceStorageModeShared];
        if (scratch == nil) {
            me::log("no memory for the scratch buffer of a draw with a geometry shader");
            return;
        }
        // Under predication the kernels run and what they emitted is drawn with arguments that are
        // zero when the predicate says to skip the draw.
        id<MTLBuffer> predicated = nil;
        if (predicate_ && g.stream_output.has_value()) {
            // The stream output kernels cannot be predicated: the CPU reads the predicate and
            // skips the draw or runs it whole.
            if (predicate_skips()) {
                return;
            }
        } else if (predicate_) {
            const uint32_t words_of_draw[5] = {
                static_cast<uint32_t>(g.raster_stream != 0
                                          ? threads * g.max_vertices
                                          : threads * g.max_primitives * primitive_size),
                1, 0, 0, 0};
            predicated = predicated_arguments(words_of_draw, 5);
            if (predicated == nil) {
                return;
            }
        }
        // The indices start as 0, which names the vertex that is never drawn.
        std::memset(scratch.contents, 0, words * 4);
        auto* header = static_cast<uint32_t*>(scratch.contents);
        header[shader::kHeaderVertexCount] = static_cast<uint32_t>(slots);
        header[shader::kHeaderPrimitives] = static_cast<uint32_t>(per_instance);
        header[shader::kHeaderStrip] = strip_adjacent ? 2 : strip ? 1 : 0;
        header[shader::kHeaderOutVertexBase] = static_cast<uint32_t>(out_vertex_base);
        header[shader::kHeaderOutIndexBase] = static_cast<uint32_t>(out_index_base);
        header[shader::kHeaderInstances] = instance_count;
        header[shader::kHeaderIndexBase] =
            indexed != nullptr ? static_cast<uint32_t>(index_copy_base) : 0;
        header[shader::kHeaderIndexWide] = indexed != nullptr && index_buffer_->wide ? 1 : 0;
        for (uint32_t k = 0; k < 3; ++k) {
            header[shader::kHeaderStreamVertices + k] = static_cast<uint32_t>(stream_records[k]);
            header[shader::kHeaderStreamCounts + k] = static_cast<uint32_t>(stream_counts[k]);
        }

        // 1. The vertex shader writes its outputs for every vertex of the draw.
        id<MTLRenderCommandEncoder> encoder = pass();
        if (pipeline_changed_) {
            apply_pipeline();
        }
        [encoder setRenderPipelineState:pipeline->state_for(true, depth_ != nullptr)];
        bind_views(pipeline->vertex_views, 1,
                   [encoder](id<MTLBuffer> buffer, uint64_t offset, NSUInteger slot) {
                       [encoder setVertexBuffer:buffer offset:offset atIndex:slot];
                   });
        [encoder setVertexBuffer:scratch offset:0 atIndex:shader::kGeometryBuffer];
        if (geometry_view_set_) {
            [encoder setVertexBytes:&geometry_view_
                             length:sizeof(geometry_view_)
                            atIndex:kGeometryViewInstanceBuffer];
        }
        if (indexed != nullptr) {
            const NSUInteger size = index_buffer_->wide ? 4 : 2;
            [encoder
                drawIndexedPrimitives:MTLPrimitiveTypePoint
                           indexCount:positions
                            indexType:index_buffer_->wide ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16
                          indexBuffer:index_source
                    indexBufferOffset:index_buffer_->offset + indexed->first_index * size
                        instanceCount:instance_count
                           baseVertex:indexed->base_vertex
                         baseInstance:first_instance];
        } else {
            [encoder drawPrimitives:MTLPrimitiveTypePoint
                        vertexStart:first_vertex
                        vertexCount:positions
                      instanceCount:instance_count
                       baseInstance:first_instance];
        }

        // 2. The geometry shader runs once for each input primitive.
        end_pass();
        if (indexed != nullptr) {
            id<MTLBlitCommandEncoder> blit = make_blit();
            [blit copyFromBuffer:index_source
                     sourceOffset:index_buffer_->offset + uint64_t{indexed->first_index} *
                                                              (index_buffer_->wide ? 4 : 2)toBuffer
                                 :scratch
                destinationOffset:index_copy_base * 4
                             size:index_bytes];
            [blit endEncoding];
        }
        const bool streams = g.stream_output.has_value();
        if (streams && g.kernel == nil) {
            // Stream output from the vertex shader alone.
            id<MTLComputeCommandEncoder> writer = make_compute();
            [writer setBuffer:scratch offset:0 atIndex:shader::kGeometryBuffer];
            stream_out(writer, g.so_main, g.so_finish, *g.stream_output, g.capture_words, total,
                       per_instance, vertices, strip);
            if (g.stream_output->rasterize) {
                draw_captured_vertices(positions, instance_count, first_vertex, first_instance,
                                       indexed);
            }
            return;
        }
        id<MTLComputeCommandEncoder> kernel = make_compute();
        [kernel setComputePipelineState:g.kernel];
        [kernel setBuffer:scratch offset:0 atIndex:shader::kGeometryBuffer];
        if (g.conservative) {
            // Half a pixel in normalized device units, from the viewport of the draw.
            float width = 1.0F, height = 1.0F;
            if (viewport_) {
                width = std::max(viewport_->width, 1.0F);
                height = std::max(viewport_->height, 1.0F);
            } else if (id<MTLTexture> target = first_target()) {
                width = static_cast<float>(target.width);
                height = static_cast<float>(target.height);
            }
            const float half_pixel[2] = {1.0F / width, 1.0F / height};
            [kernel setBytes:half_pixel
                      length:sizeof half_pixel
                     atIndex:shader::kConservativeParamsBuffer];
        }
        if (geometry_view_set_) {
            [kernel setBytes:&geometry_view_
                      length:sizeof(geometry_view_)
                     atIndex:kGeometryViewInstanceBuffer];
        }
        bind_stage_to_kernel(kernel, 8);
        bind_heap_arrays(
            g.heap,
            [kernel](id<MTLBuffer> buffer, uint32_t slot) {
                [kernel setBuffer:buffer offset:0 atIndex:slot];
            },
            [kernel](const MetalDescriptorSnapshot::Array& array) {
                [kernel useResources:array.resources.data()
                               count:array.resources.size()
                               usage:MTLResourceUsageRead |
                                     (array.written ? MTLResourceUsageWrite : 0)];
            });
        bind_views(g.views, 8, [kernel](id<MTLBuffer> buffer, uint64_t offset, NSUInteger slot) {
            [kernel setBuffer:buffer offset:offset atIndex:slot];
        });
        const NSUInteger group = std::min<NSUInteger>(64, g.kernel.maxTotalThreadsPerThreadgroup);
        [kernel dispatchThreads:MTLSizeMake(threads, 1, 1)
            threadsPerThreadgroup:MTLSizeMake(group, 1, 1)];
        [kernel endEncoding];

        if (streams) {
            id<MTLComputeCommandEncoder> writer = make_compute();
            [writer setBuffer:scratch offset:0 atIndex:shader::kGeometryBuffer];
            stream_out_geometry(writer, g, threads * g.max_primitives, g.output_kind + 1);
            for (uint32_t k = 1; k < 4; ++k) {
                if (g.stream_words[k - 1] != 0) {
                    id<MTLComputeCommandEncoder> points = make_compute();
                    [points setBuffer:scratch offset:0 atIndex:shader::kGeometryBuffer];
                    stream_out_points(points, g, threads, k);
                }
            }
            if (!g.stream_output->rasterize) {
                return;
            }
        }

        // 3. What it emitted is drawn with the pipeline's pixel shader.
        encoder = draw_pass();
        [encoder setVertexBuffer:scratch offset:0 atIndex:shader::kGeometryBuffer];
        if (geometry_view_set_) {
            [encoder setFragmentBytes:&geometry_view_
                               length:sizeof(geometry_view_)
                              atIndex:kViewInstanceBuffer];
        }
        if (g.raster_stream != 0) {
            // The points of the chosen stream, one for every slot it could have written.
            const uint64_t slots_drawn = threads * g.max_vertices;
            if (predicated != nil) {
                [encoder drawPrimitives:MTLPrimitiveTypePoint
                          indirectBuffer:predicated
                    indirectBufferOffset:0];
                return;
            }
            [encoder drawPrimitives:MTLPrimitiveTypePoint vertexStart:0 vertexCount:slots_drawn];
            return;
        }
        static constexpr MTLPrimitiveType kOutput[] = {MTLPrimitiveTypePoint, MTLPrimitiveTypeLine,
                                                       MTLPrimitiveTypeTriangle};
        if (predicated != nil) {
            [encoder drawIndexedPrimitives:kOutput[g.output_kind]
                                 indexType:MTLIndexTypeUInt32
                               indexBuffer:scratch
                         indexBufferOffset:out_index_base * 4
                            indirectBuffer:predicated
                      indirectBufferOffset:0];
            return;
        }
        [encoder drawIndexedPrimitives:kOutput[g.output_kind]
                            indexCount:threads * g.max_primitives * primitive_size
                             indexType:MTLIndexTypeUInt32
                           indexBuffer:scratch
                     indexBufferOffset:out_index_base * 4];
    }

    // What the shaders of one stage of a tessellated draw read, bound to a kernel.
    void bind_stage_to_kernel(id<MTLComputeCommandEncoder> kernel, uint32_t stage) {
        auto* pipeline = static_cast<MetalPipeline*>(pipeline_.get());
        for (const auto& [key, binding] : constant_buffers_) {
            if ((binding.stages & stage) != 0 && binding.slot < kBufferViewSlot) {
                [kernel setBuffer:static_cast<MetalBuffer*>(binding.buffer.get())->buffer
                           offset:binding.offset
                          atIndex:binding.slot];
            }
        }
        for (const auto& [key, bytes] : constant_bytes_) {
            if ((bytes.stages & stage) != 0) {
                [kernel setBytes:bytes.data.data() length:bytes.data.size() atIndex:bytes.slot];
            }
        }
        for (const auto& [key, binding] : textures_) {
            if ((binding.stages & stage) == 0) {
                continue;
            }
            id<MTLTexture> texture =
                binding.buffer != nullptr
                    ? make_typed_buffer_view(
                          static_cast<MetalBuffer*>(binding.buffer.get())->buffer, binding.format,
                          binding.buffer_offset, binding.buffer_size)
                    : make_texture_view(static_cast<MetalTexture*>(binding.texture.get())->texture,
                                        binding.format, binding.first_mip, binding.mip_count,
                                        binding.first_layer, binding.layer_count, binding.dimension,
                                        binding.swizzle);
            if (texture != nil) {
                [kernel setTexture:texture atIndex:binding.slot];
            }
        }
        for (const auto& [key, binding] : samplers_) {
            if ((binding.stages & stage) != 0) {
                [kernel setSamplerState:static_cast<MetalSampler*>(binding.sampler.get())->sampler
                                atIndex:binding.slot];
            }
        }
        for (const backend::SetSampler& own : pipeline->samplers) {
            if ((own.stages & stage) != 0) {
                [kernel setSamplerState:static_cast<MetalSampler*>(own.sampler.get())->sampler
                                atIndex:own.slot];
            }
        }
    }

    // Stream output from the domain shader. Metal's tessellator does not give out what it makes, so
    // this waits for the hull shader, reads the tessellation factors, tessellates every patch on
    // the CPU (shader/tessellator.h) and runs the domain shader as a kernel over the points. The
    // triangles are then written to the buffers as the indices of an indexed draw are.
    struct TessellatedOutput {
        id<MTLBuffer> scratch = nil;
        uint64_t primitives = 0;
        uint32_t per_primitive = 3;
        uint64_t draw_index_base = 0; // isolines: the indices to draw, in words
    };
    bool capture_tessellated(const MetalTessellation& t, id<MTLBuffer> hull, uint64_t point_offset,
                             uint64_t patch_offset, uint64_t factor_offset, uint64_t patches,
                             TessellatedOutput* result) {
        submission_.settle();
        const auto half_to_float = [](uint16_t h) {
            const uint32_t sign = uint32_t{h & 0x8000U} << 16;
            const uint32_t exponent = (h >> 10) & 0x1fU;
            uint32_t mantissa = h & 0x3ffU;
            uint32_t bits;
            if (exponent == 0) {
                if (mantissa == 0) {
                    bits = sign;
                } else {
                    uint32_t e = 113;
                    while ((mantissa & 0x400U) == 0) {
                        mantissa <<= 1;
                        --e;
                    }
                    bits = sign | (e << 23) | ((mantissa & 0x3ffU) << 13);
                }
            } else if (exponent == 31) {
                bits = sign | 0x7f800000U | (mantissa << 13);
            } else {
                bits = sign | ((exponent + 112) << 23) | (mantissa << 13);
            }
            float value;
            std::memcpy(&value, &bits, 4);
            return value;
        };
        const bool quad = t.domain == 2;
        const uint64_t stride = t.domain == 1 ? 8 : 12;
        const auto* factors = static_cast<const uint8_t*>(hull.contents) + factor_offset;
        shader::TessPatch made;
        std::vector<uint32_t> owner;    // the patch of every point
        std::vector<float> factor_list; // six for every patch: four outer, two inner
        for (uint64_t patch = 0; patch < patches; ++patch) {
            uint16_t h[6] = {};
            std::memcpy(h, factors + patch * stride, stride);
            shader::TessFactors f;
            for (uint32_t k = 0; k < (t.domain == 1 ? 3U : t.domain == 2 ? 4U : 2U); ++k) {
                f.edge[k] = half_to_float(h[k]);
            }
            f.inside[0] = t.domain == 3 ? 1.0F : half_to_float(h[quad ? 4 : 3]);
            f.inside[1] = quad ? half_to_float(h[5]) : 1.0F;
            factor_list.insert(factor_list.end(), {f.edge[0], f.edge[1], f.edge[2], f.edge[3],
                                                   f.inside[0], f.inside[1]});
            const auto first_point = static_cast<uint32_t>(made.points.size());
            const size_t first_index = made.indices.size();
            shader::tessellate(static_cast<shader::TessDomain>(t.domain),
                               static_cast<shader::TessSpacing>(t.spacing), t.clockwise, f, &made);
            for (size_t i = first_index; i < made.indices.size(); ++i) {
                made.indices[i] += first_point;
            }
            owner.resize(made.points.size(), static_cast<uint32_t>(patch));
        }
        const uint64_t point_count = made.points.size();
        // A tessellator that makes points streams every point once, as a list of points.
        if (t.point_mode && t.domain != 3) {
            made.indices.resize(point_count);
            for (uint64_t i = 0; i < point_count; ++i) {
                made.indices[i] = static_cast<uint32_t>(i);
            }
        }
        const uint32_t per_primitive = t.domain == 3 ? 2 : t.point_mode ? 1 : 3;
        const uint64_t triangles = made.indices.size() / per_primitive;
        if (triangles == 0) {
            return false;
        }
        const uint64_t capture_base = shader::kGeometryHeaderWords;
        const uint64_t list_base = capture_base + point_count * t.capture_words;
        const uint64_t table_base = list_base + point_count * 4;
        const uint64_t index_base = table_base + shader::kDomainTableWords;
        const uint64_t factors_base = index_base + made.indices.size();
        // Isolines are drawn: the indices again, one more each, because the passthrough vertex
        // shader keeps its first vertex off the screen.
        const uint64_t draw_base = factors_base + factor_list.size();
        const uint64_t words = draw_base + (t.emulated ? made.indices.size() : 0);
        if (words * 4 > (uint64_t{1} << 30)) {
            me::log("a draw with a domain shader that tessellates on the CPU needs more than a "
                    "gigabyte "
                    "of memory");
            return false;
        }
        id<MTLDevice> device = [submission_.buffer device];
        id<MTLBuffer> scratch = [device newBufferWithLength:words * 4
                                                    options:MTLResourceStorageModeShared];
        if (scratch == nil) {
            me::log("no memory for the tessellation of a domain shader");
            return false;
        }
        std::memset(scratch.contents, 0, words * 4);
        auto* data = static_cast<uint32_t*>(scratch.contents);
        data[shader::kHeaderVertexCount] = static_cast<uint32_t>(point_count);
        data[shader::kHeaderDomainPoints] = static_cast<uint32_t>(list_base);
        data[shader::kHeaderDomainTable] = static_cast<uint32_t>(table_base);
        data[shader::kHeaderDomainPointWords] = t.point_bytes / 4;
        data[shader::kHeaderDomainPatchWords] = t.patch_bytes / 4;
        data[shader::kHeaderDomainControlPoints] = t.output_points;
        data[shader::kHeaderDomainFactors] = static_cast<uint32_t>(factors_base);
        // Where the passthrough vertex shader finds vertex n: one record before the first.
        data[shader::kHeaderOutVertexBase] = static_cast<uint32_t>(capture_base) - t.capture_words;
        if (t.emulated) {
            for (size_t i = 0; i < made.indices.size(); ++i) {
                data[draw_base + i] = made.indices[i] + 1;
            }
        }
        data[shader::kHeaderIndexBase] = static_cast<uint32_t>(index_base);
        data[shader::kHeaderIndexWide] = 1;
        for (uint64_t i = 0; i < point_count; ++i) {
            const shader::TessPoint& p = made.points[i];
            uint32_t* at = data + list_base + i * 4;
            at[0] = owner[i];
            std::memcpy(at + 1, &p.u, 4);
            std::memcpy(at + 2, &p.v, 4);
            std::memcpy(at + 3, &p.w, 4);
        }
        std::copy(t.table.begin(), t.table.end(), data + table_base);
        std::copy(made.indices.begin(), made.indices.end(), data + index_base);
        std::memcpy(data + factors_base, factor_list.data(), factor_list.size() * 4);

        id<MTLComputeCommandEncoder> kernel = make_compute();
        [kernel setComputePipelineState:t.capture];
        [kernel setBuffer:scratch offset:0 atIndex:shader::kGeometryBuffer];
        [kernel setBuffer:hull offset:point_offset atIndex:kTessOutputBuffer];
        [kernel setBuffer:hull offset:patch_offset atIndex:kTessPatchBuffer];
        bind_stage_to_kernel(kernel, 64);
        [kernel dispatchThreads:MTLSizeMake(point_count, 1, 1)
            threadsPerThreadgroup:MTLSizeMake(std::min<NSUInteger>(
                                                  64, t.capture.maxTotalThreadsPerThreadgroup),
                                              1, 1)];
        [kernel endEncoding];
        result->scratch = scratch;
        result->primitives = triangles;
        result->per_primitive = per_primitive;
        result->draw_index_base = draw_base;
        return true;
    }

    // Runs a draw of a pipeline with a hull and a domain shader. The vertex shader runs as a
    // kernel over every vertex and instance, the hull shader as a kernel with a thread for every
    // control point it makes, and Metal's tessellator and the domain shader draw the patches.
    void draw_tessellated(uint32_t positions, uint32_t instance_count, uint32_t first_vertex,
                          uint32_t first_instance, const backend::DrawIndexed* indexed) {
        auto* pipeline = static_cast<MetalPipeline*>(pipeline_.get());
        const MetalTessellation& t = *pipeline->tessellation;
        if (patch_points_ == 0) {
            me::log("a pipeline with a hull and domain shader draws a topology that is not a patch "
                    "list");
            return;
        }
        // A patch the draw cuts short is not drawn.
        const uint64_t vertices = uint64_t{positions} / patch_points_ * patch_points_;
        const uint64_t patches = vertices / patch_points_ * instance_count;
        if (patches == 0) {
            return;
        }
        const bool streaming = t.stream_output.has_value();
        const bool isolines = t.emulated;
        if ((streaming || isolines) && predicate_ && predicate_skips()) {
            return;
        }
        // Under predication the kernels run and the patches are drawn with arguments that are zero
        // when the predicate says to skip the draw.
        id<MTLBuffer> predicated = nil;
        if (predicate_ && !streaming && !isolines) {
            const uint32_t words[4] = {static_cast<uint32_t>(patches), 1, 0, 0};
            predicated = predicated_arguments(words, 4);
            if (predicated == nil) {
                return;
            }
        }
        constexpr uint64_t kAlign = 256;
        const auto round_up = [](uint64_t value) { return (value + kAlign - 1) / kAlign * kAlign; };
        const uint64_t vertex_offset = 0;
        const uint64_t point_offset =
            round_up(vertex_offset + vertices * instance_count * t.vertex_bytes);
        const uint64_t patch_offset =
            round_up(point_offset + patches * t.output_points * t.point_bytes);
        const uint64_t factor_stride = t.domain == 1 ? 8 : 12;
        const uint64_t factor_offset = round_up(patch_offset + patches * t.patch_bytes);
        const uint64_t total = round_up(factor_offset + patches * factor_stride);
        if (total > (uint64_t{1} << 30)) {
            me::log("a draw with a hull and domain shader needs more than a gigabyte of memory");
            return;
        }
        id<MTLDevice> device = [submission_.buffer device];
        // The CPU reads the tessellation factors when it has to tessellate itself.
        id<MTLBuffer> scratch =
            [device newBufferWithLength:total
                                options:streaming || isolines ? MTLResourceStorageModeShared
                                                              : MTLResourceStorageModePrivate];
        // The vertex kernel is built for the strides the vertex buffers have in this draw.
        std::vector<uint32_t> strides;
        for (const auto& layout : t.bindings) {
            const auto bound = vertex_buffers_.find(layout.slot);
            strides.push_back(bound != vertex_buffers_.end() ? bound->second.stride : 0);
        }
        id<MTLComputePipelineState> vertex_state =
            pipeline->tess_vertex_state(indexed == nullptr    ? 0
                                        : index_buffer_->wide ? 2
                                                              : 1,
                                        strides);
        if (scratch == nil || vertex_state == nil) {
            me::log("no memory or no pipeline for a draw with a hull and domain shader");
            return;
        }

        end_pass();
        id<MTLComputeCommandEncoder> kernel = make_compute();
        // 1. The vertex shader, for every vertex of every instance.
        [kernel setComputePipelineState:vertex_state];
        [kernel setBuffer:scratch offset:vertex_offset atIndex:kTessOutputBuffer];
        for (const auto& [slot, binding] : vertex_buffers_) {
            uint64_t offset = binding.offset;
            bool per_instance = false;
            for (const auto& layout : t.bindings) {
                if (layout.slot == slot) {
                    per_instance = layout.per_instance;
                }
            }
            if (indexed != nullptr && !per_instance) {
                offset += uint64_t(int64_t{indexed->base_vertex}) * binding.stride;
            } else if (indexed == nullptr && !per_instance) {
                offset += uint64_t{first_vertex} * binding.stride;
            } else if (per_instance) {
                offset += uint64_t{first_instance} * binding.stride;
            }
            [kernel setBuffer:static_cast<MetalBuffer*>(binding.buffer.get())->buffer
                       offset:offset
                      atIndex:slot];
        }
        if (indexed != nullptr) {
            const NSUInteger size = index_buffer_->wide ? 4 : 2;
            [kernel setBuffer:static_cast<MetalBuffer*>(index_buffer_->buffer.get())->buffer
                       offset:index_buffer_->offset + uint64_t{indexed->first_index} * size
                      atIndex:kTessIndexBuffer];
        }
        const uint32_t grid[4] = {static_cast<uint32_t>(vertices), instance_count, 1, 0};
        [kernel setBytes:grid length:sizeof grid atIndex:kTessParamsBuffer];
        bind_stage_to_kernel(kernel, 1);
        [kernel dispatchThreads:MTLSizeMake(vertices, instance_count, 1)
            threadsPerThreadgroup:MTLSizeMake(std::min<NSUInteger>(
                                                  64, vertex_state.maxTotalThreadsPerThreadgroup),
                                              1, 1)];
        // 2. The hull shader, for every control point of every patch.
        [kernel setComputePipelineState:t.hull];
        const uint32_t params[2] = {patch_points_, static_cast<uint32_t>(patches)};
        [kernel setBytes:params length:sizeof params atIndex:kTessParamsBuffer];
        [kernel setBuffer:scratch offset:vertex_offset atIndex:kTessInputBuffer];
        [kernel setBuffer:scratch offset:point_offset atIndex:kTessOutputBuffer];
        [kernel setBuffer:scratch offset:patch_offset atIndex:kTessPatchBuffer];
        [kernel setBuffer:scratch offset:factor_offset atIndex:kTessFactorBuffer];
        bind_stage_to_kernel(kernel, 32);
        [kernel dispatchThreads:MTLSizeMake(patches * t.output_points, 1, 1)
            threadsPerThreadgroup:MTLSizeMake(t.hull_group, 1, 1)];
        [kernel endEncoding];
        if (streaming || isolines) {
            TessellatedOutput made;
            if (!capture_tessellated(t, scratch, point_offset, patch_offset, factor_offset, patches,
                                     &made)) {
                return;
            }
            if (streaming) {
                id<MTLComputeCommandEncoder> writer = make_compute();
                [writer setBuffer:made.scratch offset:0 atIndex:shader::kGeometryBuffer];
                stream_out(writer, t.so_main, t.so_finish, *t.stream_output, t.capture_words,
                           made.primitives, made.primitives, made.per_primitive, false);
            }
            if (isolines) {
                if (streaming && !t.stream_output->rasterize) {
                    return;
                }
                id<MTLRenderCommandEncoder> lines = draw_pass();
                [lines setVertexBuffer:made.scratch offset:0 atIndex:shader::kGeometryBuffer];
                [lines drawIndexedPrimitives:made.per_primitive == 2   ? MTLPrimitiveTypeLine
                                             : made.per_primitive == 1 ? MTLPrimitiveTypePoint
                                                                       : MTLPrimitiveTypeTriangle
                                  indexCount:made.primitives * made.per_primitive
                                   indexType:MTLIndexTypeUInt32
                                 indexBuffer:made.scratch
                           indexBufferOffset:made.draw_index_base * 4];
                return;
            }
            if (!t.stream_output->rasterize) {
                return;
            }
        }

        // 3. The tessellator and the domain shader.
        id<MTLRenderCommandEncoder> encoder = draw_pass();
        for (const auto& [key, binding] : constant_buffers_) {
            if (binding.stages == 64) {
                apply_constant_buffer(binding);
            }
        }
        for (const auto& [key, bytes] : constant_bytes_) {
            if (bytes.stages == 64) {
                apply_constant_bytes(bytes);
            }
        }
        for (const auto& [key, binding] : samplers_) {
            if (binding.stages == 64) {
                apply_sampler(binding);
            }
        }
        for (const auto& [key, binding] : textures_) {
            if (binding.stages == 64) {
                apply_texture(binding);
            }
        }
        [encoder setVertexBuffer:scratch offset:point_offset atIndex:kTessOutputBuffer];
        [encoder setVertexBuffer:scratch offset:patch_offset atIndex:kTessPatchBuffer];
        [encoder setTessellationFactorBuffer:scratch offset:factor_offset instanceStride:0];
        if (predicated != nil) {
            [encoder drawPatches:t.output_points
                      patchIndexBuffer:nil
                patchIndexBufferOffset:0
                        indirectBuffer:predicated
                  indirectBufferOffset:0];
            return;
        }
        [encoder drawPatches:t.output_points
                        patchStart:0
                        patchCount:patches
                  patchIndexBuffer:nil
            patchIndexBufferOffset:0
                     instanceCount:1
                      baseInstance:0];
    }

    void apply(const backend::DispatchMesh& dispatch) {
        auto* p = static_cast<MetalPipeline*>(pipeline_.get());
        if (p == nullptr || !p->mesh || !has_target()) {
            return;
        }
        if (@available(macOS 13.0, *)) {
            [draw_pass() drawMeshThreadgroups:MTLSizeMake(dispatch.x, dispatch.y, dispatch.z)
                  threadsPerObjectThreadgroup:p->object ? p->object_threads : MTLSizeMake(1, 1, 1)
                    threadsPerMeshThreadgroup:p->mesh_threads];
        }
    }

    // The numbers a pipeline statistics query counts, from the arguments of a draw or dispatch.
    void count_draw(uint64_t positions, uint64_t instances) {
        if (stats_slots_ == nullptr) {
            return;
        }
        uint64_t primitives = 0;
        if (patch_points_ != 0) {
            primitives = positions / patch_points_;
        } else {
            switch (topology_) {
            case MTLPrimitiveTypePoint:
                primitives = positions;
                break;
            case MTLPrimitiveTypeLine:
                primitives = positions / 2;
                break;
            case MTLPrimitiveTypeLineStrip:
                primitives = positions > 0 ? positions - 1 : 0;
                break;
            case MTLPrimitiveTypeTriangleStrip:
                primitives = positions > 1 ? positions - 2 : 0;
                break;
            default:
                primitives = positions / 3;
                break;
            }
        }
        stats_[0] += positions * instances;  // IAVertices
        stats_[1] += primitives * instances; // IAPrimitives
        stats_[2] += positions * instances;  // VSInvocations
    }

    void apply(const backend::BeginStatistics& begin) {
        stats_slots_ = begin.slots;
        stats_index_ = begin.index;
        stats_bytes_ = begin.bytes;
        std::fill(std::begin(stats_), std::end(stats_), uint64_t{0});
    }

    void apply(const backend::EndStatistics&) {
        if (stats_slots_ == nullptr) {
            return;
        }
        // The fields in the order of D3D12_QUERY_DATA_PIPELINE_STATISTICS: IA vertices, IA
        // primitives, VS, GS, GS primitives, clipping, clipping primitives, PS, HS, DS, CS, then
        // AS, MS and MS primitives.
        std::vector<uint8_t> bytes(stats_bytes_, 0);
        std::memcpy(bytes.data(), stats_, std::min<size_t>(sizeof(stats_), bytes.size()));
        id<MTLDevice> device = [submission_.buffer device];
        id<MTLBuffer> source = [device newBufferWithBytes:bytes.data()
                                                   length:bytes.size()
                                                  options:MTLResourceStorageModeShared];
        if (source != nil) {
            end_pass();
            id<MTLBlitCommandEncoder> blit = make_blit();
            [blit copyFromBuffer:source
                     sourceOffset:0
                         toBuffer:static_cast<MetalBuffer*>(stats_slots_.get())->buffer
                destinationOffset:uint64_t{stats_index_} * stats_bytes_
                             size:bytes.size()];
            [blit endEncoding];
        }
        stats_slots_.reset();
    }

    void apply(const backend::Draw& draw) {
        count_draw(draw.vertex_count, draw.instance_count);
        if (pipeline_ == nullptr || (!has_target() && !streams_out()) || vertex_draw_refused()) {
            return;
        }
        if (static_cast<MetalPipeline*>(pipeline_.get())->geometry != nullptr) {
            draw_geometry(draw.vertex_count, draw.instance_count, draw.first_vertex,
                          draw.first_instance, nullptr);
            return;
        }
        if (static_cast<MetalPipeline*>(pipeline_.get())->tessellation != nullptr) {
            draw_tessellated(draw.vertex_count, draw.instance_count, draw.first_vertex,
                             draw.first_instance, nullptr);
            return;
        }
        if (patch_points_ != 0) {
            me::log("a patch list is drawn with a pipeline that has no hull and domain shaders");
            return;
        }
        if (!static_cast<MetalPipeline*>(pipeline_.get())->view_layers.empty() && !predicate_) {
            for_each_view([&](id<MTLRenderCommandEncoder> encoder) {
                [encoder drawPrimitives:topology_
                            vertexStart:draw.first_vertex
                            vertexCount:draw.vertex_count
                          instanceCount:draw.instance_count
                           baseInstance:draw.first_instance];
            });
            return;
        }
        if (predicate_) {
            const uint32_t words[4] = {draw.vertex_count, draw.instance_count, draw.first_vertex,
                                       draw.first_instance};
            id<MTLBuffer> arguments = predicated_arguments(words, 4);
            if (arguments != nil) {
                [draw_pass() drawPrimitives:topology_
                             indirectBuffer:arguments
                       indirectBufferOffset:0];
            }
            return;
        }
        [draw_pass() drawPrimitives:topology_
                        vertexStart:draw.first_vertex
                        vertexCount:draw.vertex_count
                      instanceCount:draw.instance_count
                       baseInstance:draw.first_instance];
    }

    Submission& submission_;
    id<MTLRenderCommandEncoder> encoder_ = nil;
    std::vector<std::shared_ptr<backend::GpuTexture>> targets_;
    std::vector<backend::TargetSlice> target_slices_;
    std::shared_ptr<backend::GpuTexture> depth_;
    backend::TargetSlice depth_slice_;
    std::optional<backend::SetIndexBuffer> index_buffer_;
    std::array<backend::StreamOutputTarget, 4> so_targets_; // the stream output buffers
    // The statistics query of each stream that is open: what its output writes is counted in it.
    struct StreamQuery {
        std::shared_ptr<backend::GpuBuffer> slots;
        uint32_t index = 0;
    };
    StreamQuery so_queries_[4];
    // The open pipeline statistics query: where its result goes and what it has counted.
    std::shared_ptr<backend::GpuBuffer> stats_slots_;
    uint32_t stats_index_ = 0;
    uint32_t stats_bytes_ = 0;
    uint64_t stats_[14] = {};
    uint32_t view_mask_ = 0xffffffff; // which views a view instancing draw makes
    // Occlusion queries: the buffer the passes write their counts to, and the query that is open.
    struct OpenQuery {
        uint64_t offset;
        bool binary;
    };
    std::shared_ptr<backend::GpuBuffer> visibility_;
    std::optional<OpenQuery> query_;
    std::optional<backend::SetPredication> predicate_;
    std::shared_ptr<backend::GpuPipeline> pipeline_;
    std::shared_ptr<backend::GpuPipeline> compute_pipeline_;
    // The hit group offsets of the top level structure last bound to a compute shader: what a
    // DispatchRays call gives its kernel, which has no way to ask the structure.
    id<MTLBuffer> scene_hit_offsets_ = nil;
    bool pipeline_changed_ = false; // the render pipeline is not yet set in the current pass
    id<MTLComputeCommandEncoder> compute_ = nil;
    static constexpr backend::SetBlendFactor kWhite{{1.0f, 1.0f, 1.0f, 1.0f}};
    backend::SetBlendFactor blend_factor_ = kWhite;
    uint32_t stencil_reference_ = 0;
    uint32_t stencil_back_reference_ = 0;
    std::optional<backend::SetViewport> viewport_;
    std::optional<backend::SetScissor> scissor_;
    MTLPrimitiveType topology_ = MTLPrimitiveTypeTriangle;
    uint32_t d3d_topology_ = 4; // as the program set it: adjacency topologies have no Metal type
    uint32_t patch_points_ = 0; // control points of a patch when the topology is a patch list
    std::map<uint32_t, backend::SetVertexBuffer> vertex_buffers_;
    // Keyed by slot and one stage, so a later binding of the same slot and stage replaces an
    // earlier one.
    std::map<uint32_t, backend::SetConstantBuffer> constant_buffers_;
    std::map<uint32_t, backend::SetConstantBytes> constant_bytes_;
    std::map<uint32_t, backend::SetSampler> samplers_;
    std::map<uint32_t, backend::SetTexture> textures_;
    backend::SetDescriptorHeaps heaps_;
};

} // namespace

void MetalQueue::execute(const std::vector<std::shared_ptr<const backend::CommandStream>>& lists) {
    @autoreleasepool {
        Submission submission{this, [queue commandBuffer], {}};
        if (samples != nil && std::any_of(lists.begin(), lists.end(),
                                          [](const auto& list) { return list->has_timestamps; })) {
            timestamps_used = true;
        }
        submission.timed = samples != nil && timestamps_used;
        if (submission.timed) {
            submission.has_last = latest_end(&submission.last);
            submission.start = static_cast<uint32_t>(take_sample() % kSampleRing);
        }
        for (const auto& list : lists) {
            Replay(submission).run(*list);
        }
        submission.finish();
    }
}

void MetalQueue::signal(backend::GpuFence& fence, uint64_t value) {
    @autoreleasepool {
        id<MTLCommandBuffer> buffer = [queue commandBuffer];
        id<MTLSharedEvent> event = static_cast<MetalFence&>(fence).event;
        // Results that the CPU is still writing into query heaps must be there before a program
        // that waits on this fence reads them, so then the fence is signaled by the CPU, after
        // them.
        uint64_t through;
        bool settled;
        {
            std::lock_guard lock(timed->mutex);
            through = timed->submitted;
            settled = timed->processed >= through;
        }
        if (settled) {
            [buffer encodeSignalEvent:event value:value];
        } else {
            auto state = timed;
            [buffer addCompletedHandler:^(id<MTLCommandBuffer>) {
              state->wait_until_processed(through);
              event.signaledValue = value;
            }];
        }
        commit(buffer);
    }
}

void MetalQueue::update_tile_mappings(backend::GpuTexture& texture,
                                      const std::vector<backend::TileRegion>& regions) {
    auto& sparse = static_cast<MetalTexture&>(texture);
    if (!sparse.is_sparse || regions.empty()) {
        return;
    }
    @autoreleasepool {
        if (@available(macOS 13.0, *)) {
            id<MTLCommandBuffer> buffer = [queue commandBuffer];
            id<MTLResourceStateCommandEncoder> encoder = [buffer resourceStateCommandEncoder];
            id<MTLTexture> target = sparse.texture;
            const backend::SparseLayout& layout = sparse.layout;
            for (const backend::TileRegion& region : regions) {
                // The region is counted in tiles, and the tail is one tile.
                const MTLRegion area =
                    region.mip >= layout.first_tail_mip
                        ? MTLRegionMake3D(0, 0, 0, 1, 1, 1)
                        : MTLRegionMake3D(region.x, region.y, region.z, region.width, region.height,
                                          region.depth);
                [encoder updateTextureMapping:target
                                         mode:region.map ? MTLSparseTextureMappingModeMap
                                                         : MTLSparseTextureMappingModeUnmap
                                       region:area
                                     mipLevel:region.mip
                                        slice:region.slice];
            }
            [encoder endEncoding];
            commit(buffer);
        }
    }
}

void MetalQueue::wait(backend::GpuFence& fence, uint64_t value) {
    @autoreleasepool {
        id<MTLCommandBuffer> buffer = [queue commandBuffer];
        [buffer encodeWaitForEvent:static_cast<MetalFence&>(fence).event value:value];
        commit(buffer);
    }
}

} // namespace me::metal
