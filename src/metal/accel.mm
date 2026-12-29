#import "metal/accel.h"

#include <algorithm>
#include <cstring>

#include "core/log.h"
#include "metal/metal_types.h"

namespace me::metal {
namespace {

// D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS
constexpr uint32_t kAllowUpdate = 0x1;
constexpr uint32_t kPreferFastBuild = 0x8;

// DXGI formats a triangle's vertices may have.
bool vertex_format_of(uint32_t dxgi, MTLAttributeFormat* out) {
    switch (dxgi) {
    case 6: // R32G32B32_FLOAT
        *out = MTLAttributeFormatFloat3;
        return true;
    case 16: // R32G32_FLOAT
        *out = MTLAttributeFormatFloat2;
        return true;
    case 10: // R16G16B16A16_FLOAT
        *out = MTLAttributeFormatHalf4;
        return true;
    case 34: // R16G16_FLOAT
        *out = MTLAttributeFormatHalf2;
        return true;
    case 13: // R16G16B16A16_SNORM
        *out = MTLAttributeFormatShort4Normalized;
        return true;
    case 37: // R16G16_SNORM
        *out = MTLAttributeFormatShort2Normalized;
        return true;
    default:
        return false;
    }
}

id<MTLBuffer> buffer_of(const std::shared_ptr<backend::GpuBuffer>& buffer) {
    return buffer == nullptr ? nil : static_cast<MetalBuffer*>(buffer.get())->buffer;
}

// A Direct3D instance and Metal's differ in layout, so a kernel turns one into the other. The
// bottom level structure an instance names by address becomes its index in the array the top level
// structure is built over.
constexpr uint32_t kMetalInstanceBytes = 68; // MTLAccelerationStructureUserIDInstanceDescriptor

NSString* const kInstanceKernel = @R"(
#include <metal_stdlib>
using namespace metal;
struct DirectInstance {
    float transform[12];
    uint id_and_mask;
    uint contribution_and_flags;
    ulong address;
};
struct Lookup { ulong address; uint index; uint pad; };
// A buffer of the program's, by the address the program knows it at and where it lies for the GPU.
struct Range { device const uchar* data; ulong base; ulong size; };
struct Params { uint count; uint table; uint pointers; uint ranges; };
kernel void convert_instances(device const DirectInstance* in [[buffer(0)]],
                              device uchar* out [[buffer(1)]],
                              device const Lookup* lookup [[buffer(2)]],
                              constant Params& params [[buffer(3)]],
                              device const Range* ranges [[buffer(4)]],
                              device uint* hit_offsets [[buffer(5)]],
                              uint i [[thread_position_in_grid]]) {
    if (i >= params.count) { return; }
    DirectInstance d;
    if (params.pointers != 0) {
        // The buffer holds addresses; find the range an address is in and read from there.
        ulong va = ((device const ulong*)in)[i];
        bool read = false;
        d.address = 0;
        d.id_and_mask = 0;
        d.contribution_and_flags = 0;
        for (uint k = 0; k < 12; ++k) { d.transform[k] = 0; }
        for (uint r = 0; r < params.ranges && !read; ++r) {
            if (va >= ranges[r].base && va - ranges[r].base + sizeof(DirectInstance) <= ranges[r].size) {
                d = *(device const DirectInstance*)(ranges[r].data + (va - ranges[r].base));
                read = true;
            }
        }
    } else {
        d = in[i];
    }
    device float* f = (device float*)(out + i * 68);
    // Row-major 3 by 4 in, four columns of three floats out.
    for (uint c = 0; c < 4; ++c) {
        for (uint r = 0; r < 3; ++r) { f[c * 3 + r] = d.transform[r * 4 + c]; }
    }
    device uint* u = (device uint*)(out + i * 68 + 48);
    uint index = 0;
    bool found = false;
    uint lo = 0, hi = params.table;
    while (lo < hi) {
        uint mid = (lo + hi) / 2;
        if (lookup[mid].address < d.address) { lo = mid + 1; } else { hi = mid; }
    }
    if (lo < params.table && lookup[lo].address == d.address) { index = lookup[lo].index; found = true; }
    u[0] = d.contribution_and_flags >> 24;              // options: the same bits as the flags
    u[1] = found ? (d.id_and_mask >> 24) : 0;           // a missing structure is never hit
    u[2] = d.contribution_and_flags & 0xffffff;         // the hit group offset
    u[3] = index;
    u[4] = d.id_and_mask & 0xffffff;                    // InstanceID
    hit_offsets[i] = d.contribution_and_flags & 0xffffff; // for the ray tracing kernel to read back
}
)";

id<MTLComputePipelineState> instance_kernel(id<MTLDevice> device) {
    static std::mutex mutex;
    static id<MTLComputePipelineState> state = nil;
    static void* owner = nullptr;
    std::lock_guard<std::mutex> lock(mutex);
    if (state != nil && owner == (__bridge void*)device) {
        return state;
    }
    NSError* error = nil;
    id<MTLLibrary> library = [device newLibraryWithSource:kInstanceKernel options:nil error:&error];
    if (library == nil) {
        me::log(std::string("the instance conversion kernel: ") +
                [error.localizedDescription UTF8String]);
        return nil;
    }
    id<MTLFunction> function = [library newFunctionWithName:@"convert_instances"];
    state = [device newComputePipelineStateWithFunction:function error:&error];
    owner = (__bridge void*)device;
    return state;
}

// The Metal description of a structure over the given geometry or instances. Returns nil with an
// error when something about it cannot be expressed.
MTLAccelerationStructureDescriptor* make_descriptor(const backend::AccelBuildDesc& desc,
                                                    id<MTLBuffer> instance_buffer,
                                                    NSArray<id<MTLAccelerationStructure>>* children,
                                                    std::string* error) {
    MTLAccelerationStructureUsage usage = MTLAccelerationStructureUsageNone;
    if ((desc.flags & kAllowUpdate) != 0) {
        usage |= MTLAccelerationStructureUsageRefit;
    }
    if ((desc.flags & kPreferFastBuild) != 0) {
        usage |= MTLAccelerationStructureUsagePreferFastBuild;
    }
    if (desc.top_level) {
        MTLInstanceAccelerationStructureDescriptor* top =
            [MTLInstanceAccelerationStructureDescriptor descriptor];
        top.usage = usage;
        top.instanceCount = desc.instance_count;
        top.instanceDescriptorType = MTLAccelerationStructureInstanceDescriptorTypeUserID;
        top.instanceDescriptorStride = kMetalInstanceBytes;
        top.instanceDescriptorBuffer = instance_buffer;
        top.instanceDescriptorBufferOffset = 0;
        top.instancedAccelerationStructures = children;
        return top;
    }
    MTLPrimitiveAccelerationStructureDescriptor* bottom =
        [MTLPrimitiveAccelerationStructureDescriptor descriptor];
    bottom.usage = usage;
    NSMutableArray* geometries = [NSMutableArray array];
    uint32_t index = 0;
    for (const backend::AccelGeometry& g : desc.geometries) {
        if (g.boxes) {
            MTLAccelerationStructureBoundingBoxGeometryDescriptor* boxes =
                [MTLAccelerationStructureBoundingBoxGeometryDescriptor descriptor];
            boxes.boundingBoxBuffer = buffer_of(g.box_data);
            boxes.boundingBoxBufferOffset = g.box_offset;
            boxes.boundingBoxStride = g.box_stride;
            boxes.boundingBoxCount = g.box_count;
            boxes.opaque = g.opaque;
            boxes.intersectionFunctionTableOffset = index++;
            [geometries addObject:boxes];
            continue;
        }
        MTLAttributeFormat format;
        if (!vertex_format_of(g.vertex_format, &format)) {
            *error = "the vertex format of a bottom level structure is not supported";
            return nil;
        }
        MTLAccelerationStructureTriangleGeometryDescriptor* triangles =
            [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];
        triangles.vertexBuffer = buffer_of(g.vertices);
        triangles.vertexBufferOffset = g.vertex_offset;
        triangles.vertexStride = g.vertex_stride;
        triangles.vertexFormat = format;
        if (g.index_bytes != 0) {
            triangles.indexBuffer = buffer_of(g.indices);
            triangles.indexBufferOffset = g.index_offset;
            triangles.indexType = g.index_bytes == 2 ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32;
            triangles.triangleCount = g.index_count / 3;
        } else {
            triangles.triangleCount = g.vertex_count / 3;
        }
        if (g.transform != nullptr) {
            // One 3 by 4 matrix, row-major as Direct3D 12 has it, applied to every vertex.
            if (@available(macOS 15.0, *)) {
                triangles.transformationMatrixBuffer = buffer_of(g.transform);
                triangles.transformationMatrixBufferOffset = g.transform_offset;
                triangles.transformationMatrixLayout = MTLMatrixLayoutRowMajor;
            } else {
                *error = "a transform on the geometry of a structure needs macOS 15";
                return nil;
            }
        }
        triangles.opaque = g.opaque;
        triangles.allowDuplicateIntersectionFunctionInvocation = !g.no_duplicate_any_hit;
        triangles.intersectionFunctionTableOffset = index++;
        [geometries addObject:triangles];
    }
    bottom.geometryDescriptors = geometries;
    return bottom;
}

} // namespace

