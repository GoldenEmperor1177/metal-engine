#include "d3d12/device.h"
#include "d3d12/tiling.h"

#include "core/com_util.h"
#include "core/event.h"
#include "core/format.h"
#include "core/log.h"
#include "core/raw.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

#include "d3d12/objects.h"
#include "d3d12/pipeline.h"
#include "d3d12/pipeline_library.h"
#include "d3d12/pipeline_stream.h"

namespace me::d3d12 {
namespace {

bool same_iid(REFIID a, REFIID b) {
    return std::memcmp(&a, &b, sizeof(GUID)) == 0;
}

// The documented limits of a shader-visible heap: 2048 samplers, 1,000,000 other descriptors.
bool descriptor_heap_size_ok(const D3D12_DESCRIPTOR_HEAP_DESC& desc) {
    if ((raw(desc.Flags) & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) == 0) {
        return true;
    }
    const uint32_t limit = raw(desc.Type) == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER ? 2048 : 1000000;
    return desc.NumDescriptors <= limit;
}

// Watches a call that makes a view. Views this library cannot make become null descriptors without
// an error, so a view that is still empty when the call ends is reported. The flags the resource
// was made with are checked first.
class ViewGuard {
public:
    ViewGuard(Device& device, const char* api, ViewKind kind, D3D12_MESSAGE_ID id,
              ID3D12Resource* resource, Descriptor* slot, bool expect_view)
        : device_(device), api_(api), id_(id), slot_(slot),
          expect_(device.validating() && expect_view) {
        auto* made_of = dynamic_cast<Resource*>(resource);
        if (made_of != nullptr) {
            resource_ = made_of;
            resource_id_ = made_of->id();
            const D3D12_RESOURCE_DESC desc = made_of->GetDesc();
            mip_levels_ = desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER ? 1 : desc.MipLevels;
        }
        if (!device.validating()) {
            return;
        }
        if (resource != nullptr && made_of == nullptr) {
            device.report(D3D12_MESSAGE_CATEGORY_STATE_CREATION, D3D12_MESSAGE_SEVERITY_ERROR, id,
                          std::string(api) + ": the resource is not one this library made");
        } else if (made_of != nullptr) {
            for (const Finding& finding : check_view(kind, made_of->GetDesc())) {
                device.report(D3D12_MESSAGE_CATEGORY_STATE_CREATION, D3D12_MESSAGE_SEVERITY_ERROR,
                              finding.id, std::string(api) + ": " + finding.text);
            }
        }
    }
    ~ViewGuard() {
        if (slot_->kind != Descriptor::Kind::None) {
            slot_->resource_id = resource_id_;
            slot_->subresource = slot_->first_mip + slot_->first_layer * mip_levels_;
        }
        if (expect_ && slot_->kind == Descriptor::Kind::None) {
            device_.report(D3D12_MESSAGE_CATEGORY_STATE_CREATION, D3D12_MESSAGE_SEVERITY_ERROR, id_,
                           std::string(api_) +
                               ": this library could not make the view from this "
                               "resource and description, so the descriptor is "
                               "empty and uses of it draw or read nothing" +
                               detail_);
        }
    }
    // What to add to the message about a view that could not be made: the format and dimension
    // asked for and what the resource is.
    void describe(uint32_t view_format, uint32_t view_dimension) {
        if (!expect_) {
            return;
        }
        detail_ = " (view format " + std::to_string(view_format) + ", dimension " +
                  std::to_string(view_dimension);
        if (resource_ != nullptr) {
            const D3D12_RESOURCE_DESC desc = resource_->GetDesc();
            detail_ += "; resource format " + std::to_string(raw(desc.Format)) + ", " +
                       std::to_string(desc.Width) + "x" + std::to_string(desc.Height) + ", " +
                       std::to_string(desc.DepthOrArraySize) + " layers, " +
                       std::to_string(desc.MipLevels) + " mips";
        }
        detail_ += ")";
    }
    ViewGuard(const ViewGuard&) = delete;
    ViewGuard& operator=(const ViewGuard&) = delete;

private:
    Device& device_;
    const char* api_;
    D3D12_MESSAGE_ID id_;
    Descriptor* slot_;
    bool expect_;
    uint64_t resource_id_ = 0;
    uint32_t mip_levels_ = 1;
    Resource* resource_ = nullptr;
    std::string detail_;
};

} // namespace

bool Device::report_all(const char* api, D3D12_MESSAGE_CATEGORY category,
                        const std::vector<Finding>& findings) {
    for (const Finding& finding : findings) {
        report(category, D3D12_MESSAGE_SEVERITY_ERROR, finding.id,
               std::string(api) + ": " + finding.text);
    }
    return !findings.empty();
}

HRESULT Device::refused(HRESULT hr, const char* api, bool explained) {
    if (!validating_ || explained) {
        return hr;
    }
    char code[16];
    std::snprintf(code, sizeof code, "0x%08X", static_cast<unsigned>(hr));
    const std::string name = api;
    D3D12_MESSAGE_ID id = D3D12_MESSAGE_ID_UNKNOWN;
    if (name.find("Resource") != std::string::npos) {
        id = hr == E_OUTOFMEMORY ? D3D12_MESSAGE_ID_CREATERESOURCE_OUTOFMEMORY_RETURN
                                 : D3D12_MESSAGE_ID_CREATERESOURCE_INVALIDARG_RETURN;
    } else if (name == "CreateHeap") {
        id = hr == E_OUTOFMEMORY ? D3D12_MESSAGE_ID_CREATEHEAP_OUTOFMEMORY_RETURN
                                 : D3D12_MESSAGE_ID_CREATEHEAP_INVALIDARG_RETURN;
    }
    if (hr == E_NOTIMPL) {
        report(D3D12_MESSAGE_CATEGORY_STATE_CREATION, D3D12_MESSAGE_SEVERITY_WARNING, id,
               name + " returned " + code + ": Metal Engine does not support this yet");
    } else {
        report(D3D12_MESSAGE_CATEGORY_STATE_CREATION, D3D12_MESSAGE_SEVERITY_ERROR, id,
               name + " returned " + code + ": an argument was refused");
    }
    return hr;
}

Device::Device(std::shared_ptr<backend::GpuDevice> gpu) : gpu_(std::move(gpu)) {}

HRESULT Device::QueryInterface(REFIID riid, void** ppvObject) {
    if (ppvObject == nullptr) {
        return kEPointer;
    }
    if (same_iid(riid, IID_IUnknown) || same_iid(riid, IID_ID3D12Object) ||
        same_iid(riid, IID_ID3D12Device) || same_iid(riid, IID_ID3D12Device1) ||
        same_iid(riid, IID_ID3D12Device2) || same_iid(riid, IID_ID3D12Device3) ||
        same_iid(riid, IID_ID3D12Device4) || same_iid(riid, IID_ID3D12Device5) ||
        same_iid(riid, IID_ID3D12Device6) || same_iid(riid, IID_ID3D12Device7) ||
        same_iid(riid, IID_ID3D12Device8) || same_iid(riid, IID_ID3D12Device9) ||
        same_iid(riid, IID_ID3D12Device10)) {
        AddRef();
        *ppvObject = static_cast<ID3D12Device10*>(this);
        return S_OK;
    }
    if (same_iid(riid, IID_ID3D12DeviceRemovedExtendedData) ||
        same_iid(riid, IID_ID3D12DeviceRemovedExtendedData1) ||
        same_iid(riid, IID_ID3D12DeviceRemovedExtendedData2)) {
        return make_dred_data(static_cast<ID3D12Device10*>(this), riid, ppvObject);
    }
    if (validating_ && same_iid(riid, IID_ID3D12InfoQueue)) {
        info_queue_.AddRef();
        *ppvObject = static_cast<ID3D12InfoQueue*>(&info_queue_);
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG Device::AddRef() {
    return refs_.add();
}

ULONG Device::Release() {
    const ULONG remaining = refs_.release();
    if (remaining == 0) {
        delete this;
    }
    return remaining;
}

HRESULT Device::GetPrivateData(REFGUID guid, UINT* pDataSize, void* pData) {
    return private_data_.get(guid, pDataSize, pData);
}

HRESULT Device::SetPrivateData(REFGUID guid, UINT DataSize, const void* pData) {
    HRESULT result = S_OK;
    private_data_.set(guid, DataSize, pData, &result);
    return result;
}

HRESULT Device::SetPrivateDataInterface(REFGUID guid, const IUnknown* pData) {
    return private_data_.set_interface(guid, pData);
}

HRESULT Device::SetName(LPCWSTR Name) {
    private_data_.set_name(Name);
    return S_OK;
}

UINT Device::GetNodeCount() {
    return 1;
}

namespace {

template <typename T> HRESULT hand_out(T* object, REFIID riid, void** ppv) {
    const HRESULT hr = object->QueryInterface(riid, ppv);
    object->Release();
    return hr;
}

} // namespace

HRESULT Device::CreateCommandQueue(const D3D12_COMMAND_QUEUE_DESC* pDesc, REFIID riid,
                                   void** ppCommandQueue) {
    bool explained = false;
    if (pDesc == nullptr) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    const uint32_t type = raw(pDesc->Type);
    if (type != D3D12_COMMAND_LIST_TYPE_DIRECT && type != D3D12_COMMAND_LIST_TYPE_COMPUTE &&
        type != D3D12_COMMAND_LIST_TYPE_COPY) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    // Priorities are normal, high and global realtime; flags are the timeout and dynamic priority.
    const int priority = pDesc->Priority;
    if ((pDesc->NodeMask != 0 && pDesc->NodeMask != 1) ||
        (priority != D3D12_COMMAND_QUEUE_PRIORITY_NORMAL &&
         priority != D3D12_COMMAND_QUEUE_PRIORITY_HIGH &&
         priority != D3D12_COMMAND_QUEUE_PRIORITY_GLOBAL_REALTIME) ||
        (raw(pDesc->Flags) & ~(uint32_t{D3D12_COMMAND_QUEUE_FLAG_DISABLE_GPU_TIMEOUT} |
                               uint32_t{D3D12_COMMAND_QUEUE_FLAG_ALLOW_DYNAMIC_PRIORITY})) != 0) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    if (ppCommandQueue == nullptr) {
        return S_FALSE;
    }
    return hand_out(new CommandQueue(this, *pDesc, gpu_->create_queue()), riid, ppCommandQueue);
}

HRESULT Device::CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE type, REFIID riid,
                                       void** ppCommandAllocator) {
    bool explained = false;
    if (type != D3D12_COMMAND_LIST_TYPE_DIRECT && type != D3D12_COMMAND_LIST_TYPE_COMPUTE &&
        type != D3D12_COMMAND_LIST_TYPE_COPY && type != D3D12_COMMAND_LIST_TYPE_BUNDLE) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    if (ppCommandAllocator == nullptr) {
        return S_FALSE;
    }
    return hand_out(new CommandAllocator(this, type), riid, ppCommandAllocator);
}

HRESULT Device::CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc,
                                            REFIID riid, void** ppPipelineState) {
    return create_graphics_pipeline(pDesc, nullptr, riid, ppPipelineState);
}

HRESULT Device::create_graphics_pipeline(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc,
                                         const float* float_depth_bias, REFIID riid,
                                         void** ppPipelineState, const D3D12_SHADER_BYTECODE* mesh,
                                         const D3D12_SHADER_BYTECODE* amplification,
                                         const ViewInstancing* views) {
    const char* api = "CreateGraphicsPipelineState";
    bool explained = false;
    // The checks are written for a pipeline with a vertex shader.
    if (validating_ && pDesc != nullptr && mesh == nullptr) {
        explained =
            report_all(api, D3D12_MESSAGE_CATEGORY_STATE_CREATION, check_graphics_pipeline(*pDesc));
    }
    if (pDesc == nullptr) {
        return refused(E_INVALIDARG, api, explained);
    }
    uint64_t key = pipeline_key(*pDesc);
    if (mesh != nullptr) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC shader{};
        shader.CS = *mesh;
        key ^= pipeline_key(shader) * 0x100000001b3ULL;
    }
    if (amplification != nullptr) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC shader{};
        shader.CS = *amplification;
        key ^= pipeline_key(shader) * 0xcbf29ce484222325ULL;
    }
    if (const HRESULT cached = check_cached_pso(pDesc->CachedPSO, key); FAILED(cached)) {
        return refused(cached, api, explained);
    }
    std::shared_ptr<backend::GpuPipeline> pipeline;
    const HRESULT hr = build_graphics_pipeline(*gpu_, *pDesc, &pipeline, float_depth_bias, mesh,
                                               amplification, views);
    if (FAILED(hr)) {
        return refused(hr, api, explained);
    }
    if (ppPipelineState == nullptr) {
        return S_FALSE;
    }
    PipelineTraits traits;
    traits.known = true;
    traits.root_signature =
        reinterpret_cast<uintptr_t>(dynamic_cast<RootSignature*>(pDesc->pRootSignature));
    for (UINT i = 0;
         i < pDesc->InputLayout.NumElements && pDesc->InputLayout.pInputElementDescs != nullptr;
         ++i) {
        const UINT slot = pDesc->InputLayout.pInputElementDescs[i].InputSlot;
        if (slot < 32) {
            traits.vertex_slots |= 1u << slot;
        }
    }
    traits.topology_type = raw(pDesc->PrimitiveTopologyType);
    traits.render_targets = std::min<UINT>(pDesc->NumRenderTargets, 8);
    for (UINT i = 0; i < traits.render_targets; ++i) {
        traits.formats[i] = storage_format(raw(pDesc->RTVFormats[i]), false);
    }
    traits.depth_format = storage_format(raw(pDesc->DSVFormat), true);
    traits.uses_heaps = pipeline->uses_descriptor_heaps();
    traits.key = key;
    return hand_out(new PipelineState(this, std::move(pipeline), traits), riid, ppPipelineState);
}

