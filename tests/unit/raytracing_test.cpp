// Ray tracing acceleration structures: the sizes a program asks for, the build, copy and size
// commands a command list records, and the descriptor that names a structure.
#include <dxgi1_4.h>

#include <cstring>
#include <memory>
#include <vector>

#include "check.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "rt_library_shaders.h"
#include "tests.h"

namespace {

template <typename T>
const T* find_command(const std::shared_ptr<const me::backend::CommandStream>& stream) {
    for (const auto& command : stream->commands) {
        if (const auto* found = std::get_if<T>(&command)) {
            return found;
        }
    }
    return nullptr;
}

D3D12_RESOURCE_DESC buffer_of(UINT64 size, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) {
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = flags;
    return desc;
}

} // namespace

void test_raytracing() {
    auto gpu = std::make_shared<FakeGpu>("rays", 9);
    fake_gpus().assign({gpu});
    fake_log() = {};
    ID3D12Device* base = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&base)) == S_OK);
    ID3D12Device5* device = nullptr;
    CHECK(base->QueryInterface(IID_PPV_ARGS(&device)) == S_OK);

    // A GPU that cannot trace rays gives no size.
    D3D12_RAYTRACING_GEOMETRY_DESC geometry{};
    geometry.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    geometry.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    geometry.Triangles.VertexCount = 3;
    geometry.Triangles.VertexBuffer.StrideInBytes = 12;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
    inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    inputs.NumDescs = 1;
    inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    inputs.pGeometryDescs = &geometry;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);
    CHECK(info.ResultDataMaxSizeInBytes == 0);

    gpu->rays = true;
    device->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);
    CHECK(info.ResultDataMaxSizeInBytes == 1280); // 1100, to a multiple of 256
    CHECK(info.ScratchDataSizeInBytes == 512);
    CHECK(info.UpdateScratchDataSizeInBytes == 512);
    // Nothing but the null pointers is checked for a description that is not valid.
    device->GetRaytracingAccelerationStructurePrebuildInfo(nullptr, &info);
    CHECK(info.ResultDataMaxSizeInBytes == 0);

    // Buffers for the structure, the scratch memory and the geometry.
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    const D3D12_RESOURCE_DESC uav = buffer_of(4096, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource *result = nullptr, *scratch = nullptr, *copy = nullptr, *sizes = nullptr;
    for (ID3D12Resource** out : {&result, &scratch, &copy, &sizes}) {
        CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &uav,
                                              D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                              IID_PPV_ARGS(out)) == S_OK);
    }
    const D3D12_RESOURCE_DESC plain = buffer_of(1024);
    ID3D12Resource* vertices = nullptr;
    CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &plain,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&vertices)) == S_OK);
    geometry.Triangles.VertexBuffer.StartAddress = vertices->GetGPUVirtualAddress() + 64;

    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         IID_PPV_ARGS(&allocator)) == S_OK);
    ID3D12GraphicsCommandList* base_list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&base_list)) == S_OK);
    ID3D12GraphicsCommandList4* list = nullptr;
    CHECK(base_list->QueryInterface(IID_PPV_ARGS(&list)) == S_OK);

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
    build.Inputs = inputs;
    build.DestAccelerationStructureData = result->GetGPUVirtualAddress() + 256;
    build.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC post{};
    post.DestBuffer = sizes->GetGPUVirtualAddress() + 16;
    post.InfoType = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_CURRENT_SIZE;
    list->BuildRaytracingAccelerationStructure(&build, 1, &post);
    list->CopyRaytracingAccelerationStructure(
        copy->GetGPUVirtualAddress(), result->GetGPUVirtualAddress() + 256,
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_CLONE);
    list->CopyRaytracingAccelerationStructure(
        copy->GetGPUVirtualAddress(), result->GetGPUVirtualAddress() + 256,
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_SERIALIZE);
    // The tools' format is not supported: nothing is recorded for it.
    list->CopyRaytracingAccelerationStructure(
        copy->GetGPUVirtualAddress(), result->GetGPUVirtualAddress() + 256,
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_VISUALIZATION_DECODE_FOR_TOOLS);
    // An address that points into no buffer records nothing either.
    build.DestAccelerationStructureData = 0x10;
    list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    CHECK(list->Close() == S_OK);

    ID3D12CommandQueue* queue = nullptr;
    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == S_OK);
    ID3D12CommandList* lists[] = {list};
    queue->ExecuteCommandLists(1, lists);
    CHECK(fake_log().executed.size() == 1);
    const auto& stream = fake_log().executed[0];
    int builds = 0, copies = 0, writes = 0;
    for (const auto& command : stream->commands) {
        builds += std::holds_alternative<me::backend::BuildAccel>(command) ? 1 : 0;
        copies += std::holds_alternative<me::backend::CopyAccel>(command) ? 1 : 0;
        writes += std::holds_alternative<me::backend::WriteAccelSize>(command) ? 1 : 0;
    }
    CHECK(builds == 1 && copies == 2 && writes == 1);
    const auto* built = find_command<me::backend::BuildAccel>(stream);
    CHECK(built != nullptr && !built->desc.top_level && built->desc.geometries.size() == 1);
    CHECK(built->destination_offset == 256 && built->scratch_offset == 0);
    CHECK(built->desc.geometries[0].vertex_offset == 64 &&
          built->desc.geometries[0].vertex_stride == 12 &&
          built->desc.geometries[0].vertex_count == 3 &&
          built->desc.geometries[0].index_bytes == 0);
    CHECK(built->destination_address == result->GetGPUVirtualAddress() + 256);
    const auto* sized = find_command<me::backend::WriteAccelSize>(stream);
    CHECK(sized != nullptr && sized->source_offset == 256 && sized->destination_offset == 16);
    const auto* cloned = find_command<me::backend::CopyAccel>(stream);
    CHECK(cloned != nullptr && cloned->source_offset == 256 && cloned->destination_offset == 0);

    // A top level structure names its instances by address.
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS top{};
    top.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    top.NumDescs = 3;
    top.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    top.InstanceDescs = vertices->GetGPUVirtualAddress();
    device->GetRaytracingAccelerationStructurePrebuildInfo(&top, &info);
    CHECK(info.ResultDataMaxSizeInBytes == 1536); // 1300 up to a multiple of 256
    // Instances given as an array of pointers have the same size.
    top.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY_OF_POINTERS;
    device->GetRaytracingAccelerationStructurePrebuildInfo(&top, &info);
    CHECK(info.ResultDataMaxSizeInBytes == 1536);

    // Serialized data is recognised by the identifier this library writes in it.
    D3D12_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER identifier{};
    CHECK(device->CheckDriverMatchingIdentifier(
              D3D12_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE, &identifier) ==
          D3D12_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED);
    std::memcpy(&identifier.DriverOpaqueGUID, "MetalEngineACCEL", 16);
    CHECK(device->CheckDriverMatchingIdentifier(
              D3D12_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE, &identifier) ==
          D3D12_DRIVER_MATCHING_IDENTIFIER_COMPATIBLE_WITH_DEVICE);

    // A shader resource view of a structure is a descriptor of the buffer range it was built in.
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 1;
    ID3D12DescriptorHeap* descriptors = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&descriptors)) == S_OK);
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.RaytracingAccelerationStructure.Location = result->GetGPUVirtualAddress() + 256;
    device->CreateShaderResourceView(nullptr, &view,
                                     descriptors->GetCPUDescriptorHandleForHeapStart());
    CHECK(descriptors->Release() == 0);

    CHECK(queue->Release() == 0);
    CHECK(list->Release() == 1);
    CHECK(base_list->Release() == 0);
    CHECK(allocator->Release() == 0);
    for (ID3D12Resource* r : {result, scratch, copy, sizes, vertices}) {
        CHECK(r->Release() == 0);
    }
    CHECK(device->Release() == 1);
    CHECK(base->Release() == 0);
}

