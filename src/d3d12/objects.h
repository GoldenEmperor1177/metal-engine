#pragma once

#include <array>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "core/backend.h"
#include "core/event.h"
#include "d3d12/child.h"
#include "d3d12/root_signature.h"

namespace me::d3d12 {

class Fence final : public Child<ID3D12Fence1> {
public:
    Fence(Device* device, std::shared_ptr<backend::GpuFence> fence, D3D12_FENCE_FLAGS flags)
        : Child(device, IID_ID3D12Fence1), fence_(std::move(fence)), flags_(flags) {}

    D3D12_FENCE_FLAGS STDMETHODCALLTYPE GetCreationFlags() override {
        return flags_;
    }

    backend::GpuFence& backend() const {
        return *fence_;
    }

    UINT64 STDMETHODCALLTYPE GetCompletedValue() override;
    HRESULT STDMETHODCALLTYPE SetEventOnCompletion(UINT64 Value, HANDLE hEvent) override;
    HRESULT STDMETHODCALLTYPE Signal(UINT64 Value) override;

#include "d3d12/generated/fence.inc"

private:
    bool matches_extra(REFIID riid) const override {
        return same_iid(riid, IID_ID3D12Fence);
    }

    std::shared_ptr<backend::GpuFence> fence_;
    D3D12_FENCE_FLAGS flags_;
};

class GraphicsCommandList;

// Only timestamp heaps exist so far. The heap is a buffer of one 64-bit time per slot.
class QueryHeap final : public Child<ID3D12QueryHeap> {
public:
    QueryHeap(Device* device, const D3D12_QUERY_HEAP_DESC& desc,
              std::shared_ptr<backend::GpuBuffer> slots)
        : Child(device, IID_ID3D12QueryHeap), desc_(desc), slots_(std::move(slots)) {}

    const D3D12_QUERY_HEAP_DESC& desc() const {
        return desc_;
    }
    const std::shared_ptr<backend::GpuBuffer>& slots() const {
        return slots_;
    }

private:
    D3D12_QUERY_HEAP_DESC desc_;
    std::shared_ptr<backend::GpuBuffer> slots_;
};

// A command signature: the root arguments each command sets, then one draw or dispatch.
class CommandSignature final : public Child<ID3D12CommandSignature> {
public:
    CommandSignature(Device* device, backend::ExecuteIndirect::Kind kind, uint32_t stride,
                     uint32_t draw_offset, uint32_t command_bytes,
                     std::vector<backend::IndirectBinding> bindings, std::vector<UINT> parameters)
        : Child(device, IID_ID3D12CommandSignature), kind_(kind), stride_(stride),
          draw_offset_(draw_offset), command_bytes_(command_bytes), bindings_(std::move(bindings)),
          parameters_(std::move(parameters)) {}

    backend::ExecuteIndirect::Kind kind() const {
        return kind_;
    }
    uint32_t stride() const {
        return stride_;
    }
    // Where the draw or dispatch arguments lie in a command, and how many bytes a command has.
    uint32_t draw_offset() const {
        return draw_offset_;
    }
    uint32_t command_bytes() const {
        return command_bytes_;
    }
    const std::vector<backend::IndirectBinding>& bindings() const {
        return bindings_;
    }
    // The root parameter of each binding that is a block of root constants.
    const std::vector<UINT>& parameters() const {
        return parameters_;
    }

private:
    backend::ExecuteIndirect::Kind kind_;
    uint32_t stride_;
    uint32_t draw_offset_;
    uint32_t command_bytes_;
    std::vector<backend::IndirectBinding> bindings_;
    std::vector<UINT> parameters_;
};

// Makes the command signature of a D3D12_COMMAND_SIGNATURE_DESC. Returns null and sets *error
// (E_INVALIDARG, or E_NOTIMPL for an argument type that is not supported yet) when it cannot.
CommandSignature* make_command_signature(Device* device, const D3D12_COMMAND_SIGNATURE_DESC* desc,
                                         ID3D12RootSignature* root_signature, HRESULT* error);

class Heap final : public Child<ID3D12Heap> {
public:
    Heap(Device* device, const D3D12_HEAP_DESC& desc, std::shared_ptr<backend::GpuHeap> heap)
        : Child(device, IID_ID3D12Heap), desc_(desc), heap_(std::move(heap)) {}

    D3D12_HEAP_DESC STDMETHODCALLTYPE GetDesc() override {
        return desc_;
    }
    backend::GpuHeap& backend() const {
        return *heap_;
    }

private:
    D3D12_HEAP_DESC desc_;
    std::shared_ptr<backend::GpuHeap> heap_;
};

class CommandQueue final : public Child<ID3D12CommandQueue> {
public:
    CommandQueue(Device* device, const D3D12_COMMAND_QUEUE_DESC& desc,
                 std::unique_ptr<backend::GpuQueue> queue)
        : Child(device, IID_ID3D12CommandQueue), desc_(desc), queue_(std::move(queue)) {}

    backend::GpuQueue& backend() const {
        return *queue_;
    }

