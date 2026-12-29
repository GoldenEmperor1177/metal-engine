// Ray tracing pipelines: the program builds acceleration structures of a square, a square whose
// geometry is not opaque and a box, with four instances that use different hit groups, makes a
// state object of a shader library, fills the shader tables with the identifiers the object gives,
// and launches a grid of twenty-two rays with DispatchRays. Each cell of the grid sends one ray at
// a scene that is made to hit, miss, skip the closest-hit shader, be masked out, trace a second
// ray, run an any-hit shader, ask an intersection shader for a sphere or call a callable shader;
// what the shaders wrote is checked on the CPU. The shaders are made as a collection, and a
// pipeline imports it.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "raytracing_shaders.h"

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        const HRESULT hr_ = (expr);                                                                \
        if (FAILED(hr_)) {                                                                         \
            std::fprintf(stderr, "%s failed: 0x%08x\n", #expr, (unsigned)hr_);                     \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

namespace {

void print_diagnostic(const char* message) {
    std::fprintf(stderr, "metal-engine: %s\n", message);
}

D3D12_RESOURCE_DESC buffer_desc(UINT64 size, UINT flags) {
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    std::memcpy(&d.Flags, &flags, sizeof(flags));
    return d;
}

struct Cell {
    float data[4];
    float depth;
};

} // namespace

int main() {
    ME_SetLogCallback(print_diagnostic);
    ID3D12Device* base_device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&base_device)));
    ID3D12Device5* device = nullptr;
    CHECK(base_device->QueryInterface(IID_PPV_ARGS(&device)));
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5 = {};
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5,
                                           sizeof(options5))) ||
        options5.RaytracingTier < D3D12_RAYTRACING_TIER_1_0) {
        std::printf("raytracing: this GPU has no ray tracing, nothing to check\n");
        return 0;
    }

    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));

    // The global root signature: the scene as a root view, and the results as another.
    D3D12_ROOT_PARAMETER parameters[2] = {};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    D3D12_ROOT_SIGNATURE_DESC root_desc = {};
    root_desc.NumParameters = 2;
    root_desc.pParameters = parameters;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr));
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)));
    blob->Release();

    // The local root signature of the first hit group and the second miss shader, and the global
    // one, are in the library: two constants, a buffer to read, a counter to add to and a table.

    // The state object: the library, two hit groups, the sizes, two levels of recursion, and the
    // root signatures.
    D3D12_DXIL_LIBRARY_DESC library = {};
    library.DXILLibrary = {kRayTracingLib, kRayTracingLibSize};
    D3D12_HIT_GROUP_DESC group_a = {};
    group_a.HitGroupExport = L"HitGroupA";
    group_a.Type = D3D12_HIT_GROUP_TYPE_TRIANGLES;
    group_a.ClosestHitShaderImport = L"HitA";
    D3D12_HIT_GROUP_DESC group_b = group_a;
    group_b.HitGroupExport = L"HitGroupB";
    group_b.ClosestHitShaderImport = L"HitB";
    D3D12_HIT_GROUP_DESC group_c = group_a;
    group_c.HitGroupExport = L"HitGroupC";
    group_c.ClosestHitShaderImport = L"HitC";
    group_c.AnyHitShaderImport = L"AnyAlpha";
    D3D12_HIT_GROUP_DESC group_d = {};
    group_d.HitGroupExport = L"HitGroupD";
    group_d.Type = D3D12_HIT_GROUP_TYPE_PROCEDURAL_PRIMITIVE;
    group_d.ClosestHitShaderImport = L"HitD";
    group_d.IntersectionShaderImport = L"SphereIntersect";
    D3D12_RAYTRACING_SHADER_CONFIG shader_config = {};
    shader_config.MaxPayloadSizeInBytes = 32;
    shader_config.MaxAttributeSizeInBytes = 8;
    D3D12_RAYTRACING_PIPELINE_CONFIG pipeline_config = {};
    pipeline_config.MaxTraceRecursionDepth = 2;
    // The shaders, hit groups and local root signature are a collection, which the pipeline then
    // imports with the sizes and the recursion depth.
    D3D12_STATE_SUBOBJECT parts[5] = {};
    parts[0] = {D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &library};
    parts[1] = {D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP, &group_a};
    parts[2] = {D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP, &group_b};
    parts[3] = {D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP, &group_c};
    parts[4] = {D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP, &group_d};
    D3D12_STATE_OBJECT_DESC collection_desc = {};
    collection_desc.Type = D3D12_STATE_OBJECT_TYPE_COLLECTION;
    collection_desc.NumSubobjects = 5;
    collection_desc.pSubobjects = parts;
    ID3D12StateObject* collection = nullptr;
    CHECK(device->CreateStateObject(&collection_desc, IID_PPV_ARGS(&collection)));
    D3D12_EXISTING_COLLECTION_DESC existing = {collection, 0, nullptr};
    D3D12_STATE_SUBOBJECT subobjects[3] = {};
    subobjects[0] = {D3D12_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, &existing};
    subobjects[1] = {D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG, &shader_config};
    subobjects[2] = {D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, &pipeline_config};
    D3D12_STATE_OBJECT_DESC state_desc = {};
    state_desc.Type = D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE;
    state_desc.NumSubobjects = 3;
    state_desc.pSubobjects = subobjects;
    ID3D12StateObject* state = nullptr;
    CHECK(device->CreateStateObject(&state_desc, IID_PPV_ARGS(&state)));
    ID3D12StateObjectProperties* properties = nullptr;
    CHECK(state->QueryInterface(IID_PPV_ARGS(&properties)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    auto make = [&](const D3D12_HEAP_PROPERTIES& heap, UINT64 size, UINT flags,
                    D3D12_RESOURCE_STATES state_at_start, ID3D12Resource** out) {
        const D3D12_RESOURCE_DESC desc = buffer_desc(size, flags);
        return device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state_at_start,
                                               nullptr, IID_PPV_ARGS(out));
    };

    // The shader tables: the ray generation record, two miss records and two hit group records,
    // each 64 bytes apart.
    ID3D12Resource* table = nullptr;
    CHECK(make(upload_heap, 512, 0, D3D12_RESOURCE_STATE_GENERIC_READ, &table));
    void* mapped = nullptr;
    CHECK(table->Map(0, nullptr, &mapped));
    std::memset(mapped, 0, 512);
    const auto put = [&](UINT offset, LPCWSTR name) {
        const void* identifier = properties->GetShaderIdentifier(name);
        if (identifier == nullptr) {
            return false;
        }
        std::memcpy(static_cast<char*>(mapped) + offset, identifier,
                    D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES);
        return true;
    };
    if (!put(0, L"RayGen") || !put(64, L"Miss0") || !put(128, L"Miss1") ||
        !put(192, L"HitGroupA") || !put(256, L"HitGroupB") || !put(320, L"HitGroupC") ||
        !put(384, L"HitGroupD") || !put(448, L"Callable0")) {
        std::fprintf(stderr, "raytracing: a shader has no identifier\n");
        return 1;
    }
    // The arguments after the identifiers of the two shaders with a local root signature: the
    // constants 2.0 and 5, then the addresses of a buffer holding 10.0 and of a counter.
    ID3D12Resource* local_data = nullptr;
    ID3D12Resource* counter = nullptr;
    ID3D12Resource* counter_readback = nullptr;
    CHECK(make(upload_heap, 256, 0, D3D12_RESOURCE_STATE_GENERIC_READ, &local_data));
    ID3D12Resource* rays_buffer = nullptr;
    CHECK(make(upload_heap, 256, 0, D3D12_RESOURCE_STATE_GENERIC_READ, &rays_buffer));
    D3D12_INDIRECT_ARGUMENT_DESC rays_argument = {};
    rays_argument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS;
    D3D12_COMMAND_SIGNATURE_DESC rays_signature_desc = {};
    rays_signature_desc.ByteStride = sizeof(D3D12_DISPATCH_RAYS_DESC);
    rays_signature_desc.NumArgumentDescs = 1;
    rays_signature_desc.pArgumentDescs = &rays_argument;
    ID3D12CommandSignature* rays_signature = nullptr;
    CHECK(device->CreateCommandSignature(&rays_signature_desc, nullptr,
                                         IID_PPV_ARGS(&rays_signature)));
    void* data_mapped = nullptr;
    CHECK(local_data->Map(0, nullptr, &data_mapped));
    const float data_values[2] = {0.0f, 10.0f};
    std::memcpy(data_mapped, data_values, sizeof(data_values));
    local_data->Unmap(0, nullptr);
    CHECK(make(default_heap, 256, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
               D3D12_RESOURCE_STATE_COPY_DEST, &counter));
    CHECK(make(readback_heap, 256, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST,
               &counter_readback));
    // The table: two views of the buffer the root descriptor names, one starting at its second
    // float, and a view of the counter's buffer from its fifth.
    D3D12_DESCRIPTOR_HEAP_DESC table_heap_desc = {};
    table_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    table_heap_desc.NumDescriptors = 3;
    table_heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* table_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&table_heap_desc, IID_PPV_ARGS(&table_heap)));
    const UINT table_step =
        device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE slot = table_heap->GetCPUDescriptorHandleForHeapStart();
    for (UINT first = 0; first < 2; ++first) {
        D3D12_SHADER_RESOURCE_VIEW_DESC view = {};
        view.Format = DXGI_FORMAT_R32_TYPELESS;
        view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Buffer.FirstElement = first;
        view.Buffer.NumElements = 2 - first;
        view.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
        device->CreateShaderResourceView(local_data, &view, slot);
        slot.ptr += table_step;
    }
    D3D12_UNORDERED_ACCESS_VIEW_DESC out_view = {};
    out_view.Format = DXGI_FORMAT_R32_TYPELESS;
    out_view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    out_view.Buffer.FirstElement = 4;
    out_view.Buffer.NumElements = 4;
    out_view.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    device->CreateUnorderedAccessView(counter, nullptr, &out_view, slot);
    for (const UINT record : {128u, 192u}) {
        char* at = static_cast<char*>(mapped) + record + 32;
        const float scale = 2.0f;
        const UINT extra = 5;
        const UINT64 data_address = local_data->GetGPUVirtualAddress();
        const UINT64 counter_address = counter->GetGPUVirtualAddress();
        std::memcpy(at, &scale, 4);
        std::memcpy(at + 4, &extra, 4);
        std::memcpy(at + 8, &data_address, 8);
        std::memcpy(at + 16, &counter_address, 8);
        const UINT64 table_handle = table_heap->GetGPUDescriptorHandleForHeapStart().ptr;
        std::memcpy(at + 24, &table_handle, 8);
    }
    table->Unmap(0, nullptr);

    // The scene: a unit square of two triangles, and a top level structure of two instances of it.
    const float vertices[12] = {0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0};
    const unsigned short indices[6] = {0, 1, 2, 2, 1, 3};
    const float box[6] = {0, 0, 0, 1, 1, 1};
    ID3D12Resource* geometry = nullptr;
    CHECK(make(upload_heap, 1024, 0, D3D12_RESOURCE_STATE_GENERIC_READ, &geometry));
    CHECK(geometry->Map(0, nullptr, &mapped));
    std::memcpy(mapped, vertices, sizeof(vertices));
    std::memcpy(static_cast<char*>(mapped) + 256, indices, sizeof(indices));
    std::memcpy(static_cast<char*>(mapped) + 512, box, sizeof(box));
    geometry->Unmap(0, nullptr);
    D3D12_RAYTRACING_GEOMETRY_DESC geometry_description = {};
    geometry_description.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    geometry_description.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
    geometry_description.Triangles.VertexBuffer.StartAddress = geometry->GetGPUVirtualAddress();
    geometry_description.Triangles.VertexBuffer.StrideInBytes = 12;
    geometry_description.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    geometry_description.Triangles.VertexCount = 4;
    geometry_description.Triangles.IndexBuffer = geometry->GetGPUVirtualAddress() + 256;
    geometry_description.Triangles.IndexFormat = DXGI_FORMAT_R16_UINT;
    geometry_description.Triangles.IndexCount = 6;
    // The same square with geometry that is not opaque, so that its hits go to an any-hit shader,
    // and a box for the intersection shader.
    D3D12_RAYTRACING_GEOMETRY_DESC clear_description = geometry_description;
    clear_description.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
    D3D12_RAYTRACING_GEOMETRY_DESC box_description = {};
    box_description.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS;
    box_description.AABBs.AABBCount = 1;
    box_description.AABBs.AABBs.StartAddress = geometry->GetGPUVirtualAddress() + 512;
    box_description.AABBs.AABBs.StrideInBytes = sizeof(box);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS bottom_inputs = {};
    bottom_inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    bottom_inputs.NumDescs = 1;
    bottom_inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    bottom_inputs.pGeometryDescs = &geometry_description;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS clear_inputs = bottom_inputs;
    clear_inputs.pGeometryDescs = &clear_description;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS box_inputs = bottom_inputs;
    box_inputs.pGeometryDescs = &box_description;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO bottom_info = {};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&bottom_inputs, &bottom_info);
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO box_info = {};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&box_inputs, &box_info);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS top_inputs = {};
    top_inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    top_inputs.NumDescs = 4;
    top_inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO top_info = {};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&top_inputs, &top_info);
    UINT64 scratch_size = bottom_info.ScratchDataSizeInBytes;
    for (const UINT64 other : {top_info.ScratchDataSizeInBytes, box_info.ScratchDataSizeInBytes}) {
        scratch_size = other > scratch_size ? other : scratch_size;
    }
    ID3D12Resource* bottom = nullptr;
    ID3D12Resource* clear_bottom = nullptr;
    ID3D12Resource* box_bottom = nullptr;
    ID3D12Resource* top = nullptr;
    ID3D12Resource* scratch = nullptr;
    ID3D12Resource* results = nullptr;
    ID3D12Resource* readback = nullptr;
    const UINT result_bytes = static_cast<UINT>(size_t{22} * 2 * 4 * sizeof(float));
    CHECK(make(default_heap, bottom_info.ResultDataMaxSizeInBytes,
               D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
               D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, &bottom));
    CHECK(make(default_heap, bottom_info.ResultDataMaxSizeInBytes,
               D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
               D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, &clear_bottom));
    CHECK(make(default_heap, box_info.ResultDataMaxSizeInBytes,
               D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
               D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, &box_bottom));
    CHECK(make(default_heap, top_info.ResultDataMaxSizeInBytes,
               D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
               D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, &top));
    CHECK(make(default_heap, scratch_size, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
               D3D12_RESOURCE_STATE_UNORDERED_ACCESS, &scratch));
    CHECK(make(default_heap, result_bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
               D3D12_RESOURCE_STATE_UNORDERED_ACCESS, &results));
    CHECK(make(readback_heap, result_bytes, D3D12_RESOURCE_FLAG_NONE,
               D3D12_RESOURCE_STATE_COPY_DEST, &readback));

    // The second instance is moved two to the right and uses the second hit group.
    ID3D12Resource* instances = nullptr;
    CHECK(make(upload_heap, 256, 0, D3D12_RESOURCE_STATE_GENERIC_READ, &instances));
    D3D12_RAYTRACING_INSTANCE_DESC instance_data[4] = {};
    for (int i = 0; i < 4; ++i) {
        instance_data[i].Transform[0][0] = instance_data[i].Transform[1][1] =
            instance_data[i].Transform[2][2] = 1.0f;
        instance_data[i].InstanceMask = 0x0f;
        instance_data[i].InstanceContributionToHitGroupIndex = static_cast<UINT>(i);
        instance_data[i].AccelerationStructure = bottom->GetGPUVirtualAddress();
    }
    instance_data[0].InstanceID = 7;
    instance_data[1].InstanceID = 9;
    instance_data[1].Transform[0][3] = 2.0f;
    instance_data[2].InstanceID = 11;
    instance_data[2].Transform[0][3] = 4.0f;
    instance_data[2].AccelerationStructure = clear_bottom->GetGPUVirtualAddress();
    instance_data[3].InstanceID = 13;
    instance_data[3].Transform[0][3] = 8.0f;
    instance_data[3].AccelerationStructure = box_bottom->GetGPUVirtualAddress();
    CHECK(instances->Map(0, nullptr, &mapped));
    std::memcpy(mapped, instance_data, sizeof(instance_data));
    instances->Unmap(0, nullptr);
    top_inputs.InstanceDescs = instances->GetGPUVirtualAddress();

    ID3D12GraphicsCommandList* base_list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&base_list)));
    ID3D12GraphicsCommandList4* list = nullptr;
    CHECK(base_list->QueryInterface(IID_PPV_ARGS(&list)));
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build = {};
    build.Inputs = bottom_inputs;
    build.DestAccelerationStructureData = bottom->GetGPUVirtualAddress();
    build.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
    list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    barrier.UAV.pResource = bottom;
    list->ResourceBarrier(1, &barrier);
    barrier.UAV.pResource = scratch;
    list->ResourceBarrier(1, &barrier);
    build.Inputs = clear_inputs;
    build.DestAccelerationStructureData = clear_bottom->GetGPUVirtualAddress();
    list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    barrier.UAV.pResource = clear_bottom;
    list->ResourceBarrier(1, &barrier);
    barrier.UAV.pResource = scratch;
    list->ResourceBarrier(1, &barrier);
    build.Inputs = box_inputs;
    build.DestAccelerationStructureData = box_bottom->GetGPUVirtualAddress();
    list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    barrier.UAV.pResource = box_bottom;
    list->ResourceBarrier(1, &barrier);
    barrier.UAV.pResource = scratch;
    list->ResourceBarrier(1, &barrier);
    build.Inputs = top_inputs;
    build.DestAccelerationStructureData = top->GetGPUVirtualAddress();
    list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    barrier.UAV.pResource = top;
    list->ResourceBarrier(1, &barrier);

    // The counter starts at zero.
    list->CopyBufferRegion(counter, 0, local_data, 64, 16);
    D3D12_RESOURCE_BARRIER counter_barrier = {};
    counter_barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    counter_barrier.Transition.pResource = counter;
    counter_barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    counter_barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    counter_barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    list->ResourceBarrier(1, &counter_barrier);
    list->SetComputeRootSignature(root);
    ID3D12DescriptorHeap* heaps[] = {table_heap};
    list->SetDescriptorHeaps(1, heaps);
    list->SetPipelineState1(state);
    list->SetComputeRootShaderResourceView(0, top->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(1, results->GetGPUVirtualAddress());
    D3D12_DISPATCH_RAYS_DESC rays = {};
    const D3D12_GPU_VIRTUAL_ADDRESS base = table->GetGPUVirtualAddress();
    rays.RayGenerationShaderRecord = {base, 64};
    rays.MissShaderTable = {base + 64, 128, 64};
    rays.HitGroupTable = {base + 192, 256, 64};
    rays.CallableShaderTable = {base + 448, 64, 64};
    rays.Width = 11;
    rays.Height = 2;
    rays.Depth = 1;
    list->DispatchRays(&rays);
    // The same launch again through ExecuteIndirect, from a description in a buffer.
    void* description = nullptr;
    CHECK(rays_buffer->Map(0, nullptr, &description));
    std::memcpy(description, &rays, sizeof(rays));
    rays_buffer->Unmap(0, nullptr);
    list->ExecuteIndirect(rays_signature, 1, rays_buffer, 0, nullptr, 0);
    D3D12_RESOURCE_BARRIER to_copy = {};
    to_copy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    to_copy.Transition.pResource = results;
    to_copy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    to_copy.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    to_copy.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    list->ResourceBarrier(1, &to_copy);
    counter_barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    counter_barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    list->ResourceBarrier(1, &counter_barrier);
    list->CopyBufferRegion(counter_readback, 0, counter, 0, 32);
    list->CopyBufferRegion(readback, 0, results, 0, result_bytes);
    CHECK(list->Close());

    ID3D12CommandList* lists[] = {list};
    queue->ExecuteCommandLists(1, lists);
    ID3D12Fence* fence = nullptr;
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    HANDLE fence_event = ME_CreateEvent(FALSE, FALSE);
    CHECK(queue->Signal(fence, 1));
    if (fence->GetCompletedValue() < 1) {
        CHECK(fence->SetEventOnCompletion(1, fence_event));
        ME_WaitForSingleObject(fence_event, ME_INFINITE);
    }

    // What each cell should hold. Rays in the second row use the second miss shader.
    struct Expected {
        float data[4];
        float depth;
        float local; // what a local root argument gave the shader, or -9 when none was read
    };
    // The hit group with a local root signature gives 2 * 10 + 5 to its shader, and 10 from the
    // table; the second miss shader gives 2.
    const Expected row0[11] = {
        {{1, 1, 7, 0.25f}, 1000, 35}, {{2, 1, 9, 0.25f}, 2000, -9},  {{-1, 0, 0, 0}, 1, -9},
        {{5, 5, 5, 5}, 0, -9},        {{-1, 0, 0, 0}, 1, -9},        {{1, 1, 7, 101}, 1000, 35},
        {{-1, 0, 0, 0}, 11, -9},      {{3, 1, 11, 0.25f}, 3011, -9}, {{4, 1, 13, -1}, 4007, -9},
        {{-1, 0, 0, 0}, 1, -9},       {{2, 4, 6, 108}, 77, -9}};
    Expected row1[11];
    std::memcpy(row1, row0, sizeof(row0));
    for (const unsigned miss : {2u, 4u, 6u, 9u}) {
        row1[miss].data[0] = -2; // the second row uses the second miss shader
        row1[miss].local = 2;
    }
    const float* values = nullptr;
    CHECK(readback->Map(0, nullptr, reinterpret_cast<void**>(const_cast<float**>(&values))));
    unsigned wrong = 0;
    for (unsigned y = 0; y < 2; ++y) {
        for (unsigned x = 0; x < 11; ++x) {
            const float* got = values + size_t{y * 11 + x} * 8;
            const Expected& e = y == 0 ? row0[x] : row1[x];
            bool ok = std::fabs(got[4] - e.depth) < 1e-4f && std::fabs(got[7] - e.local) < 1e-4f;
            for (int k = 0; k < 4; ++k) {
                ok = ok && std::fabs(got[k] - e.data[k]) < 1e-4f;
            }
            ok =
                ok && got[5] == 11.0f && got[6] == static_cast<float>(y); // the launch size and row
            if (!ok) {
                std::printf("raytracing: cell %u,%u gave %g %g %g %g | %g %g, expected %g %g %g "
                            "%g | %g\n",
                            x, y, got[0], got[1], got[2], got[3], got[4], got[5], e.data[0],
                            e.data[1], e.data[2], e.data[3], e.depth);
                ++wrong;
            }
        }
    }
    readback->Unmap(0, nullptr);
    // The counter every call of the first hit group added 5 to: four calls, in each of two
    // launches.
    const UINT* counted = nullptr;
    CHECK(
        counter_readback->Map(0, nullptr, reinterpret_cast<void**>(const_cast<UINT**>(&counted))));
    if (counted[0] != 40) {
        std::printf("raytracing: the counter holds %u, expected 40\n", counted[0]);
        ++wrong;
    }
    if (counted[4] != 77) {
        std::printf("raytracing: the table's buffer holds %u, expected 77\n", counted[4]);
        ++wrong;
    }
    counter_readback->Unmap(0, nullptr);
    std::printf("raytracing: %u cells or counters wrong of 23\n", wrong);
    return wrong == 0 ? 0 : 1;
}
