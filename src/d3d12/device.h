#pragma once

#include "d3d12/api.h"

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/backend.h"
#include "core/refcount.h"
#include "d3d12/checks.h"
#include "d3d12/info_queue.h"
#include "d3d12/pipeline_stream.h"
#include "d3d12/private_data.h"

namespace me::d3d12 {

class DescriptorHeap;
struct Descriptor;

// Held while descriptor slots are written. For a shader-visible heap it keeps a submission on
// another thread from reading the slots half written, and marks the heap changed when the write is
// over. For any other heap it does nothing.
class DescriptorWrite {
public:
    explicit DescriptorWrite(DescriptorHeap* heap);
    ~DescriptorWrite();
    DescriptorWrite(const DescriptorWrite&) = delete;
    DescriptorWrite& operator=(const DescriptorWrite&) = delete;

private:
    DescriptorHeap* heap_;
    std::unique_lock<std::mutex> lock_;
};

// DRED: the settings a program makes before creating a device, and the data it reads after one is
// removed.
HRESULT make_dred_settings(REFIID riid, void** ppv);
HRESULT make_dred_data(ID3D12Device* device, REFIID riid, void** ppv);

struct StateModel;

class Device final : public ID3D12Device10 {
public:
    explicit Device(std::shared_ptr<backend::GpuDevice> gpu);

    // GPU virtual addresses stand in for buffer locations: command lists resolve them back.
    uint64_t register_buffer(const std::shared_ptr<backend::GpuBuffer>& buffer);
    void unregister_buffer(uint64_t address);
    // Every buffer by its address, in ascending order.
    std::vector<backend::AddressRange> address_ranges();
    bool resolve_address(uint64_t address, std::shared_ptr<backend::GpuBuffer>* buffer,
                         uint64_t* offset);

    backend::GpuDevice& gpu() const {
        return *gpu_;
    }

    // Shader-visible descriptor heaps, found by address, so that a write to a slot can tell its
    // heap that the arrays shaders read from it are out of date.
    void register_heap(DescriptorHeap* heap, const void* first, size_t count);
    void unregister_heap(const void* first);
    [[nodiscard]] DescriptorWrite write_descriptors(const Descriptor* first, size_t count);