HRESULT Device::CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc,
                                           REFIID riid, void** ppPipelineState) {
    bool explained = false;
    if (validating_ && pDesc != nullptr) {
        explained = report_all(__func__, D3D12_MESSAGE_CATEGORY_STATE_CREATION,
                               check_compute_pipeline(*pDesc));
    }
    if (pDesc == nullptr) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    const uint64_t key = pipeline_key(*pDesc);
    if (const HRESULT cached = check_cached_pso(pDesc->CachedPSO, key); FAILED(cached)) {
        return refused(cached, __func__, explained);
    }
    std::shared_ptr<backend::GpuPipeline> pipeline;
    const HRESULT hr = build_compute_pipeline(*gpu_, *pDesc, &pipeline);
    if (FAILED(hr)) {
        return refused(hr, __func__, explained);
    }
    if (ppPipelineState == nullptr) {
        return S_FALSE;
    }
    PipelineTraits traits;
    traits.known = true;
    traits.compute = true;
    traits.uses_heaps = pipeline->uses_descriptor_heaps();
    traits.key = key;
    traits.root_signature =
        reinterpret_cast<uintptr_t>(dynamic_cast<RootSignature*>(pDesc->pRootSignature));
    return hand_out(new PipelineState(this, std::move(pipeline), traits), riid, ppPipelineState);
}

HRESULT Device::CreateCommandList(UINT nodeMask, D3D12_COMMAND_LIST_TYPE type,
                                  ID3D12CommandAllocator* pCommandAllocator,
                                  ID3D12PipelineState* pInitialState, REFIID riid,
                                  void** ppCommandList) {
    bool explained = false;
    auto* allocator = dynamic_cast<CommandAllocator*>(pCommandAllocator);
    if ((nodeMask != 0 && nodeMask != 1) || allocator == nullptr || allocator->type() != type) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    if (ppCommandList == nullptr) {
        return S_FALSE;
    }
    auto* list = new GraphicsCommandList(this, type);
    if (pInitialState != nullptr) {
        list->SetPipelineState(pInitialState);
    }
    return hand_out(list, riid, ppCommandList);
}

HRESULT Device::CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC* pDescriptorHeapDesc,
                                     REFIID riid, void** ppvHeap) {
    bool explained = false;
    if (validating_ && pDescriptorHeapDesc != nullptr) {
        explained = report_all(__func__, D3D12_MESSAGE_CATEGORY_STATE_CREATION,
                               check_descriptor_heap(*pDescriptorHeapDesc));
    }
    if (pDescriptorHeapDesc == nullptr || pDescriptorHeapDesc->NumDescriptors == 0 ||
        raw(pDescriptorHeapDesc->Type) >= D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES ||
        (pDescriptorHeapDesc->NodeMask != 0 && pDescriptorHeapDesc->NodeMask != 1) ||
        (raw(pDescriptorHeapDesc->Flags) & ~uint32_t{D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE}) !=
            0 ||
        !descriptor_heap_size_ok(*pDescriptorHeapDesc)) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    if (ppvHeap == nullptr) {
        return S_FALSE;
    }
    try {
        return hand_out(new DescriptorHeap(this, *pDescriptorHeapDesc), riid, ppvHeap);
    } catch (const std::bad_alloc&) {
        return refused(E_OUTOFMEMORY, __func__, explained);
    } catch (const std::length_error&) {
        return refused(E_OUTOFMEMORY, __func__, explained);
    }
}

UINT Device::GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE DescriptorHeapType) {
    return DescriptorHeapType < D3D12_DESCRIPTOR_HEAP_TYPE_NUM_TYPES ? sizeof(Descriptor) : 0;
}

HRESULT Device::CreateRootSignature(UINT nodeMask, const void* pBlobWithRootSignature,
                                    SIZE_T blobLengthInBytes, REFIID riid,
                                    void** ppvRootSignature) {
    bool explained = false;
    RootSignatureModel model;
    if ((nodeMask != 0 && nodeMask != 1) ||
        (!deserialize(pBlobWithRootSignature, blobLengthInBytes, &model) &&
         !deserialize_microsoft(pBlobWithRootSignature, blobLengthInBytes, &model))) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    if (ppvRootSignature == nullptr) {
        return S_FALSE;
    }
    return hand_out(new RootSignature(this, std::move(model)), riid, ppvRootSignature);
}

void Device::CreateConstantBufferView(const D3D12_CONSTANT_BUFFER_VIEW_DESC* pDesc,
                                      D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) {
    auto* slot = reinterpret_cast<Descriptor*>(DestDescriptor.ptr);
    if (slot == nullptr) {
        return;
    }
    ViewGuard guard(*this, __func__, ViewKind::ShaderResource, D3D12_MESSAGE_ID_UNKNOWN, nullptr,
                    slot, pDesc != nullptr && pDesc->BufferLocation != 0);
    // A view that does not describe a range of a live buffer becomes a null descriptor.
    const DescriptorWrite writing = write_descriptors(slot, 1);
    *slot = {};
    std::shared_ptr<backend::GpuBuffer> buffer;
    uint64_t offset = 0;
    if (pDesc == nullptr || !resolve_address(pDesc->BufferLocation, &buffer, &offset) ||
        pDesc->SizeInBytes > buffer->size() - offset) {
        return;
    }
    slot->kind = Descriptor::Kind::ConstantBuffer;
    slot->buffer = std::move(buffer);
    slot->offset = offset;
    slot->size = pDesc->SizeInBytes;
}

namespace {

// The range of a structured or raw buffer view, or false when the description does not describe
// one that lies inside the buffer. A raw view needs R32_TYPELESS and no stride, a structured view
// no format and a stride.
// The range of a typed buffer view: elements of a format with a plain layout. The offset has to
// suit Metal's texel alignment, which the backend checks when the view is bound.
bool typed_view_range(const Resource& resource, uint64_t first, uint64_t count, uint32_t format,
                      uint64_t* offset, uint64_t* size) {
    FormatInfo info;
    if (!format_info(format, &info) || info.block_width != 1 || info.block_height != 1 ||
        is_depth_format(format) || count == 0) {
        return false;
    }
    const uint64_t stride = info.bytes_per_block;
    const uint64_t buffer_size = resource.buffer()->size();
    if (first > buffer_size / stride || count > buffer_size / stride - first) {
        return false;
    }
    *offset = first * stride;
    *size = count * stride;
    return true;
}

bool buffer_view_range(const Resource& resource, uint64_t first, uint64_t count, uint64_t stride,
                       bool is_raw, uint32_t format, uint64_t* offset, uint64_t* size) {
    if (is_raw) {
        if (format != DXGI_FORMAT_R32_TYPELESS || stride != 0) {
            return false;
        }
        stride = 4;
    } else if (format != DXGI_FORMAT_UNKNOWN || stride == 0) {
        return false;
    }
    const uint64_t buffer_size = resource.buffer()->size();
    // Both the first element and the count are checked against what remains, so the products
    // cannot overflow.
    if (first > buffer_size / stride || count > buffer_size / stride - first) {
        return false;
    }
    *offset = first * stride;
    *size = count * stride;
    return true;
}

} // namespace

