// Inline ray tracing: the program builds a bottom level acceleration structure of two triangles and
// a box and a top level one with two instances of it, and a compute shader traces nine rays with
// RayQuery. The hit distances, instance and primitive numbers and barycentric coordinates are
// checked on the CPU.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "inlineray_shaders.h"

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

D3D12_RESOURCE_DESC buffer_desc(UINT64 size, D3D12_RESOURCE_FLAGS flags) {
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Flags = flags;
    return d;
}

// The build flags are a set; this sets them without the header's operators, whose results the
// static analyzer takes for values the enumeration does not have.
void set_flags(D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS* flags, UINT value) {
    std::memcpy(flags, &value, sizeof(value));
}

struct Expected {
    bool hit;
    float status; // 1 for a triangle, 2 for a box
    float t;
    float instance_id;
    float primitive;
    float u, v;
    float instance_index;
    float geometry;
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
        options5.RaytracingTier < D3D12_RAYTRACING_TIER_1_1) {
        std::printf("inlineray: this GPU has no inline ray tracing, nothing to check\n");
        return 0;
    }

    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));

    // Root signature: the structure as a root view, and the results as another.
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
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso = {};
    pso.pRootSignature = root;
    pso.CS = {kInlineRayCS, kInlineRayCSSize};
    ID3D12PipelineState* pipeline = nullptr;
    CHECK(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;

    // The geometry: a unit square of two triangles, vertices then 16-bit indices.
    const float vertices[12] = {0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0};
    const unsigned short indices[6] = {0, 1, 2, 2, 1, 3};
    const float box[6] = {4, 0, 0, 5, 1, 1}; // one box, for the shader to intersect
    const D3D12_RESOURCE_DESC geometry_desc =
        buffer_desc(512 + sizeof(box), D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* geometry = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &geometry_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&geometry)));
    void* mapped = nullptr;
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

    // A structure holds geometry of one kind, so the box has a structure of its own.
    D3D12_RAYTRACING_GEOMETRY_DESC box_description = {};
    box_description.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS;
    box_description.AABBs.AABBCount = 1;
    box_description.AABBs.AABBs.StartAddress = geometry->GetGPUVirtualAddress() + 512;
    box_description.AABBs.AABBs.StrideInBytes = sizeof(box);

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS bottom_inputs = {};
    bottom_inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    bottom_inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    bottom_inputs.NumDescs = 1;
    bottom_inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    bottom_inputs.pGeometryDescs = &geometry_description;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS box_inputs = bottom_inputs;
    box_inputs.pGeometryDescs = &box_description;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO bottom_info = {};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&bottom_inputs, &bottom_info);
    if (bottom_info.ResultDataMaxSizeInBytes == 0) {
        std::fprintf(stderr, "inlineray: the bottom level structure has no size\n");
        return 1;
    }

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS top_inputs = {};
    top_inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    set_flags(&top_inputs.Flags, 4u | 1u); // fast trace, and allowed to be updated
    top_inputs.NumDescs = 3;
    top_inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO top_info = {};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&top_inputs, &top_info);
    if (top_info.ResultDataMaxSizeInBytes == 0) {
        std::fprintf(stderr, "inlineray: the top level structure has no size\n");
        return 1;
    }

    UINT64 scratch_size = bottom_info.ScratchDataSizeInBytes;
    for (const UINT64 other :
         {top_info.ScratchDataSizeInBytes, top_info.UpdateScratchDataSizeInBytes}) {
        scratch_size = other > scratch_size ? other : scratch_size;
    }
    auto make_default = [&](UINT64 size, D3D12_RESOURCE_STATES state, ID3D12Resource** out) {
        const D3D12_RESOURCE_DESC desc =
            buffer_desc(size, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        return device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc, state,
                                               nullptr, IID_PPV_ARGS(out));
    };
    ID3D12Resource* bottom = nullptr;
    ID3D12Resource* top = nullptr;
    ID3D12Resource* scratch = nullptr;
    ID3D12Resource* results = nullptr;
    ID3D12Resource* clone = nullptr;
    ID3D12Resource* box_structure = nullptr;
    ID3D12Resource* sizes = nullptr;
    CHECK(make_default(bottom_info.ResultDataMaxSizeInBytes,
                       D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, &bottom));
    CHECK(make_default(top_info.ResultDataMaxSizeInBytes,
                       D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, &top));
    CHECK(make_default(scratch_size, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, &scratch));
    CHECK(make_default(bottom_info.ResultDataMaxSizeInBytes,
                       D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, &clone));
    CHECK(make_default(256, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, &sizes));
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO box_info = {};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&box_inputs, &box_info);
    CHECK(make_default(box_info.ResultDataMaxSizeInBytes,
                       D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, &box_structure));
    const auto result_bytes = static_cast<UINT>(size_t{9} * 2 * 4 * sizeof(float));
    CHECK(make_default(result_bytes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, &results));
    const D3D12_RESOURCE_DESC readback_desc =
        buffer_desc(result_bytes + 256, D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    // Two instances of the bottom level structure: where it is, and moved two right and one back.
    const D3D12_RESOURCE_DESC instance_desc = buffer_desc(256, D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* instances = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &instance_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&instances)));
    D3D12_RAYTRACING_INSTANCE_DESC instance_data[3] = {};
    instance_data[0].Transform[0][0] = instance_data[0].Transform[1][1] =
        instance_data[0].Transform[2][2] = 1.0f;
    instance_data[0].InstanceID = 7;
    instance_data[0].InstanceMask = 0xff;
    instance_data[0].AccelerationStructure = bottom->GetGPUVirtualAddress();
    instance_data[1].Transform[0][0] = instance_data[1].Transform[1][1] =
        instance_data[1].Transform[2][2] = 1.0f;
    instance_data[1].Transform[0][3] = 2.0f;
    instance_data[1].Transform[2][3] = 1.0f;
    instance_data[1].InstanceID = 9;
    instance_data[1].InstanceMask = 0xff;
    instance_data[1].AccelerationStructure = bottom->GetGPUVirtualAddress();
    instance_data[2].Transform[0][0] = instance_data[2].Transform[1][1] =
        instance_data[2].Transform[2][2] = 1.0f;
    instance_data[2].InstanceID = 11;
    instance_data[2].InstanceMask = 0xff;
    instance_data[2].AccelerationStructure = box_structure->GetGPUVirtualAddress();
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
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC post = {};
    post.DestBuffer = sizes->GetGPUVirtualAddress();
    post.InfoType = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_CURRENT_SIZE;
    list->BuildRaytracingAccelerationStructure(&build, 1, &post);
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    barrier.UAV.pResource = bottom;
    list->ResourceBarrier(1, &barrier);
    barrier.UAV.pResource = scratch;
    list->ResourceBarrier(1, &barrier);
    build.Inputs = box_inputs;
    build.DestAccelerationStructureData = box_structure->GetGPUVirtualAddress();
    list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    barrier.UAV.pResource = box_structure;
    list->ResourceBarrier(1, &barrier);
    barrier.UAV.pResource = scratch;
    list->ResourceBarrier(1, &barrier);
    build.Inputs = top_inputs;
    build.DestAccelerationStructureData = top->GetGPUVirtualAddress();
    list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    barrier.UAV.pResource = top;
    list->ResourceBarrier(1, &barrier);

    list->SetComputeRootSignature(root);
    list->SetPipelineState(pipeline);
    list->SetComputeRootShaderResourceView(0, top->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(1, results->GetGPUVirtualAddress());
    list->Dispatch(1, 1, 1);
    D3D12_RESOURCE_BARRIER to_copy = {};
    to_copy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    to_copy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    auto transition = [&](ID3D12GraphicsCommandList4* l, ID3D12Resource* resource,
                          D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        to_copy.Transition.pResource = resource;
        to_copy.Transition.StateBefore = before;
        to_copy.Transition.StateAfter = after;
        l->ResourceBarrier(1, &to_copy);
    };
    transition(list, results, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
               D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(list, sizes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
               D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(readback, 0, results, 0, result_bytes);
    list->CopyBufferRegion(readback, result_bytes, sizes, 0, 8);
    CHECK(list->Close());

    ID3D12Fence* fence = nullptr;
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    HANDLE fence_event = ME_CreateEvent(FALSE, FALSE);
    UINT64 fence_value = 0;
    auto run = [&](ID3D12GraphicsCommandList4* l) -> HRESULT {
        ID3D12CommandList* lists[] = {l};
        queue->ExecuteCommandLists(1, lists);
        const HRESULT hr = queue->Signal(fence, ++fence_value);
        if (FAILED(hr)) {
            return hr;
        }
        if (fence->GetCompletedValue() < fence_value) {
            const HRESULT wait = fence->SetEventOnCompletion(fence_value, fence_event);
            if (FAILED(wait)) {
                return wait;
            }
            ME_WaitForSingleObject(fence_event, ME_INFINITE);
        }
        return S_OK;
    };
    CHECK(run(list));

    // What each ray should find: a hit says its distance, the instance id and index, the primitive
    // and the barycentric weights of the second and third vertex.
    unsigned wrong = 0;
    auto check = [&](const char* phase, const Expected(&expected)[9]) {
        const float* values = nullptr;
        if (FAILED(readback->Map(0, nullptr,
                                 reinterpret_cast<void**>(const_cast<float**>(&values))))) {
            ++wrong;
            return;
        }
        for (unsigned i = 0; i < 9; ++i) {
            const float* got = values + size_t{i} * 8;
            const Expected& e = expected[i];
            const bool hit = got[0] != 0.0f;
            bool ok = hit == e.hit && (!hit || got[0] == e.status);
            if (ok && hit) {
                ok = std::fabs(got[1] - e.t) < 1e-4f && got[2] == e.instance_id &&
                     got[3] == e.primitive && std::fabs(got[4] - e.u) < 1e-4f &&
                     std::fabs(got[5] - e.v) < 1e-4f && got[6] == e.instance_index &&
                     got[7] == e.geometry;
            }
            if (!ok) {
                std::printf("inlineray: %s: ray %u gave %g %g %g %g | %g %g %g %g\n", phase, i,
                            got[0], got[1], got[2], got[3], got[4], got[5], got[6], got[7]);
                ++wrong;
            }
        }
        readback->Unmap(0, nullptr);
    };
    const Expected first_phase[9] = {
        {true, 1, 1.0f, 7, 0, 0.25f, 0.25f, 0, 0}, {true, 1, 1.0f, 7, 1, 0.25f, 0.50f, 0, 0},
        {true, 1, 1.0f, 7, 0, 0.10f, 0.60f, 0, 0}, {true, 1, 2.0f, 9, 0, 0.25f, 0.25f, 1, 0},
        {true, 1, 2.0f, 9, 1, 0.25f, 0.50f, 1, 0}, {false, 0, 0, 0, 0, 0, 0, 0, 0},
        {false, 0, 0, 0, 0, 0, 0, 0, 0},           {false, 0, 0, 0, 0, 0, 0, 0, 0},
        {true, 2, 1.0f, 11, 0, 0, 0, 2, 0}};
    check("built", first_phase);
    {
        // The size the build reported is the one its structure has.
        const UINT64* size = nullptr;
        CHECK(readback->Map(0, nullptr, reinterpret_cast<void**>(const_cast<UINT64**>(&size))));
        const UINT64 reported =
            *reinterpret_cast<const UINT64*>(reinterpret_cast<const char*>(size) + result_bytes);
        if (reported == 0 || reported > bottom_info.ResultDataMaxSizeInBytes) {
            std::printf("inlineray: the reported size %llu is not in 1 to %llu\n",
                        (unsigned long long)reported,
                        (unsigned long long)bottom_info.ResultDataMaxSizeInBytes);
            ++wrong;
        }
        readback->Unmap(0, nullptr);
    }

    // The second round: clone the bottom level structure, point the second instance at the clone,
    // move it one further back, and update the top level structure in place.
    CHECK(allocator->Reset());
    ID3D12GraphicsCommandList* base_second = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&base_second)));
    ID3D12GraphicsCommandList4* second = nullptr;
    CHECK(base_second->QueryInterface(IID_PPV_ARGS(&second)));
    second->CopyRaytracingAccelerationStructure(
        clone->GetGPUVirtualAddress(), bottom->GetGPUVirtualAddress(),
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_CLONE);
    barrier.UAV.pResource = clone;
    second->ResourceBarrier(1, &barrier);
    instance_data[1].AccelerationStructure = clone->GetGPUVirtualAddress();
    instance_data[1].Transform[2][3] = 3.0f;
    CHECK(instances->Map(0, nullptr, &mapped));
    std::memcpy(mapped, instance_data, sizeof(instance_data));
    instances->Unmap(0, nullptr);
    build.Inputs = top_inputs;
    set_flags(&build.Inputs.Flags, 4u | 1u | 0x20u); // and perform an update
    build.SourceAccelerationStructureData = top->GetGPUVirtualAddress();
    build.DestAccelerationStructureData = top->GetGPUVirtualAddress();
    build.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
    second->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    barrier.UAV.pResource = top;
    second->ResourceBarrier(1, &barrier);
    second->SetComputeRootSignature(root);
    second->SetPipelineState(pipeline);
    second->SetComputeRootShaderResourceView(0, top->GetGPUVirtualAddress());
    second->SetComputeRootUnorderedAccessView(1, results->GetGPUVirtualAddress());
    transition(second, results, D3D12_RESOURCE_STATE_COPY_SOURCE,
               D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    second->Dispatch(1, 1, 1);
    transition(second, results, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
               D3D12_RESOURCE_STATE_COPY_SOURCE);
    second->CopyBufferRegion(readback, 0, results, 0, result_bytes);
    CHECK(second->Close());
    CHECK(run(second));
    const Expected second_phase[9] = {
        {true, 1, 1.0f, 7, 0, 0.25f, 0.25f, 0, 0}, {true, 1, 1.0f, 7, 1, 0.25f, 0.50f, 0, 0},
        {true, 1, 1.0f, 7, 0, 0.10f, 0.60f, 0, 0}, {true, 1, 4.0f, 9, 0, 0.25f, 0.25f, 1, 0},
        {true, 1, 4.0f, 9, 1, 0.25f, 0.50f, 1, 0}, {false, 0, 0, 0, 0, 0, 0, 0, 0},
        {false, 0, 0, 0, 0, 0, 0, 0, 0},           {false, 0, 0, 0, 0, 0, 0, 0, 0},
        {true, 2, 1.0f, 11, 0, 0, 0, 2, 0}};
    check("updated", second_phase);
    std::printf("inlineray: %u values wrong over 18 rays\n", wrong);
    return wrong == 0 ? 0 : 1;
}