    void on_named(const std::string& name) override {
        queue_->set_label(name);
    }

    void STDMETHODCALLTYPE ExecuteCommandLists(UINT NumCommandLists,
                                               ID3D12CommandList* const* ppCommandLists) override;
    HRESULT STDMETHODCALLTYPE Signal(ID3D12Fence* pFence, UINT64 Value) override;
    HRESULT STDMETHODCALLTYPE Wait(ID3D12Fence* pFence, UINT64 Value) override;
    void STDMETHODCALLTYPE UpdateTileMappings(
        ID3D12Resource* pResource, UINT NumResourceRegions,
        const D3D12_TILED_RESOURCE_COORDINATE* pResourceRegionStartCoordinates,
        const D3D12_TILE_REGION_SIZE* pResourceRegionSizes, ID3D12Heap* pHeap, UINT NumRanges,
        const D3D12_TILE_RANGE_FLAGS* pRangeFlags, const UINT* pHeapRangeStartOffsets,
        const UINT* pRangeTileCounts, D3D12_TILE_MAPPING_FLAGS Flags) override;
    void STDMETHODCALLTYPE CopyTileMappings(
        ID3D12Resource* pDstResource,
        const D3D12_TILED_RESOURCE_COORDINATE* pDstRegionStartCoordinate,
        ID3D12Resource* pSrcResource,
        const D3D12_TILED_RESOURCE_COORDINATE* pSrcRegionStartCoordinate,
        const D3D12_TILE_REGION_SIZE* pRegionSize, D3D12_TILE_MAPPING_FLAGS Flags) override;
    D3D12_COMMAND_QUEUE_DESC STDMETHODCALLTYPE GetDesc() override {
        return desc_;
    }
    // Timestamps are in nanoseconds, so a second is a billion of them.
    HRESULT STDMETHODCALLTYPE GetTimestampFrequency(UINT64* pFrequency) override {
        if (pFrequency == nullptr) {
            return E_INVALIDARG;
        }
        *pFrequency = 1000000000;
        return S_OK;
    }
    // The CPU value is on the clock of std::chrono::steady_clock, which is what the Windows
    // compatibility header's QueryPerformanceCounter reads, at its frequency of a billion.
    HRESULT STDMETHODCALLTYPE GetClockCalibration(UINT64* pGpuTimestamp,
                                                  UINT64* pCpuTimestamp) override {
        if (pGpuTimestamp == nullptr || pCpuTimestamp == nullptr) {
            return E_INVALIDARG;
        }
        return queue_->calibrate_clocks(pGpuTimestamp, pCpuTimestamp) ? S_OK : E_FAIL;
    }

#include "d3d12/generated/command_queue.inc"

private:
    D3D12_COMMAND_QUEUE_DESC desc_;
    std::unique_ptr<backend::GpuQueue> queue_;
};

class CommandAllocator final : public Child<ID3D12CommandAllocator> {
public:
    CommandAllocator(Device* device, D3D12_COMMAND_LIST_TYPE type)
        : Child(device, IID_ID3D12CommandAllocator), type_(type) {}

    D3D12_COMMAND_LIST_TYPE type() const {
        return type_;
    }

    HRESULT STDMETHODCALLTYPE Reset() override {
        return S_OK;
    }

private:
    D3D12_COMMAND_LIST_TYPE type_;
};

// One slot of a descriptor heap. A CPU or GPU descriptor handle is the address of a slot.
struct Descriptor {
    enum class Kind : uint8_t {
        None,
        RenderTarget,
        ConstantBuffer,
        ShaderResource,
        DepthStencil,
        UnorderedAccess,
        Sampler
    };

    Kind kind = Kind::None;
    std::shared_ptr<backend::GpuTexture> texture;
    std::shared_ptr<backend::GpuBuffer> buffer;
    std::shared_ptr<backend::GpuSampler> sampler;
    uint64_t offset = 0;
    uint64_t size = 0;
    // Shader resource views: format 0 keeps the texture's own format.
    uint32_t view_format = 0;
    uint32_t first_mip = 0;
    uint32_t mip_count = 0;
    uint32_t first_layer = 0;
    uint32_t layer_count = 1;
    uint32_t dimension = 0; // 0 two-dimensional, 1 array, 2 cube, 3 cube array, 4 multisampled
    // Shader resource views: the component mapping, four 3-bit sources and the always-set bit 12.
    uint32_t swizzle = 0x1688;
    // Depth views: the D3D12_DSV_FLAGS read-only bits, whose planes cannot be cleared through it.
    uint32_t read_only = 0;
    // Unordered access views of structured buffers: the 32-bit counter, when the view has one.
    std::shared_ptr<backend::GpuBuffer> counter;
    uint64_t counter_offset = 0;
    // The resource the view was made of and the subresource it starts at, for the debug layer's
    // check of the state a resource is in when it is used.
    uint64_t resource_id = 0;
    uint32_t subresource = 0;
};

class DescriptorHeap final : public Child<ID3D12DescriptorHeap> {
public:
    DescriptorHeap(Device* device, const D3D12_DESCRIPTOR_HEAP_DESC& desc);
    ~DescriptorHeap() override;