AccelRegistry& AccelRegistry::instance() {
    static AccelRegistry registry;
    return registry;
}

void AccelRegistry::put(id<MTLBuffer> buffer, uint64_t offset, uint64_t address, AccelEntry entry) {
    const std::lock_guard<std::mutex> lock(mutex_);
    void* key = (__bridge void*)buffer;
    bool replaced = false;
    for (auto& [range, existing] : by_range_) {
        if (range.first == key && range.second == offset) {
            existing = entry;
            replaced = true;
        }
    }
    if (!replaced) {
        by_range_.push_back({{key, offset}, entry});
    }
    if (!entry.top && !entry.serialized) {
        auto at = std::lower_bound(by_address_.begin(), by_address_.end(), address,
                                   [](const auto& a, uint64_t b) { return a.first < b; });
        if (at != by_address_.end() && at->first == address) {
            at->second = entry;
        } else {
            by_address_.insert(at, {address, entry});
        }
    }
}

bool AccelRegistry::find(id<MTLBuffer> buffer, uint64_t offset, AccelEntry* out) {
    const std::lock_guard<std::mutex> lock(mutex_);
    void* key = (__bridge void*)buffer;
    for (const auto& [range, entry] : by_range_) {
        if (range.first == key && range.second == offset) {
            *out = entry;
            return true;
        }
    }
    return false;
}