void Device::CreateShaderResourceView(ID3D12Resource* pResource,
                                      const D3D12_SHADER_RESOURCE_VIEW_DESC* pDesc,
                                      D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) {
    auto* slot = reinterpret_cast<Descriptor*>(DestDescriptor.ptr);
    if (slot == nullptr) {
        return;
    }
    ViewGuard guard(*this, __func__, ViewKind::ShaderResource,
                    D3D12_MESSAGE_ID_CREATESHADERRESOURCEVIEW_INVALIDDESC, pResource, slot,
                    pResource != nullptr);
    guard.describe(pDesc != nullptr ? raw(pDesc->Format) : 0,
                   pDesc != nullptr ? raw(pDesc->ViewDimension) : 0);
    // A view this version cannot represent becomes a null descriptor.
    const DescriptorWrite writing = write_descriptors(slot, 1);
    *slot = {};
    auto* resource = dynamic_cast<Resource*>(pResource);
    if (resource == nullptr && pDesc != nullptr &&
        raw(pDesc->ViewDimension) == D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE) {
        // An acceleration structure is named by the address of the buffer range it was built into.
        std::shared_ptr<backend::GpuBuffer> buffer;
        uint64_t offset = 0;
        if (resolve_address(pDesc->RaytracingAccelerationStructure.Location, &buffer, &offset)) {
            slot->kind = Descriptor::Kind::ShaderResource;
            slot->buffer = std::move(buffer);
            slot->offset = offset;
            slot->size = 0;
        }
        return;
    }
    if (resource != nullptr && resource->buffer() != nullptr) {
        // A buffer view: structured or raw, read through a device buffer.
        uint64_t offset = 0;
        uint64_t size = 0;
        if (pDesc != nullptr && raw(pDesc->ViewDimension) == D3D12_SRV_DIMENSION_BUFFER &&
            raw(pDesc->Format) != DXGI_FORMAT_UNKNOWN &&
            (raw(pDesc->Buffer.Flags) & D3D12_BUFFER_SRV_FLAG_RAW) == 0 &&
            pDesc->Buffer.StructureByteStride == 0) {
            // A typed buffer: the shader reads texels of the view's format.
            if (!typed_view_range(*resource, pDesc->Buffer.FirstElement, pDesc->Buffer.NumElements,
                                  raw(pDesc->Format), &offset, &size)) {
                return;
            }
            slot->kind = Descriptor::Kind::ShaderResource;
            slot->buffer = resource->buffer();
            slot->offset = offset;
            slot->size = size;
            slot->view_format = raw(pDesc->Format);
            return;
        }
        if (pDesc == nullptr || raw(pDesc->ViewDimension) != D3D12_SRV_DIMENSION_BUFFER ||
            !buffer_view_range(*resource, pDesc->Buffer.FirstElement, pDesc->Buffer.NumElements,
                               pDesc->Buffer.StructureByteStride,
                               (raw(pDesc->Buffer.Flags) & D3D12_BUFFER_SRV_FLAG_RAW) != 0,
                               raw(pDesc->Format), &offset, &size)) {
            return;
        }
        slot->kind = Descriptor::Kind::ShaderResource;
        slot->buffer = resource->buffer();
        slot->offset = offset;
        slot->size = size;
        return;
    }
    if (resource == nullptr || resource->texture() == nullptr) {
        return;
    }
    const D3D12_RESOURCE_DESC desc = resource->GetDesc();
    const bool multisampled = desc.SampleDesc.Count != 1;
    const bool depth_target = (raw(desc.Flags) & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0;
    const uint32_t stored = storage_format(raw(desc.Format), depth_target);
    const bool typeless = stored != raw(desc.Format);
    const bool volume = raw(desc.Dimension) == D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    const bool one_d = raw(desc.Dimension) == D3D12_RESOURCE_DIMENSION_TEXTURE1D;
    const uint32_t layers = volume ? 1 : desc.DepthOrArraySize;
    uint32_t format = 0;
    uint32_t first = 0;
    uint32_t count = desc.MipLevels;
    uint32_t first_layer = 0;
    uint32_t layer_count = 1;
    uint32_t dimension = multisampled ? (layers > 1 ? 9 : 4)
                         : volume     ? 8
                         : one_d      ? (layers > 1 ? 7 : 6)
                                      : 0;
    if (typeless && pDesc == nullptr) {
        return;
    }
    if (pDesc != nullptr) {
        const uint32_t view_format = raw(pDesc->Format);
        // A view keeps the texture's format, with two exceptions: a depth texture is read as the
        // numbers it holds, and a typeless color texture may be read as sRGB. A typeless texture
        // needs its view to name a format.
        const bool depth_read =
            depth_target && view_format != 0 && view_format == depth_read_format(stored);
        const bool srgb_read = typeless && !depth_target && view_format == srgb_format(stored);
        const bool same = typeless ? !depth_target && view_format == stored
                                   : view_format == DXGI_FORMAT_UNKNOWN || view_format == stored;
        if (!same && !depth_read && !srgb_read) {
            return;
        }
        if (srgb_read) {
            format = view_format;
        }
        // A multisampled texture has only the multisampled view dimension, and only it has that.
        const bool multisampled_view =
            raw(pDesc->ViewDimension) == D3D12_SRV_DIMENSION_TEXTURE2DMS ||
            raw(pDesc->ViewDimension) == D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY;
        if (multisampled_view != multisampled) {
            return;
        }
        // The mip range of every texture view dimension has the same two fields.
        uint32_t most_detailed = 0;
        uint32_t mip_levels = 0;
        switch (raw(pDesc->ViewDimension)) {
        case D3D12_SRV_DIMENSION_TEXTURE2DMS:
            dimension = 4;
            mip_levels = 1;
            break;
        case D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY: {
            const auto& view = pDesc->Texture2DMSArray;
            if (view.FirstArraySlice >= layers) {
                return;
            }
            first_layer = view.FirstArraySlice;
            layer_count = view.ArraySize == UINT_MAX ? layers - first_layer : view.ArraySize;
            dimension = 9;
            mip_levels = 1;
            break;
        }
        case D3D12_SRV_DIMENSION_TEXTURE1D:
            if (!one_d) {
                return;
            }
            most_detailed = pDesc->Texture1D.MostDetailedMip;
            mip_levels = pDesc->Texture1D.MipLevels;
            dimension = 6;
            break;
        case D3D12_SRV_DIMENSION_TEXTURE1DARRAY: {
            const auto& view = pDesc->Texture1DArray;
            if (!one_d || view.FirstArraySlice >= layers) {
                return;
            }
            most_detailed = view.MostDetailedMip;
            mip_levels = view.MipLevels;
            first_layer = view.FirstArraySlice;
            layer_count = view.ArraySize == UINT_MAX ? layers - first_layer : view.ArraySize;
            dimension = 7;
            break;
        }
        case D3D12_SRV_DIMENSION_TEXTURE3D:
            if (!volume) {
                return;
            }
            most_detailed = pDesc->Texture3D.MostDetailedMip;
            mip_levels = pDesc->Texture3D.MipLevels;
            dimension = 8;
            break;
        case D3D12_SRV_DIMENSION_TEXTURE2D:
            if (volume || one_d || pDesc->Texture2D.PlaneSlice != 0) {
                return;
            }
            most_detailed = pDesc->Texture2D.MostDetailedMip;
            mip_levels = pDesc->Texture2D.MipLevels;
            break;
        case D3D12_SRV_DIMENSION_TEXTURE2DARRAY: {
            const auto& view = pDesc->Texture2DArray;
            if (volume || one_d || view.PlaneSlice != 0 || view.FirstArraySlice >= layers) {
                return;
            }
            most_detailed = view.MostDetailedMip;
            mip_levels = view.MipLevels;
            first_layer = view.FirstArraySlice;
            layer_count = view.ArraySize == UINT_MAX ? layers - first_layer : view.ArraySize;
            dimension = 1;
            break;
        }
        case D3D12_SRV_DIMENSION_TEXTURECUBE:
            most_detailed = pDesc->TextureCube.MostDetailedMip;
            mip_levels = pDesc->TextureCube.MipLevels;
            layer_count = 6;
            dimension = 2;
            break;
        case D3D12_SRV_DIMENSION_TEXTURECUBEARRAY: {
            const auto& view = pDesc->TextureCubeArray;
            if (view.NumCubes == 0 || view.NumCubes > layers / 6) {
                return;
            }
            most_detailed = view.MostDetailedMip;
            mip_levels = view.MipLevels;
            first_layer = view.First2DArrayFace;
            layer_count = view.NumCubes * 6;
            dimension = 3;
            break;
        }
        default:
            return;
        }
        // A cube is six square layers, and a cube array a whole number of cubes.
        if ((dimension == 2 || dimension == 3) &&
            (volume || one_d || desc.Width != desc.Height || layers < 6 || layers % 6 != 0 ||
             first_layer % 6 != 0)) {
            return;
        }
        first = most_detailed;
        count = mip_levels == UINT_MAX ? desc.MipLevels - std::min(first, uint32_t{desc.MipLevels})
                                       : mip_levels;
    }
    if (first >= desc.MipLevels || count == 0 || count > desc.MipLevels - first ||
        layer_count == 0 || first_layer >= layers || layer_count > layers - first_layer) {
        return;
    }
    slot->kind = Descriptor::Kind::ShaderResource;
    slot->texture = resource->texture();
    slot->view_format = format;
    slot->first_mip = first;
    slot->mip_count = count;
    slot->first_layer = first_layer;
    slot->layer_count = layer_count;
    slot->dimension = dimension;
    if (pDesc != nullptr) {
        // A source above 5 is not a component: such a mapping is left as it was.
        const uint32_t mapping = pDesc->Shader4ComponentMapping;
        bool valid = true;
        for (int channel = 0; channel < 4; ++channel) {
            valid = valid && ((mapping >> (3 * channel)) & 7) <= 5;
        }
        if (valid) {
            slot->swizzle = (mapping & 0xFFF) | 0x1000;
        }
    }
}

// Structured buffers (with or without a counter), raw and typed buffers and two-dimensional
// textures are the unordered access views so far; any other view becomes a null descriptor.
void Device::CreateUnorderedAccessView(ID3D12Resource* pResource, ID3D12Resource* pCounterResource,
                                       const D3D12_UNORDERED_ACCESS_VIEW_DESC* pDesc,
                                       D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) {
    auto* slot = reinterpret_cast<Descriptor*>(DestDescriptor.ptr);
    if (slot == nullptr) {
        return;
    }
    ViewGuard guard(*this, __func__, ViewKind::UnorderedAccess,
                    D3D12_MESSAGE_ID_CREATEUNORDEREDACCESSVIEW_INVALIDDESC, pResource, slot,
                    pResource != nullptr);
    guard.describe(pDesc != nullptr ? raw(pDesc->Format) : 0,
                   pDesc != nullptr ? raw(pDesc->ViewDimension) : 0);
    const DescriptorWrite writing = write_descriptors(slot, 1);
    *slot = {};
    auto* resource = dynamic_cast<Resource*>(pResource);
    // Without a description a texture is viewed whole, at its first mip and in its own format.
    D3D12_UNORDERED_ACCESS_VIEW_DESC whole{};
    if (pDesc == nullptr && resource != nullptr && resource->texture() != nullptr) {
        const D3D12_RESOURCE_DESC desc = resource->GetDesc();
        whole.Format = desc.Format;
        if (raw(desc.Dimension) == D3D12_RESOURCE_DIMENSION_TEXTURE3D) {
            whole.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
            whole.Texture3D.WSize = UINT_MAX;
        } else if (raw(desc.Dimension) == D3D12_RESOURCE_DIMENSION_TEXTURE1D) {
            whole.ViewDimension = desc.DepthOrArraySize > 1 ? D3D12_UAV_DIMENSION_TEXTURE1DARRAY
                                                            : D3D12_UAV_DIMENSION_TEXTURE1D;
            whole.Texture1DArray.ArraySize = desc.DepthOrArraySize;
        } else if (desc.DepthOrArraySize > 1) {
            whole.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
            whole.Texture2DArray.ArraySize = desc.DepthOrArraySize;
        } else {
            whole.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        }
        pDesc = &whole;
    }
    if (resource != nullptr && resource->texture() != nullptr && pCounterResource == nullptr &&
        pDesc != nullptr) {
        // A two-dimensional texture, or an array of them, made with the unordered access flag and
        // viewed as one mip level in its own format.
        const D3D12_RESOURCE_DESC desc = resource->GetDesc();
        const uint32_t view_format = raw(pDesc->Format);
        const uint32_t dimension = raw(pDesc->ViewDimension);
        uint32_t mip = 0;
        uint32_t first_layer = 0;
        uint32_t layer_count = 1;
        bool is_array = false;
        const uint32_t resource_dimension = raw(desc.Dimension);
        const bool volume = resource_dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D;
        const bool one_d = resource_dimension == D3D12_RESOURCE_DIMENSION_TEXTURE1D;
        const uint32_t layers_in_resource = volume ? 1 : desc.DepthOrArraySize;
        uint32_t texture_dimension = 0;
        if (dimension == D3D12_UAV_DIMENSION_TEXTURE1D && one_d) {
            mip = pDesc->Texture1D.MipSlice;
            texture_dimension = 6;
        } else if (dimension == D3D12_UAV_DIMENSION_TEXTURE1DARRAY && one_d) {
            const auto& view = pDesc->Texture1DArray;
            if (view.FirstArraySlice >= layers_in_resource) {
                return;
            }
            mip = view.MipSlice;
            first_layer = view.FirstArraySlice;
            layer_count =
                view.ArraySize == UINT_MAX ? layers_in_resource - first_layer : view.ArraySize;
            texture_dimension = 7;
        } else if (dimension == D3D12_UAV_DIMENSION_TEXTURE3D && volume) {
            // Metal cannot view some of the slices of a volume: the view has to cover them all.
            const auto& view = pDesc->Texture3D;
            const uint32_t depth_here = std::max<uint32_t>(
                1, desc.DepthOrArraySize >> std::min<uint32_t>(view.MipSlice, 31));
            if (view.FirstWSlice != 0 || (view.WSize != UINT_MAX && view.WSize != depth_here)) {
                return;
            }
            mip = view.MipSlice;
            texture_dimension = 8;
        } else if (dimension == D3D12_UAV_DIMENSION_TEXTURE2D) {
            if (volume || one_d || pDesc->Texture2D.PlaneSlice != 0) {
                return;
            }
            mip = pDesc->Texture2D.MipSlice;
        } else if (dimension == D3D12_UAV_DIMENSION_TEXTURE2DARRAY) {
            const auto& view = pDesc->Texture2DArray;
            if (volume || one_d || view.PlaneSlice != 0 ||
                view.FirstArraySlice >= desc.DepthOrArraySize) {
                return;
            }
            mip = view.MipSlice;
            first_layer = view.FirstArraySlice;
            layer_count =
                view.ArraySize == UINT_MAX ? desc.DepthOrArraySize - first_layer : view.ArraySize;
            is_array = true;
        } else if (dimension != D3D12_UAV_DIMENSION_BUFFER) {
            return;
        }
        if (dimension != D3D12_UAV_DIMENSION_BUFFER) {
            if ((raw(desc.Flags) & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0 ||
                mip >= desc.MipLevels || layer_count == 0 ||
                layer_count > layers_in_resource - first_layer ||
                (storage_format(raw(desc.Format), false) == raw(desc.Format)
                     ? view_format != DXGI_FORMAT_UNKNOWN && view_format != raw(desc.Format)
                     : view_format != storage_format(raw(desc.Format), false))) {
                return;
            }
            slot->kind = Descriptor::Kind::UnorderedAccess;
            slot->texture = resource->texture();
            slot->first_mip = mip;
            slot->mip_count = 1;
            slot->first_layer = first_layer;
            slot->layer_count = layer_count;
            slot->dimension = texture_dimension != 0 ? texture_dimension : is_array ? 1 : 0;
            return;
        }
    }
    if (resource == nullptr || resource->buffer() == nullptr || pDesc == nullptr ||
        raw(pDesc->ViewDimension) != D3D12_UAV_DIMENSION_BUFFER) {
        return;
    }
    const auto& view = pDesc->Buffer;
    uint64_t offset = 0;
    uint64_t size = 0;
    // A counter belongs to a structured view only, at a 4096 byte boundary inside its buffer.
    std::shared_ptr<backend::GpuBuffer> counter;
    if (pCounterResource != nullptr) {
        auto* holder = dynamic_cast<Resource*>(pCounterResource);
        if (holder == nullptr || holder->buffer() == nullptr ||
            raw(pDesc->Format) != DXGI_FORMAT_UNKNOWN || view.StructureByteStride == 0 ||
            (raw(view.Flags) & D3D12_BUFFER_UAV_FLAG_RAW) != 0 ||
            view.CounterOffsetInBytes % D3D12_UAV_COUNTER_PLACEMENT_ALIGNMENT != 0 ||
            view.CounterOffsetInBytes > holder->buffer()->size() ||
            holder->buffer()->size() - view.CounterOffsetInBytes < sizeof(uint32_t)) {
            return;
        }
        counter = holder->buffer();
    } else if (view.CounterOffsetInBytes != 0) {
        return;
    }
    if (raw(pDesc->Format) != DXGI_FORMAT_UNKNOWN &&
        (raw(view.Flags) & D3D12_BUFFER_UAV_FLAG_RAW) == 0 && view.StructureByteStride == 0) {
        if (!typed_view_range(*resource, view.FirstElement, view.NumElements, raw(pDesc->Format),
                              &offset, &size)) {
            return;
        }
        slot->kind = Descriptor::Kind::UnorderedAccess;
        slot->buffer = resource->buffer();
        slot->offset = offset;
        slot->size = size;
        slot->view_format = raw(pDesc->Format);
        return;
    }
    if (!buffer_view_range(*resource, view.FirstElement, view.NumElements, view.StructureByteStride,
                           (raw(view.Flags) & D3D12_BUFFER_UAV_FLAG_RAW) != 0, raw(pDesc->Format),
                           &offset, &size)) {
        return;
    }
    slot->kind = Descriptor::Kind::UnorderedAccess;
    slot->buffer = resource->buffer();
    slot->offset = offset;
    slot->size = size;
    slot->counter = std::move(counter);
    slot->counter_offset = view.CounterOffsetInBytes;
}

// A view of one mip level and one layer of a two-dimensional texture. A view that names several
// layers, another dimension, or a mip or layer that does not exist becomes a null descriptor.
void Device::CreateRenderTargetView(ID3D12Resource* pResource,
                                    const D3D12_RENDER_TARGET_VIEW_DESC* pDesc,
                                    D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) {
    auto* slot = reinterpret_cast<Descriptor*>(DestDescriptor.ptr);
    if (slot == nullptr) {
        return;
    }
    ViewGuard guard(*this, __func__, ViewKind::RenderTarget,
                    D3D12_MESSAGE_ID_CREATERENDERTARGETVIEW_INVALIDDESC, pResource, slot,
                    pResource != nullptr);
    guard.describe(pDesc != nullptr ? raw(pDesc->Format) : 0,
                   pDesc != nullptr ? raw(pDesc->ViewDimension) : 0);
    auto* resource = dynamic_cast<Resource*>(pResource);
    const DescriptorWrite writing = write_descriptors(slot, 1);
    *slot = {};
    if (resource == nullptr || resource->texture() == nullptr) {
        return;
    }
    const D3D12_RESOURCE_DESC desc = resource->GetDesc();
    const bool volume = raw(desc.Dimension) == D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    if (raw(desc.Dimension) == D3D12_RESOURCE_DIMENSION_TEXTURE1D) {
        return; // Metal draws into no one-dimensional texture
    }
    uint32_t mip = 0;
    uint32_t layer = 0;
    uint32_t layers = 1;
    // A typeless texture needs the view to name its stored format, or the sRGB one of it.
    const uint32_t stored = storage_format(raw(desc.Format), false);
    const uint32_t srgb = srgb_format(stored);
    uint32_t target_format = stored;
    if (stored != raw(desc.Format) &&
        (pDesc == nullptr ||
         (raw(pDesc->Format) != stored && (srgb == 0 || raw(pDesc->Format) != srgb)))) {
        return;
    }
    if (pDesc != nullptr) {
        const uint32_t view_format = raw(pDesc->Format);
        const bool srgb_view = stored != raw(desc.Format) && srgb != 0 && view_format == srgb;
        if (view_format != DXGI_FORMAT_UNKNOWN && view_format != stored && !srgb_view) {
            return;
        }
        if (srgb_view) {
            target_format = srgb;
        }
        if (volume != (raw(pDesc->ViewDimension) == D3D12_RTV_DIMENSION_TEXTURE3D)) {
            return;
        }
        switch (raw(pDesc->ViewDimension)) {
        case D3D12_RTV_DIMENSION_UNKNOWN:
        case D3D12_RTV_DIMENSION_TEXTURE2DMS:
            break;
        case D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY: {
            const auto& view = pDesc->Texture2DMSArray;
            if (view.ArraySize == 0 || view.FirstArraySlice >= desc.DepthOrArraySize) {
                return;
            }
            layer = view.FirstArraySlice;
            layers = view.ArraySize == UINT_MAX ? desc.DepthOrArraySize - layer : view.ArraySize;
            if (layers > desc.DepthOrArraySize - layer) {
                return;
            }
            break;
        }
        case D3D12_RTV_DIMENSION_TEXTURE3D: {
            // The slices of a volume are drawn into one at a time; a view may name several.
            const auto& view = pDesc->Texture3D;
            const uint32_t depth_here = std::max<uint32_t>(
                1, desc.DepthOrArraySize >> std::min<uint32_t>(view.MipSlice, 31));
            if (view.MipSlice >= desc.MipLevels || view.FirstWSlice >= depth_here) {
                return;
            }
            mip = view.MipSlice;
            layer = view.FirstWSlice;
            layers = view.WSize == UINT_MAX ? depth_here - layer : view.WSize;
            if (layers == 0 || layers > depth_here - layer) {
                return;
            }
            break;
        }
        case D3D12_RTV_DIMENSION_TEXTURE2D:
            if (pDesc->Texture2D.PlaneSlice != 0) {
                return;
            }
            mip = pDesc->Texture2D.MipSlice;
            break;
        case D3D12_RTV_DIMENSION_TEXTURE2DARRAY:
            if (pDesc->Texture2DArray.PlaneSlice != 0 || pDesc->Texture2DArray.ArraySize == 0 ||
                pDesc->Texture2DArray.FirstArraySlice >= desc.DepthOrArraySize) {
                return;
            }
            mip = pDesc->Texture2DArray.MipSlice;
            layer = pDesc->Texture2DArray.FirstArraySlice;
            layers = pDesc->Texture2DArray.ArraySize == UINT_MAX ? desc.DepthOrArraySize - layer
                                                                 : pDesc->Texture2DArray.ArraySize;
            if (layers > desc.DepthOrArraySize - layer) {
                return;
            }
            break;
        default:
            return;
        }
    }
    if (pDesc == nullptr && volume) {
        layers = desc.DepthOrArraySize; // a whole volume, when no description says otherwise
    }
    if (mip >= desc.MipLevels || layer >= desc.DepthOrArraySize) {
        return;
    }
    slot->kind = Descriptor::Kind::RenderTarget;
    slot->view_format = target_format;
    slot->texture = resource->texture();
    slot->first_mip = mip;
    slot->first_layer = layer;
    slot->layer_count = layers;
}

void Device::CreateDepthStencilView(ID3D12Resource* pResource,
                                    const D3D12_DEPTH_STENCIL_VIEW_DESC* pDesc,
                                    D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) {
    auto* slot = reinterpret_cast<Descriptor*>(DestDescriptor.ptr);
    if (slot == nullptr) {
        return;
    }
    ViewGuard guard(*this, __func__, ViewKind::DepthStencil,
                    D3D12_MESSAGE_ID_CREATEDEPTHSTENCILVIEW_INVALIDDESC, pResource, slot,
                    pResource != nullptr);
    guard.describe(pDesc != nullptr ? raw(pDesc->Format) : 0,
                   pDesc != nullptr ? raw(pDesc->ViewDimension) : 0);
    const DescriptorWrite writing = write_descriptors(slot, 1);
    *slot = {};
    auto* resource = dynamic_cast<Resource*>(pResource);
    if (resource == nullptr || resource->texture() == nullptr) {
        return;
    }
    // One mip level and one layer, in the format the depth is stored in. Whether depth is written
    // while drawing is up to the pipeline; the read-only flags only stop clears through the view.
    const D3D12_RESOURCE_DESC desc = resource->GetDesc();
    uint32_t mip = 0;
    uint32_t layer = 0;
    uint32_t layers = 1;
    const uint32_t stored = storage_format(raw(desc.Format), true);
    if (stored != raw(desc.Format) && (pDesc == nullptr || raw(pDesc->Format) != stored)) {
        return;
    }
    if (pDesc != nullptr) {
        constexpr uint32_t kReadOnly =
            uint32_t{D3D12_DSV_FLAG_READ_ONLY_DEPTH} | uint32_t{D3D12_DSV_FLAG_READ_ONLY_STENCIL};
        if ((raw(pDesc->Format) != DXGI_FORMAT_UNKNOWN && raw(pDesc->Format) != stored) ||
            (raw(pDesc->Flags) & ~kReadOnly) != 0) {
            return;
        }
        if (raw(pDesc->ViewDimension) == D3D12_DSV_DIMENSION_TEXTURE2D) {
            mip = pDesc->Texture2D.MipSlice;
        } else if (raw(pDesc->ViewDimension) == D3D12_DSV_DIMENSION_TEXTURE2DMSARRAY &&
                   pDesc->Texture2DMSArray.ArraySize != 0 &&
                   pDesc->Texture2DMSArray.FirstArraySlice < desc.DepthOrArraySize) {
            layer = pDesc->Texture2DMSArray.FirstArraySlice;
            layers = pDesc->Texture2DMSArray.ArraySize == UINT_MAX
                         ? desc.DepthOrArraySize - layer
                         : pDesc->Texture2DMSArray.ArraySize;
            if (layers > desc.DepthOrArraySize - layer) {
                return;
            }
        } else if (raw(pDesc->ViewDimension) == D3D12_DSV_DIMENSION_TEXTURE2DMS) {
            // The single multisampled view: nothing to pick.
        } else if (raw(pDesc->ViewDimension) == D3D12_DSV_DIMENSION_TEXTURE2DARRAY &&
                   pDesc->Texture2DArray.ArraySize != 0 &&
                   pDesc->Texture2DArray.FirstArraySlice < desc.DepthOrArraySize) {
            mip = pDesc->Texture2DArray.MipSlice;
            layer = pDesc->Texture2DArray.FirstArraySlice;
            layers = pDesc->Texture2DArray.ArraySize == UINT_MAX ? desc.DepthOrArraySize - layer
                                                                 : pDesc->Texture2DArray.ArraySize;
            if (layers > desc.DepthOrArraySize - layer) {
                return;
            }
        } else {
            return;
        }
    }
    if (mip >= desc.MipLevels || layer >= desc.DepthOrArraySize) {
        return;
    }
    if ((raw(desc.Flags) & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) == 0 ||
        !is_depth_format(stored)) {
        return;
    }
    slot->view_format = stored;
    slot->read_only = pDesc != nullptr ? raw(pDesc->Flags) : 0;
    slot->kind = Descriptor::Kind::DepthStencil;
    slot->texture = resource->texture();
    slot->first_mip = mip;
    slot->first_layer = layer;
    slot->layer_count = layers;
}

// A sampler that cannot be described (a value outside the enumerations, or no description) becomes
// a null descriptor. Metal's border colors are the three fixed ones: the closest to the requested
// color is used.
void Device::CreateSampler(const D3D12_SAMPLER_DESC* pDesc,
                           D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) {
    auto* slot = reinterpret_cast<Descriptor*>(DestDescriptor.ptr);
    if (slot == nullptr) {
        return;
    }
    const DescriptorWrite writing = write_descriptors(slot, 1);
    *slot = {};
    if (pDesc == nullptr) {
        return;
    }
    const uint32_t address[3] = {raw(pDesc->AddressU), raw(pDesc->AddressV), raw(pDesc->AddressW)};
    backend::SamplerDesc desc;
    if (!sampler_desc_of(raw(pDesc->Filter), address, pDesc->MipLODBias, pDesc->MaxAnisotropy,
                         raw(pDesc->ComparisonFunc), pDesc->MinLOD, pDesc->MaxLOD, &desc)) {
        return;
    }
    const float* color = pDesc->BorderColor;
    desc.border = color[3] < 0.5f ? 0 : (color[0] + color[1] + color[2] >= 1.5f ? 2 : 1);
    auto sampler = gpu_->create_sampler(desc);
    if (sampler == nullptr) {
        return;
    }
    slot->kind = Descriptor::Kind::Sampler;
    slot->sampler = std::move(sampler);
}

// Descriptor handles are the addresses of slots, so a copy is a copy of slot contents. As in
// D3D12 the ranges must not overlap and must stay inside their heaps.
void Device::CopyDescriptors(UINT NumDestDescriptorRanges,
                             const D3D12_CPU_DESCRIPTOR_HANDLE* pDestDescriptorRangeStarts,
                             const UINT* pDestDescriptorRangeSizes, UINT NumSrcDescriptorRanges,
                             const D3D12_CPU_DESCRIPTOR_HANDLE* pSrcDescriptorRangeStarts,
                             const UINT* pSrcDescriptorRangeSizes, D3D12_DESCRIPTOR_HEAP_TYPE) {
    if (NumDestDescriptorRanges == 0 || NumSrcDescriptorRanges == 0 ||
        pDestDescriptorRangeStarts == nullptr || pSrcDescriptorRangeStarts == nullptr) {
        return;
    }
    // A null size array means every range holds one descriptor.
    auto range_size = [](const UINT* sizes, UINT index) {
        return sizes != nullptr ? sizes[index] : 1U;
    };
    uint64_t total_destination = 0;
    uint64_t total_source = 0;
    for (UINT i = 0; i < NumDestDescriptorRanges; ++i) {
        total_destination += range_size(pDestDescriptorRangeSizes, i);
    }
    for (UINT i = 0; i < NumSrcDescriptorRanges; ++i) {
        total_source += range_size(pSrcDescriptorRangeSizes, i);
    }
    if (total_destination != total_source) {
        return;
    }
    UINT source_range = 0;
    UINT source_used = 0;
    for (UINT d = 0; d < NumDestDescriptorRanges; ++d) {
        auto* destination = reinterpret_cast<Descriptor*>(pDestDescriptorRangeStarts[d].ptr);
        const UINT count = range_size(pDestDescriptorRangeSizes, d);
        const DescriptorWrite writing = write_descriptors(destination, count);
        for (UINT i = 0; i < count; ++i) {
            while (source_used == range_size(pSrcDescriptorRangeSizes, source_range)) {
                ++source_range;
                source_used = 0;
            }
            const auto* source =
                reinterpret_cast<const Descriptor*>(pSrcDescriptorRangeStarts[source_range].ptr);
            destination[i] = source[source_used++];
        }
    }
}

void Device::CopyDescriptorsSimple(UINT NumDescriptors,
                                   D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptorRangeStart,
                                   D3D12_CPU_DESCRIPTOR_HANDLE SrcDescriptorRangeStart,
                                   D3D12_DESCRIPTOR_HEAP_TYPE) {
    auto* destination = reinterpret_cast<Descriptor*>(DestDescriptorRangeStart.ptr);
    const auto* source = reinterpret_cast<const Descriptor*>(SrcDescriptorRangeStart.ptr);
    if (destination == nullptr || source == nullptr || destination == source) {
        return;
    }
    const DescriptorWrite writing = write_descriptors(destination, NumDescriptors);
    for (UINT i = 0; i < NumDescriptors; ++i) {
        destination[i] = source[i];
    }
}

// The resources one after another, each at its own alignment. A description that cannot be made
// gives a size of UINT64_MAX, as D3D12 does.
D3D12_RESOURCE_ALLOCATION_INFO
Device::GetResourceAllocationInfo(UINT, UINT numResourceDescs,
                                  const D3D12_RESOURCE_DESC* pResourceDescs) {
    D3D12_RESOURCE_ALLOCATION_INFO info{0, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT};
    for (UINT i = 0; pResourceDescs != nullptr && i < numResourceDescs; ++i) {
        uint64_t size = 0;
        uint64_t alignment = 0;
        if (!placement_of(pResourceDescs[i], &size, &alignment)) {
            return {UINT64_MAX, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT};
        }
        if (info.SizeInBytes > UINT64_MAX - alignment - size) {
            return {UINT64_MAX, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT};
        }
        info.SizeInBytes = (info.SizeInBytes + alignment - 1) / alignment * alignment + size;
        info.Alignment = std::max<UINT64>(info.Alignment, alignment);
    }
    return info;
}

D3D12_HEAP_PROPERTIES Device::GetCustomHeapProperties(UINT, D3D12_HEAP_TYPE) {
    return {};
}

namespace {

// What the flags of a heap, or of a committed resource's implicit heap, come to: fine, wrong (a
// bit that does not exist, or all three kinds denied) or something this engine cannot do.
HRESULT heap_flags_result(uint32_t flags) {
    constexpr uint32_t kKnown =
        0x1 | 0x4 | 0x8 | 0x20 | 0x40 | 0x80 | 0x100 | 0x200 | 0x400 | 0x800 | 0x1000;
    if ((flags & ~kKnown) != 0 || (flags & 0xC4) == 0xC4) {
        return E_INVALIDARG;
    }
    if ((flags & (0x1 | 0x20 | 0x100)) != 0) {
        log("shared and protected heaps are not supported");
        return static_cast<HRESULT>(0x887A0004);
    }
    return S_OK;
}

std::string describe(const D3D12_RESOURCE_DESC& desc) {
    return "format " + std::to_string(raw(desc.Format)) + ", " + std::to_string(desc.Width) + "x" +
           std::to_string(desc.Height) + "x" + std::to_string(desc.DepthOrArraySize) + ", mips " +
           std::to_string(desc.MipLevels) + ", samples " + std::to_string(desc.SampleDesc.Count) +
           ", flags " + std::to_string(raw(desc.Flags));
}

} // namespace

namespace {

// What D3D12 asks of the description of a buffer: one row, no mips, no format, no samples, and a
// row-major layout (or none given, which this library has always taken to mean the same).
bool valid_buffer_description(const D3D12_RESOURCE_DESC& desc) {
    return desc.Width != 0 && desc.Height == 1 && desc.DepthOrArraySize == 1 &&
           desc.MipLevels == 1 && raw(desc.Format) == DXGI_FORMAT_UNKNOWN &&
           desc.SampleDesc.Count == 1 && desc.SampleDesc.Quality == 0 &&
           (raw(desc.Layout) == D3D12_TEXTURE_LAYOUT_UNKNOWN ||
            raw(desc.Layout) == D3D12_TEXTURE_LAYOUT_ROW_MAJOR) &&
           (raw(desc.Flags) & (uint32_t{D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET} |
                               uint32_t{D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL})) == 0;
}

} // namespace

HRESULT Device::CreateCommittedResource(const D3D12_HEAP_PROPERTIES* pHeapProperties,
                                        D3D12_HEAP_FLAGS HeapFlags,
                                        const D3D12_RESOURCE_DESC* pDesc,
                                        D3D12_RESOURCE_STATES InitialResourceState,
                                        const D3D12_CLEAR_VALUE*, REFIID riidResource,
                                        void** ppvResource) {
    bool explained = false;
    if (validating_ && pDesc != nullptr) {
        explained = report_all(__func__, D3D12_MESSAGE_CATEGORY_STATE_CREATION,
                               check_resource(pHeapProperties, *pDesc, InitialResourceState));
    }
    if (pHeapProperties == nullptr || pDesc == nullptr) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    const uint32_t heap_type = raw(pHeapProperties->Type);
    const uint32_t dimension = raw(pDesc->Dimension);
    if (heap_type < D3D12_HEAP_TYPE_DEFAULT || heap_type > D3D12_HEAP_TYPE_CUSTOM ||
        dimension > D3D12_RESOURCE_DIMENSION_TEXTURE3D) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    // The flags that deny a kind of resource apply to the one made here.
    const uint32_t heap_flags = raw(HeapFlags);
    if (const HRESULT flags = heap_flags_result(heap_flags); FAILED(flags)) {
        return refused(flags, __func__, explained);
    }
    const bool is_buffer = dimension == D3D12_RESOURCE_DIMENSION_BUFFER;
    const bool is_target =
        (raw(pDesc->Flags) & (uint32_t{D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET} |
                              uint32_t{D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL})) != 0;
    const uint32_t denied = is_buffer   ? uint32_t{D3D12_HEAP_FLAG_DENY_BUFFERS}
                            : is_target ? uint32_t{D3D12_HEAP_FLAG_DENY_RT_DS_TEXTURES}
                                        : uint32_t{D3D12_HEAP_FLAG_DENY_NON_RT_DS_TEXTURES};
    if ((heap_flags & denied) != 0) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    if (!is_buffer) {
        backend::TextureDesc texture{};
        D3D12_RESOURCE_DESC resolved{};
        const HRESULT described = describe_texture(*pDesc, &texture, &resolved);
        if (described != S_OK) {
            log("texture refused: " + describe(*pDesc));
            return refused(described, __func__, explained);
        }
        if (heap_type != D3D12_HEAP_TYPE_DEFAULT) {
            return refused(E_NOTIMPL, __func__, explained);
        }
        if (ppvResource == nullptr) {
            return S_FALSE;
        }
        auto created = gpu_->create_texture(texture);
        if (created == nullptr) {
            log("the GPU did not create a texture: " + describe(*pDesc));
            return refused(E_INVALIDARG, __func__, explained);
        }
        return hand_out((new Resource(this, resolved, std::move(created)))
                            ->with_heap(*pHeapProperties, HeapFlags),
                        riidResource, ppvResource);
    }
    if (dimension != D3D12_RESOURCE_DIMENSION_BUFFER) {
        return refused(E_NOTIMPL, __func__, explained);
    }
    if (!valid_buffer_description(*pDesc)) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    if (ppvResource == nullptr) {
        return S_FALSE;
    }
    auto buffer = gpu_->create_buffer(pDesc->Width);
    if (buffer == nullptr) {
        return refused(E_OUTOFMEMORY, __func__, explained);
    }
    return hand_out(
        (new Resource(this, *pDesc, std::move(buffer)))->with_heap(*pHeapProperties, HeapFlags),
        riidResource, ppvResource);
}

HRESULT Device::CreateHeap(const D3D12_HEAP_DESC* pDesc, REFIID riid, void** ppvHeap) {
    bool explained = false;
    if (validating_ && pDesc != nullptr) {
        explained = report_all(__func__, D3D12_MESSAGE_CATEGORY_STATE_CREATION, check_heap(*pDesc));
    }
    if (pDesc == nullptr || pDesc->SizeInBytes == 0) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    if (const HRESULT flags = heap_flags_result(raw(pDesc->Flags)); FAILED(flags)) {
        return refused(flags, __func__, explained);
    }
    const uint32_t type = raw(pDesc->Properties.Type);
    if (type == D3D12_HEAP_TYPE_CUSTOM) {
        return refused(E_NOTIMPL, __func__, explained);
    }
    if (type < D3D12_HEAP_TYPE_DEFAULT || type > D3D12_HEAP_TYPE_READBACK ||
        (pDesc->Alignment != 0 && pDesc->Alignment != D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT &&
         pDesc->Alignment != D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT)) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    auto heap = gpu_->create_heap(pDesc->SizeInBytes);
    if (heap == nullptr) {
        return refused(E_OUTOFMEMORY, __func__, explained);
    }
    return hand_out(new Heap(this, *pDesc, std::move(heap)), riid, ppvHeap);
}

// The resource has to lie inside the heap at a multiple of its alignment, and be a kind the heap
// allows. Upload and readback heaps hold buffers only.
HRESULT Device::CreatePlacedResource(ID3D12Heap* pHeap, UINT64 HeapOffset,
                                     const D3D12_RESOURCE_DESC* pDesc,
                                     D3D12_RESOURCE_STATES InitialState, const D3D12_CLEAR_VALUE*,
                                     REFIID riid, void** ppvResource) {
    bool explained = false;
    if (validating_ && pDesc != nullptr) {
        explained = report_all(__func__, D3D12_MESSAGE_CATEGORY_STATE_CREATION,
                               check_resource(nullptr, *pDesc, InitialState));
    }
    auto* heap = dynamic_cast<Heap*>(pHeap);
    uint64_t size = 0;
    uint64_t alignment = 0;
    if (heap == nullptr || pDesc == nullptr || !placement_of(*pDesc, &size, &alignment) ||
        HeapOffset % alignment != 0 || HeapOffset > heap->backend().size() ||
        size > heap->backend().size() - HeapOffset) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    const D3D12_HEAP_DESC heap_desc = heap->GetDesc();
    const uint32_t flags = raw(heap_desc.Flags);
    const bool buffer = raw(pDesc->Dimension) == D3D12_RESOURCE_DIMENSION_BUFFER;
    const bool target =
        (raw(pDesc->Flags) & (uint32_t{D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET} |
                              uint32_t{D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL})) != 0;
    const uint32_t denied = buffer   ? uint32_t{D3D12_HEAP_FLAG_DENY_BUFFERS}
                            : target ? uint32_t{D3D12_HEAP_FLAG_DENY_RT_DS_TEXTURES}
                                     : uint32_t{D3D12_HEAP_FLAG_DENY_NON_RT_DS_TEXTURES};
    if ((flags & denied) != 0 ||
        (!buffer && raw(heap_desc.Properties.Type) != D3D12_HEAP_TYPE_DEFAULT)) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    if (buffer && !valid_buffer_description(*pDesc)) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    if (ppvResource == nullptr) {
        return S_FALSE;
    }
    if (buffer) {
        auto placed = gpu_->create_placed_buffer(heap->backend(), HeapOffset, pDesc->Width);
        if (placed == nullptr) {
            return refused(E_OUTOFMEMORY, __func__, explained);
        }
        return hand_out((new Resource(this, *pDesc, std::move(placed)))
                            ->with_heap(heap_desc.Properties, heap_desc.Flags),
                        riid, ppvResource);
    }
    backend::TextureDesc texture{};
    D3D12_RESOURCE_DESC resolved{};
    if (FAILED(describe_texture(*pDesc, &texture, &resolved))) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    auto placed = gpu_->create_placed_texture(heap->backend(), HeapOffset, texture);
    if (placed == nullptr) {
        return refused(E_OUTOFMEMORY, __func__, explained);
    }
    return hand_out((new Resource(this, resolved, std::move(placed)))
                        ->with_heap(heap_desc.Properties, heap_desc.Flags),
                    riid, ppvResource);
}

// A reserved texture starts with no memory; its tiles get some from UpdateTileMappings. A reserved
// buffer is backed in full at once, because Metal has no sparse buffers, and its mappings do
// nothing.
HRESULT Device::CreateReservedResource(const D3D12_RESOURCE_DESC* pDesc, D3D12_RESOURCE_STATES,
                                       const D3D12_CLEAR_VALUE*, REFIID riid, void** ppvResource) {
    if (pDesc == nullptr) {
        return E_INVALIDARG;
    }
    if (raw(pDesc->Dimension) == D3D12_RESOURCE_DIMENSION_BUFFER) {
        if (!valid_buffer_description(*pDesc) || ppvResource == nullptr) {
            return valid_buffer_description(*pDesc) ? S_FALSE : E_INVALIDARG;
        }
        auto buffer = gpu_->create_buffer(pDesc->Width);
        if (buffer == nullptr) {
            return E_OUTOFMEMORY;
        }
        return hand_out(new Resource(this, *pDesc, std::move(buffer)), riid, ppvResource);
    }
    if (raw(pDesc->Dimension) < D3D12_RESOURCE_DIMENSION_BUFFER ||
        raw(pDesc->Dimension) > D3D12_RESOURCE_DIMENSION_TEXTURE3D) {
        return E_INVALIDARG;
    }
    if (raw(pDesc->Dimension) != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        pDesc->DepthOrArraySize != 1 || !gpu_->supports_sparse_textures()) {
        return E_NOTIMPL;
    }
    D3D12_RESOURCE_DESC plain = *pDesc;
    plain.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    backend::TextureDesc texture{};
    D3D12_RESOURCE_DESC resolved{};
    if (const HRESULT described = describe_texture(plain, &texture, &resolved); FAILED(described)) {
        return described;
    }
    if (ppvResource == nullptr) {
        return S_FALSE;
    }
    auto created = gpu_->create_sparse_texture(texture);
    if (created == nullptr) {
        log("the GPU did not make a sparse texture: " + describe(*pDesc));
        return E_INVALIDARG;
    }
    resolved.Layout = pDesc->Layout;
    return hand_out(new Resource(this, resolved, std::move(created)), riid, ppvResource);
}

namespace {

// Shared handles work inside one process: the handle is an event-like object that holds a
// reference to the object it was made for, and the names of handles are kept here.
struct SharedNames {
    std::mutex mutex;
    // A name lasts while a handle that has it is open.
    std::map<std::wstring, std::weak_ptr<void>> by_name;
};
SharedNames& shared_names() {
    static SharedNames names;
    return names;
}

std::shared_ptr<void> hold(ID3D12DeviceChild* object) {
    object->AddRef();
    return std::shared_ptr<void>(static_cast<void*>(object),
                                 [](void* p) { static_cast<ID3D12DeviceChild*>(p)->Release(); });
}

} // namespace

HRESULT Device::CreateSharedHandle(ID3D12DeviceChild* pObject, const SECURITY_ATTRIBUTES*, DWORD,
                                   LPCWSTR Name, HANDLE* pHandle) {
    if (pObject == nullptr || pHandle == nullptr) {
        return E_INVALIDARG;
    }
    // Only this device's own objects can be shared through it.
    ID3D12Device* owner = nullptr;
    if (FAILED(pObject->GetDevice(IID_PPV_ARGS(&owner)))) {
        return E_INVALIDARG;
    }
    owner->Release();
    if (owner != static_cast<ID3D12Device*>(this)) {
        return E_INVALIDARG;
    }
    const std::shared_ptr<void> held = hold(pObject);
    if (Name != nullptr) {
        SharedNames& names = shared_names();
        const std::lock_guard<std::mutex> lock(names.mutex);
        auto found = names.by_name.find(Name);
        if (found != names.by_name.end() && !found->second.expired()) {
            return static_cast<HRESULT>(0x800700B7);
        }
        names.by_name[Name] = held;
    }
    auto* handle = new Event(true, false);
    handle->set_payload(held);
    *pHandle = handle;
    return S_OK;
}

HRESULT Device::OpenSharedHandle(HANDLE NTHandle, REFIID riid, void** ppvObj) {
    if (ppvObj == nullptr) {
        return E_INVALIDARG;
    }
    *ppvObj = nullptr;
    const auto* handle = static_cast<const Event*>(NTHandle);
    if (handle == nullptr || handle->payload() == nullptr) {
        return E_INVALIDARG;
    }
    return static_cast<IUnknown*>(handle->payload())->QueryInterface(riid, ppvObj);
}

HRESULT Device::OpenSharedHandleByName(LPCWSTR Name, DWORD, HANDLE* pNTHandle) {
    if (Name == nullptr || pNTHandle == nullptr) {
        return E_INVALIDARG;
    }
    *pNTHandle = nullptr;
    std::shared_ptr<void> found;
    {
        SharedNames& names = shared_names();
        const std::lock_guard<std::mutex> lock(names.mutex);
        const auto it = names.by_name.find(Name);
        if (it != names.by_name.end()) {
            found = it->second.lock();
        }
        if (found == nullptr) {
            return static_cast<HRESULT>(0x80070002);
        }
    }
    auto* handle = new Event(true, false);
    handle->set_payload(found);
    *pNTHandle = handle;
    return S_OK;
}

namespace {

// Every object has to be one of this library's pageable objects before any of them is changed, so
// a list with a bad entry changes nothing.
bool residency_targets(UINT count, ID3D12Pageable* const* objects, std::vector<Residency*>* out) {
    if (count != 0 && objects == nullptr) {
        return false;
    }
    for (UINT i = 0; i < count; ++i) {
        auto* residency = dynamic_cast<Residency*>(objects[i]);
        if (residency == nullptr) {
            return false;
        }
        out->push_back(residency);
    }
    return true;
}

} // namespace

HRESULT Device::MakeResident(UINT NumObjects, ID3D12Pageable* const* ppObjects) {
    std::vector<Residency*> targets;
    if (!residency_targets(NumObjects, ppObjects, &targets)) {
        return E_INVALIDARG;
    }
    for (Residency* target : targets) {
        target->make_resident();
    }
    return S_OK;
}

HRESULT Device::Evict(UINT NumObjects, ID3D12Pageable* const* ppObjects) {
    std::vector<Residency*> targets;
    if (!residency_targets(NumObjects, ppObjects, &targets)) {
        return E_INVALIDARG;
    }
    for (Residency* target : targets) {
        target->evict();
    }
    return S_OK;
}

HRESULT Device::CreateFence(UINT64 InitialValue, D3D12_FENCE_FLAGS Flags, REFIID riid,
                            void** ppFence) {
    // Shared, shared across adapters and non-monitored are the only flag bits.
    if (raw(Flags) > 7) {
        return E_INVALIDARG;
    }
    if (ppFence == nullptr) {
        return S_FALSE;
    }
    return hand_out(new Fence(this, gpu_->create_fence(InitialValue), Flags), riid, ppFence);
}

void Device::register_heap(DescriptorHeap* heap, const void* first, size_t count) {
    const auto start = reinterpret_cast<uintptr_t>(first);
    const std::lock_guard<std::mutex> lock(heap_mutex_);
    shader_heaps_[start] = {heap, start + count * sizeof(Descriptor)};
}

void Device::unregister_heap(const void* first) {
    const std::lock_guard<std::mutex> lock(heap_mutex_);
    shader_heaps_.erase(reinterpret_cast<uintptr_t>(first));
}

DescriptorWrite::DescriptorWrite(DescriptorHeap* heap) : heap_(heap) {
    if (heap_ != nullptr) {
        lock_ = std::unique_lock<std::mutex>(heap_->slots_mutex());
    }
}

DescriptorWrite::~DescriptorWrite() {
    if (heap_ != nullptr) {
        heap_->touch(); // still under the lock
    }
}

DescriptorWrite Device::write_descriptors(const Descriptor* first, size_t count) {
    DescriptorHeap* heap = nullptr;
    if (count != 0) {
        const auto at = reinterpret_cast<uintptr_t>(first);
        const std::lock_guard<std::mutex> lock(heap_mutex_);
        auto found = shader_heaps_.upper_bound(at);
        if (found != shader_heaps_.begin()) {
            --found;
            if (at < found->second.second) {
                heap = found->second.first;
            }
        }
    }
    return DescriptorWrite(heap);
}

HRESULT Device::CreatePipelineLibrary(const void* pLibraryBlob, SIZE_T BlobLength, REFIID riid,
                                      void** ppPipelineLibrary) {
    if (ppPipelineLibrary == nullptr || (pLibraryBlob == nullptr && BlobLength != 0)) {
        return E_INVALIDARG;
    }
    auto* library = new PipelineLibrary(this);
    if (BlobLength != 0 && !library->read(pLibraryBlob, BlobLength)) {
        library->Release();
        return static_cast<HRESULT>(0x887E0002); // D3D12_ERROR_DRIVER_VERSION_MISMATCH
    }
    return hand_out(library, riid, ppPipelineLibrary);
}

HRESULT Device::SetEventOnMultipleFenceCompletion(ID3D12Fence* const* ppFences,
                                                  const UINT64* pFenceValues, UINT NumFences,
                                                  D3D12_MULTIPLE_FENCE_WAIT_FLAGS Flags,
                                                  HANDLE hEvent) {
    const uint32_t flags = raw(Flags);
    if (ppFences == nullptr || pFenceValues == nullptr || NumFences == 0 || NumFences > 64 ||
        flags > D3D12_MULTIPLE_FENCE_WAIT_FLAG_ANY) {
        return E_INVALIDARG;
    }
    std::vector<Fence*> fences;
    for (UINT i = 0; i < NumFences; ++i) {
        auto* fence = dynamic_cast<Fence*>(ppFences[i]);
        if (fence == nullptr) {
            return E_INVALIDARG;
        }
        fences.push_back(fence);
    }
    if (hEvent == nullptr) {
        // Wait here until the fences have reached their values.
        if (flags == D3D12_MULTIPLE_FENCE_WAIT_FLAG_ALL) {
            for (UINT i = 0; i < NumFences; ++i) {
                fences[i]->backend().wait(pFenceValues[i], UINT32_MAX);
            }
            return S_OK;
        }
        me::Event first(true, false);
        for (UINT i = 0; i < NumFences; ++i) {
            fences[i]->backend().notify(pFenceValues[i], first.setter());
        }
        first.wait(UINT32_MAX);
        return S_OK;
    }
    const std::function<void()> set = static_cast<me::Event*>(hEvent)->setter();
    // The event is set when the last one is done, or when the first one is.
    auto remaining = std::make_shared<std::atomic<UINT>>(
        flags == D3D12_MULTIPLE_FENCE_WAIT_FLAG_ALL ? NumFences : 1);
    for (UINT i = 0; i < NumFences; ++i) {
        fences[i]->backend().notify(pFenceValues[i], [set, remaining] {
            if (remaining->fetch_sub(1) == 1) {
                set();
            }
        });
    }
    return S_OK;
}

HRESULT Device::SetResidencyPriority(UINT NumObjects, ID3D12Pageable* const* ppObjects,
                                     const D3D12_RESIDENCY_PRIORITY* pPriorities) {
    if (NumObjects != 0 && (ppObjects == nullptr || pPriorities == nullptr)) {
        return E_INVALIDARG;
    }
    return S_OK; // the GPU decides what stays resident; the priorities change nothing
}

HRESULT Device::CreatePipelineState(const D3D12_PIPELINE_STATE_STREAM_DESC* pDesc, REFIID riid,
                                    void** ppPipelineState) {
    if (pDesc == nullptr) {
        return E_INVALIDARG;
    }
    ParsedStream parsed;
    const HRESULT hr = parse_pipeline_stream(*pDesc, &parsed);
    if (FAILED(hr)) {
        return hr;
    }
    if (parsed.compute) {
        return CreateComputePipelineState(&parsed.compute_desc, riid, ppPipelineState);
    }
    return create_graphics_pipeline(
        &parsed.graphics, parsed.has_float_depth_bias ? &parsed.float_depth_bias : nullptr, riid,
        ppPipelineState, parsed.mesh.BytecodeLength != 0 ? &parsed.mesh : nullptr,
        parsed.amplification.BytecodeLength != 0 ? &parsed.amplification : nullptr,
        parsed.views.count > 1 || parsed.views.separate_stencil_masks ? &parsed.views : nullptr);
}

HRESULT Device::OpenExistingHeapFromAddress(const void*, REFIID, void**) {
    log("heaps over existing memory are not supported");
    return static_cast<HRESULT>(0x887A0004);
}

HRESULT Device::OpenExistingHeapFromFileMapping(HANDLE, REFIID, void**) {
    log("heaps over file mappings are not supported");
    return static_cast<HRESULT>(0x887A0004);
}

HRESULT Device::EnqueueMakeResident(D3D12_RESIDENCY_FLAGS Flags, UINT NumObjects,
                                    ID3D12Pageable* const* ppObjects, ID3D12Fence* pFenceToSignal,
                                    UINT64 FenceValueToSignal) {
    if (raw(Flags) > D3D12_RESIDENCY_FLAG_DENY_OVERBUDGET || pFenceToSignal == nullptr ||
        (NumObjects != 0 && ppObjects == nullptr)) {
        return E_INVALIDARG;
    }
    const HRESULT hr = MakeResident(NumObjects, ppObjects);
    if (FAILED(hr)) {
        return hr;
    }
    return pFenceToSignal->Signal(FenceValueToSignal);
}

HRESULT Device::CreateCommandList1(UINT nodeMask, D3D12_COMMAND_LIST_TYPE type,
                                   D3D12_COMMAND_LIST_FLAGS flags, REFIID riid,
                                   void** ppCommandList) {
    const uint32_t kind = raw(type);
    if ((nodeMask != 0 && nodeMask != 1) || raw(flags) != D3D12_COMMAND_LIST_FLAG_NONE ||
        kind > D3D12_COMMAND_LIST_TYPE_COPY) {
        return E_INVALIDARG;
    }
    if (ppCommandList == nullptr) {
        return S_FALSE;
    }
    auto* list = new GraphicsCommandList(this, type);
    list->Close(); // made closed: the program resets it with an allocator before use
    return hand_out(list, riid, ppCommandList);
}

HRESULT Device::CreateProtectedResourceSession(const D3D12_PROTECTED_RESOURCE_SESSION_DESC*, REFIID,
                                               void**) {
    log("protected resource sessions are not supported");
    return static_cast<HRESULT>(0x887A0004);
}

HRESULT Device::CreateCommittedResource1(const D3D12_HEAP_PROPERTIES* pHeapProperties,
                                         D3D12_HEAP_FLAGS HeapFlags,
                                         const D3D12_RESOURCE_DESC* pDesc,
                                         D3D12_RESOURCE_STATES InitialResourceState,
                                         const D3D12_CLEAR_VALUE* pOptimizedClearValue,
                                         ID3D12ProtectedResourceSession* pProtectedSession,
                                         REFIID riidResource, void** ppvResource) {
    if (pProtectedSession != nullptr) {
        return E_INVALIDARG; // none can exist
    }
    return CreateCommittedResource(pHeapProperties, HeapFlags, pDesc, InitialResourceState,
                                   pOptimizedClearValue, riidResource, ppvResource);
}

HRESULT Device::CreateHeap1(const D3D12_HEAP_DESC* pDesc,
                            ID3D12ProtectedResourceSession* pProtectedSession, REFIID riid,
                            void** ppvHeap) {
    if (pProtectedSession != nullptr) {
        return E_INVALIDARG;
    }
    return CreateHeap(pDesc, riid, ppvHeap);
}

HRESULT Device::CreateReservedResource1(const D3D12_RESOURCE_DESC* pDesc,
                                        D3D12_RESOURCE_STATES InitialState,
                                        const D3D12_CLEAR_VALUE* pOptimizedClearValue,
                                        ID3D12ProtectedResourceSession* pProtectedSession,
                                        REFIID riid, void** ppvResource) {
    if (pProtectedSession != nullptr) {
        return E_INVALIDARG;
    }
    return CreateReservedResource(pDesc, InitialState, pOptimizedClearValue, riid, ppvResource);
}

namespace {

// The plain description of one that has the sampler feedback fields too. Returns false when it asks
// for sampler feedback, which is not supported.
bool plain_desc(const D3D12_RESOURCE_DESC1& in, D3D12_RESOURCE_DESC* out) {
    *out = {in.Dimension, in.Alignment, in.Width,      in.Height, in.DepthOrArraySize,
            in.MipLevels, in.Format,    in.SampleDesc, in.Layout, in.Flags};
    return in.SamplerFeedbackMipRegion.Width == 0 && in.SamplerFeedbackMipRegion.Height == 0 &&
           in.SamplerFeedbackMipRegion.Depth == 0;
}

// What a resource starts in when it is made with a layout: the state that heap type needs.
D3D12_RESOURCE_STATES state_for_layout(const D3D12_HEAP_PROPERTIES* heap) {
    if (heap != nullptr && raw(heap->Type) == D3D12_HEAP_TYPE_UPLOAD) {
        return D3D12_RESOURCE_STATE_GENERIC_READ;
    }
    if (heap != nullptr && raw(heap->Type) == D3D12_HEAP_TYPE_READBACK) {
        return D3D12_RESOURCE_STATE_COPY_DEST;
    }
    return D3D12_RESOURCE_STATE_COMMON;
}

} // namespace

D3D12_RESOURCE_ALLOCATION_INFO
Device::GetResourceAllocationInfo2(UINT visibleMask, UINT numResourceDescs,
                                   const D3D12_RESOURCE_DESC1* pResourceDescs,
                                   D3D12_RESOURCE_ALLOCATION_INFO1* pResourceAllocationInfo1) {
    std::vector<D3D12_RESOURCE_DESC> plain;
    for (UINT i = 0; pResourceDescs != nullptr && i < numResourceDescs; ++i) {
        D3D12_RESOURCE_DESC one{};
        if (!plain_desc(pResourceDescs[i], &one)) {
            return {UINT64_MAX, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT};
        }
        plain.push_back(one);
    }
    return GetResourceAllocationInfo1(visibleMask, static_cast<UINT>(plain.size()), plain.data(),
                                      pResourceAllocationInfo1);
}

HRESULT Device::CreateCommittedResource2(const D3D12_HEAP_PROPERTIES* pHeapProperties,
                                         D3D12_HEAP_FLAGS HeapFlags,
                                         const D3D12_RESOURCE_DESC1* pDesc,
                                         D3D12_RESOURCE_STATES InitialResourceState,
                                         const D3D12_CLEAR_VALUE* pOptimizedClearValue,
                                         ID3D12ProtectedResourceSession* pProtectedSession,
                                         REFIID riidResource, void** ppvResource) {
    D3D12_RESOURCE_DESC plain{};
    if (pDesc == nullptr || pProtectedSession != nullptr || !plain_desc(*pDesc, &plain)) {
        return E_INVALIDARG;
    }
    return CreateCommittedResource(pHeapProperties, HeapFlags, &plain, InitialResourceState,
                                   pOptimizedClearValue, riidResource, ppvResource);
}

HRESULT Device::CreatePlacedResource1(ID3D12Heap* pHeap, UINT64 HeapOffset,
                                      const D3D12_RESOURCE_DESC1* pDesc,
                                      D3D12_RESOURCE_STATES InitialState,
                                      const D3D12_CLEAR_VALUE* pOptimizedClearValue, REFIID riid,
                                      void** ppvResource) {
    D3D12_RESOURCE_DESC plain{};
    if (pDesc == nullptr || !plain_desc(*pDesc, &plain)) {
        return E_INVALIDARG;
    }
    return CreatePlacedResource(pHeap, HeapOffset, &plain, InitialState, pOptimizedClearValue, riid,
                                ppvResource);
}

void Device::GetCopyableFootprints1(const D3D12_RESOURCE_DESC1* pResourceDesc,
                                    UINT FirstSubresource, UINT NumSubresources, UINT64 BaseOffset,
                                    D3D12_PLACED_SUBRESOURCE_FOOTPRINT* pLayouts, UINT* pNumRows,
                                    UINT64* pRowSizeInBytes, UINT64* pTotalBytes) {
    D3D12_RESOURCE_DESC plain{};
    const bool ok = pResourceDesc != nullptr && plain_desc(*pResourceDesc, &plain);
    GetCopyableFootprints(ok ? &plain : nullptr, FirstSubresource, NumSubresources, BaseOffset,
                          pLayouts, pNumRows, pRowSizeInBytes, pTotalBytes);
}

HRESULT Device::CreateCommittedResource3(const D3D12_HEAP_PROPERTIES* pHeapProperties,
                                         D3D12_HEAP_FLAGS HeapFlags,
                                         const D3D12_RESOURCE_DESC1* pDesc, D3D12_BARRIER_LAYOUT,
                                         const D3D12_CLEAR_VALUE* clear,
                                         ID3D12ProtectedResourceSession* pProtectedSession, UINT32,
                                         const DXGI_FORMAT*, REFIID riidResource,
                                         void** ppvResource) {
    D3D12_RESOURCE_DESC plain{};
    if (pDesc == nullptr || pProtectedSession != nullptr || !plain_desc(*pDesc, &plain)) {
        return E_INVALIDARG;
    }
    return CreateCommittedResource(pHeapProperties, HeapFlags, &plain,
                                   state_for_layout(pHeapProperties), clear, riidResource,
                                   ppvResource);
}

HRESULT Device::CreatePlacedResource2(ID3D12Heap* pHeap, UINT64 HeapOffset,
                                      const D3D12_RESOURCE_DESC1* pDesc, D3D12_BARRIER_LAYOUT,
                                      const D3D12_CLEAR_VALUE* clear, UINT32, const DXGI_FORMAT*,
                                      REFIID riid, void** ppvResource) {
    D3D12_RESOURCE_DESC plain{};
    if (pDesc == nullptr || !plain_desc(*pDesc, &plain)) {
        return E_INVALIDARG;
    }
    return CreatePlacedResource(pHeap, HeapOffset, &plain, D3D12_RESOURCE_STATE_COMMON, clear, riid,
                                ppvResource);
}

HRESULT Device::CreateReservedResource2(const D3D12_RESOURCE_DESC* pDesc, D3D12_BARRIER_LAYOUT,
                                        const D3D12_CLEAR_VALUE* clear,
                                        ID3D12ProtectedResourceSession* pProtectedSession, UINT32,
                                        const DXGI_FORMAT*, REFIID riid, void** ppvResource) {
    if (pProtectedSession != nullptr) {
        return E_INVALIDARG;
    }
    return CreateReservedResource(pDesc, D3D12_RESOURCE_STATE_COMMON, clear, riid, ppvResource);
}

D3D12_RESOURCE_ALLOCATION_INFO
Device::GetResourceAllocationInfo1(UINT visibleMask, UINT numResourceDescs,
                                   const D3D12_RESOURCE_DESC* pResourceDescs,
                                   D3D12_RESOURCE_ALLOCATION_INFO1* pResourceAllocationInfo1) {
    // The same packing as the plain call, with where each resource starts reported on the side.
    D3D12_RESOURCE_ALLOCATION_INFO total{0, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT};
    for (UINT i = 0; pResourceDescs != nullptr && i < numResourceDescs; ++i) {
        const D3D12_RESOURCE_ALLOCATION_INFO one =
            GetResourceAllocationInfo(visibleMask, 1, &pResourceDescs[i]);
        if (one.SizeInBytes == UINT64_MAX) {
            return {UINT64_MAX, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT};
        }
        if (total.SizeInBytes > UINT64_MAX - one.Alignment) {
            return {UINT64_MAX, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT};
        }
        const UINT64 start =
            (total.SizeInBytes + one.Alignment - 1) / one.Alignment * one.Alignment;
        if (pResourceAllocationInfo1 != nullptr) {
            pResourceAllocationInfo1[i] = {start, one.Alignment, one.SizeInBytes};
        }
        if (start > UINT64_MAX - one.SizeInBytes) {
            return {UINT64_MAX, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT};
        }
        total.SizeInBytes = start + one.SizeInBytes;
        total.Alignment = std::max<UINT64>(total.Alignment, one.Alignment);
    }
    return total;
}

HRESULT Device::GetDeviceRemovedReason() {
    return static_cast<HRESULT>(gpu_->removed_reason());
}

void Device::GetCopyableFootprints(const D3D12_RESOURCE_DESC* pResourceDesc, UINT FirstSubresource,
                                   UINT NumSubresources, UINT64 BaseOffset,
                                   D3D12_PLACED_SUBRESOURCE_FOOTPRINT* pLayouts, UINT* pNumRows,
                                   UINT64* pRowSizeInBytes, UINT64* pTotalBytes) {
    // On failure every output is zeroed and the total is the maximum value, as in D3D12.
    for (UINT i = 0; i < NumSubresources; ++i) {
        if (pLayouts != nullptr) {
            pLayouts[i] = {};
        }
        if (pNumRows != nullptr) {
            pNumRows[i] = 0;
        }
        if (pRowSizeInBytes != nullptr) {
            pRowSizeInBytes[i] = 0;
        }
    }
    if (pTotalBytes != nullptr) {
        *pTotalBytes = UINT64_MAX;
    }
    if (pResourceDesc == nullptr) {
        return;
    }

    const uint32_t dimension = raw(pResourceDesc->Dimension);
    const uint32_t format = raw(pResourceDesc->Format);
    uint64_t end = BaseOffset;
    if (dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
        if (FirstSubresource != 0 || NumSubresources != 1 || pResourceDesc->Width == 0) {
            return;
        }
        if (pLayouts != nullptr) {
            pLayouts[0].Offset = BaseOffset;
            pLayouts[0].Footprint = {DXGI_FORMAT_UNKNOWN, static_cast<UINT>(pResourceDesc->Width),
                                     1, 1, static_cast<UINT>(pResourceDesc->Width)};
        }
        if (pNumRows != nullptr) {
            pNumRows[0] = 1;
        }
        if (pRowSizeInBytes != nullptr) {
            pRowSizeInBytes[0] = pResourceDesc->Width;
        }
        end = BaseOffset + pResourceDesc->Width;
    } else if (dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
               dimension == D3D12_RESOURCE_DIMENSION_TEXTURE1D ||
               dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D) {
        const bool volume = dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D;
        FormatInfo info;
        if (pResourceDesc->Width == 0 || pResourceDesc->Width > UINT32_MAX ||
            pResourceDesc->Height == 0 || pResourceDesc->DepthOrArraySize == 0 ||
            !format_info(format, &info)) {
            return;
        }
        const uint32_t mips = pResourceDesc->MipLevels != 0
                                  ? pResourceDesc->MipLevels
                                  : mip_chain_length(static_cast<uint32_t>(pResourceDesc->Width),
                                                     pResourceDesc->Height,
                                                     volume ? pResourceDesc->DepthOrArraySize : 1);
        if (mips > mip_chain_length(static_cast<uint32_t>(pResourceDesc->Width),
                                    pResourceDesc->Height,
                                    volume ? pResourceDesc->DepthOrArraySize : 1)) {
            return;
        }
        const uint64_t total = uint64_t{mips} * (volume ? 1 : pResourceDesc->DepthOrArraySize);
        if (FirstSubresource >= total || NumSubresources > total - FirstSubresource) {
            return;
        }
        for (UINT i = 0; i < NumSubresources; ++i) {
            const uint32_t mip = (FirstSubresource + i) % mips;
            const uint32_t width =
                static_cast<uint32_t>(std::max<uint64_t>(1, pResourceDesc->Width >> mip));
            const uint32_t height = std::max<uint32_t>(1, pResourceDesc->Height >> mip);
            const uint32_t depth =
                volume ? std::max<uint32_t>(1, pResourceDesc->DepthOrArraySize >> mip) : 1;
            const uint64_t blocks_wide = (width + info.block_width - 1) / info.block_width;
            const uint64_t rows = (height + info.block_height - 1) / info.block_height;
            const uint64_t row_size = blocks_wide * info.bytes_per_block;
            const uint64_t pitch = (row_size + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) &
                                   ~uint64_t{D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1};
            const uint64_t offset = i == 0
                                        ? BaseOffset
                                        : (end + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) &
                                              ~uint64_t{D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1};
            if (pLayouts != nullptr) {
                pLayouts[i].Offset = offset;
                pLayouts[i].Footprint = {pResourceDesc->Format, width, height, depth,
                                         static_cast<UINT>(pitch)};
            }
            if (pNumRows != nullptr) {
                pNumRows[i] = static_cast<UINT>(rows);
            }
            if (pRowSizeInBytes != nullptr) {
                pRowSizeInBytes[i] = row_size;
            }
            end = offset + pitch * rows * (depth - 1) + pitch * (rows - 1) + row_size;
        }
    } else {
        return;
    }
    if (pTotalBytes != nullptr) {
        *pTotalBytes = end - BaseOffset;
    }
}

// Timestamp, occlusion, stream output statistics and pipeline statistics heaps. The pipeline
// statistics results are all zeros (docs/deviations.md).
HRESULT Device::CreateQueryHeap(const D3D12_QUERY_HEAP_DESC* pDesc, REFIID riid, void** ppvHeap) {
    bool explained = false;
    if (pDesc == nullptr || pDesc->Count == 0) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    const uint32_t type = raw(pDesc->Type);
    if (type > D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1 ||
        (pDesc->NodeMask != 0 && pDesc->NodeMask != 1)) {
        return refused(E_INVALIDARG, __func__, explained);
    }
    if (type != D3D12_QUERY_HEAP_TYPE_TIMESTAMP &&
        type != D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP &&
        type != D3D12_QUERY_HEAP_TYPE_OCCLUSION && type != D3D12_QUERY_HEAP_TYPE_SO_STATISTICS &&
        type != D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS &&
        type != D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1) {
        return refused(E_NOTIMPL, __func__, explained);
    }
    // One 64-bit time or count per query, or for stream output statistics two of them.
    uint64_t per_query =
        type == D3D12_QUERY_HEAP_TYPE_SO_STATISTICS ? 2 * sizeof(uint64_t) : sizeof(uint64_t);
    if (type == D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS) {
        per_query = sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS);
    } else if (type == D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1) {
        per_query = sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS1);
    }
    auto slots = gpu_->create_buffer(uint64_t{pDesc->Count} * per_query);
    if (slots == nullptr) {
        return refused(E_OUTOFMEMORY, __func__, explained);
    }
    std::memset(slots->data(), 0, slots->size());
    return hand_out(new QueryHeap(this, *pDesc, std::move(slots)), riid, ppvHeap);
}