    // Held while a slot is written and while the slots are copied for a snapshot.
    std::mutex& slots_mutex() {
        return slots_mutex_;
    }
    // Called when a slot has been written, so that the arrays built from the heap for shaders that
    // index it are made again.
    void touch() {
        version_.fetch_add(1);
    }
    // The heap's slots as such a shader reads them, made again only after a write.
    std::shared_ptr<backend::GpuDescriptorSnapshot> snapshot();

    D3D12_DESCRIPTOR_HEAP_DESC STDMETHODCALLTYPE GetDesc() override {
        return desc_;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE STDMETHODCALLTYPE GetCPUDescriptorHandleForHeapStart() override {
        return {reinterpret_cast<SIZE_T>(slots_.data())};
    }
    D3D12_GPU_DESCRIPTOR_HANDLE STDMETHODCALLTYPE GetGPUDescriptorHandleForHeapStart() override {
        if ((desc_.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) == 0) {
            return {};
        }
        return {reinterpret_cast<UINT64>(slots_.data())};
    }

    // The slot a GPU handle points at, or null if the handle is outside this heap.
    const Descriptor* slot_at(UINT64 gpu_handle, size_t* remaining) const;

#include "d3d12/generated/descriptor_heap.inc"

private:
    D3D12_DESCRIPTOR_HEAP_DESC desc_;
    std::vector<Descriptor> slots_;
    std::atomic<uint64_t> version_{1};
    std::mutex slots_mutex_;
    uint64_t snapshot_version_ = 0;
    std::shared_ptr<backend::GpuDescriptorSnapshot> snapshot_;
};

class Resource final : public Child<ID3D12Resource> {
public:
    Resource(Device* device, const D3D12_RESOURCE_DESC& desc,
             std::shared_ptr<backend::GpuTexture> texture)
        : Child(device, IID_ID3D12Resource), desc_(desc), texture_(std::move(texture)) {}

    Resource(Device* device, const D3D12_RESOURCE_DESC& desc,
             std::shared_ptr<backend::GpuBuffer> buffer);

    ~Resource() override;

    void on_named(const std::string& name) override;

    const std::shared_ptr<backend::GpuTexture>& texture() const {
        return texture_;
    }
    const std::shared_ptr<backend::GpuBuffer>& buffer() const {
        return buffer_;
    }
    // A number no other resource of the process has, for the checks that remember resources
    // without holding them.
    uint64_t id() const {
        return id_;
    }
    // Which tiles of a reserved texture have memory, as the queue calls so far have left them.
    std::vector<bool>& mapped_tiles() {
        return mapped_tiles_;
    }
    // One more than the largest valid subresource index. Exact except for depth-stencil formats,
    // where it allows for two planes.
    UINT subresource_limit() const;

    D3D12_RESOURCE_DESC STDMETHODCALLTYPE GetDesc() override {
        return desc_;
    }
    HRESULT STDMETHODCALLTYPE Map(UINT Subresource, const D3D12_RANGE* pReadRange,
                                  void** ppData) override;
    void STDMETHODCALLTYPE Unmap(UINT Subresource, const D3D12_RANGE* pWrittenRange) override;
    D3D12_GPU_VIRTUAL_ADDRESS STDMETHODCALLTYPE GetGPUVirtualAddress() override {
        return va_;
    }

    HRESULT STDMETHODCALLTYPE WriteToSubresource(UINT DstSubresource, const D3D12_BOX* pDstBox,
                                                 const void* pSrcData, UINT SrcRowPitch,
                                                 UINT SrcDepthPitch) override;
    HRESULT STDMETHODCALLTYPE ReadFromSubresource(void* pDstData, UINT DstRowPitch,
                                                  UINT DstDepthPitch, UINT SrcSubresource,
                                                  const D3D12_BOX* pSrcBox) override;
    HRESULT STDMETHODCALLTYPE GetHeapProperties(D3D12_HEAP_PROPERTIES* pHeapProperties,
                                                D3D12_HEAP_FLAGS* pHeapFlags) override;

    // Remembers the heap a committed or placed resource lives in, for GetHeapProperties. A
    // reserved resource has none.
    Resource* with_heap(const D3D12_HEAP_PROPERTIES& properties, D3D12_HEAP_FLAGS flags) {
        heap_properties_ = properties;
        heap_flags_ = flags;
        has_heap_ = true;
        return this;
    }

#include "d3d12/generated/resource.inc"

private:
    static uint64_t next_id();

    D3D12_HEAP_PROPERTIES heap_properties_{};
    D3D12_HEAP_FLAGS heap_flags_ = D3D12_HEAP_FLAG_NONE;
    bool has_heap_ = false;