std::vector<std::pair<uint64_t, id<MTLAccelerationStructure>>> AccelRegistry::bottom_level() {
    const std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::pair<uint64_t, id<MTLAccelerationStructure>>> all;
    for (const auto& [address, entry] : by_address_) {
        all.push_back({address, entry.structure});
    }
    return all;
}

bool accel_supported(id<MTLDevice> device) {
    // A paravirtualized GPU (a virtual machine's) says it has ray tracing and then reports every
    // structure as size 0, so only the GPUs this library is made for count.
    return device.supportsRaytracing && [device supportsFamily:MTLGPUFamilyApple7];
}

bool accel_sizes(id<MTLDevice> device, const backend::AccelBuildDesc& desc,
                 backend::AccelSizes* out, std::string* error) {
    @autoreleasepool {
        // The size of a top level structure depends on how many instances it has, and of a bottom
        // level one on its geometry's counts; no buffer is read.
        id<MTLBuffer> placeholder = nil;
        if (desc.top_level) {
            placeholder = [device
                newBufferWithLength:std::max<uint64_t>(
                                        uint64_t{desc.instance_count} * kMetalInstanceBytes, 16)
                            options:MTLResourceStorageModePrivate];
        }
        MTLAccelerationStructureDescriptor* d =
            make_descriptor(desc, placeholder, desc.top_level ? @[] : nil, error);
        if (d == nil) {
            return false;
        }
        const MTLAccelerationStructureSizes sizes =
            [device accelerationStructureSizesWithDescriptor:d];
        out->result = sizes.accelerationStructureSize;
        out->scratch = sizes.buildScratchBufferSize;
        out->update_scratch = sizes.refitScratchBufferSize;
        return true;
    }
}