// Ray tracing pipelines: a state object made of a shader library, the identifiers it gives for
// shader tables, and the commands that set it and launch rays.

void test_state_object() {
    auto gpu = std::make_shared<FakeGpu>("pipelines", 9);
    gpu->rays = true;
    fake_gpus().assign({gpu});
    fake_log() = {};
    ID3D12Device* base = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&base)) == S_OK);
    ID3D12Device5* device = nullptr;
    CHECK(base->QueryInterface(IID_PPV_ARGS(&device)) == S_OK);

    D3D12_DXIL_LIBRARY_DESC library{};
    library.DXILLibrary = {kRtLibrary, kRtLibrarySize};
    D3D12_HIT_GROUP_DESC group{};
    group.HitGroupExport = L"HitGroup";
    group.Type = D3D12_HIT_GROUP_TYPE_TRIANGLES;
    group.ClosestHitShaderImport = L"Hit";
    D3D12_RAYTRACING_SHADER_CONFIG shader_config{};
    shader_config.MaxPayloadSizeInBytes = 32;
    shader_config.MaxAttributeSizeInBytes = 8;
    D3D12_RAYTRACING_PIPELINE_CONFIG pipeline_config{};
    pipeline_config.MaxTraceRecursionDepth = 2;
    D3D12_STATE_SUBOBJECT subobjects[4] = {
        {D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &library},
        {D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP, &group},
        {D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG, &shader_config},
        {D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, &pipeline_config}};
    D3D12_STATE_OBJECT_DESC desc{};
    desc.Type = D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
    desc.NumSubobjects = 4;
    desc.pSubobjects = subobjects;
    ID3D12StateObject* state = nullptr;
    CHECK(device->CreateStateObject(&desc, IID_PPV_ARGS(&state)) == S_OK);
    ID3D12StateObjectProperties* properties = nullptr;
    CHECK(state->QueryInterface(IID_PPV_ARGS(&properties)) == S_OK);

    // Every shader and the hit group has an identifier of its own; a name the object lacks has
    // none.
    const void* raygen = properties->GetShaderIdentifier(L"RayGen");
    const void* miss = properties->GetShaderIdentifier(L"Miss");
    const void* hit = properties->GetShaderIdentifier(L"HitGroup");
    CHECK(raygen != nullptr && miss != nullptr && hit != nullptr);
    CHECK(std::memcmp(raygen, miss, 32) != 0 && std::memcmp(miss, hit, 32) != 0);
    CHECK(properties->GetShaderIdentifier(L"Hit") == nullptr); // a hit shader, not a group
    CHECK(properties->GetShaderIdentifier(L"Absent") == nullptr);
    CHECK(properties->GetShaderStackSize(L"RayGen") != ~UINT64{0});
    CHECK(properties->GetShaderStackSize(L"Absent") == ~UINT64{0});
    properties->SetPipelineStackSize(4096);
    CHECK(properties->GetPipelineStackSize() == 4096);

    // A state object that names what is not there, or has no ray generation shader, is refused.
    D3D12_HIT_GROUP_DESC lost = group;
    lost.ClosestHitShaderImport = L"Nowhere";
    subobjects[1].pDesc = &lost;
    ID3D12StateObject* refused = nullptr;
    CHECK(FAILED(device->CreateStateObject(&desc, IID_PPV_ARGS(&refused))));
    subobjects[1].pDesc = &group;
    D3D12_EXPORT_DESC only_miss = {L"Miss", nullptr, D3D12_EXPORT_FLAG_NONE};
    D3D12_DXIL_LIBRARY_DESC partial = library;
    partial.NumExports = 1;
    partial.pExports = &only_miss;
    subobjects[0].pDesc = &partial;
    CHECK(FAILED(device->CreateStateObject(&desc, IID_PPV_ARGS(&refused))));
    subobjects[0].pDesc = &library;
    const UINT not_a_type = 77;
    std::memcpy(&desc.Type, &not_a_type, sizeof(not_a_type)); // not a type there is
    CHECK(FAILED(device->CreateStateObject(&desc, IID_PPV_ARGS(&refused))));
    desc.Type = D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;

    // A collection holds shaders and a hit group; a pipeline imports it, with renames, and an
    // object can grow by a hit group on top of the shaders it has.
    D3D12_STATE_SUBOBJECT collected[2] = {{D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &library},
                                          {D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP, &group}};
    D3D12_STATE_OBJECT_DESC collection_desc{};
    collection_desc.Type = D3D12_STATE_OBJECT_TYPE_COLLECTION;
    collection_desc.NumSubobjects = 2;
    collection_desc.pSubobjects = collected;
    ID3D12StateObject* collection = nullptr;
    CHECK(device->CreateStateObject(&collection_desc, IID_PPV_ARGS(&collection)) == S_OK);
    ID3D12StateObjectProperties* collection_properties = nullptr;
    CHECK(collection->QueryInterface(IID_PPV_ARGS(&collection_properties)) == S_OK);
    CHECK(collection_properties->GetShaderIdentifier(L"RayGen") == nullptr); // nothing to run yet

    D3D12_EXPORT_DESC renames[3] = {{L"Main", L"RayGen", D3D12_EXPORT_FLAG_NONE},
                                    {L"Miss", nullptr, D3D12_EXPORT_FLAG_NONE},
                                    {L"Group", L"HitGroup", D3D12_EXPORT_FLAG_NONE}};
    D3D12_EXISTING_COLLECTION_DESC import{collection, 3, renames};
    D3D12_STATE_SUBOBJECT importing[2] = {
        {D3D12_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &import},
        {D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, &pipeline_config}};
    D3D12_STATE_OBJECT_DESC importing_desc{};
    importing_desc.Type = D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
    importing_desc.NumSubobjects = 2;
    importing_desc.pSubobjects = importing;
    ID3D12StateObject* imported = nullptr;
    CHECK(device->CreateStateObject(&importing_desc, IID_PPV_ARGS(&imported)) == S_OK);
    ID3D12StateObjectProperties* imported_properties = nullptr;
    CHECK(imported->QueryInterface(IID_PPV_ARGS(&imported_properties)) == S_OK);
    CHECK(imported_properties->GetShaderIdentifier(L"Main") != nullptr);
    CHECK(imported_properties->GetShaderIdentifier(L"Group") != nullptr);
    CHECK(imported_properties->GetShaderIdentifier(L"RayGen") == nullptr); // renamed away
    // A collection cannot be set to run, and importing what it does not have fails.
    D3D12_EXPORT_DESC absent[1] = {{L"Gone", nullptr, D3D12_EXPORT_FLAG_NONE}};
    D3D12_EXISTING_COLLECTION_DESC bad_import{collection, 1, absent};
    importing[0].pDesc = &bad_import;
    ID3D12StateObject* nothing = nullptr;
    CHECK(FAILED(device->CreateStateObject(&importing_desc, IID_PPV_ARGS(&nothing))));

    // The object grows: a second hit group on the closest-hit shader it already has.
    D3D12_HIT_GROUP_DESC extra = group;
    extra.HitGroupExport = L"ExtraGroup";
    D3D12_STATE_SUBOBJECT addition[1] = {{D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP, &extra}};
    D3D12_STATE_OBJECT_DESC addition_desc{};
    addition_desc.Type = D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
    addition_desc.NumSubobjects = 1;
    addition_desc.pSubobjects = addition;
    ID3D12StateObject* grown = nullptr;
    ID3D12Device7* device7 = nullptr;
    CHECK(device->QueryInterface(IID_PPV_ARGS(&device7)) == S_OK);
    CHECK(device7->AddToStateObject(&addition_desc, state, IID_PPV_ARGS(&grown)) == S_OK);
    ID3D12StateObjectProperties* grown_properties = nullptr;
    CHECK(grown->QueryInterface(IID_PPV_ARGS(&grown_properties)) == S_OK);
    CHECK(grown_properties->GetShaderIdentifier(L"ExtraGroup") != nullptr);
    CHECK(grown_properties->GetShaderIdentifier(L"RayGen") != nullptr);
    CHECK(properties->GetShaderIdentifier(L"ExtraGroup") == nullptr); // the first is unchanged

    // Setting the object and launching rays records the pipeline and a launch with its tables.
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    const D3D12_RESOURCE_DESC table_desc = buffer_of(1024);
    ID3D12Resource* table = nullptr;
    CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &table_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&table)) == S_OK);
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         IID_PPV_ARGS(&allocator)) == S_OK);
    ID3D12GraphicsCommandList* base_list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&base_list)) == S_OK);
    ID3D12GraphicsCommandList4* list = nullptr;
    CHECK(base_list->QueryInterface(IID_PPV_ARGS(&list)) == S_OK);
    D3D12_DISPATCH_RAYS_DESC rays{};
    const D3D12_GPU_VIRTUAL_ADDRESS at = table->GetGPUVirtualAddress();
    rays.RayGenerationShaderRecord = {at, 64};
    rays.MissShaderTable = {at + 64, 64, 64};
    rays.HitGroupTable = {at + 128, 64, 64};
    rays.Width = 5;
    rays.Height = 3;
    rays.Depth = 1;
    list->SetPipelineState1(state);
    list->DispatchRays(&rays);
    D3D12_DISPATCH_RAYS_DESC bad = rays;
    bad.HitGroupTable.StartAddress = 0x10; // in no buffer
    list->DispatchRays(&bad);
    D3D12_DISPATCH_RAYS_DESC empty = rays;
    empty.Depth = 0;
    list->DispatchRays(&empty);
    CHECK(list->Close() == S_OK);
    ID3D12CommandQueue* queue = nullptr;
    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == S_OK);
    ID3D12CommandList* lists[] = {list};
    queue->ExecuteCommandLists(1, lists);
    CHECK(fake_log().executed.size() == 1);
    size_t launches = 0;
    for (const auto& command : fake_log().executed[0]->commands) {
        if (const auto* launch = std::get_if<me::backend::DispatchRays>(&command)) {
            ++launches;
            CHECK(launch->width == 5 && launch->height == 3 && launch->depth == 1);
            CHECK(launch->miss.stride == 64 && launch->hit.offset == 128);
            CHECK(launch->raygen.buffer != nullptr && launch->callable.buffer == nullptr);
        }
    }
    CHECK(launches == 1);

    // Everything is let go of.
    properties->Release();
    collection_properties->Release();
    imported_properties->Release();
    grown_properties->Release();
    state->Release();
    collection->Release();
    imported->Release();
    grown->Release();
    queue->Release();
    list->Release();
    base_list->Release();
    allocator->Release();
    table->Release();
    device7->Release();
    device->Release();
    base->Release();
}

// The tier a device reports follows what its GPU can do.
void test_raytracing_tier() {
    auto gpu = std::make_shared<FakeGpu>("tier", 9);
    fake_gpus().assign({gpu});
    fake_log() = {};
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)) == S_OK);
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 options{};
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options, sizeof(options)) ==
          S_OK);
    CHECK(options.RaytracingTier == D3D12_RAYTRACING_TIER_NOT_SUPPORTED);
    gpu->rays = true;
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options, sizeof(options)) ==
          S_OK);
    CHECK(options.RaytracingTier == D3D12_RAYTRACING_TIER_1_1);
    device->Release();
}