    // True when the debug layer was on as this device was made: calls are checked and the
    // messages go to the info queue.
    bool validating() const {
        return validating_;
    }
    // Records one finding of the layer's own checks. Does nothing without the debug layer.
    void report(D3D12_MESSAGE_CATEGORY category, D3D12_MESSAGE_SEVERITY severity,
                D3D12_MESSAGE_ID id, const std::string& text) {
        if (validating_) {
            info_queue_.report(category, severity, id, text);
        }
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, UINT* pDataSize, void* pData) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, UINT DataSize,
                                             const void* pData) override;
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID guid, const IUnknown* pData) override;
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR Name) override;

    UINT STDMETHODCALLTYPE GetNodeCount() override;
    HRESULT STDMETHODCALLTYPE CreateCommandQueue(const D3D12_COMMAND_QUEUE_DESC* pDesc, REFIID riid,
                                                 void** ppCommandQueue) override;
    HRESULT STDMETHODCALLTYPE CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE type, REFIID riid,
                                                     void** ppCommandAllocator) override;
    HRESULT STDMETHODCALLTYPE
    CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc, REFIID riid,
                                void** ppPipelineState) override;
    HRESULT STDMETHODCALLTYPE
    CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc, REFIID riid,
                               void** ppPipelineState) override;
    HRESULT STDMETHODCALLTYPE CreateCommandList(UINT nodeMask, D3D12_COMMAND_LIST_TYPE type,
                                                ID3D12CommandAllocator* pCommandAllocator,
                                                ID3D12PipelineState* pInitialState, REFIID riid,
                                                void** ppCommandList) override;
    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D12_FEATURE Feature, void* pFeatureSupportData,
                                                  UINT FeatureSupportDataSize) override;
    HRESULT STDMETHODCALLTYPE
    CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC* pDescriptorHeapDesc, REFIID riid,
                         void** ppvHeap) override;
    UINT STDMETHODCALLTYPE
    GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE DescriptorHeapType) override;
    HRESULT STDMETHODCALLTYPE CreateRootSignature(UINT nodeMask, const void* pBlobWithRootSignature,
                                                  SIZE_T blobLengthInBytes, REFIID riid,
                                                  void** ppvRootSignature) override;
    void STDMETHODCALLTYPE
    CreateConstantBufferView(const D3D12_CONSTANT_BUFFER_VIEW_DESC* pDesc,
                             D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) override;
    void STDMETHODCALLTYPE CreateShaderResourceView(
        ID3D12Resource* pResource, const D3D12_SHADER_RESOURCE_VIEW_DESC* pDesc,
        D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) override;
    void STDMETHODCALLTYPE
    CreateUnorderedAccessView(ID3D12Resource* pResource, ID3D12Resource* pCounterResource,
                              const D3D12_UNORDERED_ACCESS_VIEW_DESC* pDesc,
                              D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) override;
    void STDMETHODCALLTYPE
    CreateRenderTargetView(ID3D12Resource* pResource, const D3D12_RENDER_TARGET_VIEW_DESC* pDesc,
                           D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) override;
    void STDMETHODCALLTYPE
    CreateDepthStencilView(ID3D12Resource* pResource, const D3D12_DEPTH_STENCIL_VIEW_DESC* pDesc,
                           D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) override;
    void STDMETHODCALLTYPE CreateSampler(const D3D12_SAMPLER_DESC* pDesc,
                                         D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) override;
    void STDMETHODCALLTYPE CopyDescriptors(
        UINT NumDestDescriptorRanges, const D3D12_CPU_DESCRIPTOR_HANDLE* pDestDescriptorRangeStarts,
        const UINT* pDestDescriptorRangeSizes, UINT NumSrcDescriptorRanges,
        const D3D12_CPU_DESCRIPTOR_HANDLE* pSrcDescriptorRangeStarts,
        const UINT* pSrcDescriptorRangeSizes,
        D3D12_DESCRIPTOR_HEAP_TYPE DescriptorHeapsType) override;
    void STDMETHODCALLTYPE
    CopyDescriptorsSimple(UINT NumDescriptors, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptorRangeStart,
                          D3D12_CPU_DESCRIPTOR_HANDLE SrcDescriptorRangeStart,
                          D3D12_DESCRIPTOR_HEAP_TYPE DescriptorHeapsType) override;
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE
    GetResourceAllocationInfo(UINT visibleMask, UINT numResourceDescs,
                              const D3D12_RESOURCE_DESC* pResourceDescs) override;
    D3D12_HEAP_PROPERTIES STDMETHODCALLTYPE
    GetCustomHeapProperties(UINT nodeMask, D3D12_HEAP_TYPE heapType) override;
    HRESULT STDMETHODCALLTYPE CreateCommittedResource(const D3D12_HEAP_PROPERTIES* pHeapProperties,
                                                      D3D12_HEAP_FLAGS HeapFlags,
                                                      const D3D12_RESOURCE_DESC* pDesc,
                                                      D3D12_RESOURCE_STATES InitialResourceState,
                                                      const D3D12_CLEAR_VALUE* pOptimizedClearValue,
                                                      REFIID riidResource,
                                                      void** ppvResource) override;
    HRESULT STDMETHODCALLTYPE CreateHeap(const D3D12_HEAP_DESC* pDesc, REFIID riid,
                                         void** ppvHeap) override;
    HRESULT STDMETHODCALLTYPE CreatePlacedResource(ID3D12Heap* pHeap, UINT64 HeapOffset,
                                                   const D3D12_RESOURCE_DESC* pDesc,
                                                   D3D12_RESOURCE_STATES InitialState,
                                                   const D3D12_CLEAR_VALUE* pOptimizedClearValue,
                                                   REFIID riid, void** ppvResource) override;
    HRESULT STDMETHODCALLTYPE CreateReservedResource(const D3D12_RESOURCE_DESC* pDesc,
                                                     D3D12_RESOURCE_STATES InitialState,
                                                     const D3D12_CLEAR_VALUE* pOptimizedClearValue,
                                                     REFIID riid, void** ppvResource) override;
    HRESULT STDMETHODCALLTYPE CreateSharedHandle(ID3D12DeviceChild* pObject,
                                                 const SECURITY_ATTRIBUTES* pAttributes,
                                                 DWORD Access, LPCWSTR Name,
                                                 HANDLE* pHandle) override;
    HRESULT STDMETHODCALLTYPE OpenSharedHandle(HANDLE NTHandle, REFIID riid,
                                               void** ppvObj) override;
    HRESULT STDMETHODCALLTYPE OpenSharedHandleByName(LPCWSTR Name, DWORD Access,
                                                     HANDLE* pNTHandle) override;
    HRESULT STDMETHODCALLTYPE MakeResident(UINT NumObjects,
                                           ID3D12Pageable* const* ppObjects) override;
    HRESULT STDMETHODCALLTYPE Evict(UINT NumObjects, ID3D12Pageable* const* ppObjects) override;
    HRESULT STDMETHODCALLTYPE CreateFence(UINT64 InitialValue, D3D12_FENCE_FLAGS Flags, REFIID riid,
                                          void** ppFence) override;
    HRESULT STDMETHODCALLTYPE GetDeviceRemovedReason() override;

    // ID3D12Device1 to ID3D12Device4.
    HRESULT STDMETHODCALLTYPE CreatePipelineLibrary(const void* pLibraryBlob, SIZE_T BlobLength,
                                                    REFIID riid, void** ppPipelineLibrary) override;
    HRESULT STDMETHODCALLTYPE SetEventOnMultipleFenceCompletion(
        ID3D12Fence* const* ppFences, const UINT64* pFenceValues, UINT NumFences,
        D3D12_MULTIPLE_FENCE_WAIT_FLAGS Flags, HANDLE hEvent) override;
    HRESULT STDMETHODCALLTYPE
    SetResidencyPriority(UINT NumObjects, ID3D12Pageable* const* ppObjects,
                         const D3D12_RESIDENCY_PRIORITY* pPriorities) override;
    HRESULT STDMETHODCALLTYPE CreatePipelineState(const D3D12_PIPELINE_STATE_STREAM_DESC* pDesc,
                                                  REFIID riid, void** ppPipelineState) override;
    HRESULT STDMETHODCALLTYPE OpenExistingHeapFromAddress(const void* pAddress, REFIID riid,
                                                          void** ppvHeap) override;
    HRESULT STDMETHODCALLTYPE OpenExistingHeapFromFileMapping(HANDLE hFileMapping, REFIID riid,
                                                              void** ppvHeap) override;
    HRESULT STDMETHODCALLTYPE EnqueueMakeResident(D3D12_RESIDENCY_FLAGS Flags, UINT NumObjects,
                                                  ID3D12Pageable* const* ppObjects,
                                                  ID3D12Fence* pFenceToSignal,
                                                  UINT64 FenceValueToSignal) override;
    HRESULT STDMETHODCALLTYPE CreateCommandList1(UINT nodeMask, D3D12_COMMAND_LIST_TYPE type,
                                                 D3D12_COMMAND_LIST_FLAGS flags, REFIID riid,
                                                 void** ppCommandList) override;
    HRESULT STDMETHODCALLTYPE CreateProtectedResourceSession(
        const D3D12_PROTECTED_RESOURCE_SESSION_DESC* pDesc, REFIID riid, void** ppSession) override;
    HRESULT STDMETHODCALLTYPE CreateCommittedResource1(
        const D3D12_HEAP_PROPERTIES* pHeapProperties, D3D12_HEAP_FLAGS HeapFlags,
        const D3D12_RESOURCE_DESC* pDesc, D3D12_RESOURCE_STATES InitialResourceState,
        const D3D12_CLEAR_VALUE* pOptimizedClearValue,
        ID3D12ProtectedResourceSession* pProtectedSession, REFIID riidResource,
        void** ppvResource) override;
    HRESULT STDMETHODCALLTYPE CreateHeap1(const D3D12_HEAP_DESC* pDesc,
                                          ID3D12ProtectedResourceSession* pProtectedSession,
                                          REFIID riid, void** ppvHeap) override;
    HRESULT STDMETHODCALLTYPE
    CreateReservedResource1(const D3D12_RESOURCE_DESC* pDesc, D3D12_RESOURCE_STATES InitialState,
                            const D3D12_CLEAR_VALUE* pOptimizedClearValue,
                            ID3D12ProtectedResourceSession* pProtectedSession, REFIID riid,
                            void** ppvResource) override;
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo1(
        UINT visibleMask, UINT numResourceDescs, const D3D12_RESOURCE_DESC* pResourceDescs,
        D3D12_RESOURCE_ALLOCATION_INFO1* pResourceAllocationInfo1) override;
    void STDMETHODCALLTYPE GetCopyableFootprints(const D3D12_RESOURCE_DESC* pResourceDesc,
                                                 UINT FirstSubresource, UINT NumSubresources,
                                                 UINT64 BaseOffset,
                                                 D3D12_PLACED_SUBRESOURCE_FOOTPRINT* pLayouts,
                                                 UINT* pNumRows, UINT64* pRowSizeInBytes,
                                                 UINT64* pTotalBytes) override;
    HRESULT STDMETHODCALLTYPE CreateQueryHeap(const D3D12_QUERY_HEAP_DESC* pDesc, REFIID riid,
                                              void** ppvHeap) override;
    HRESULT STDMETHODCALLTYPE SetStablePowerState(BOOL Enable) override;
    HRESULT STDMETHODCALLTYPE CreateCommandSignature(const D3D12_COMMAND_SIGNATURE_DESC* pDesc,
                                                     ID3D12RootSignature* pRootSignature,
                                                     REFIID riid,
                                                     void** ppvCommandSignature) override;
    void STDMETHODCALLTYPE GetResourceTiling(
        ID3D12Resource* pTiledResource, UINT* pNumTilesForEntireResource,
        D3D12_PACKED_MIP_INFO* pPackedMipDesc, D3D12_TILE_SHAPE* pStandardTileShapeForNonPackedMips,
        UINT* pNumSubresourceTilings, UINT FirstSubresourceTilingToGet,
        D3D12_SUBRESOURCE_TILING* pSubresourceTilingsForNonPackedMips) override;
    LUID STDMETHODCALLTYPE GetAdapterLuid() override;

    // ID3D12Device8 and 10: the resource calls that take a D3D12_RESOURCE_DESC1, and the ones that
    // take a barrier layout in place of a state. Sampler feedback and protected sessions are not
    // supported, and the layout is only noted: Metal tracks the hazards itself.
    D3D12_RESOURCE_ALLOCATION_INFO STDMETHODCALLTYPE GetResourceAllocationInfo2(
        UINT visibleMask, UINT numResourceDescs, const D3D12_RESOURCE_DESC1* pResourceDescs,
        D3D12_RESOURCE_ALLOCATION_INFO1* pResourceAllocationInfo1) override;
    HRESULT STDMETHODCALLTYPE CreateCommittedResource2(
        const D3D12_HEAP_PROPERTIES* pHeapProperties, D3D12_HEAP_FLAGS HeapFlags,
        const D3D12_RESOURCE_DESC1* pDesc, D3D12_RESOURCE_STATES InitialResourceState,
        const D3D12_CLEAR_VALUE* pOptimizedClearValue,
        ID3D12ProtectedResourceSession* pProtectedSession, REFIID riidResource,
        void** ppvResource) override;
    HRESULT STDMETHODCALLTYPE CreatePlacedResource1(ID3D12Heap* pHeap, UINT64 HeapOffset,
                                                    const D3D12_RESOURCE_DESC1* pDesc,
                                                    D3D12_RESOURCE_STATES InitialState,
                                                    const D3D12_CLEAR_VALUE* pOptimizedClearValue,
                                                    REFIID riid, void** ppvResource) override;
    // Ray tracing: whether data serialized earlier is something this device can read back.
    D3D12_DRIVER_MATCHING_IDENTIFIER_STATUS STDMETHODCALLTYPE CheckDriverMatchingIdentifier(
        D3D12_SERIALIZED_DATA_TYPE SerializedDataType,
        const D3D12_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER* pIdentifierToCheck) override;
    // Ray tracing: the size of an acceleration structure before it is built.
    void STDMETHODCALLTYPE GetRaytracingAccelerationStructurePrebuildInfo(
        const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS* pDesc,
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO* pInfo) override;
    // Ray tracing: a pipeline of ray generation, miss, hit and callable shaders, or a collection
    // of them to build pipelines from.
    HRESULT STDMETHODCALLTYPE CreateStateObject(const D3D12_STATE_OBJECT_DESC* pDesc, REFIID riid,
                                                void** ppStateObject) override;
    HRESULT STDMETHODCALLTYPE AddToStateObject(const D3D12_STATE_OBJECT_DESC* pAddition,
                                               ID3D12StateObject* pStateObjectToGrowFrom,
                                               REFIID riid, void** ppNewStateObject) override;
    HRESULT build_state_object(const std::shared_ptr<const StateModel>& model, REFIID riid,
                               void** ppStateObject);
    // Turns the description of a structure into the backend's; with `resolve`, the buffers its
    // addresses name are found too. Returns false, with a reason, for one that cannot be expressed.
    bool make_accel_desc(const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS& inputs,
                         bool resolve, backend::AccelBuildDesc* out, std::string* error);

    void STDMETHODCALLTYPE GetCopyableFootprints1(const D3D12_RESOURCE_DESC1* pResourceDesc,
                                                  UINT FirstSubresource, UINT NumSubresources,
                                                  UINT64 BaseOffset,
                                                  D3D12_PLACED_SUBRESOURCE_FOOTPRINT* pLayouts,
                                                  UINT* pNumRows, UINT64* pRowSizeInBytes,
                                                  UINT64* pTotalBytes) override;
    HRESULT STDMETHODCALLTYPE CreateCommittedResource3(
        const D3D12_HEAP_PROPERTIES* pHeapProperties, D3D12_HEAP_FLAGS HeapFlags,
        const D3D12_RESOURCE_DESC1* pDesc, D3D12_BARRIER_LAYOUT InitialLayout,
        const D3D12_CLEAR_VALUE* pOptimizedClearValue,
        ID3D12ProtectedResourceSession* pProtectedSession, UINT32 NumCastableFormats,
        const DXGI_FORMAT* pCastableFormats, REFIID riidResource, void** ppvResource) override;
    HRESULT STDMETHODCALLTYPE CreatePlacedResource2(ID3D12Heap* pHeap, UINT64 HeapOffset,
                                                    const D3D12_RESOURCE_DESC1* pDesc,
                                                    D3D12_BARRIER_LAYOUT InitialLayout,
                                                    const D3D12_CLEAR_VALUE* pOptimizedClearValue,
                                                    UINT32 NumCastableFormats,
                                                    const DXGI_FORMAT* pCastableFormats,
                                                    REFIID riid, void** ppvResource) override;
    HRESULT STDMETHODCALLTYPE CreateReservedResource2(
        const D3D12_RESOURCE_DESC* pDesc, D3D12_BARRIER_LAYOUT InitialLayout,
        const D3D12_CLEAR_VALUE* pOptimizedClearValue,
        ID3D12ProtectedResourceSession* pProtectedSession, UINT32 NumCastableFormats,
        const DXGI_FORMAT* pCastableFormats, REFIID riid, void** ppvResource) override;

    // ID3D12Device5 to ID3D12Device9 methods that are answered here.
    HRESULT STDMETHODCALLTYPE CreateLifetimeTracker(ID3D12LifetimeOwner* pOwner, REFIID riid,
                                                    void** ppvTracker) override;
    HRESULT STDMETHODCALLTYPE SetBackgroundProcessingMode(
        D3D12_BACKGROUND_PROCESSING_MODE Mode, D3D12_MEASUREMENTS_ACTION MeasurementsAction,
        HANDLE hEventToSignalUponCompletion, BOOL* pbFurtherMeasurementsDesired) override;
    HRESULT STDMETHODCALLTYPE CreateShaderCacheSession(const D3D12_SHADER_CACHE_SESSION_DESC* pDesc,
                                                       REFIID riid, void** ppvSession) override;
    HRESULT STDMETHODCALLTYPE ShaderCacheControl(D3D12_SHADER_CACHE_KIND_FLAGS Kinds,
                                                 D3D12_SHADER_CACHE_CONTROL_FLAGS Control) override;
    HRESULT STDMETHODCALLTYPE CreateCommandQueue1(const D3D12_COMMAND_QUEUE_DESC* pDesc,
                                                  REFIID riidCommandQueue, REFIID riid,
                                                  void** ppCommandQueue) override;

    // ID3D12Device5 to ID3D12Device10: ray tracing, work graphs and the rest are not supported, so
    // these refuse.