HRESULT Device::SetStablePowerState(BOOL) {
    return E_NOTIMPL;
}

HRESULT Device::CreateCommandSignature(const D3D12_COMMAND_SIGNATURE_DESC* pDesc,
                                       ID3D12RootSignature* pRootSignature, REFIID riid,
                                       void** ppvCommandSignature) {
    bool explained = false;
    HRESULT error = E_INVALIDARG;
    CommandSignature* signature = make_command_signature(this, pDesc, pRootSignature, &error);
    if (signature == nullptr) {
        return refused(error, __func__, explained);
    }
    return hand_out(signature, riid, ppvCommandSignature);
}

void Device::GetResourceTiling(ID3D12Resource* pTiledResource, UINT* pNumTilesForEntireResource,
                               D3D12_PACKED_MIP_INFO* pPackedMipDesc,
                               D3D12_TILE_SHAPE* pStandardTileShapeForNonPackedMips,
                               UINT* pNumSubresourceTilings, UINT FirstSubresourceTilingToGet,
                               D3D12_SUBRESOURCE_TILING* pSubresourceTilingsForNonPackedMips) {
    auto* resource = dynamic_cast<Resource*>(pTiledResource);
    const backend::SparseLayout* sparse = resource != nullptr && resource->texture() != nullptr
                                              ? resource->texture()->sparse()
                                              : nullptr;
    if (pNumTilesForEntireResource != nullptr) {
        *pNumTilesForEntireResource = 0;
    }
    if (pPackedMipDesc != nullptr) {
        *pPackedMipDesc = {};
    }
    if (pStandardTileShapeForNonPackedMips != nullptr) {
        *pStandardTileShapeForNonPackedMips = {};
    }
    if (sparse == nullptr) {
        if (pNumSubresourceTilings != nullptr) {
            *pNumSubresourceTilings = 0;
        }
        return;
    }
    const D3D12_RESOURCE_DESC desc = resource->GetDesc();
    const Tiling tiling =
        make_tiling(*sparse, static_cast<uint32_t>(desc.Width), desc.Height, desc.MipLevels);
    if (pNumTilesForEntireResource != nullptr) {
        *pNumTilesForEntireResource = tiling.total;
    }
    if (pPackedMipDesc != nullptr) {
        pPackedMipDesc->NumStandardMips = static_cast<UINT8>(tiling.standard_mips);
        pPackedMipDesc->NumPackedMips = static_cast<UINT8>(tiling.mips - tiling.standard_mips);
        pPackedMipDesc->NumTilesForPackedMips = tiling.packed_tiles;
        pPackedMipDesc->StartTileIndexInOverallResource = tiling.total - tiling.packed_tiles;
    }
    if (pStandardTileShapeForNonPackedMips != nullptr) {
        *pStandardTileShapeForNonPackedMips = {sparse->tile_width, sparse->tile_height,
                                               sparse->tile_depth};
    }
    if (pNumSubresourceTilings != nullptr) {
        const UINT wanted = *pNumSubresourceTilings;
        UINT written = 0;
        for (UINT sub = FirstSubresourceTilingToGet; sub < tiling.mips && written < wanted;
             ++sub, ++written) {
            if (pSubresourceTilingsForNonPackedMips == nullptr) {
                continue;
            }
            D3D12_SUBRESOURCE_TILING& out = pSubresourceTilingsForNonPackedMips[written];
            if (sub < tiling.standard_mips) {
                out = {tiling.across[sub], static_cast<UINT16>(tiling.down[sub]), 1,
                       tiling.start[sub]};
            } else {
                out = {0, 0, 0, 0xffffffffu};
            }
        }
        *pNumSubresourceTilings = written;
    }
}

