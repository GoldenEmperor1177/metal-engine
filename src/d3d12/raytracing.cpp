// Ray tracing acceleration structures: sizing them, building and copying them, and measuring them.
// A structure lives in a buffer range the program chose; the backend keeps the real one and finds
// it again by that range, or, for an instance, by the range's address.
#include <algorithm>
#include <cstring>
#include <string>

#include "core/log.h"
#include "d3d12/device.h"
#include "d3d12/objects.h"

namespace me::d3d12 {
namespace {

constexpr uint64_t kAlignment = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT;
constexpr uint32_t kPerformUpdate = 0x20;

uint64_t align_up(uint64_t value) {
    return (value + kAlignment - 1) / kAlignment * kAlignment;
}

} // namespace

bool Device::make_accel_desc(const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS& inputs,
                             bool resolve, backend::AccelBuildDesc* out, std::string* error) {
    backend::AccelBuildDesc desc;
    desc.flags = inputs.Flags & ~kPerformUpdate;
    // A buffer an address names, found only when the structure is going to be built.
    const auto find = [&](D3D12_GPU_VIRTUAL_ADDRESS address,
                          std::shared_ptr<backend::GpuBuffer>* buffer, uint64_t* offset) {
        if (!resolve || address == 0) {
            return !resolve || address == 0;
        }
        return resolve_address(address, buffer, offset);
    };
    if (inputs.Type == D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL) {
        desc.top_level = true;
        desc.instance_count = inputs.NumDescs;
        desc.instance_pointers = inputs.DescsLayout == D3D12_ELEMENTS_LAYOUT_ARRAY_OF_POINTERS;
        if (!find(inputs.InstanceDescs, &desc.instances, &desc.instance_offset)) {
            *error = "the address of the instances does not point into a buffer this library made";
            return false;
        }
        *out = std::move(desc);
        return true;
    }
    if (inputs.Type != D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL) {
        *error = "the type of the acceleration structure is not one Direct3D 12 has";
        return false;
    }
    for (UINT i = 0; i < inputs.NumDescs; ++i) {
        const D3D12_RAYTRACING_GEOMETRY_DESC& g = inputs.DescsLayout == D3D12_ELEMENTS_LAYOUT_ARRAY
                                                      ? inputs.pGeometryDescs[i]
                                                      : *inputs.ppGeometryDescs[i];
        backend::AccelGeometry geometry;
        geometry.opaque = (g.Flags & D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE) != 0;
        geometry.no_duplicate_any_hit =
            (g.Flags & D3D12_RAYTRACING_GEOMETRY_FLAG_NO_DUPLICATE_ANYHIT_INVOCATION) != 0;
        bool found = true;
        if (g.Type == D3D12_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS) {
            geometry.boxes = true;
            geometry.box_count = static_cast<uint32_t>(g.AABBs.AABBCount);
            geometry.box_stride = g.AABBs.AABBs.StrideInBytes;
            found = find(g.AABBs.AABBs.StartAddress, &geometry.box_data, &geometry.box_offset);
        } else if (g.Type == D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES) {
            const auto& t = g.Triangles;
            geometry.vertex_format = t.VertexFormat;
            geometry.vertex_count = t.VertexCount;
            geometry.vertex_stride = static_cast<uint32_t>(t.VertexBuffer.StrideInBytes);
            geometry.index_count = t.IndexCount;
            geometry.index_bytes = t.IndexFormat == DXGI_FORMAT_R16_UINT   ? 2
                                   : t.IndexFormat == DXGI_FORMAT_R32_UINT ? 4
                                                                           : 0;
            if (t.IndexFormat != DXGI_FORMAT_UNKNOWN && geometry.index_bytes == 0) {
                *error = "the index format of a triangle geometry is not 16 or 32 bits";
                return false;
            }
            found =
                find(t.VertexBuffer.StartAddress, &geometry.vertices, &geometry.vertex_offset) &&
                (geometry.index_bytes == 0 ||
                 find(t.IndexBuffer, &geometry.indices, &geometry.index_offset)) &&
                (t.Transform3x4 == 0 ||
                 find(t.Transform3x4, &geometry.transform, &geometry.transform_offset));
            if (resolve && t.Transform3x4 != 0 && geometry.transform == nullptr) {
                found = false;
            }
        } else {
            *error = "the type of a geometry is not one Direct3D 12 has";
            return false;
        }
        if (!found) {
            *error = "an address of a geometry does not point into a buffer this library made";
            return false;
        }
        desc.geometries.push_back(std::move(geometry));
    }
    *out = std::move(desc);
    return true;
}

D3D12_DRIVER_MATCHING_IDENTIFIER_STATUS Device::CheckDriverMatchingIdentifier(
    D3D12_SERIALIZED_DATA_TYPE SerializedDataType,
    const D3D12_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER* pIdentifierToCheck) {
    if (SerializedDataType != D3D12_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE) {
        return D3D12_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE;
    }
    // The identifier this library writes in the header of a serialized structure.
    static constexpr uint8_t kGuid[16] = {'M', 'e', 't', 'a', 'l', 'E', 'n', 'g',
                                          'i', 'n', 'e', 'A', 'C', 'C', 'E', 'L'};
    if (pIdentifierToCheck == nullptr ||
        std::memcmp(&pIdentifierToCheck->DriverOpaqueGUID, kGuid, sizeof(kGuid)) != 0) {
        return D3D12_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED;
    }
    return D3D12_DRIVER_MATCHING_IDENTIFIER_COMPATIBLE_WITH_DEVICE;
}

void Device::GetRaytracingAccelerationStructurePrebuildInfo(
    const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS* pDesc,
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO* pInfo) {
    if (pInfo == nullptr) {
        return;
    }
    *pInfo = {};
    if (pDesc == nullptr || !gpu().supports_raytracing()) {
        return;
    }
    backend::AccelBuildDesc desc;
    std::string error;
    backend::AccelSizes sizes;
    if (!make_accel_desc(*pDesc, false, &desc, &error) || !gpu().accel_sizes(desc, &sizes)) {
        me::log("GetRaytracingAccelerationStructurePrebuildInfo: " +
                (error.empty() ? std::string("the description is not valid") : error));
        return;
    }
    pInfo->ResultDataMaxSizeInBytes = align_up(sizes.result);
    pInfo->ScratchDataSizeInBytes = align_up(std::max<uint64_t>(sizes.scratch, 1));
    pInfo->UpdateScratchDataSizeInBytes = align_up(std::max<uint64_t>(sizes.update_scratch, 1));
}

void GraphicsCommandList::BuildRaytracingAccelerationStructure(
    const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC* pDesc, UINT NumPostbuildInfoDescs,
    const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC* pPostbuildInfoDescs) {
    if (is_closed(__func__) || pDesc == nullptr) {
        return;
    }
    backend::BuildAccel build;
    std::string error;
    if (!device().make_accel_desc(pDesc->Inputs, true, &build.desc, &error)) {
        me::log("BuildRaytracingAccelerationStructure: " + error);
        return;
    }
    build.update = (pDesc->Inputs.Flags & kPerformUpdate) != 0;
    if (build.desc.instance_pointers) {
        build.ranges = device().address_ranges();
    }
    build.destination_address = pDesc->DestAccelerationStructureData;
    if (!device().resolve_address(pDesc->DestAccelerationStructureData, &build.destination,
                                  &build.destination_offset) ||
        (pDesc->ScratchAccelerationStructureData != 0 &&
         !device().resolve_address(pDesc->ScratchAccelerationStructureData, &build.scratch,
                                   &build.scratch_offset)) ||
        (pDesc->SourceAccelerationStructureData != 0 &&
         !device().resolve_address(pDesc->SourceAccelerationStructureData, &build.source,
                                   &build.source_offset))) {
        me::log(
            "BuildRaytracingAccelerationStructure: an address does not point into a buffer this "
            "library made");
        return;
    }
    stream_->commands.push_back(std::move(build));
    if (NumPostbuildInfoDescs != 0 && pPostbuildInfoDescs != nullptr) {
        const D3D12_GPU_VIRTUAL_ADDRESS source = pDesc->DestAccelerationStructureData;
        EmitRaytracingAccelerationStructurePostbuildInfo(pPostbuildInfoDescs, 1, &source);
        for (UINT i = 1; i < NumPostbuildInfoDescs; ++i) {
            EmitRaytracingAccelerationStructurePostbuildInfo(pPostbuildInfoDescs + i, 1, &source);
        }
    }
}

void GraphicsCommandList::EmitRaytracingAccelerationStructurePostbuildInfo(
    const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC* pDesc,
    UINT NumSourceAccelerationStructures, const D3D12_GPU_VIRTUAL_ADDRESS* pSources) {
    if (is_closed(__func__) || pDesc == nullptr || pSources == nullptr) {
        return;
    }
    // The size of a structure here is the one it was built at, whether asked for compacted or
    // current. The serialization information is the size of its serialized form and the number of
    // pointers after the header; the tools' format is not supported.
    const bool serialization =
        pDesc->InfoType == D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_SERIALIZATION;
    if (pDesc->InfoType != D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE &&
        pDesc->InfoType != D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_CURRENT_SIZE &&
        !serialization) {
        me::log("EmitRaytracingAccelerationStructurePostbuildInfo: the information for tools is "
                "not supported");
        return;
    }
    const uint64_t element = serialization ? 2 * sizeof(uint64_t) : sizeof(uint64_t);
    for (UINT i = 0; i < NumSourceAccelerationStructures; ++i) {
        backend::WriteAccelSize write;
        write.serialization = serialization;
        if (!device().resolve_address(pSources[i], &write.source, &write.source_offset) ||
            !device().resolve_address(pDesc->DestBuffer + uint64_t{i} * element, &write.destination,
                                      &write.destination_offset)) {
            me::log("EmitRaytracingAccelerationStructurePostbuildInfo: an address does not point "
                    "into a buffer this library made");
            return;
        }
        stream_->commands.push_back(std::move(write));
    }
}

void GraphicsCommandList::CopyRaytracingAccelerationStructure(
    D3D12_GPU_VIRTUAL_ADDRESS DestAccelerationStructureData,
    D3D12_GPU_VIRTUAL_ADDRESS SourceAccelerationStructureData,
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE Mode) {
    if (is_closed(__func__)) {
        return;
    }
    // A clone and a compaction both make a copy of the same size; compaction has nothing to save
    // here. A serialized structure only stands for the structure in this run. The tools' format
    // is not supported.
    if (Mode != D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_CLONE &&
        Mode != D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT &&
        Mode != D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_SERIALIZE &&
        Mode != D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_DESERIALIZE) {
        me::log("CopyRaytracingAccelerationStructure: the tools' visualization format is not "
                "supported");
        return;
    }
    backend::CopyAccel copy;
    copy.mode = static_cast<uint32_t>(Mode);
    copy.destination_address = DestAccelerationStructureData;
    if (!device().resolve_address(DestAccelerationStructureData, &copy.destination,
                                  &copy.destination_offset) ||
        !device().resolve_address(SourceAccelerationStructureData, &copy.source,
                                  &copy.source_offset)) {
        me::log("CopyRaytracingAccelerationStructure: an address does not point into a buffer this "
                "library made");
        return;
    }
    stream_->commands.push_back(std::move(copy));
}

} // namespace me::d3d12