    D3D12_RESOURCE_DESC desc_;
    std::shared_ptr<backend::GpuTexture> texture_;
    std::shared_ptr<backend::GpuBuffer> buffer_;
    std::vector<bool> mapped_tiles_;
    D3D12_GPU_VIRTUAL_ADDRESS va_ = 0;
    uint64_t id_ = next_id();
};

class RootSignature final : public Child<ID3D12RootSignature> {
public:
    RootSignature(Device* device, RootSignatureModel model)
        : Child(device, IID_ID3D12RootSignature), model_(std::move(model)) {
        flatten(&model_);
    }

    const RootSignatureModel& model() const {
        return model_;
    }

private:
    RootSignatureModel model_;
};

// What the debug layer's checks need to know of a pipeline, taken from its description.
struct PipelineTraits {
    bool known = false;
    bool uses_heaps = false; // a shader indexes the descriptor heaps
    bool compute = false;
    uintptr_t root_signature = 0; // for comparing only, never followed
    uint32_t vertex_slots = 0;    // bit N: the input layout reads vertex buffer slot N
    uint32_t topology_type = 0;
    UINT render_targets = 0;
    uint32_t formats[8] = {};
    uint32_t depth_format = 0;
    uint64_t key = 0; // of what the pipeline was made from, for caches and libraries
};

class PipelineState final : public Child<ID3D12PipelineState> {
public:
    PipelineState(Device* device, std::shared_ptr<backend::GpuPipeline> pipeline,
                  const PipelineTraits& traits = {})
        : Child(device, IID_ID3D12PipelineState), pipeline_(std::move(pipeline)), traits_(traits) {}

    const PipelineTraits& traits() const {
        return traits_;
    }

    const std::shared_ptr<backend::GpuPipeline>& pipeline() const {
        return pipeline_;
    }

    HRESULT STDMETHODCALLTYPE GetCachedBlob(ID3DBlob** ppBlob) override;

#include "d3d12/generated/pipeline_state.inc"

private:
    std::shared_ptr<backend::GpuPipeline> pipeline_;
    PipelineTraits traits_;
};

struct StateModel;

// A ray tracing pipeline: the kernel its shaders became, and the identifiers a program copies into
// its shader tables. Or a collection, which has no kernel and only what it is made of.
class StateObject final : public Child<ID3D12StateObject> {
public:
    struct Export {
        std::string name;
        std::array<uint8_t, 32> identifier;
        uint64_t stack_bytes = 0;
    };

    StateObject(Device* device, std::shared_ptr<backend::GpuPipeline> pipeline,
                std::vector<Export> exports, const PipelineTraits& traits, uint64_t stack_bytes,
                bool ray_addresses, std::shared_ptr<const StateModel> model)
        : Child(device, IID_ID3D12StateObject), pipeline_(std::move(pipeline)),
          exports_(std::move(exports)), traits_(traits), stack_bytes_(stack_bytes),
          ray_addresses_(ray_addresses), model_(std::move(model)), properties_(*this) {}

    // What the object is made of, for a collection to be imported and an object to grow.
    const StateModel* model() const {
        return model_.get();
    }

    // Whether the shaders read addresses from their shader table records.
    bool ray_addresses() const {
        return ray_addresses_;
    }

    const PipelineTraits& traits() const {
        return traits_;
    }
    const std::shared_ptr<backend::GpuPipeline>& pipeline() const {
        return pipeline_;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;

private:
    // ID3D12StateObjectProperties, which the object answers for as a second interface.
    class Properties final : public ID3D12StateObjectProperties {
    public:
        explicit Properties(StateObject& owner) : owner_(owner) {}
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
            return owner_.QueryInterface(riid, ppvObject);
        }
        ULONG STDMETHODCALLTYPE AddRef() override {
            return owner_.AddRef();
        }
        ULONG STDMETHODCALLTYPE Release() override {
            return owner_.Release();
        }
        void* STDMETHODCALLTYPE GetShaderIdentifier(LPCWSTR pExportName) override;
        UINT64 STDMETHODCALLTYPE GetShaderStackSize(LPCWSTR pExportName) override;
        UINT64 STDMETHODCALLTYPE GetPipelineStackSize() override {
            return owner_.stack_bytes_;
        }
        void STDMETHODCALLTYPE SetPipelineStackSize(UINT64 PipelineStackSizeInBytes) override {
            owner_.stack_bytes_ = PipelineStackSizeInBytes;
        }

    private:
        StateObject& owner_;
    };

    std::shared_ptr<backend::GpuPipeline> pipeline_;
    std::vector<Export> exports_;
    PipelineTraits traits_;
    uint64_t stack_bytes_;
    bool ray_addresses_;
    std::shared_ptr<const StateModel> model_;
    Properties properties_;
};

// A descriptor table set on a command list. D3D12 reads descriptors when the list executes, so a
// program may write them after setting the table; the bindings are made at ExecuteCommandLists.
struct TableBinding {
    size_t position = 0; // the bindings go in front of the command at this index
    std::vector<D3D12_DESCRIPTOR_RANGE1> ranges;
    uint32_t stages = 0;
    bool compute = false;
    std::shared_ptr<DescriptorHeap> heap; // keeps the table's memory alive
    const Descriptor* table = nullptr;
    size_t available = 0; // descriptors from the table's start to the end of the heap
};

class GraphicsCommandList final : public Child<ID3D12GraphicsCommandList8> {
public:
    GraphicsCommandList(Device* device, D3D12_COMMAND_LIST_TYPE type)
        : Child(device, IID_ID3D12GraphicsCommandList), type_(type),
          stream_(std::make_shared<backend::CommandStream>()) {}