#include "d3d12/generated/device5_to_10.inc"

private:
    // Reports every finding of a check, and says whether there was one.
    bool report_all(const char* api, D3D12_MESSAGE_CATEGORY category,
                    const std::vector<Finding>& findings);
    // Passes a failure through, with a message for it when the checks have not given one.
    HRESULT refused(HRESULT hr, const char* api, bool explained);
    // The depth bias overrides the description's when given.
    HRESULT create_graphics_pipeline(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc,
                                     const float* float_depth_bias, REFIID riid,
                                     void** ppPipelineState,
                                     const D3D12_SHADER_BYTECODE* mesh = nullptr,
                                     const D3D12_SHADER_BYTECODE* amplification = nullptr,
                                     const ViewInstancing* views = nullptr);

    PrivateData private_data_;
    ~Device() = default;

    // Checks a two-dimensional texture description and turns it into what the backend makes and the
    // description the resource reports.
    HRESULT describe_texture(const D3D12_RESOURCE_DESC& desc, backend::TextureDesc* texture,
                             D3D12_RESOURCE_DESC* resolved);
    // The size and alignment a resource takes in a heap, or false for a description that is
    // refused.
    bool placement_of(const D3D12_RESOURCE_DESC& desc, uint64_t* size, uint64_t* alignment);

    RefCount refs_;
    bool validating_ = debug_layer_enabled();
    InfoQueue info_queue_{this};
    std::shared_ptr<backend::GpuDevice> gpu_;
    std::mutex address_mutex_;
    std::mutex heap_mutex_;
    // Start of a heap's slots to the heap and the address just past its last slot.
    std::map<uintptr_t, std::pair<DescriptorHeap*, uintptr_t>> shader_heaps_;
    std::map<uint64_t, std::shared_ptr<backend::GpuBuffer>> buffers_;
    uint64_t next_address_ = 0x100000000;
};

} // namespace me::d3d12
