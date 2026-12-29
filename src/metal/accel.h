#pragma once

#import <Metal/Metal.h>

#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "core/backend.h"

namespace me::metal {

// What stands for a Direct3D acceleration structure: the Metal one, and for a top level structure
// the bottom level ones it was built over, which every pass that traces against it has to keep
// resident.
struct AccelEntry {
    id<MTLAccelerationStructure> structure = nil;
    std::vector<id<MTLAccelerationStructure>> children;
    uint64_t size = 0;
    uint32_t instances = 0; // of a top level structure
    // Of a top level structure: the hit group offset of each instance, for the kernel of a
    // DispatchRays call, which cannot ask the structure for it.
    id<MTLBuffer> hit_offsets = nil;
    bool top = false;
    bool serialized = false; // stands for the serialized form of a structure, not a structure
};

// Every structure built so far, by the buffer range the program keeps it in, and by that range's
// address, which is how an instance names its bottom level structure.
class AccelRegistry {
public:
    static AccelRegistry& instance();

    void put(id<MTLBuffer> buffer, uint64_t offset, uint64_t address, AccelEntry entry);
    bool find(id<MTLBuffer> buffer, uint64_t offset, AccelEntry* out);
    // The bottom level structures, in address order.
    std::vector<std::pair<uint64_t, id<MTLAccelerationStructure>>> bottom_level();

private:
    std::mutex mutex_;
    std::vector<std::pair<std::pair<void*, uint64_t>, AccelEntry>> by_range_;
    std::vector<std::pair<uint64_t, AccelEntry>> by_address_;
};

bool accel_supported(id<MTLDevice> device);

// The sizes a structure of this description needs.
bool accel_sizes(id<MTLDevice> device, const backend::AccelBuildDesc& desc,
                 backend::AccelSizes* out, std::string* error);

// Encodes a build, a copy or a size query into the command buffer. Each leaves no encoder open.
bool accel_build(id<MTLDevice> device, id<MTLCommandBuffer> buffer,
                 const backend::BuildAccel& build, std::string* error);
bool accel_copy(id<MTLDevice> device, id<MTLCommandBuffer> buffer, const backend::CopyAccel& copy,
                std::string* error);
bool accel_write_size(id<MTLDevice> device, id<MTLCommandBuffer> buffer,
                      const backend::WriteAccelSize& write, std::string* error);

} // namespace me::metal
