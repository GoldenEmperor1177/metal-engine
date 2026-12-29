// 16-bit arithmetic on the GPU: half floats, 16-bit integers and minimum precision types, with the
// results read back and checked.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "precision_shaders.h"

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        const HRESULT hr_ = (expr);                                                                \
        if (FAILED(hr_)) {                                                                         \
            std::fprintf(stderr, "%s failed: 0x%08x\n", #expr, (unsigned)hr_);                     \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

namespace {

constexpr UINT kCount = 64;
constexpr UINT kBytes = kCount * 4;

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

// What a half float holds of a value, as the GPU rounds it (to nearest, ties to even).
float to_half(float value) {
    uint32_t bits;
    std::memcpy(&bits, &value, 4);
    const uint32_t sign = bits & 0x80000000u;
    const int exponent = static_cast<int>((bits >> 23) & 0xff) - 127;
    if (exponent < -14) {
        return 0.0f; // not reached by the values used here
    }
    // 10 bits of mantissa: round the 23 bit one to 10.
    uint32_t mantissa = bits & 0x7fffffu;
    const uint32_t keep = mantissa >> 13;
    const uint32_t rest = mantissa & 0x1fffu;
    uint32_t rounded = keep + (rest > 0x1000u || (rest == 0x1000u && (keep & 1)) ? 1 : 0);
    uint32_t exp_bits = static_cast<uint32_t>(exponent + 127);
    if (rounded == 0x400u) {
        rounded = 0;
        ++exp_bits;
    }
    const uint32_t result = sign | (exp_bits << 23) | (rounded << 13);
    float out;
    std::memcpy(&out, &result, 4);
    return out;
}

} // namespace

int main() {
    ME_SetLogCallback(print_diagnostic);
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));

    // A program that wants 16-bit arithmetic asks first.
    D3D12_FEATURE_DATA_D3D12_OPTIONS4 options4 = {};
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS4, &options4, sizeof(options4)));
    D3D12_FEATURE_DATA_SHADER_MODEL model = {D3D_SHADER_MODEL_6_2};
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &model, sizeof(model)));
    std::printf("precision: native 16-bit ops %s, shader model 6_2 %s\n",
                options4.Native16BitShaderOpsSupported ? "yes" : "no",
                model.HighestShaderModel >= D3D_SHADER_MODEL_6_2 ? "yes" : "no");
    if (!options4.Native16BitShaderOpsSupported ||
        model.HighestShaderModel < D3D_SHADER_MODEL_6_2) {
        return 1;
    }

    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));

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

    ID3D12PipelineState* pipelines[2] = {};
    const struct {
        const unsigned char* code;
        size_t size;
    } shaders[2] = {{kHalfCS, kHalfCSSize}, {kMinCS, kMinCSSize}};
    for (int i = 0; i < 2; ++i) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC pso = {};
        pso.pRootSignature = root;
        pso.CS = {shaders[i].code, shaders[i].size};
        CHECK(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipelines[i])));
    }

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES upload_heap = {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    const D3D12_RESOURCE_DESC input_desc = buffer_desc(kBytes, D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* input = nullptr;
    CHECK(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &input_desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&input)));
    float* values = nullptr;
    CHECK(input->Map(0, nullptr, reinterpret_cast<void**>(&values)));
    for (UINT i = 0; i < kCount; ++i) {
        values[i] = static_cast<float>(i) * 0.37f + 0.1f;
    }
    input->Unmap(0, nullptr);
    const D3D12_RESOURCE_DESC output_desc =
        buffer_desc(kBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    ID3D12Resource* output = nullptr;
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &output_desc,
                                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
                                          IID_PPV_ARGS(&output)));
    const D3D12_RESOURCE_DESC readback_desc =
        buffer_desc(UINT64{kBytes} * 2, D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* readback = nullptr;
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&list)));
    auto transition = [&](D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = output;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = before;
        barrier.Transition.StateAfter = after;
        list->ResourceBarrier(1, &barrier);
    };
    list->SetComputeRootSignature(root);
    for (int i = 0; i < 2; ++i) {
        list->SetPipelineState(pipelines[i]);
        list->SetComputeRootShaderResourceView(0, input->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(1, output->GetGPUVirtualAddress());
        list->Dispatch(1, 1, 1);
        transition(D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->CopyBufferRegion(readback, static_cast<UINT64>(i) * kBytes, output, 0, kBytes);
        transition(D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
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

    const float* got = nullptr;
    CHECK(readback->Map(0, nullptr, reinterpret_cast<void**>(const_cast<float**>(&got))));
    UINT wrong = 0;
    for (UINT i = 0; i < kCount; ++i) {
        // The half shader: the input as a half, times 2.5 plus 0.5 as halves, plus i - 3.
        const float a = to_half(values[i]);
        const float b = to_half(to_half(a * 2.5f) + 0.5f);
        const float half_result = b + (static_cast<float>(i) - 3.0f);
        // The minimum precision shader may use more bits than 16, so it has a wider margin.
        const float min_result = values[i] * 2.0f + static_cast<float>(i);
        const float h = got[i];
        const float m = got[kCount + i];
        if (std::fabs(h - half_result) > 0.02f * (1.0f + std::fabs(half_result)) ||
            std::fabs(m - min_result) > 0.02f * (1.0f + std::fabs(min_result))) {
            if (wrong++ < 8) {
                std::printf("precision: %u half %g (expected %g), min16 %g (expected %g)\n", i, h,
                            half_result, m, min_result);
            }
        }
    }
    std::printf("precision: %u of %u values wrong\n", wrong, kCount);
    readback->Unmap(0, nullptr);

    ME_CloseHandle(fence_event);
    fence->Release();
    list->Release();
    readback->Release();
    output->Release();
    input->Release();
    pipelines[0]->Release();
    pipelines[1]->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