LUID Device::GetAdapterLuid() {
    return {};
}

} // namespace me::d3d12

namespace me::d3d12 {

uint64_t Device::register_buffer(const std::shared_ptr<backend::GpuBuffer>& buffer) {
    constexpr uint64_t kPage = 0x10000;
    std::lock_guard lock(address_mutex_);
    const uint64_t base = next_address_;
    next_address_ += ((buffer->size() + kPage - 1) / kPage + 1) * kPage;
    buffers_[base] = buffer;
    return base;
}

void Device::unregister_buffer(uint64_t address) {
    std::lock_guard lock(address_mutex_);
    buffers_.erase(address);
}

std::vector<backend::AddressRange> Device::address_ranges() {
    std::lock_guard lock(address_mutex_);
    std::vector<backend::AddressRange> ranges;
    ranges.reserve(buffers_.size());
    for (const auto& [address, buffer] : buffers_) {
        ranges.push_back({address, buffer->size(), buffer});
    }
    return ranges;
}

bool Device::resolve_address(uint64_t address, std::shared_ptr<backend::GpuBuffer>* buffer,
                             uint64_t* offset) {
    std::lock_guard lock(address_mutex_);
    auto it = buffers_.upper_bound(address);
    if (it == buffers_.begin()) {
        return false;
    }
    --it;
    if (address - it->first >= it->second->size()) {
        return false;
    }
    *buffer = it->second;
    *offset = address - it->first;
    return true;
}

} // namespace me::d3d12

