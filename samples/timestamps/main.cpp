// Times known amounts of GPU work with timestamp queries and checks the times against what was
// asked of the GPU: they must be real (not zero), in order, inside the wall-clock interval of the
// submission, and twice the work must take about twice as long. Also checks that a timestamp
// recorded in one submission can be resolved in a later one, and that the answers hold up over
// many repeats.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <metal_engine.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>

#ifdef ME_DXBC
#include "timestamps_dxbc_shaders.h"
#else
#include "timestamps_shaders.h"
#endif

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        const HRESULT hr_ = (expr);                                                                \
        if (FAILED(hr_)) {                                                                         \
            std::fprintf(stderr, "%s failed: 0x%08x\n", #expr, (unsigned)hr_);                     \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

namespace {

constexpr UINT kThreads = 1u << 20; // enough to keep the GPU busy for a few milliseconds
constexpr UINT kSpin = 4000;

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

uint64_t steady_now() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

} // namespace

int main() {
    ME_SetLogCallback(print_diagnostic);
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));

    D3D12_ROOT_PARAMETER parameters[2] = {};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[0].Constants = {0, 0, 1};
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[1].Descriptor = {0, 0};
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
    pso.CS = {kTimestampsSpin, kTimestampsSpinSize};
    ID3D12PipelineState* spin = nullptr;
    CHECK(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&spin)));

    D3D12_HEAP_PROPERTIES default_heap = {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_PROPERTIES readback_heap = {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;
    ID3D12Resource* out = nullptr;
    D3D12_RESOURCE_DESC desc =
        buffer_desc(UINT64{kThreads} * 4, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    CHECK(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&out)));
    // Eight times per round at offset 8, to prove the offset is honored.
    ID3D12Resource* readback = nullptr;
    desc = buffer_desc(8 + 8 * 8, D3D12_RESOURCE_FLAG_NONE);
    CHECK(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &desc,
                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&readback)));
    D3D12_QUERY_HEAP_DESC query_desc = {};
    query_desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    query_desc.Count = 16;
    ID3D12QueryHeap* queries = nullptr;
    CHECK(device->CreateQueryHeap(&query_desc, IID_PPV_ARGS(&queries)));

    ID3D12Fence* fence = nullptr;
    CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    HANDLE fence_event = ME_CreateEvent(FALSE, FALSE);
    UINT64 fence_value = 0;
    auto finish = [&]() -> HRESULT {
        const HRESULT hr = queue->Signal(fence, ++fence_value);
        if (FAILED(hr)) {
            return hr;
        }
        if (fence->GetCompletedValue() < fence_value) {
            const HRESULT set = fence->SetEventOnCompletion(fence_value, fence_event);
            if (FAILED(set)) {
                return set;
            }
            ME_WaitForSingleObject(fence_event, ME_INFINITE);
        }
        return S_OK;
    };
    auto record = [&](ID3D12GraphicsCommandList* list, UINT rounds) {
        list->SetPipelineState(spin);
        list->SetComputeRootSignature(root);
        list->SetComputeRoot32BitConstant(0, rounds, 0);
        list->SetComputeRootUnorderedAccessView(1, out->GetGPUVirtualAddress());
        list->Dispatch(kThreads / 64, 1, 1);
    };
    auto read = [&](uint64_t times[8]) -> HRESULT {
        const unsigned char* bytes = nullptr;
        const HRESULT hr = readback->Map(
            0, nullptr, reinterpret_cast<void**>(const_cast<unsigned char**>(&bytes)));
        if (SUCCEEDED(hr)) {
            std::memcpy(times, bytes + 8, sizeof(uint64_t) * 8);
            readback->Unmap(0, nullptr);
        }
        return hr;
    };

    UINT wrong = 0;
    auto expect = [&](bool ok, const char* what) {
        if (!ok) {
            std::fprintf(stderr, "wrong: %s\n", what);
            ++wrong;
        }
    };

    UINT64 frequency = 0;
    CHECK(queue->GetTimestampFrequency(&frequency));
#ifndef ME_NATIVE_D3D12 // Metal Engine's clock is in nanoseconds; a real GPU picks its own
    expect(frequency == 1000000000, "the frequency is a billion");
#endif
    UINT64 gpu_clock = 0;
    UINT64 cpu_clock = 0;
    if (FAILED(queue->GetClockCalibration(&gpu_clock, &cpu_clock))) {
        // Some GPUs, virtual ones among them, cannot read their clock between pieces of work.
        std::printf("timestamps: skipped, this GPU cannot read its clock\n");
        queue->Release();
        device->Release();
        return 0;
    }
    const uint64_t now = steady_now();