    ~GraphicsCommandList() override;

    bool closed() const {
        return closed_;
    }
    // The commands to submit, with every descriptor table read as it is now.
    std::shared_ptr<const backend::CommandStream> submission() const;

    D3D12_COMMAND_LIST_TYPE STDMETHODCALLTYPE GetType() override {
        return type_;
    }
    HRESULT STDMETHODCALLTYPE Close() override;
    HRESULT STDMETHODCALLTYPE Reset(ID3D12CommandAllocator* pAllocator,
                                    ID3D12PipelineState* pInitialState) override;
    // A timestamp has no beginning; an occlusion query counts what is drawn until EndQuery.
    void STDMETHODCALLTYPE BeginQuery(ID3D12QueryHeap* pQueryHeap, D3D12_QUERY_TYPE Type,
                                      UINT Index) override;
    void STDMETHODCALLTYPE SetMarker(UINT Metadata, const void* pData, UINT Size) override;
    void STDMETHODCALLTYPE BeginEvent(UINT Metadata, const void* pData, UINT Size) override;
    void STDMETHODCALLTYPE EndEvent() override;
    void STDMETHODCALLTYPE EndQuery(ID3D12QueryHeap* pQueryHeap, D3D12_QUERY_TYPE Type,
                                    UINT Index) override;
    void STDMETHODCALLTYPE ExecuteIndirect(ID3D12CommandSignature* pCommandSignature,
                                           UINT MaxCommandCount, ID3D12Resource* pArgumentBuffer,
                                           UINT64 ArgumentBufferOffset,
                                           ID3D12Resource* pCountBuffer,
                                           UINT64 CountBufferOffset) override;
    void STDMETHODCALLTYPE ResolveQueryData(ID3D12QueryHeap* pQueryHeap, D3D12_QUERY_TYPE Type,
                                            UINT StartIndex, UINT NumQueries,
                                            ID3D12Resource* pDestinationBuffer,
                                            UINT64 AlignedDestinationBufferOffset) override;
    void STDMETHODCALLTYPE SetPredication(ID3D12Resource* pBuffer, UINT64 AlignedBufferOffset,
                                          D3D12_PREDICATION_OP Operation) override;
    void STDMETHODCALLTYPE ClearUnorderedAccessViewUint(
        D3D12_GPU_DESCRIPTOR_HANDLE ViewGPUHandleInCurrentHeap,
        D3D12_CPU_DESCRIPTOR_HANDLE ViewCPUHandle, ID3D12Resource* pResource, const UINT Values[4],
        UINT NumRects, const D3D12_RECT* pRects) override;
    void STDMETHODCALLTYPE ClearUnorderedAccessViewFloat(
        D3D12_GPU_DESCRIPTOR_HANDLE ViewGPUHandleInCurrentHeap,
        D3D12_CPU_DESCRIPTOR_HANDLE ViewCPUHandle, ID3D12Resource* pResource, const FLOAT Values[4],
        UINT NumRects, const D3D12_RECT* pRects) override;
    void STDMETHODCALLTYPE BeginRenderPass(
        UINT NumRenderTargets, const D3D12_RENDER_PASS_RENDER_TARGET_DESC* pRenderTargets,
        const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC* pDepthStencil,
        D3D12_RENDER_PASS_FLAGS Flags) override;
    void STDMETHODCALLTYPE EndRenderPass() override;
    void STDMETHODCALLTYPE
    WriteBufferImmediate(UINT Count, const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER* pParams,
                         const D3D12_WRITEBUFFERIMMEDIATE_MODE* pModes) override;
    void STDMETHODCALLTYPE ClearRenderTargetView(D3D12_CPU_DESCRIPTOR_HANDLE RenderTargetView,
                                                 const FLOAT ColorRGBA[4], UINT NumRects,
                                                 const D3D12_RECT* pRects) override;
    void STDMETHODCALLTYPE ClearDepthStencilView(D3D12_CPU_DESCRIPTOR_HANDLE DepthStencilView,
                                                 D3D12_CLEAR_FLAGS ClearFlags, FLOAT Depth,
                                                 UINT8 Stencil, UINT NumRects,
                                                 const D3D12_RECT* pRects) override;
    void STDMETHODCALLTYPE IASetIndexBuffer(const D3D12_INDEX_BUFFER_VIEW* pView) override;
    void STDMETHODCALLTYPE DrawIndexedInstanced(UINT IndexCountPerInstance, UINT InstanceCount,
                                                UINT StartIndexLocation, INT BaseVertexLocation,
                                                UINT StartInstanceLocation) override;
    void STDMETHODCALLTYPE SetComputeRootSignature(ID3D12RootSignature* pRootSignature) override;
    void STDMETHODCALLTYPE SetComputeRootDescriptorTable(
        UINT RootParameterIndex, D3D12_GPU_DESCRIPTOR_HANDLE BaseDescriptor) override;
    void STDMETHODCALLTYPE SetComputeRootConstantBufferView(
        UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) override;
    void STDMETHODCALLTYPE SetGraphicsRoot32BitConstant(UINT RootParameterIndex, UINT SrcData,
                                                        UINT DestOffsetIn32BitValues) override;
    void STDMETHODCALLTYPE SetComputeRoot32BitConstant(UINT RootParameterIndex, UINT SrcData,
                                                       UINT DestOffsetIn32BitValues) override;
    void STDMETHODCALLTYPE SetGraphicsRoot32BitConstants(UINT RootParameterIndex,
                                                         UINT Num32BitValuesToSet,
                                                         const void* pSrcData,
                                                         UINT DestOffsetIn32BitValues) override;
    void STDMETHODCALLTYPE SetComputeRoot32BitConstants(UINT RootParameterIndex,
                                                        UINT Num32BitValuesToSet,
                                                        const void* pSrcData,
                                                        UINT DestOffsetIn32BitValues) override;
    void STDMETHODCALLTYPE SetGraphicsRootShaderResourceView(
        UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) override;
    void STDMETHODCALLTYPE SetComputeRootShaderResourceView(
        UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) override;
    void STDMETHODCALLTYPE SetGraphicsRootUnorderedAccessView(
        UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) override;
    void STDMETHODCALLTYPE SetComputeRootUnorderedAccessView(
        UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) override;
    void STDMETHODCALLTYPE Dispatch(UINT ThreadGroupCountX, UINT ThreadGroupCountY,
                                    UINT ThreadGroupCountZ) override;
    void STDMETHODCALLTYPE ExecuteBundle(ID3D12GraphicsCommandList* pCommandList) override;
    void STDMETHODCALLTYPE ResolveSubresource(ID3D12Resource* pDstResource, UINT DstSubresource,
                                              ID3D12Resource* pSrcResource, UINT SrcSubresource,
                                              DXGI_FORMAT Format) override;
    void STDMETHODCALLTYPE OMSetStencilRef(UINT StencilRef) override;
    void STDMETHODCALLTYPE OMSetBlendFactor(const FLOAT BlendFactor[4]) override;
    void STDMETHODCALLTYPE ResourceBarrier(UINT NumBarriers,
                                           const D3D12_RESOURCE_BARRIER* pBarriers) override;
    void STDMETHODCALLTYPE SetGraphicsRootSignature(ID3D12RootSignature* pRootSignature) override;
    void STDMETHODCALLTYPE CopyBufferRegion(ID3D12Resource* pDstBuffer, UINT64 DstOffset,
                                            ID3D12Resource* pSrcBuffer, UINT64 SrcOffset,
                                            UINT64 NumBytes) override;
    void STDMETHODCALLTYPE CopyResource(ID3D12Resource* pDstResource,
                                        ID3D12Resource* pSrcResource) override;
    void STDMETHODCALLTYPE CopyTextureRegion(const D3D12_TEXTURE_COPY_LOCATION* pDst, UINT DstX,
                                             UINT DstY, UINT DstZ,
                                             const D3D12_TEXTURE_COPY_LOCATION* pSrc,
                                             const D3D12_BOX* pSrcBox) override;
    void STDMETHODCALLTYPE SetDescriptorHeaps(
        UINT NumDescriptorHeaps, ID3D12DescriptorHeap* const* ppDescriptorHeaps) override;
    void STDMETHODCALLTYPE SetGraphicsRootDescriptorTable(
        UINT RootParameterIndex, D3D12_GPU_DESCRIPTOR_HANDLE BaseDescriptor) override;
    void STDMETHODCALLTYPE SetGraphicsRootConstantBufferView(
        UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) override;
    void STDMETHODCALLTYPE SetPipelineState(ID3D12PipelineState* pPipelineState) override;
    void STDMETHODCALLTYPE RSSetViewports(UINT NumViewports,
                                          const D3D12_VIEWPORT* pViewports) override;
    void STDMETHODCALLTYPE RSSetScissorRects(UINT NumRects, const D3D12_RECT* pRects) override;
    void STDMETHODCALLTYPE ClearState(ID3D12PipelineState* pPipelineState) override;
    void STDMETHODCALLTYPE
    IASetPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY PrimitiveTopology) override;
    void STDMETHODCALLTYPE IASetVertexBuffers(UINT StartSlot, UINT NumViews,
                                              const D3D12_VERTEX_BUFFER_VIEW* pViews) override;
    void STDMETHODCALLTYPE DrawInstanced(UINT VertexCountPerInstance, UINT InstanceCount,
                                         UINT StartVertexLocation,
                                         UINT StartInstanceLocation) override;
    void STDMETHODCALLTYPE
    OMSetRenderTargets(UINT NumRenderTargetDescriptors,
                       const D3D12_CPU_DESCRIPTOR_HANDLE* pRenderTargetDescriptors,
                       BOOL RTsSingleHandleToDescriptorRange,
                       const D3D12_CPU_DESCRIPTOR_HANDLE* pDepthStencilDescriptor) override;

#include "d3d12/generated/graphics_command_list.inc"