namespace me::d3d12 {

HRESULT Device::describe_texture(const D3D12_RESOURCE_DESC& desc, backend::TextureDesc* texture,
                                 D3D12_RESOURCE_DESC* resolved) {
    constexpr uint32_t kMaxTextureSize = 16384;
    const uint32_t flags = raw(desc.Flags);
    const bool depth_flag = (flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0;
    // A typeless texture is stored in a concrete format; its views choose how to read it.
    const uint32_t format = storage_format(raw(desc.Format), depth_flag);
    const uint32_t layout = raw(desc.Layout);
    const uint32_t dimension = raw(desc.Dimension);
    const bool one_d = dimension == D3D12_RESOURCE_DIMENSION_TEXTURE1D;
    const bool volume = dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D;
    if (!one_d && !volume && dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) {
        return E_INVALIDARG;
    }
    // A one-dimensional texture is one row; a volume is at most 2048 deep and is neither an array
    // nor a render, depth or multisampled one here.
    if ((one_d && desc.Height != 1) || (volume && desc.DepthOrArraySize > 2048)) {
        return E_INVALIDARG;
    }
    FormatInfo info;
    if (desc.Width == 0 || desc.Width > kMaxTextureSize || desc.Height == 0 ||
        desc.Height > kMaxTextureSize || desc.DepthOrArraySize == 0 || desc.SampleDesc.Count == 0 ||
        layout != D3D12_TEXTURE_LAYOUT_UNKNOWN || !format_info(format, &info)) {
        return E_INVALIDARG;
    }
    const uint32_t width = static_cast<uint32_t>(desc.Width);
    const uint32_t full_chain =
        mip_chain_length(width, desc.Height, volume ? desc.DepthOrArraySize : 1);
    if (desc.MipLevels > full_chain) {
        return E_INVALIDARG;
    }
    const bool depth_format = is_depth_format(format);
    if ((one_d || volume) &&
        (depth_format || desc.SampleDesc.Count != 1 ||
         (volume && (raw(desc.Flags) & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)))) {
        return E_INVALIDARG;
    }
    // A depth format needs the depth flag and the depth flag needs a depth format.
    if (depth_format != depth_flag) {
        return E_INVALIDARG;
    }
    // Multisampled textures are render and depth targets with a single mip level, and the GPU
    // has to support the sample count.
    constexpr uint32_t kRenderTarget = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    constexpr uint32_t kDepthStencil = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    const uint32_t samples = desc.SampleDesc.Count;
    // Quality is 0, or the standard pattern of D3D11 (0xFFFFFFFF); no GPU here has others.
    if (desc.SampleDesc.Quality != 0 && desc.SampleDesc.Quality != 0xFFFFFFFFu) {
        return E_INVALIDARG;
    }
    if (samples != 1 && samples != 2 && samples != 4 && samples != 8) {
        return E_INVALIDARG;
    }
    if (samples > 1 && (desc.MipLevels != 1 || (flags & (kRenderTarget | kDepthStencil)) == 0 ||
                        !gpu_->supports_sample_count(format, samples))) {
        return E_INVALIDARG;
    }
    // Unordered access textures are single-sample color textures; a depth format cannot have one.
    constexpr uint32_t kUnorderedAccess = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const bool shader_write = (flags & kUnorderedAccess) != 0;
    if (shader_write && (depth_format || samples > 1)) {
        return E_INVALIDARG;
    }
    // Arrays have at most 2048 layers; a multisampled one is a multisampled array.
    constexpr uint32_t kMaxArrayLayers = 2048;
    if (desc.DepthOrArraySize > kMaxArrayLayers) {
        return E_INVALIDARG;
    }
    // Denying shader access only lets a driver choose a better layout; it changes nothing here.
    if ((flags & ~(kRenderTarget | kDepthStencil | kUnorderedAccess |
                   D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) != 0) {
        return E_NOTIMPL;
    }
    *resolved = desc;
    resolved->MipLevels = desc.MipLevels == 0 ? static_cast<UINT16>(full_chain) : desc.MipLevels;
    *texture = {width,
                desc.Height,
                volume ? 1u : uint32_t{desc.DepthOrArraySize},
                resolved->MipLevels,
                format,
                (flags & (kRenderTarget | kDepthStencil)) != 0,
                samples,
                shader_write,
                !depth_format && format != raw(desc.Format),
                one_d    ? 1u
                : volume ? 2u
                         : 0u,
                volume ? uint32_t{desc.DepthOrArraySize} : 1u};
    return S_OK;
}

// Resources are placed on 64 KiB boundaries, multisampled textures on 4 MiB ones, as D3D12's
// default alignments are; Metal's own requirements are smaller.
bool Device::placement_of(const D3D12_RESOURCE_DESC& desc, uint64_t* size, uint64_t* alignment) {
    constexpr uint64_t kLargestBuffer = uint64_t{1} << 40;
    *alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    uint64_t bytes = 0;
    if (raw(desc.Dimension) == D3D12_RESOURCE_DIMENSION_BUFFER) {
        if (desc.Width == 0 || desc.Width > kLargestBuffer) {
            return false;
        }
        bytes = desc.Width;
    } else {
        backend::TextureDesc texture{};
        D3D12_RESOURCE_DESC resolved{};
        if (describe_texture(desc, &texture, &resolved) != S_OK) {
            return false;
        }
        bytes = gpu_->texture_size(texture);
        if (texture.sample_count > 1) {
            *alignment = D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT;
        }
    }
    *size = (bytes + *alignment - 1) / *alignment * *alignment;
    return bytes != 0;
}

namespace {

// A tracker of objects owned by another object. Nothing here frees an owned object early, so
// destroying one only checks the argument.
class LifetimeTracker final : public Child<ID3D12LifetimeTracker> {
public:
    explicit LifetimeTracker(Device* device) : Child(device, IID_ID3D12LifetimeTracker) {}

    HRESULT STDMETHODCALLTYPE DestroyOwnedObject(ID3D12DeviceChild* pObject) override {
        return pObject == nullptr ? E_INVALIDARG : S_OK;
    }
};

// A shader cache that keeps its entries in memory for the life of the session.
class ShaderCacheSession final : public Child<ID3D12ShaderCacheSession> {
public:
    ShaderCacheSession(Device* device, const D3D12_SHADER_CACHE_SESSION_DESC& desc)
        : Child(device, IID_ID3D12ShaderCacheSession), desc_(desc) {}

    HRESULT STDMETHODCALLTYPE FindValue(const void* pKey, UINT KeySize, void* pValue,
                                        UINT* pValueSize) override {
        if (pKey == nullptr || KeySize == 0 || pValueSize == nullptr) {
            return E_INVALIDARG;
        }
        const std::string key(static_cast<const char*>(pKey), KeySize);
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = entries_.find(key);
        if (found == entries_.end()) {
            return static_cast<HRESULT>(0x887A0002); // DXGI_ERROR_NOT_FOUND
        }
        const UINT size = static_cast<UINT>(found->second.size());
        if (pValue == nullptr || *pValueSize < size) {
            *pValueSize = size;
            return static_cast<HRESULT>(0x887A0003); // DXGI_ERROR_MORE_DATA
        }
        std::memcpy(pValue, found->second.data(), found->second.size());
        *pValueSize = size;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE StoreValue(const void* pKey, UINT KeySize, const void* pValue,
                                         UINT ValueSize) override {
        if (pKey == nullptr || KeySize == 0 || pValue == nullptr || ValueSize == 0) {
            return E_INVALIDARG;
        }
        const std::string key(static_cast<const char*>(pKey), KeySize);
        std::lock_guard<std::mutex> lock(mutex_);
        if (entries_.count(key) != 0) {
            return static_cast<HRESULT>(0x887A0036); // DXGI_ERROR_ALREADY_EXISTS
        }
        entries_.emplace(key, std::string(static_cast<const char*>(pValue), ValueSize));
        return S_OK;
    }

    void STDMETHODCALLTYPE SetDeleteOnDestroy() override {}

    D3D12_SHADER_CACHE_SESSION_DESC STDMETHODCALLTYPE GetDesc() override {
        return desc_;
    }

private:
    D3D12_SHADER_CACHE_SESSION_DESC desc_;
    std::mutex mutex_;
    std::map<std::string, std::string> entries_;
};

} // namespace

HRESULT Device::CreateLifetimeTracker(ID3D12LifetimeOwner* pOwner, REFIID riid, void** ppvTracker) {
    if (pOwner == nullptr) {
        return E_INVALIDARG;
    }
    if (ppvTracker == nullptr) {
        return S_FALSE;
    }
    return hand_out(new LifetimeTracker(this), riid, ppvTracker);
}

// There is no background work to give way to, so the mode is accepted and nothing measured.
HRESULT Device::SetBackgroundProcessingMode(D3D12_BACKGROUND_PROCESSING_MODE Mode,
                                            D3D12_MEASUREMENTS_ACTION Action, HANDLE,
                                            BOOL* pbFurtherMeasurementsDesired) {
    if (raw(Mode) > D3D12_BACKGROUND_PROCESSING_MODE_DISABLE_PROFILING_BY_SYSTEM ||
        raw(Action) > D3D12_MEASUREMENTS_ACTION_DISCARD_PREVIOUS) {
        return E_INVALIDARG;
    }
    if (pbFurtherMeasurementsDesired != nullptr) {
        *pbFurtherMeasurementsDesired = FALSE;
    }
    return S_OK;
}

HRESULT Device::CreateShaderCacheSession(const D3D12_SHADER_CACHE_SESSION_DESC* pDesc, REFIID riid,
                                         void** ppvSession) {
    if (pDesc == nullptr || raw(pDesc->Mode) > D3D12_SHADER_CACHE_MODE_DISK) {
        return E_INVALIDARG;
    }
    if (ppvSession == nullptr) {
        return S_FALSE;
    }
    return hand_out(new ShaderCacheSession(this, *pDesc), riid, ppvSession);
}

// The device keeps no cache of its own to clear, disable or enable.
HRESULT Device::ShaderCacheControl(D3D12_SHADER_CACHE_KIND_FLAGS,
                                   D3D12_SHADER_CACHE_CONTROL_FLAGS) {
    return S_OK;
}

// The creator is not used and the priority is not acted on, so this is CreateCommandQueue.
HRESULT Device::CreateCommandQueue1(const D3D12_COMMAND_QUEUE_DESC* pDesc, REFIID, REFIID riid,
                                    void** ppCommandQueue) {
    return CreateCommandQueue(pDesc, riid, ppCommandQueue);
}

// Memory is shared with the CPU, so a buffer's bytes are read and written in place. Textures have
// no CPU view of their contents here, so they are not supported. A buffer is one row, and the box
// gives the byte range.
namespace {

bool buffer_range(const Resource& resource, UINT subresource, const D3D12_BOX* box,
                  uint64_t* offset, uint64_t* length) {
    if (resource.buffer() == nullptr || subresource != 0) {
        return false;
    }
    const uint64_t size = resource.buffer()->size();
    if (box == nullptr) {
        *offset = 0;
        *length = size;
        return true;
    }
    if (box->left > box->right || box->right > size || box->top != 0 || box->bottom != 1 ||
        box->front != 0 || box->back != 1) {
        return false;
    }
    *offset = box->left;
    *length = uint64_t{box->right} - box->left;
    return true;
}

} // namespace

HRESULT Resource::WriteToSubresource(UINT DstSubresource, const D3D12_BOX* pDstBox,
                                     const void* pSrcData, UINT, UINT) {
    if (buffer_ == nullptr) {
        return E_NOTIMPL;
    }
    uint64_t offset = 0;
    uint64_t length = 0;
    if (pSrcData == nullptr || !buffer_range(*this, DstSubresource, pDstBox, &offset, &length)) {
        return E_INVALIDARG;
    }
    std::memcpy(static_cast<char*>(buffer_->data()) + offset, pSrcData, length);
    return S_OK;
}

HRESULT Resource::ReadFromSubresource(void* pDstData, UINT, UINT, UINT SrcSubresource,
                                      const D3D12_BOX* pSrcBox) {
    if (buffer_ == nullptr) {
        return E_NOTIMPL;
    }
    uint64_t offset = 0;
    uint64_t length = 0;
    if (pDstData == nullptr || !buffer_range(*this, SrcSubresource, pSrcBox, &offset, &length)) {
        return E_INVALIDARG;
    }
    std::memcpy(pDstData, static_cast<const char*>(buffer_->data()) + offset, length);
    return S_OK;
}

// Only committed and placed resources say where they live.
HRESULT Resource::GetHeapProperties(D3D12_HEAP_PROPERTIES* pHeapProperties,
                                    D3D12_HEAP_FLAGS* pHeapFlags) {
    if (!has_heap_) {
        return E_INVALIDARG;
    }
    if (pHeapProperties != nullptr) {
        *pHeapProperties = heap_properties_;
    }
    if (pHeapFlags != nullptr) {
        *pHeapFlags = heap_flags_;
    }
    return S_OK;
}

} // namespace me::d3d12