#ifndef ME_NATIVE_D3D12
    expect((cpu_clock > now ? cpu_clock - now : now - cpu_clock) < 1000000000ull,
           "the calibrated CPU clock is the steady clock");
#else
    (void)now;
#endif

    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&list)));
    CHECK(list->Close());

    // One list: a mark, one unit of work, a mark, two units, a mark and straight away another.
    auto timed_list = [&](UINT rounds) -> HRESULT {
        HRESULT hr = list->Reset(allocator, nullptr);
        if (FAILED(hr)) {
            return hr;
        }
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
        record(list, rounds);
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
        record(list, rounds * 2);
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 2);
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 3);
        list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 4, readback, 8);
        hr = list->Close();
        if (FAILED(hr)) {
            return hr;
        }
        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        return finish();
    };
    CHECK(timed_list(kSpin)); // the first run also compiles the shader
    uint64_t gpu_before = 0;
    uint64_t gpu_after = 0;
    uint64_t cpu_unused = 0;
    CHECK(queue->GetClockCalibration(&gpu_before, &cpu_unused));
    CHECK(timed_list(kSpin));
    CHECK(queue->GetClockCalibration(&gpu_after, &cpu_unused));
    uint64_t t[8] = {};
    CHECK(read(t));
    const double one = static_cast<double>(t[1] - t[0]) / 1e6;
    const double two = static_cast<double>(t[2] - t[1]) / 1e6;
    const double none = static_cast<double>(t[3] - t[2]) / 1e6;
    std::printf("timestamps: one unit %.2f ms, two units %.2f ms, nothing %.3f ms\n", one, two,
                none);
    expect(t[0] != 0 && t[1] != 0 && t[2] != 0 && t[3] != 0, "every time was written");
    expect(t[0] <= t[1] && t[1] <= t[2] && t[2] <= t[3], "times are in order");
    expect(t[0] >= gpu_before && t[3] <= gpu_after, "times are inside the submission");
    expect(one > 0.5, "a unit of work takes measurable time");
    expect(two / one > 1.5 && two / one < 2.6, "twice the work takes about twice as long");
    expect(none < one / 4, "marks with nothing between are close together");

    // The GPU sits idle for a while and then gets a little work: the idle time is not the work's.
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    CHECK(timed_list(1));
    CHECK(read(t));
    const double after_idle = static_cast<double>(t[1] - t[0]) / 1e6;
    std::printf("timestamps: a little work after 40 ms of idle reads %.2f ms\n", after_idle);
    expect(after_idle < 10, "a timestamp does not reach back into idle time");

    // Recorded in one submission, resolved in a later one.
    CHECK(list->Reset(allocator, nullptr));
    list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 8);
    record(list, kSpin);
    list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 9);
    CHECK(list->Close());
    ID3D12CommandList* lists[] = {list};
    queue->ExecuteCommandLists(1, lists);
    CHECK(finish());
    CHECK(list->Reset(allocator, nullptr));
    list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 8, 2, readback, 8);
    CHECK(list->Close());
    queue->ExecuteCommandLists(1, lists);
    CHECK(finish());
    CHECK(read(t));
    expect(t[0] != 0 && t[1] > t[0], "a time resolved in a later submission");
    expect(static_cast<double>(t[1] - t[0]) / 1e6 > 0.5, "and it measures the work between");

    // Many short repeats, each checked: nothing zero, nothing out of order.
    UINT bad = 0;
    constexpr UINT kRepeats = 200;
    for (UINT i = 0; i < kRepeats; ++i) {
        CHECK(timed_list(1 + i % 7));
        CHECK(read(t));
        if (t[0] == 0 || t[0] > t[1] || t[1] > t[2] || t[2] > t[3]) {
            ++bad;
            if (bad < 6) {
                std::fprintf(stderr, "repeat %u (rounds %u): %llu %llu %llu %llu\n", i, 1 + i % 7,
                             (unsigned long long)t[0], (unsigned long long)t[1],
                             (unsigned long long)t[2], (unsigned long long)t[3]);
            }
        }
    }
    expect(bad == 0, "every repeat was complete and in order");
    std::printf("timestamps: %u of %u repeats wrong\n", bad, kRepeats);
    std::printf("timestamps: %u checks wrong\n", wrong);

    ME_CloseHandle(fence_event);
    fence->Release();
    queries->Release();
    readback->Release();
    out->Release();
    list->Release();
    spin->Release();
    root->Release();
    allocator->Release();
    queue->Release();
    device->Release();
    return wrong == 0 ? 0 : 1;
}