    // View instancing: with masking, which of the views a draw makes.
    void STDMETHODCALLTYPE SetViewInstanceMask(UINT Mask) override;
    void STDMETHODCALLTYPE SetPipelineState1(ID3D12StateObject* pStateObject) override;
    void STDMETHODCALLTYPE DispatchRays(const D3D12_DISPATCH_RAYS_DESC* pDesc) override;
    // Stream output: where the vertices a draw writes go, and the byte count each buffer holds.
    void STDMETHODCALLTYPE SOSetTargets(UINT StartSlot, UINT NumViews,
                                        const D3D12_STREAM_OUTPUT_BUFFER_VIEW* pViews) override;

    // Ray tracing acceleration structures: built, copied and measured. Pipelines that trace rays
    // are not supported yet.
    void STDMETHODCALLTYPE BuildRaytracingAccelerationStructure(
        const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC* pDesc, UINT NumPostbuildInfoDescs,
        const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC* pPostbuildInfoDescs)
        override;
    void STDMETHODCALLTYPE EmitRaytracingAccelerationStructurePostbuildInfo(
        const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC* pDesc,
        UINT NumSourceAccelerationStructures,
        const D3D12_GPU_VIRTUAL_ADDRESS* pSourceAccelerationStructureData) override;
    void STDMETHODCALLTYPE CopyRaytracingAccelerationStructure(
        D3D12_GPU_VIRTUAL_ADDRESS DestAccelerationStructureData,
        D3D12_GPU_VIRTUAL_ADDRESS SourceAccelerationStructureData,
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE Mode) override;