bool accel_build(id<MTLDevice> device, id<MTLCommandBuffer> command_buffer,
                 const backend::BuildAccel& build, std::string* error) {
    @autoreleasepool {
        const backend::AccelBuildDesc& desc = build.desc;
        id<MTLBuffer> instance_buffer = nil;
        id<MTLBuffer> hit_offsets = nil;
        NSMutableArray<id<MTLAccelerationStructure>>* children = [NSMutableArray array];
        std::vector<id<MTLAccelerationStructure>> kept;
        if (desc.top_level) {
            const auto bottoms = AccelRegistry::instance().bottom_level();
            struct Lookup {
                uint64_t address;
                uint32_t index;
                uint32_t pad;
            };
            std::vector<Lookup> table;
            for (size_t i = 0; i < bottoms.size(); ++i) {
                table.push_back({bottoms[i].first, static_cast<uint32_t>(i), 0});
                [children addObject:bottoms[i].second];
                kept.push_back(bottoms[i].second);
            }
            if (table.empty()) {
                table.push_back({0, 0, 0});
            }
            id<MTLComputePipelineState> kernel = instance_kernel(device);
            if (kernel == nil) {
                *error = "the instance conversion kernel did not compile";
                return false;
            }
            instance_buffer = [device
                newBufferWithLength:std::max<uint64_t>(
                                        uint64_t{desc.instance_count} * kMetalInstanceBytes, 16)
                            options:MTLResourceStorageModePrivate];
            id<MTLBuffer> lookup = [device newBufferWithBytes:table.data()
                                                       length:table.size() * sizeof(Lookup)
                                                      options:MTLResourceStorageModeShared];
            // With the instances given by address, the buffers they may lie in go to the kernel.
            struct RangeRecord {
                uint64_t gpu; // a pointer, for the kernel
                uint64_t base;
                uint64_t size;
            };
            std::vector<RangeRecord> ranges;
            std::vector<id<MTLBuffer>> held;
            if (desc.instance_pointers) {
                for (const backend::AddressRange& range : build.ranges) {
                    id<MTLBuffer> buffer = buffer_of(range.buffer);
                    if (buffer != nil) {
                        ranges.push_back({buffer.gpuAddress, range.address, range.size});
                        held.push_back(buffer);
                    }
                }
            }
            if (ranges.empty()) {
                ranges.push_back({0, 0, 0});
            }
            id<MTLBuffer> range_buffer =
                [device newBufferWithBytes:ranges.data()
                                    length:ranges.size() * sizeof(RangeRecord)
                                   options:MTLResourceStorageModeShared];
            const uint32_t params[4] = {desc.instance_count, static_cast<uint32_t>(bottoms.size()),
                                        desc.instance_pointers ? 1u : 0u,
                                        static_cast<uint32_t>(held.size())};
            id<MTLComputeCommandEncoder> compute = [command_buffer computeCommandEncoder];
            [compute setComputePipelineState:kernel];
            [compute setBuffer:buffer_of(desc.instances) offset:desc.instance_offset atIndex:0];
            [compute setBuffer:instance_buffer offset:0 atIndex:1];
            [compute setBuffer:lookup offset:0 atIndex:2];
            [compute setBytes:params length:sizeof(params) atIndex:3];
            [compute setBuffer:range_buffer offset:0 atIndex:4];
            hit_offsets = [device
                newBufferWithLength:std::max<uint64_t>(uint64_t{desc.instance_count} * 4, 16)
                            options:MTLResourceStorageModePrivate];
            [compute setBuffer:hit_offsets offset:0 atIndex:5];
            for (id<MTLBuffer> buffer : held) {
                [compute useResource:buffer usage:MTLResourceUsageRead];
            }
            [compute dispatchThreads:MTLSizeMake(std::max<uint32_t>(desc.instance_count, 1), 1, 1)
                threadsPerThreadgroup:MTLSizeMake(32, 1, 1)];
            [compute endEncoding];
        }
        MTLAccelerationStructureDescriptor* d =
            make_descriptor(desc, instance_buffer, children, error);
        if (d == nil) {
            return false;
        }
        const MTLAccelerationStructureSizes sizes =
            [device accelerationStructureSizesWithDescriptor:d];
        id<MTLAccelerationStructure> structure =
            [device newAccelerationStructureWithSize:sizes.accelerationStructureSize];
        if (structure == nil) {
            *error = "Metal could not make an acceleration structure";
            return false;
        }
        id<MTLBuffer> scratch = buffer_of(build.scratch);
        uint64_t scratch_offset = build.scratch_offset;
        if (scratch == nil || scratch.length < scratch_offset + sizes.buildScratchBufferSize) {
            scratch =
                [device newBufferWithLength:std::max<uint64_t>(sizes.buildScratchBufferSize, 16)
                                    options:MTLResourceStorageModePrivate];
            scratch_offset = 0;
        }
        id<MTLAccelerationStructureCommandEncoder> encoder =
            [command_buffer accelerationStructureCommandEncoder];
        [encoder buildAccelerationStructure:structure
                                 descriptor:d
                              scratchBuffer:scratch
                        scratchBufferOffset:scratch_offset];
        [encoder endEncoding];
        AccelEntry entry;
        entry.structure = structure;
        entry.children = std::move(kept);
        entry.size = sizes.accelerationStructureSize;
        entry.instances = desc.instance_count;
        entry.hit_offsets = hit_offsets;
        entry.top = desc.top_level;
        AccelRegistry::instance().put(buffer_of(build.destination), build.destination_offset,
                                      build.destination_address, std::move(entry));
        return true;
    }
}

// What a serialized structure begins with: who made it, and how big it is. Direct3D 12's header
// is 56 bytes, and the pointers to the bottom level structures of a top level one follow it.
constexpr uint64_t kSerializedHeaderBytes = 56;
constexpr uint8_t kSerializedGuid[16] = {'M', 'e', 't', 'a', 'l', 'E', 'n', 'g',
                                         'i', 'n', 'e', 'A', 'C', 'C', 'E', 'L'};

