// More of what a program does with acceleration structures: a bottom level structure whose geometry
// has its own transform, a top level structure whose instances are given by address, a bottom level
// structure serialized and deserialized, and a ray traced from a pixel shader with the structure in
// a descriptor table. The results are the same four rays every time, checked on the CPU.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cmath>
#include <cstdio>
#include <cstring>

#include "rayextras_shaders.h"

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

D3D12_RESOURCE_DESC buffer_desc(UINT64 size, UINT flags = 0) {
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

void set_flags(D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS* flags, UINT value) {
    std::memcpy(flags, &value, sizeof(value));
}

struct Expected {
    float status, t, instance_id, primitive;
};

// What the four rays find, with the first instance 7 and the moved one 13.
const Expected kExpected[4] = {{1, 1.0f, 7, 0}, {1, 1.0f, 7, 1}, {1, 1.0f, 13, 0}, {0, 0, 0, 0}};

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
        std::printf("rayextras: this GPU has no inline ray tracing, nothing to check\n");
        return 0;
    }
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;

    // Root signatures: for the compute shader, the structure and the results as root views; for the
    // pixel shader, a table with the structure.
    D3D12_ROOT_PARAMETER compute_parameters[2] = {};
    compute_parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    compute_parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    D3D12_ROOT_SIGNATURE_DESC compute_root_desc = {};
    compute_root_desc.NumParameters = 2;
    compute_root_desc.pParameters = compute_parameters;
    ID3DBlob* blob = nullptr;
    CHECK(D3D12SerializeRootSignature(&compute_root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob,
                                      nullptr));
    ID3D12RootSignature* compute_root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&compute_root)));
    blob->Release();
    D3D12_DESCRIPTOR_RANGE table_range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
    D3D12_ROOT_PARAMETER pixel_parameter = {};
    pixel_parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    pixel_parameter.DescriptorTable = {1, &table_range};
    pixel_parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC pixel_root_desc = {};
    pixel_root_desc.NumParameters = 1;
    pixel_root_desc.pParameters = &pixel_parameter;
    CHECK(D3D12SerializeRootSignature(&pixel_root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob,
                                      nullptr));
    ID3D12RootSignature* pixel_root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&pixel_root)));
    blob->Release();

    D3D12_COMPUTE_PIPELINE_STATE_DESC compute_pso = {};
    compute_pso.pRootSignature = compute_root;
    compute_pso.CS = {kRayExtrasCS, kRayExtrasCSSize};
    ID3D12PipelineState* compute_pipeline = nullptr;
    CHECK(device->CreateComputePipelineState(&compute_pso, IID_PPV_ARGS(&compute_pipeline)));
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pixel_pso = {};
    pixel_pso.pRootSignature = pixel_root;
    pixel_pso.VS = {kRayExtrasVS, kRayExtrasVSSize};
    pixel_pso.PS = {kRayExtrasPS, kRayExtrasPSSize};
    pixel_pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pixel_pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pixel_pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pixel_pso.SampleMask = UINT_MAX;
    pixel_pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pixel_pso.NumRenderTargets = 1;
    pixel_pso.RTVFormats[0] = DXGI_FORMAT_R32G32B32A32_FLOAT;
    pixel_pso.SampleDesc.Count = 1;
    ID3D12PipelineState* pixel_pipeline = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&pixel_pso, IID_PPV_ARGS(&pixel_pipeline)));

    // Geometry, the geometry's transform (moves everything up by three), and the instance
    // descriptions with the addresses that name them.
    const float vertices[12] = {0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0};
    const unsigned short indices[6] = {0, 1, 2, 2, 1, 3};
    const float transform[12] = {1, 0, 0, 0, 0, 1, 0, 3, 0, 0, 1, 0};
    ID3D12Resource* geometry = nullptr;
    const D3D12_RESOURCE_DESC geometry_desc = buffer_desc(1024);
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &geometry_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&geometry)));
    void* mapped = nullptr;
    CHECK(geometry->Map(0, nullptr, &mapped));
    std::memcpy(mapped, vertices, sizeof(vertices));
    std::memcpy(static_cast<char*>(mapped) + 256, indices, sizeof(indices));
    std::memcpy(static_cast<char*>(mapped) + 512, transform, sizeof(transform));
    geometry->Unmap(0, nullptr);
    D3D12_RAYTRACING_GEOMETRY_DESC plain = {};
    plain.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    plain.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
    plain.Triangles.VertexBuffer.StartAddress = geometry->GetGPUVirtualAddress();
    plain.Triangles.VertexBuffer.StrideInBytes = 12;
    plain.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    plain.Triangles.VertexCount = 4;
    plain.Triangles.IndexBuffer = geometry->GetGPUVirtualAddress() + 256;
    plain.Triangles.IndexFormat = DXGI_FORMAT_R16_UINT;
    plain.Triangles.IndexCount = 6;
    D3D12_RAYTRACING_GEOMETRY_DESC moved = plain;
    moved.Triangles.Transform3x4 = geometry->GetGPUVirtualAddress() + 512;

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS bottom_inputs = {};
    bottom_inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    set_flags(&bottom_inputs.Flags, 4);
    bottom_inputs.NumDescs = 1;
    bottom_inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    bottom_inputs.pGeometryDescs = &plain;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS moved_inputs = bottom_inputs;
    moved_inputs.pGeometryDescs = &moved;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS top_inputs = {};
    top_inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    set_flags(&top_inputs.Flags, 4);
    top_inputs.NumDescs = 2;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO bottom_info = {};
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO top_info = {};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&bottom_inputs, &bottom_info);
    device->GetRaytracingAccelerationStructurePrebuildInfo(&top_inputs, &top_info);
    if (bottom_info.ResultDataMaxSizeInBytes == 0 || top_info.ResultDataMaxSizeInBytes == 0) {
        std::fprintf(stderr, "rayextras: a structure has no size\n");
        return 1;
    }
    const UINT64 scratch_size = bottom_info.ScratchDataSizeInBytes > top_info.ScratchDataSizeInBytes
                                    ? bottom_info.ScratchDataSizeInBytes
                                    : top_info.ScratchDataSizeInBytes;
    auto make = [&](UINT64 size, D3D12_RESOURCE_STATES state, ID3D12Resource** out) {
        const D3D12_RESOURCE_DESC desc =
            buffer_desc(size, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        return device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc, state,
                                               nullptr, IID_PPV_ARGS(out));
    };
    constexpr D3D12_RESOURCE_STATES kStructure =
        D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE;
    ID3D12Resource *plain_structure = nullptr, *moved_structure = nullptr, *restored = nullptr;
    ID3D12Resource *top_pointers = nullptr, *top_array = nullptr, *scratch = nullptr;
    ID3D12Resource *serialized = nullptr, *results = nullptr, *sizes = nullptr;
    CHECK(make(bottom_info.ResultDataMaxSizeInBytes, kStructure, &plain_structure));
    CHECK(make(bottom_info.ResultDataMaxSizeInBytes, kStructure, &moved_structure));
    CHECK(make(bottom_info.ResultDataMaxSizeInBytes, kStructure, &restored));
    CHECK(make(top_info.ResultDataMaxSizeInBytes, kStructure, &top_pointers));
    CHECK(make(top_info.ResultDataMaxSizeInBytes, kStructure, &top_array));
    CHECK(make(scratch_size, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, &scratch));
    CHECK(make(65536, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, &serialized));
    CHECK(make(256, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, &sizes));
    CHECK(make(64, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, &results));

    // The instances: two of 64 bytes each, and a buffer of their addresses. A second set uses the
    // structure that was serialized and brought back.
    ID3D12Resource* instances = nullptr;
    ID3D12Resource* pointers = nullptr;
    ID3D12Resource* instances_restored = nullptr;
    const D3D12_RESOURCE_DESC instance_desc = buffer_desc(256);
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &instance_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&instances)));
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &instance_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&pointers)));
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &instance_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&instances_restored)));
    D3D12_RAYTRACING_INSTANCE_DESC data[2] = {};
    for (int i = 0; i < 2; ++i) {
        data[i].Transform[0][0] = data[i].Transform[1][1] = data[i].Transform[2][2] = 1.0f;
        data[i].InstanceMask = 0xff;
    }
    data[0].InstanceID = 7;
    data[0].AccelerationStructure = plain_structure->GetGPUVirtualAddress();
    data[1].InstanceID = 13;
    data[1].AccelerationStructure = moved_structure->GetGPUVirtualAddress();
    CHECK(instances->Map(0, nullptr, &mapped));
    std::memcpy(mapped, data, sizeof(data));
    instances->Unmap(0, nullptr);
    const D3D12_GPU_VIRTUAL_ADDRESS addresses[2] = {instances->GetGPUVirtualAddress(),
                                                    instances->GetGPUVirtualAddress() +
                                                        sizeof(D3D12_RAYTRACING_INSTANCE_DESC)};
    CHECK(pointers->Map(0, nullptr, &mapped));
    std::memcpy(mapped, addresses, sizeof(addresses));
    pointers->Unmap(0, nullptr);
    data[0].AccelerationStructure = restored->GetGPUVirtualAddress();
    CHECK(instances_restored->Map(0, nullptr, &mapped));
    std::memcpy(mapped, data, sizeof(data));
    instances_restored->Unmap(0, nullptr);

    // Results, the picture, and where they are read back.
    D3D12_RESOURCE_DESC picture_desc = buffer_desc(0);
    picture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    picture_desc.Width = 16;
    picture_desc.Height = 1;
    picture_desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    picture_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    set_flags(
        reinterpret_cast<D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS*>(&picture_desc.Flags),
        D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    ID3D12Resource* picture = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &picture_desc,
                                          D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                          IID_PPV_ARGS(&picture)));
    D3D12_DESCRIPTOR_HEAP_DESC rtv_desc = {};
    rtv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtv_desc.NumDescriptors = 1;
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&rtv_heap)));
    device->CreateRenderTargetView(picture, nullptr,
                                   rtv_heap->GetCPUDescriptorHandleForHeapStart());
    D3D12_DESCRIPTOR_HEAP_DESC srv_desc = {};
    srv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srv_desc.NumDescriptors = 1;
    srv_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* srv_heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&srv_desc, IID_PPV_ARGS(&srv_heap)));
    D3D12_SHADER_RESOURCE_VIEW_DESC view = {};
    view.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.RaytracingAccelerationStructure.Location = top_array->GetGPUVirtualAddress();
    device->CreateShaderResourceView(nullptr, &view,
                                     srv_heap->GetCPUDescriptorHandleForHeapStart());
    // Readback: the compute results (64 bytes), the picture (256), the two sizes, and the size the
    // serialization says it needs.
    ID3D12Resource* readback = nullptr;
    const D3D12_RESOURCE_DESC readback_desc = buffer_desc(1024);
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    ID3D12GraphicsCommandList* base_list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&base_list)));
    ID3D12GraphicsCommandList4* list = nullptr;
    CHECK(base_list->QueryInterface(IID_PPV_ARGS(&list)));
    auto uav_barrier = [&](ID3D12Resource* resource) {
        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        barrier.UAV.pResource = resource;
        list->ResourceBarrier(1, &barrier);
    };
    auto transition = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                          D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = resource;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = before;
        barrier.Transition.StateAfter = after;
        list->ResourceBarrier(1, &barrier);
    };
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build = {};
    build.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
    auto build_structure =
        [&](const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS& inputs,
            ID3D12Resource* destination, UINT postbuilds,
            const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC* post) {
            build.Inputs = inputs;
            build.DestAccelerationStructureData = destination->GetGPUVirtualAddress();
            list->BuildRaytracingAccelerationStructure(&build, postbuilds, post);
            uav_barrier(destination);
            uav_barrier(scratch);
        };
    // The structures: one plain, one with the geometry's transform, and the plain one asked how big
    // its serialized form is.
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC serialization_info = {};
    serialization_info.DestBuffer = sizes->GetGPUVirtualAddress();
    serialization_info.InfoType =
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_SERIALIZATION;
    build_structure(bottom_inputs, plain_structure, 1, &serialization_info);
    build_structure(moved_inputs, moved_structure, 0, nullptr);
    // The plain structure serialized, and brought back into another buffer.
    list->CopyRaytracingAccelerationStructure(
        serialized->GetGPUVirtualAddress(), plain_structure->GetGPUVirtualAddress(),
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_SERIALIZE);
    uav_barrier(serialized);
    list->CopyRaytracingAccelerationStructure(
        restored->GetGPUVirtualAddress(), serialized->GetGPUVirtualAddress(),
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_DESERIALIZE);
    uav_barrier(restored);
    // One top level structure over instances given by address, one over the instances themselves
    // that uses the restored structure.
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS pointer_inputs = top_inputs;
    pointer_inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY_OF_POINTERS;
    pointer_inputs.InstanceDescs = pointers->GetGPUVirtualAddress();
    build_structure(pointer_inputs, top_pointers, 0, nullptr);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS array_inputs = top_inputs;
    array_inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    array_inputs.InstanceDescs = instances_restored->GetGPUVirtualAddress();
    build_structure(array_inputs, top_array, 0, nullptr);

    CHECK(list->Close());
    ID3D12CommandList* build_lists[] = {list};
    queue->ExecuteCommandLists(1, build_lists);
    ID3D12Fence* build_fence = nullptr;
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&build_fence)));
    HANDLE build_event = ME_CreateEvent(FALSE, FALSE);
    CHECK(queue->Signal(build_fence, 1));
    if (build_fence->GetCompletedValue() < 1) {
        CHECK(build_fence->SetEventOnCompletion(1, build_event));
        ME_WaitForSingleObject(build_event, ME_INFINITE);
    }
    CHECK(allocator->Reset());
    CHECK(list->Reset(allocator, nullptr));
    // The compute shader traces against the structure of addresses.
    list->SetComputeRootSignature(compute_root);
    list->SetPipelineState(compute_pipeline);
    list->SetComputeRootShaderResourceView(0, top_pointers->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(1, results->GetGPUVirtualAddress());
    list->Dispatch(1, 1, 1);
    // The pixel shader traces against the other, from a table.
    list->SetGraphicsRootSignature(pixel_root);
    list->SetPipelineState(pixel_pipeline);
    ID3D12DescriptorHeap* heaps[] = {srv_heap};
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootDescriptorTable(0, srv_heap->GetGPUDescriptorHandleForHeapStart());
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    const float clear[4] = {7, 7, 7, 7}; // what a pixel the shader does not write holds
    list->ClearRenderTargetView(rtv, clear, 0, nullptr);
    const D3D12_VIEWPORT viewport = {0, 0, 16, 1, 0, 1};
    const D3D12_RECT scissor = {0, 0, 16, 1};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);
    transition(results, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(picture, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(sizes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(readback, 0, results, 0, 64);
    list->CopyBufferRegion(readback, 768, sizes, 0, 16);
    D3D12_TEXTURE_COPY_LOCATION destination = {};
    destination.pResource = readback;
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    destination.PlacedFootprint.Offset = 512; // a multiple of 512, as a footprint needs
    destination.PlacedFootprint.Footprint = {DXGI_FORMAT_R32G32B32A32_FLOAT, 16, 1, 1, 256};
    D3D12_TEXTURE_COPY_LOCATION source = {};
    source.pResource = picture;
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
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

    const float* values = nullptr;
    CHECK(readback->Map(0, nullptr, reinterpret_cast<void**>(const_cast<float**>(&values))));
    unsigned wrong = 0;
    auto matches = [](const float* got, const Expected& e) {
        const bool hit = got[0] == 1.0f;
        if (hit != (e.status == 1.0f)) {
            return false;
        }
        return !hit || (std::fabs(got[1] - e.t) < 1e-4f && got[2] == e.instance_id &&
                        got[3] == e.primitive);
    };
    for (unsigned i = 0; i < 4; ++i) {
        const float* compute = values + size_t{i} * 4;
        const float* pixel = values + 128 + size_t{i} * 4;
        if (!matches(compute, kExpected[i])) {
            std::printf("rayextras: compute ray %u gave %g %g %g %g\n", i, compute[0], compute[1],
                        compute[2], compute[3]);
            ++wrong;
        }
        if (!matches(pixel, kExpected[i])) {
            std::printf("rayextras: pixel ray %u gave %g %g %g %g\n", i, pixel[0], pixel[1],
                        pixel[2], pixel[3]);
            ++wrong;
        }
    }
    // The serialization information: some bytes, and no pointers after the header of a bottom level
    // structure.
    unsigned long long info[2];
    std::memcpy(info, reinterpret_cast<const char*>(values) + 768, sizeof(info));
    if (info[0] < 56 || info[0] > 65536 || info[1] != 0) {
        std::printf("rayextras: serialization says %llu bytes and %llu pointers\n", info[0],
                    info[1]);
        ++wrong;
    }
    std::printf("rayextras: %u values wrong over eight rays\n", wrong);
    readback->Unmap(0, nullptr);
    return wrong == 0 ? 0 : 1;
}