    // ID3D12GraphicsCommandList5 to 8: variable rate shading, mesh shaders and enhanced barriers
    // are not supported, so those do nothing. One stencil reference serves both faces.
    void STDMETHODCALLTYPE DispatchMesh(UINT ThreadGroupCountX, UINT ThreadGroupCountY,
                                        UINT ThreadGroupCountZ) override;

#include "d3d12/generated/graphics_command_list5_to_8.inc"
    // Enhanced barriers: Metal tracks the hazards between passes itself, so the groups are taken
    // and nothing is recorded.
    void STDMETHODCALLTYPE Barrier(UINT32 NumBarrierGroups,
                                   const D3D12_BARRIER_GROUP* pBarrierGroups) override;
    void STDMETHODCALLTYPE OMSetFrontAndBackStencilRef(UINT FrontStencilRef,
                                                       UINT BackStencilRef) override;

protected:
    bool matches_extra(REFIID riid) const override {
        return same_iid(riid, IID_ID3D12CommandList) ||
               same_iid(riid, IID_ID3D12GraphicsCommandList1) ||
               same_iid(riid, IID_ID3D12GraphicsCommandList2) ||
               same_iid(riid, IID_ID3D12GraphicsCommandList3) ||
               same_iid(riid, IID_ID3D12GraphicsCommandList4) ||
               same_iid(riid, IID_ID3D12GraphicsCommandList5) ||
               same_iid(riid, IID_ID3D12GraphicsCommandList6) ||
               same_iid(riid, IID_ID3D12GraphicsCommandList7) ||
               same_iid(riid, IID_ID3D12GraphicsCommandList8);
    }

private:
    // The root signatures, heaps, constants and tables set; and with them what has been placed.
    void drop_set_state();
    void drop_binding_state();
    // What was set, as far as the checks at a draw remember it.
    void forget_checked_state();
    // Places the tables set since the last draw or dispatch in front of the next command.
    void place_tables(bool compute, bool closing = false);
    void clear_unordered(D3D12_CPU_DESCRIPTOR_HANDLE view, ID3D12Resource* resource,
                         const uint32_t values[4], bool is_float, UINT num_rects,
                         const D3D12_RECT* rects);
    void copy_texture_to_texture(const D3D12_TEXTURE_COPY_LOCATION& dst, UINT dst_x, UINT dst_y,
                                 UINT dst_z, const D3D12_TEXTURE_COPY_LOCATION& src,
                                 const D3D12_BOX* pBox);
    void copy_texture_to_buffer(const D3D12_TEXTURE_COPY_LOCATION& dst,
                                const D3D12_TEXTURE_COPY_LOCATION& src, const D3D12_BOX* box);
    void bind_table(const RootSignature* root_signature, bool compute, UINT RootParameterIndex,
                    D3D12_GPU_DESCRIPTOR_HANDLE BaseDescriptor);
    // Binds the buffer at a GPU address to a root constant buffer, shader resource or unordered
    // access view parameter, whichever type the parameter has to be.
    void bind_root_view(const RootSignature* root_signature, bool compute,
                        D3D12_ROOT_PARAMETER_TYPE type, UINT RootParameterIndex,
                        D3D12_GPU_VIRTUAL_ADDRESS BufferLocation);
    void set_root_constants(const RootSignature* root_signature, bool compute,
                            UINT RootParameterIndex, UINT count, const void* data, UINT offset);