uint64_t serialized_bytes(const AccelEntry& entry) {
    return kSerializedHeaderBytes + (entry.top ? uint64_t{entry.instances} * sizeof(uint64_t) : 0);
}

bool accel_copy(id<MTLDevice> device, id<MTLCommandBuffer> command_buffer,
                const backend::CopyAccel& copy, std::string* error) {
    @autoreleasepool {
        AccelEntry from;
        if (!AccelRegistry::instance().find(buffer_of(copy.source), copy.source_offset, &from)) {
            *error = "the source of an acceleration structure copy was never built";
            return false;
        }
        constexpr uint32_t kSerialize = 3;
        constexpr uint32_t kDeserialize = 4;
        if (copy.mode == kSerialize) {
            // Metal cannot give a structure up as bytes. The serialized form is a header, and the
            // buffer range is remembered as standing for the structure, which a deserialize in
            // the same run finds again. The bytes are no use in another run.
            struct Header {
                uint8_t guid[16];
                uint8_t version[16];
                uint64_t serialized_bytes;
                uint64_t deserialized_bytes;
                uint64_t pointers;
            } header{};
            std::memcpy(header.guid, kSerializedGuid, sizeof(header.guid));
            header.serialized_bytes = serialized_bytes(from);
            header.deserialized_bytes = from.size;
            header.pointers = from.top ? from.instances : 0;
            static_assert(sizeof(Header) == kSerializedHeaderBytes, "the header is 56 bytes");
            id<MTLBuffer> staging = [device newBufferWithBytes:&header
                                                        length:sizeof(header)
                                                       options:MTLResourceStorageModeShared];
            id<MTLBlitCommandEncoder> blit = [command_buffer blitCommandEncoder];
            [blit copyFromBuffer:staging
                     sourceOffset:0
                         toBuffer:buffer_of(copy.destination)
                destinationOffset:copy.destination_offset
                             size:sizeof(header)];
            [blit endEncoding];
            AccelEntry entry = from;
            entry.serialized = true;
            AccelRegistry::instance().put(buffer_of(copy.destination), copy.destination_offset,
                                          copy.destination_address, std::move(entry));
            return true;
        }
        if (copy.mode == kDeserialize) {
            if (!from.serialized) {
                *error =
                    "the source of a deserialize was not serialized by this library in this run";
                return false;
            }
            AccelEntry entry = from;
            entry.serialized = false;
            AccelRegistry::instance().put(buffer_of(copy.destination), copy.destination_offset,
                                          copy.destination_address, std::move(entry));
            return true;
        }
        id<MTLAccelerationStructure> structure =
            [device newAccelerationStructureWithSize:from.size];
        if (structure == nil) {
            *error = "Metal could not make an acceleration structure";
            return false;
        }
        id<MTLAccelerationStructureCommandEncoder> encoder =
            [command_buffer accelerationStructureCommandEncoder];
        [encoder copyAccelerationStructure:from.structure toAccelerationStructure:structure];
        [encoder endEncoding];
        AccelEntry entry = from;
        entry.structure = structure;
        AccelRegistry::instance().put(buffer_of(copy.destination), copy.destination_offset,
                                      copy.destination_address, std::move(entry));
        return true;
    }
}

bool accel_write_size(id<MTLDevice> device, id<MTLCommandBuffer> command_buffer,
                      const backend::WriteAccelSize& write, std::string* error) {
    @autoreleasepool {
        AccelEntry entry;
        if (!AccelRegistry::instance().find(buffer_of(write.source), write.source_offset, &entry)) {
            *error = "a size was asked of an acceleration structure that was never built";
            return false;
        }
        // One number: the size. For serialization, two: the size of the serialized form, and how
        // many pointers to bottom level structures follow its header.
        uint64_t values[2] = {entry.size, 0};
        if (write.serialization) {
            values[0] = serialized_bytes(entry);
            values[1] = entry.top ? entry.instances : 0;
        }
        const uint64_t bytes = write.serialization ? sizeof(values) : sizeof(values[0]);
        id<MTLBuffer> staging = [device newBufferWithBytes:values
                                                    length:bytes
                                                   options:MTLResourceStorageModeShared];
        id<MTLBlitCommandEncoder> blit = [command_buffer blitCommandEncoder];
        [blit copyFromBuffer:staging
                 sourceOffset:0
                     toBuffer:buffer_of(write.destination)
            destinationOffset:write.destination_offset
                         size:bytes];
        [blit endEncoding];
        return true;
    }
}

} // namespace me::metal