    D3D12_COMMAND_LIST_TYPE type_;
    bool closed_ = false;
    // The descriptor heaps set on the list when a draw or dispatch that indexes them was recorded.
    // The arrays the shaders read are made from the heaps when the list is submitted.
    struct HeapBinding {
        size_t position = 0;
        std::shared_ptr<DescriptorHeap> resources;
        std::shared_ptr<DescriptorHeap> samplers;
    };
    std::vector<HeapBinding> heap_bindings_;
    bool heaps_pending_ = false; // SetDescriptorHeaps was called since the last binding was made
    // A draw or dispatch recorded here indexes the heaps. For a bundle, the list that runs it
    // provides them.
    bool indexes_heaps_ = false;
    void place_heaps();
    // Between BeginRenderPass and EndRenderPass: what the end of the pass has to resolve.
    struct PassResolve {
        ID3D12Resource* source;
        ID3D12Resource* destination;
        DXGI_FORMAT format;
        UINT source_subresource = 0;
        UINT destination_subresource = 0;
    };
    bool in_pass_ = false;
    std::vector<PassResolve> pass_resolves_;
    // Resolves a multisampled texture into a single-sample one, if the two fit together.
    void resolve_textures(Resource* destination, Resource* source, DXGI_FORMAT format,
                          UINT destination_subresource = 0, UINT source_subresource = 0);

    // Reports a dispatch with a group count over 65535 and says whether to skip it.
    bool oversized_dispatch(const char* api, UINT x, UINT y, UINT z);
    // Reports a call on a closed list and says whether the list is closed.
    bool is_closed(const char* api);
    // The debug layer's checks, all quiet unless the device is validating.
    bool checking() const;
    void complain(D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id, const char* api,
                  const std::string& text);
    // Reports a use of a resource the list has moved to a state that does not allow it.
    void check_use(uint64_t resource_id, UINT subresource, UINT allowed, const char* api,
                   const char* use);
    void check_use(ID3D12Resource* resource, UINT subresource, UINT allowed, const char* api,
                   const char* use);
    void check_draw(const char* api, bool indexed, UINT index_count, UINT start_index);
    void check_dispatch(const char* api);
    // What the list has been told, for the checks made at a draw. Reset forgets all of it.
    PipelineTraits pipeline_;
    bool pipeline_set_ = false;
    bool ray_addresses_ = false; // the state object set reads addresses from its shader tables
    bool root_unknown_ = false;  // a bundle may have set the root signature
    uint32_t topology_ = 0;
    uint32_t vertex_buffers_ = 0;
    bool index_set_ = false;
    uint64_t index_bytes_ = 0;
    uint32_t index_stride_ = 0;
    bool targets_set_ = false;
    UINT target_count_ = 0;
    uint32_t target_formats_[8] = {};
    uint32_t target_depth_format_ = 0;
    // The resource and subresource behind each bound render target and the depth stencil, and the
    // uses already reported in this list, so that a draw does not repeat itself.
    struct BoundTarget {
        uint64_t resource_id = 0;
        uint32_t subresource = 0;
    };
    BoundTarget bound_colors_[8];
    BoundTarget bound_depth_;
    std::set<std::tuple<uint64_t, uint32_t, uint32_t, std::string>> reported_uses_;
    bool scissor_set_ = false;
    bool scissor_empty_ = false;
    // The state each resource was last moved to by a barrier in this list. A resource a barrier has
    // not named yet is unknown, so a first barrier is not checked.
    struct TrackedState {
        UINT all = 0;
        bool has_all = false;
        std::map<UINT, UINT> subresources;
    };
    std::map<uint64_t, TrackedState> tracked_;
    std::shared_ptr<backend::CommandStream> stream_;
    // The root signature and descriptor heaps set on this list. Each is held until the list is
    // reset, so a handle that points into one stays valid.
    RootSignature* root_signature_ = nullptr;
    RootSignature* compute_root_signature_ = nullptr;
    std::vector<DescriptorHeap*> heaps_;
    // The 32-bit values last set for each root constants parameter, by parameter index. Setting a
    // root signature clears them, since D3D12 leaves them undefined after a change.
    std::map<UINT, std::vector<uint32_t>> graphics_constants_;
    std::map<UINT, std::vector<uint32_t>> compute_constants_;
    // Tables set and not yet placed, by root parameter index, and the placed ones in order.
    std::map<UINT, TableBinding> graphics_tables_;
    std::map<UINT, TableBinding> compute_tables_;
    std::vector<TableBinding> tables_;
};

} // namespace me::d3d12
