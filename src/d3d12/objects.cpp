#include "d3d12/objects.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/binding.h"
#include "core/format.h"
#include "core/log.h"
#include "core/raw.h"
#include "d3d12/tiling.h"

namespace me::d3d12 {

namespace {

// The format a texture's data is stored in, which differs from its description when typeless.
uint32_t stored_format(const D3D12_RESOURCE_DESC& desc) {
    return storage_format(raw(desc.Format),
                          (raw(desc.Flags) & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0);
}

// A volume has one layer, and the depth at a mip level halves like its width.
bool is_volume(const D3D12_RESOURCE_DESC& desc) {
    return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D;
}
uint32_t layers_of(const D3D12_RESOURCE_DESC& desc) {
    return is_volume(desc) ? 1u : desc.DepthOrArraySize;
}
uint32_t depth_at(const D3D12_RESOURCE_DESC& desc, uint32_t mip) {
    return is_volume(desc) ? std::max<uint32_t>(1, desc.DepthOrArraySize >> mip) : 1u;
}

// Products and sums that stop at the largest number instead of wrapping, so that a size a program
// made up cannot wrap to a small one and pass a range check.
uint64_t saturating_mul(uint64_t a, uint64_t b) {
    return b != 0 && a > UINT64_MAX / b ? UINT64_MAX : a * b;
}
uint64_t saturating_add(uint64_t a, uint64_t b) {
    return a > UINT64_MAX - b ? UINT64_MAX : a + b;
}

} // namespace

const Descriptor* DescriptorHeap::slot_at(UINT64 gpu_handle, size_t* remaining) const {
    const auto start = reinterpret_cast<UINT64>(slots_.data());
    const UINT64 end = start + slots_.size() * sizeof(Descriptor);
    if ((desc_.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) == 0 || gpu_handle < start ||
        gpu_handle >= end || (gpu_handle - start) % sizeof(Descriptor) != 0) {
        return nullptr;
    }
    const size_t index = (gpu_handle - start) / sizeof(Descriptor);
    *remaining = slots_.size() - index;
    return slots_.data() + index;
}

UINT64 Fence::GetCompletedValue() {
    return fence_->completed_value();
}

HRESULT Fence::SetEventOnCompletion(UINT64 Value, HANDLE hEvent) {
    if (hEvent == nullptr) {
        fence_->wait(Value, UINT32_MAX);
        return S_OK;
    }
    fence_->notify(Value, static_cast<me::Event*>(hEvent)->setter());
    return S_OK;
}

HRESULT Fence::Signal(UINT64 Value) {
    fence_->signal(Value);
    return S_OK;
}

void CommandQueue::ExecuteCommandLists(UINT NumCommandLists,
                                       ID3D12CommandList* const* ppCommandLists) {
    std::vector<std::shared_ptr<const backend::CommandStream>> streams;
    for (UINT i = 0; ppCommandLists != nullptr && i < NumCommandLists; ++i) {
        auto* list = dynamic_cast<GraphicsCommandList*>(ppCommandLists[i]);
        if (list != nullptr && list->closed()) {
            streams.push_back(list->submission());
        }
    }
    queue_->execute(streams);
}

HRESULT CommandQueue::Signal(ID3D12Fence* pFence, UINT64 Value) {
    auto* fence = dynamic_cast<Fence*>(pFence);
    if (fence == nullptr) {
        return E_INVALIDARG;
    }
    queue_->signal(fence->backend(), Value);
    return S_OK;
}

HRESULT CommandQueue::Wait(ID3D12Fence* pFence, UINT64 Value) {
    auto* fence = dynamic_cast<Fence*>(pFence);
    if (fence == nullptr) {
        return E_INVALIDARG;
    }
    queue_->wait(fence->backend(), Value);
    return S_OK;
}

namespace {

// The tiles of one region, in order, added to the list.
void add_tiles(const Tiling& tiling, const D3D12_TILED_RESOURCE_COORDINATE& at,
               const D3D12_TILE_REGION_SIZE& size, std::vector<uint32_t>* named) {
    const uint32_t mip = at.Subresource;
    if (mip >= tiling.standard_mips) {
        // No region can name more tiles than the resource has.
        for (uint32_t i = 0; i < std::min(size.NumTiles, tiling.total); ++i) {
            named->push_back(tiling.total - tiling.packed_tiles + at.X + i);
        }
    } else if (size.UseBox) {
        // Only the part of the box inside the level names tiles, so the loops stop there.
        const uint32_t across = tiling.across[mip];
        const uint32_t down = tiling.down[mip];
        const uint32_t width = at.X < across ? std::min(size.Width, across - at.X) : 0;
        const uint32_t height = at.Y < down ? std::min<uint32_t>(size.Height, down - at.Y) : 0;
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                named->push_back(tiling.start[mip] + (at.Y + y) * across + at.X + x);
            }
        }
    } else {
        const uint32_t first = tiling.start[mip] + at.Y * tiling.across[mip] + at.X;
        for (uint32_t i = 0; i < std::min(size.NumTiles, tiling.total); ++i) {
            named->push_back(first + i);
        }
    }
}

// The reserved texture behind a resource and how it is cut into tiles, or null.
Resource* reserved_texture(ID3D12Resource* pResource, Tiling* tiling) {
    auto* resource = dynamic_cast<Resource*>(pResource);
    if (resource == nullptr || resource->texture() == nullptr ||
        resource->texture()->sparse() == nullptr) {
        return nullptr;
    }
    const D3D12_RESOURCE_DESC desc = resource->GetDesc();
    *tiling = make_tiling(*resource->texture()->sparse(), static_cast<uint32_t>(desc.Width),
                          desc.Height, desc.MipLevels);
    resource->mapped_tiles().resize(tiling->total);
    return resource;
}

void apply_tiles(backend::GpuQueue& queue, Resource& resource, const Tiling& tiling,
                 const std::vector<TileAction>& actions) {
    for (const TileAction& action : actions) {
        if (action.index < tiling.total) {
            resource.mapped_tiles()[action.index] = action.map;
        }
    }
    queue.update_tile_mappings(*resource.texture(), join_tiles(tiling, actions));
}

} // namespace

// Which tiles of a reserved texture have memory behind them. The heap and the offsets into it are
// not used: Metal puts a sparse texture's tiles wherever it likes, so two tiles cannot share
// memory, and a reserved resource cannot overlap a placed one.
void CommandQueue::UpdateTileMappings(
    ID3D12Resource* pResource, UINT NumResourceRegions,
    const D3D12_TILED_RESOURCE_COORDINATE* pResourceRegionStartCoordinates,
    const D3D12_TILE_REGION_SIZE* pResourceRegionSizes, ID3D12Heap*, UINT NumRanges,
    const D3D12_TILE_RANGE_FLAGS* pRangeFlags, const UINT*, const UINT* pRangeTileCounts,
    D3D12_TILE_MAPPING_FLAGS) {
    Tiling tiling;
    Resource* resource = reserved_texture(pResource, &tiling);
    if (resource == nullptr || NumResourceRegions == 0 ||
        pResourceRegionStartCoordinates == nullptr) {
        return;
    }
    // The tiles the regions name, in order.
    std::vector<uint32_t> named;
    for (UINT r = 0; r < NumResourceRegions; ++r) {
        add_tiles(tiling, pResourceRegionStartCoordinates[r],
                  pResourceRegionSizes != nullptr ? pResourceRegionSizes[r]
                                                  : D3D12_TILE_REGION_SIZE{1, FALSE, 0, 0, 0},
                  &named);
    }
    // What each of them is to become: the ranges take the tiles in turn.
    std::vector<TileAction> actions;
    size_t next = 0;
    for (UINT range = 0; range < std::max<UINT>(NumRanges, 1) && next < named.size(); ++range) {
        const D3D12_TILE_RANGE_FLAGS flag =
            pRangeFlags != nullptr ? pRangeFlags[range] : D3D12_TILE_RANGE_FLAG_NONE;
        const uint32_t count = pRangeTileCounts != nullptr ? pRangeTileCounts[range] : 1;
        for (uint32_t i = 0; i < count && next < named.size(); ++i, ++next) {
            if (flag != D3D12_TILE_RANGE_FLAG_SKIP) {
                actions.push_back({named[next], flag != D3D12_TILE_RANGE_FLAG_NULL});
            }
        }
    }
    apply_tiles(*queue_, *resource, tiling, actions);
}

void CommandQueue::CopyTileMappings(
    ID3D12Resource* pDstResource, const D3D12_TILED_RESOURCE_COORDINATE* pDstRegionStartCoordinate,
    ID3D12Resource* pSrcResource, const D3D12_TILED_RESOURCE_COORDINATE* pSrcRegionStartCoordinate,
    const D3D12_TILE_REGION_SIZE* pRegionSize, D3D12_TILE_MAPPING_FLAGS) {
    Tiling source_tiling;
    Tiling target_tiling;
    Resource* source = reserved_texture(pSrcResource, &source_tiling);
    Resource* target = reserved_texture(pDstResource, &target_tiling);
    if (source == nullptr || target == nullptr || pDstRegionStartCoordinate == nullptr ||
        pSrcRegionStartCoordinate == nullptr || pRegionSize == nullptr) {
        return;
    }
    std::vector<uint32_t> from;
    std::vector<uint32_t> to;
    add_tiles(source_tiling, *pSrcRegionStartCoordinate, *pRegionSize, &from);
    add_tiles(target_tiling, *pDstRegionStartCoordinate, *pRegionSize, &to);
    // Read before any tile changes: the two regions may overlap.
    std::vector<TileAction> actions;
    for (size_t i = 0; i < from.size() && i < to.size(); ++i) {
        if (from[i] < source_tiling.total) {
            actions.push_back({to[i], source->mapped_tiles()[from[i]]});
        }
    }
    apply_tiles(*queue_, *target, target_tiling, actions);
}

bool GraphicsCommandList::is_closed(const char* api) {
    if (closed_ && device().validating()) {
        device().report(D3D12_MESSAGE_CATEGORY_EXECUTION, D3D12_MESSAGE_SEVERITY_ERROR,
                        D3D12_MESSAGE_ID_COMMAND_LIST_CLOSED,
                        std::string(api) + ": the command list is closed. Call Reset before "
                                           "recording into it.");
    }
    return closed_;
}

namespace {

std::string hex(UINT value) {
    char text[16];
    std::snprintf(text, sizeof text, "0x%X", value);
    return text;
}

} // namespace

bool GraphicsCommandList::checking() const {
    return device().validating();
}

// D3D12 allows at most 65535 groups in each dimension. A larger dispatch is reported and skipped.
bool GraphicsCommandList::oversized_dispatch(const char* api, UINT x, UINT y, UINT z) {
    constexpr UINT kMaxGroups = 65535;
    if (x <= kMaxGroups && y <= kMaxGroups && z <= kMaxGroups) {
        return false;
    }
    if (checking()) {
        complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_OVERSIZED_DISPATCH, api,
                 "a thread group count is larger than 65535; nothing is dispatched");
    }
    return true;
}

void GraphicsCommandList::complain(D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id,
                                   const char* api, const std::string& text) {
    device().report(D3D12_MESSAGE_CATEGORY_EXECUTION, severity, id, std::string(api) + ": " + text);
}

// A subresource's state as far as this list knows it: what a barrier in the list last moved it
// to. A resource the list has not moved, or one in COMMON (which a use may promote), is not
// checked.
void GraphicsCommandList::check_use(uint64_t resource_id, UINT subresource, UINT allowed,
                                    const char* api, const char* use) {
    if (!checking() || resource_id == 0) {
        return;
    }
    const auto found = tracked_.find(resource_id);
    if (found == tracked_.end()) {
        return;
    }
    const TrackedState& known = found->second;
    UINT state = 0;
    if (auto one = known.subresources.find(subresource); one != known.subresources.end()) {
        state = one->second;
    } else if (known.has_all) {
        state = known.all;
    } else {
        return;
    }
    if (state == D3D12_RESOURCE_STATE_COMMON || (state & allowed) != 0) {
        return;
    }
    if (!reported_uses_.insert({resource_id, subresource, state, use}).second) {
        return;
    }
    complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_INVALID_SUBRESOURCE_STATE, api,
             std::string(use) + " needs the resource in a state that includes " + hex(allowed) +
                 ", but this list moved it to " + hex(state));
}

void GraphicsCommandList::check_use(ID3D12Resource* resource, UINT subresource, UINT allowed,
                                    const char* api, const char* use) {
    if (!checking()) {
        return;
    }
    if (const auto* made = dynamic_cast<const Resource*>(resource); made != nullptr) {
        check_use(made->id(), subresource, allowed, api, use);
    }
}

namespace {

// The kind of primitive each topology draws, as a pipeline names it, or 0 for none.
uint32_t topology_type_of(uint32_t topology) {
    switch (topology) {
    case D3D_PRIMITIVE_TOPOLOGY_POINTLIST:
        return D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
    case D3D_PRIMITIVE_TOPOLOGY_LINELIST:
    case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP:
    case D3D_PRIMITIVE_TOPOLOGY_LINELIST_ADJ:
    case D3D_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ:
        return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
    case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST:
    case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:
    case D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ:
    case D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ:
        return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    default:
        return topology >= 33 && topology <= 64 ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH : 0;
    }
}

} // namespace

// What D3D12's debug layer checks at a draw: that a pipeline of the right kind and a matching
// root signature are set, that every vertex buffer the input layout reads is, that the topology
// fits the pipeline, and that an indexed draw has an index buffer that holds the indices.
void GraphicsCommandList::check_draw(const char* api, bool indexed, UINT index_count,
                                     UINT start_index) {
    if (!checking()) {
        return;
    }
    if (!pipeline_set_) {
        complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_PIPELINE_STATE_TYPE_MISMATCH, api,
                 "no pipeline state is set");
    } else if (pipeline_.compute) {
        complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_PIPELINE_STATE_TYPE_MISMATCH, api,
                 "the pipeline state is a compute pipeline");
    }
    if (!root_unknown_) {
        if (root_signature_ == nullptr) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR,
                     D3D12_MESSAGE_ID_COMMAND_LIST_DRAW_ROOT_SIGNATURE_NOT_SET, api,
                     "no graphics root signature is set");
        } else if (pipeline_set_ && !pipeline_.compute && pipeline_.root_signature != 0 &&
                   pipeline_.root_signature != reinterpret_cast<uintptr_t>(root_signature_)) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR,
                     D3D12_MESSAGE_ID_COMMAND_LIST_DRAW_ROOT_SIGNATURE_MISMATCH, api,
                     "the graphics root signature is not the one the pipeline was made with");
        }
    }
    const bool graphics = pipeline_set_ && !pipeline_.compute;
    if (topology_ == 0) {
        complain(D3D12_MESSAGE_SEVERITY_ERROR,
                 D3D12_MESSAGE_ID_COMMAND_LIST_DRAW_INVALID_PRIMITIVETOPOLOGY, api,
                 "no primitive topology is set");
    } else if (graphics && pipeline_.topology_type != 0 &&
               topology_type_of(topology_) != pipeline_.topology_type) {
        complain(D3D12_MESSAGE_SEVERITY_ERROR,
                 D3D12_MESSAGE_ID_PRIMITIVE_TOPOLOGY_MISMATCH_PIPELINE_STATE, api,
                 "topology " + std::to_string(topology_) +
                     " does not match the pipeline's primitive topology type " +
                     std::to_string(pipeline_.topology_type));
    }
    if (graphics) {
        for (uint32_t slot = 0; slot < 32; ++slot) {
            const uint32_t bit = uint32_t{1} << slot;
            if ((pipeline_.vertex_slots & bit) != 0 && (vertex_buffers_ & bit) == 0) {
                complain(D3D12_MESSAGE_SEVERITY_ERROR,
                         D3D12_MESSAGE_ID_COMMAND_LIST_DRAW_VERTEX_BUFFER_NOT_SET, api,
                         "the input layout reads vertex buffer slot " + std::to_string(slot) +
                             " but none is set there");
            }
        }
        if (targets_set_) {
            for (UINT i = 0; i < pipeline_.render_targets && i < 8; ++i) {
                if (i < target_count_ && target_formats_[i] != 0 && pipeline_.formats[i] != 0 &&
                    target_formats_[i] != pipeline_.formats[i]) {
                    complain(D3D12_MESSAGE_SEVERITY_ERROR,
                             D3D12_MESSAGE_ID_RENDER_TARGET_FORMAT_MISMATCH_PIPELINE_STATE, api,
                             "render target " + std::to_string(i) + " has format " +
                                 std::to_string(target_formats_[i]) +
                                 " but the pipeline writes format " +
                                 std::to_string(pipeline_.formats[i]));
                }
            }
            if (pipeline_.depth_format != 0 && target_depth_format_ != 0 &&
                pipeline_.depth_format != target_depth_format_) {
                complain(D3D12_MESSAGE_SEVERITY_ERROR,
                         D3D12_MESSAGE_ID_DEPTH_STENCIL_FORMAT_MISMATCH_PIPELINE_STATE, api,
                         "the depth stencil has format " + std::to_string(target_depth_format_) +
                             " but the pipeline expects " + std::to_string(pipeline_.depth_format));
            }
        }
    }
    // Barriers can come after the targets are set and before the draw, so the states are checked
    // here, where the targets are used.
    if (targets_set_) {
        for (UINT i = 0; i < target_count_ && i < 8; ++i) {
            check_use(bound_colors_[i].resource_id, bound_colors_[i].subresource,
                      D3D12_RESOURCE_STATE_RENDER_TARGET, api, "drawing to a render target");
        }
        check_use(bound_depth_.resource_id, bound_depth_.subresource,
                  UINT{D3D12_RESOURCE_STATE_DEPTH_WRITE} | UINT{D3D12_RESOURCE_STATE_DEPTH_READ},
                  api, "drawing with a depth stencil");
    }
    if (scissor_set_ && scissor_empty_) {
        complain(D3D12_MESSAGE_SEVERITY_WARNING, D3D12_MESSAGE_ID_DRAW_EMPTY_SCISSOR_RECTANGLE, api,
                 "the scissor rectangle is empty, so nothing is drawn");
    }
    if (indexed) {
        if (!index_set_) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR,
                     D3D12_MESSAGE_ID_COMMAND_LIST_DRAW_INDEX_BUFFER_NOT_SET, api,
                     "an indexed draw with no index buffer set");
        } else if ((uint64_t{start_index} + index_count) * index_stride_ > index_bytes_) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR,
                     D3D12_MESSAGE_ID_COMMAND_LIST_DRAW_INDEX_BUFFER_TOO_SMALL, api,
                     "the draw reads indices up to " +
                         std::to_string(uint64_t{start_index} + index_count) +
                         " but the index buffer view holds " +
                         std::to_string(index_bytes_ / index_stride_));
        }
    }
}

void GraphicsCommandList::check_dispatch(const char* api) {
    if (!checking()) {
        return;
    }
    if (!pipeline_set_) {
        complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_PIPELINE_STATE_TYPE_MISMATCH, api,
                 "no pipeline state is set");
    } else if (!pipeline_.compute) {
        complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_PIPELINE_STATE_TYPE_MISMATCH, api,
                 "the pipeline state is a graphics pipeline");
    }
    if (!root_unknown_) {
        if (compute_root_signature_ == nullptr) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR,
                     D3D12_MESSAGE_ID_COMMAND_LIST_DISPATCH_ROOT_SIGNATURE_NOT_SET, api,
                     "no compute root signature is set");
        } else if (pipeline_set_ && pipeline_.compute && pipeline_.root_signature != 0 &&
                   pipeline_.root_signature !=
                       reinterpret_cast<uintptr_t>(compute_root_signature_)) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR,
                     D3D12_MESSAGE_ID_COMMAND_LIST_DISPATCH_ROOT_SIGNATURE_MISMATCH, api,
                     "the compute root signature is not the one the pipeline was made with");
        }
    }
}

HRESULT GraphicsCommandList::Close() {
    if (closed_) {
        device().report(D3D12_MESSAGE_CATEGORY_EXECUTION, D3D12_MESSAGE_SEVERITY_ERROR,
                        D3D12_MESSAGE_ID_COMMAND_LIST_CLOSED,
                        "Close: the command list is already closed.");
        return E_FAIL;
    }
    if (in_pass_) {
        device().report(D3D12_MESSAGE_CATEGORY_EXECUTION, D3D12_MESSAGE_SEVERITY_ERROR,
                        D3D12_MESSAGE_ID_RENDER_PASS_CANNOT_CLOSE_COMMAND_LIST,
                        "Close: a render pass is still open. Call EndRenderPass first.");
        return E_FAIL;
    }
    // Tables set after the last draw still bind: a bundle passes them on to the list that runs it.
    place_tables(false, true);
    place_tables(true, true);
    closed_ = true;
    return S_OK;
}

HRESULT GraphicsCommandList::Reset(ID3D12CommandAllocator*, ID3D12PipelineState* pInitialState) {
    if (!closed_) {
        device().report(D3D12_MESSAGE_CATEGORY_EXECUTION, D3D12_MESSAGE_SEVERITY_ERROR,
                        D3D12_MESSAGE_ID_COMMAND_LIST_OPEN,
                        "Reset: the command list is still open. Close it first.");
        return E_FAIL;
    }
    closed_ = false;
    tracked_.clear();
    forget_checked_state();
    reported_uses_.clear();
    drop_binding_state();
    stream_ = std::make_shared<backend::CommandStream>();
    if (pInitialState != nullptr) {
        SetPipelineState(pInitialState);
    }
    return S_OK;
}

void GraphicsCommandList::forget_checked_state() {
    pipeline_ = {};
    pipeline_set_ = false;
    root_unknown_ = false;
    topology_ = 0;
    vertex_buffers_ = 0;
    index_set_ = false;
    targets_set_ = false;
    target_count_ = 0;
    target_depth_format_ = 0;
    scissor_set_ = false;
    scissor_empty_ = false;
    for (BoundTarget& target : bound_colors_) {
        target = {};
    }
    bound_depth_ = {};
}

// A bundle is recorded like any list. Executing it
// copies its commands onto the end of this list, so the state it sets carries on afterwards, as in
// D3D12. Only a closed bundle can run, and only on a direct list.
void GraphicsCommandList::ExecuteBundle(ID3D12GraphicsCommandList* pCommandList) {
    auto* bundle = dynamic_cast<GraphicsCommandList*>(pCommandList);
    if (is_closed(__func__) || bundle == nullptr || bundle == this ||
        type_ != D3D12_COMMAND_LIST_TYPE_DIRECT ||
        bundle->type_ != D3D12_COMMAND_LIST_TYPE_BUNDLE || !bundle->closed_) {
        return;
    }
    // The bundle's draws see the tables set here so far.
    place_tables(false);
    place_tables(true);
    // A bundle runs with the heaps of the list that calls it.
    if (bundle->indexes_heaps_) {
        indexes_heaps_ = true;
        place_heaps();
    }
    const size_t start = stream_->commands.size();
    for (TableBinding binding : bundle->tables_) {
        binding.position += start;
        tables_.push_back(std::move(binding));
    }
    const auto& source = bundle->stream_->commands;
    stream_->commands.insert(stream_->commands.end(), source.begin(), source.end());
    // What the bundle set stays set afterwards, so the checks carry it over.
    if (bundle->pipeline_set_) {
        pipeline_ = bundle->pipeline_;
        pipeline_set_ = true;
    }
    if (bundle->topology_ != 0) {
        topology_ = bundle->topology_;
    }
    vertex_buffers_ |= bundle->vertex_buffers_;
    if (bundle->index_set_) {
        index_set_ = true;
        index_bytes_ = bundle->index_bytes_;
        index_stride_ = bundle->index_stride_;
    }
    if (bundle->root_signature_ != nullptr || bundle->compute_root_signature_ != nullptr) {
        root_unknown_ = true;
    }
}

namespace {

// The rectangles of a clear that cover anything.
std::vector<backend::ScissorRect> rects_of(UINT count, const D3D12_RECT* rects) {
    std::vector<backend::ScissorRect> out;
    for (UINT i = 0; rects != nullptr && i < count; ++i) {
        const LONG left = std::max<LONG>(rects[i].left, 0);
        const LONG top = std::max<LONG>(rects[i].top, 0);
        if (rects[i].right > left && rects[i].bottom > top) {
            out.push_back({static_cast<uint32_t>(left), static_cast<uint32_t>(top),
                           static_cast<uint32_t>(rects[i].right - left),
                           static_cast<uint32_t>(rects[i].bottom - top)});
        }
    }
    return out;
}

} // namespace

void GraphicsCommandList::ClearRenderTargetView(D3D12_CPU_DESCRIPTOR_HANDLE RenderTargetView,
                                                const FLOAT ColorRGBA[4], UINT NumRects,
                                                const D3D12_RECT* pRects) {
    if (is_closed(__func__)) {
        return;
    }
    const auto* slot = reinterpret_cast<const Descriptor*>(RenderTargetView.ptr);
    if (slot == nullptr || slot->texture == nullptr || ColorRGBA == nullptr) {
        if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_INVALID_DESCRIPTOR_HANDLE,
                     __func__,
                     "the handle is not a render target view descriptor with a texture, or the "
                     "color is null");
        }
        return;
    }
    check_use(slot->resource_id, slot->subresource, D3D12_RESOURCE_STATE_RENDER_TARGET, __func__,
              "clearing a render target");
    std::vector<backend::ScissorRect> rects = rects_of(NumRects, pRects);
    if (NumRects != 0 && pRects != nullptr && rects.empty()) {
        return; // every rectangle is empty
    }
    stream_->commands.push_back(backend::ClearTarget{
        slot->texture,
        {ColorRGBA[0], ColorRGBA[1], ColorRGBA[2], ColorRGBA[3]},
        {slot->first_mip, slot->first_layer, slot->layer_count, slot->view_format},
        std::move(rects)});
}

// The arguments of every command the buffer could be asked for have to lie inside it, at offsets
// that are multiples of four. A call that breaks a rule is ignored.
void GraphicsCommandList::ExecuteIndirect(ID3D12CommandSignature* pCommandSignature,
                                          UINT MaxCommandCount, ID3D12Resource* pArgumentBuffer,
                                          UINT64 ArgumentBufferOffset, ID3D12Resource* pCountBuffer,
                                          UINT64 CountBufferOffset) {
    const auto* signature = dynamic_cast<CommandSignature*>(pCommandSignature);
    auto* arguments = dynamic_cast<Resource*>(pArgumentBuffer);
    if (is_closed(__func__) || signature == nullptr || arguments == nullptr ||
        arguments->buffer() == nullptr || MaxCommandCount == 0 || ArgumentBufferOffset % 4 != 0) {
        return;
    }
    const uint64_t size = arguments->buffer()->size();
    const uint64_t span =
        uint64_t{MaxCommandCount - 1} * signature->stride() + signature->command_bytes();
    if (ArgumentBufferOffset > size || span > size - ArgumentBufferOffset) {
        return;
    }
    const bool rays = signature->kind() == backend::ExecuteIndirect::Kind::DispatchRays;
    const bool compute = signature->kind() == backend::ExecuteIndirect::Kind::Dispatch || rays;
    backend::ExecuteIndirect execute;
    execute.kind = signature->kind();
    execute.stride = signature->stride();
    execute.max_count = MaxCommandCount;
    execute.arguments = arguments->buffer();
    execute.offset = ArgumentBufferOffset;
    if (pCountBuffer != nullptr) {
        auto* count = dynamic_cast<Resource*>(pCountBuffer);
        if (count == nullptr || count->buffer() == nullptr || CountBufferOffset % 4 != 0 ||
            CountBufferOffset > count->buffer()->size() ||
            count->buffer()->size() - CountBufferOffset < sizeof(uint32_t)) {
            return;
        }
        execute.count = count->buffer();
        execute.count_offset = CountBufferOffset;
    }
    execute.draw_offset = signature->draw_offset();
    execute.bindings = signature->bindings();
    if (!execute.bindings.empty()) {
        // Root constants a command does not set keep the values the list has now.
        const auto& shadow = compute ? compute_constants_ : graphics_constants_;
        for (size_t k = 0; k < execute.bindings.size(); ++k) {
            auto& binding = execute.bindings[k];
            const auto values = shadow.find(signature->parameters()[k]);
            if (binding.kind == backend::IndirectBinding::Kind::Constants &&
                values != shadow.end()) {
                std::memcpy(binding.block.data(), values->second.data(),
                            std::min(binding.block.size(), values->second.size() * 4));
            }
        }
        execute.ranges = device().address_ranges();
    }
    if (rays) {
        // The tables the arguments name are found by address when the call runs.
        execute.ranges = device().address_ranges();
        for (DescriptorHeap* heap : heaps_) {
            const auto low = static_cast<uint32_t>(heap->GetGPUDescriptorHandleForHeapStart().ptr);
            if (raw(heap->GetDesc().Type) == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER) {
                execute.sampler_heap_low = low;
            } else if (raw(heap->GetDesc().Type) == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) {
                execute.resource_heap_low = low;
            }
        }
        execute.descriptor_size = sizeof(Descriptor);
    }
    place_tables(compute);
    stream_->commands.push_back(std::move(execute));
}

// Records the time the GPU reaches this point, once the work before it is done. The index has to be
// inside the heap.
namespace {

// The text of a PIX event. Metadata 0 is wide text and 1 is narrow text, as
// ID3D12GraphicsCommandList documents; the encoded form newer PIX libraries use (2) is not decoded
// and gets a plain name.
std::string event_text(UINT metadata, const void* data, UINT size) {
    constexpr size_t kMost = 256; // longer names are cut
    if (data == nullptr || size == 0) {
        return "event";
    }
    std::string text;
    if (metadata == 1) {
        const char* chars = static_cast<const char*>(data);
        text.assign(chars, strnlen(chars, std::min<size_t>(size, kMost)));
    } else if (metadata == 0) {
        const wchar_t* chars = static_cast<const wchar_t*>(data);
        const size_t count = std::min<size_t>(size / sizeof(wchar_t), kMost);
        for (size_t i = 0; i < count && chars[i] != 0; ++i) {
            const wchar_t c = chars[i];
            // ASCII is kept as it is; anything else is spelled out so that no text is invalid.
            text += (c >= 0x20 && c < 0x7F) ? static_cast<char>(c) : '?';
        }
    } else {
        return "event";
    }
    return text.empty() ? "event" : text;
}

} // namespace

void GraphicsCommandList::SetMarker(UINT Metadata, const void* pData, UINT Size) {
    if (!is_closed(__func__)) {
        stream_->commands.push_back(backend::InsertMarker{event_text(Metadata, pData, Size)});
    }
}

void GraphicsCommandList::BeginEvent(UINT Metadata, const void* pData, UINT Size) {
    if (!is_closed(__func__)) {
        stream_->commands.push_back(backend::PushMarker{event_text(Metadata, pData, Size)});
    }
}

void GraphicsCommandList::EndEvent() {
    if (!is_closed(__func__)) {
        stream_->commands.push_back(backend::PopMarker{});
    }
}

namespace {

bool is_occlusion(D3D12_QUERY_TYPE type) {
    return raw(type) == D3D12_QUERY_TYPE_OCCLUSION ||
           raw(type) == D3D12_QUERY_TYPE_BINARY_OCCLUSION;
}

// The statistics of one of the four streams of a geometry shader.
bool is_stream_output(D3D12_QUERY_TYPE type) {
    return raw(type) >= D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0 &&
           raw(type) <= D3D12_QUERY_TYPE_SO_STATISTICS_STREAM3;
}

// A timestamp can only be written into, and resolved from, a heap made for timestamps.
bool is_timestamp_heap(D3D12_QUERY_HEAP_TYPE type) {
    return raw(type) == D3D12_QUERY_HEAP_TYPE_TIMESTAMP ||
           raw(type) == D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP;
}

} // namespace

void GraphicsCommandList::BeginQuery(ID3D12QueryHeap* pQueryHeap, D3D12_QUERY_TYPE Type,
                                     UINT Index) {
    const auto* heap = dynamic_cast<QueryHeap*>(pQueryHeap);
    if (!is_closed(__func__) && heap != nullptr && is_stream_output(Type) &&
        raw(heap->desc().Type) == D3D12_QUERY_HEAP_TYPE_SO_STATISTICS &&
        Index < heap->desc().Count) {
        stream_->commands.push_back(backend::BeginStreamOutputQuery{
            heap->slots(), Index,
            static_cast<uint32_t>(raw(Type) - D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0)});
        return;
    }
    if (!is_closed(__func__) && heap != nullptr && Index < heap->desc().Count &&
        ((raw(Type) == D3D12_QUERY_TYPE_PIPELINE_STATISTICS &&
          raw(heap->desc().Type) == D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS) ||
         (raw(Type) == D3D12_QUERY_TYPE_PIPELINE_STATISTICS1 &&
          raw(heap->desc().Type) == D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1))) {
        const uint32_t bytes = raw(Type) == D3D12_QUERY_TYPE_PIPELINE_STATISTICS
                                   ? sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS)
                                   : sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS1);
        stream_->commands.push_back(backend::BeginStatistics{heap->slots(), Index, bytes});
        return;
    }
    if (is_closed(__func__) || heap == nullptr || !is_occlusion(Type) ||
        raw(heap->desc().Type) != D3D12_QUERY_HEAP_TYPE_OCCLUSION || Index >= heap->desc().Count) {
        return;
    }
    stream_->commands.push_back(backend::BeginOcclusion{
        heap->slots(), Index, raw(Type) == D3D12_QUERY_TYPE_BINARY_OCCLUSION});
}

void GraphicsCommandList::EndQuery(ID3D12QueryHeap* pQueryHeap, D3D12_QUERY_TYPE Type, UINT Index) {
    const auto* heap = dynamic_cast<QueryHeap*>(pQueryHeap);
    if (is_closed(__func__) || heap == nullptr || Index >= heap->desc().Count) {
        return;
    }
    if (is_occlusion(Type) && raw(heap->desc().Type) == D3D12_QUERY_HEAP_TYPE_OCCLUSION) {
        stream_->commands.push_back(backend::EndOcclusion{});
        return;
    }
    if ((raw(Type) == D3D12_QUERY_TYPE_PIPELINE_STATISTICS &&
         raw(heap->desc().Type) == D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS) ||
        (raw(Type) == D3D12_QUERY_TYPE_PIPELINE_STATISTICS1 &&
         raw(heap->desc().Type) == D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1)) {
        stream_->commands.push_back(backend::EndStatistics{});
        return;
    }
    if (is_stream_output(Type) && raw(heap->desc().Type) == D3D12_QUERY_HEAP_TYPE_SO_STATISTICS) {
        stream_->commands.push_back(backend::EndStreamOutputQuery{
            static_cast<uint32_t>(raw(Type) - D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0)});
        return;
    }
    if (raw(Type) != D3D12_QUERY_TYPE_TIMESTAMP || !is_timestamp_heap(heap->desc().Type)) {
        return;
    }
    stream_->commands.push_back(backend::WriteTimestamp{heap->slots(), Index});
    stream_->has_timestamps = true;
}

// Copies the results of the queries into the destination, in order with the rest of the list, so
// the ones recorded earlier in it are there. The range has to lie inside the heap and inside the
// buffer.
void GraphicsCommandList::ResolveQueryData(ID3D12QueryHeap* pQueryHeap, D3D12_QUERY_TYPE Type,
                                           UINT StartIndex, UINT NumQueries,
                                           ID3D12Resource* pDestinationBuffer,
                                           UINT64 AlignedDestinationBufferOffset) {
    const auto* heap = dynamic_cast<QueryHeap*>(pQueryHeap);
    auto* destination = dynamic_cast<Resource*>(pDestinationBuffer);
    const bool occlusion = is_occlusion(Type);
    const bool stream_output = is_stream_output(Type);
    // Pipeline statistics are kept as zeros (see docs/deviations.md), so a resolve copies them.
    const bool statistics = raw(Type) == D3D12_QUERY_TYPE_PIPELINE_STATISTICS ||
                            raw(Type) == D3D12_QUERY_TYPE_PIPELINE_STATISTICS1;
    const bool statistics_heap =
        raw(Type) == D3D12_QUERY_TYPE_PIPELINE_STATISTICS
            ? raw(heap == nullptr ? D3D12_QUERY_HEAP_TYPE_TIMESTAMP : heap->desc().Type) ==
                  D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS
            : raw(heap == nullptr ? D3D12_QUERY_HEAP_TYPE_TIMESTAMP : heap->desc().Type) ==
                  D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1;
    if (is_closed(__func__) || heap == nullptr || destination == nullptr ||
        destination->buffer() == nullptr || (statistics && !statistics_heap) ||
        (!statistics && !occlusion && !stream_output && raw(Type) != D3D12_QUERY_TYPE_TIMESTAMP) ||
        (!statistics && occlusion != (raw(heap->desc().Type) == D3D12_QUERY_HEAP_TYPE_OCCLUSION)) ||
        (!statistics &&
         stream_output != (raw(heap->desc().Type) == D3D12_QUERY_HEAP_TYPE_SO_STATISTICS)) ||
        (!statistics && !occlusion && !stream_output && !is_timestamp_heap(heap->desc().Type)) ||
        NumQueries == 0 || StartIndex > heap->desc().Count ||
        NumQueries > heap->desc().Count - StartIndex) {
        return;
    }
    // A stream output result is two counts, the others one number.
    uint64_t element = stream_output ? 2 * sizeof(uint64_t) : sizeof(uint64_t);
    if (statistics) {
        element = raw(Type) == D3D12_QUERY_TYPE_PIPELINE_STATISTICS
                      ? sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS)
                      : sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS1);
    }
    const uint64_t size = uint64_t{NumQueries} * element;
    const uint64_t buffer_size = destination->buffer()->size();
    if (AlignedDestinationBufferOffset % sizeof(uint64_t) != 0 ||
        AlignedDestinationBufferOffset > buffer_size ||
        size > buffer_size - AlignedDestinationBufferOffset) {
        return;
    }
    if (occlusion || stream_output || statistics) {
        // The counts are plain numbers, copied as they are.
        stream_->commands.push_back(
            backend::CopyBuffer{heap->slots(), uint64_t{StartIndex} * element,
                                destination->buffer(), AlignedDestinationBufferOffset, size});
        return;
    }
    stream_->commands.push_back(backend::ResolveTimestamps{heap->slots(), StartIndex, NumQueries,
                                                           destination->buffer(),
                                                           AlignedDestinationBufferOffset});
}

// Predication is on while the 64-bit value at the offset is zero (EQUAL_ZERO) or is not zero
// (NOT_EQUAL_ZERO), and then the draws and dispatches that follow do nothing. Copies, clears and
// resolves are not covered: they run.
void GraphicsCommandList::SetPredication(ID3D12Resource* pBuffer, UINT64 AlignedBufferOffset,
                                         D3D12_PREDICATION_OP Operation) {
    if (is_closed(__func__)) {
        return;
    }
    if (pBuffer == nullptr) {
        stream_->commands.push_back(backend::SetPredication{nullptr, 0, true});
        return;
    }
    auto* resource = dynamic_cast<Resource*>(pBuffer);
    if (resource == nullptr || resource->buffer() == nullptr || AlignedBufferOffset % 8 != 0 ||
        AlignedBufferOffset > resource->buffer()->size() ||
        resource->buffer()->size() - AlignedBufferOffset < sizeof(uint64_t)) {
        return;
    }
    stream_->commands.push_back(
        backend::SetPredication{resource->buffer(), AlignedBufferOffset,
                                raw(Operation) == D3D12_PREDICATION_OP_NOT_EQUAL_ZERO});
}

// Clears an unordered access view. The view has to be an unordered access descriptor of the
// resource named, and the value kind has to suit the format: a float clear for float and
// normalized formats, an integer clear for integer formats and for buffers of 32-bit components.
// Anything else is ignored, as are rectangles outside the level and any rectangle on a buffer.
void GraphicsCommandList::clear_unordered(D3D12_CPU_DESCRIPTOR_HANDLE view,
                                          ID3D12Resource* pResource, const uint32_t values[4],
                                          bool is_float, UINT num_rects, const D3D12_RECT* rects) {
    const auto* slot = reinterpret_cast<const Descriptor*>(view.ptr);
    auto* resource = dynamic_cast<Resource*>(pResource);
    if (is_closed(__func__) || slot == nullptr || resource == nullptr ||
        slot->kind != Descriptor::Kind::UnorderedAccess || (num_rects != 0 && rects == nullptr)) {
        return;
    }
    check_use(resource, slot->subresource, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, __func__,
              "clearing an unordered access view");
    backend::ClearUnordered clear;
    std::copy(values, values + 4, clear.values);
    if (slot->buffer != nullptr) {
        // A raw or structured view fills dwords with the first value; a typed view of 32-bit
        // components fills each texel with its components.
        const uint32_t components = slot->view_format == 0 ? 1 : word_components(slot->view_format);
        // A typed view keeps the value kind of its format; a typeless one takes either.
        const TexelClass kind = texel_class(slot->view_format);
        if (resource->buffer() != slot->buffer || num_rects != 0 || components == 0 ||
            (kind != TexelClass::None && (kind == TexelClass::Float) != is_float) ||
            slot->size == 0 || slot->offset % 4 != 0 ||
            slot->size % (uint64_t{4} * components) != 0) {
            return;
        }
        clear.buffer = slot->buffer;
        clear.buffer_offset = slot->offset;
        clear.buffer_size = slot->size;
        clear.components = components;
        stream_->commands.push_back(std::move(clear));
        return;
    }
    if (slot->texture == nullptr || resource->texture() != slot->texture) {
        return;
    }
    const D3D12_RESOURCE_DESC desc = resource->GetDesc();
    const TexelClass kind = texel_class(stored_format(desc));
    if (desc.SampleDesc.Count != 1 || kind == TexelClass::None ||
        (kind == TexelClass::Float) != is_float) {
        return;
    }
    const uint64_t width = std::max<uint64_t>(1, desc.Width >> slot->first_mip);
    const uint64_t height = std::max<uint64_t>(1, desc.Height >> slot->first_mip);
    for (UINT i = 0; i < num_rects; ++i) {
        const D3D12_RECT& r = rects[i];
        if (r.left < 0 || r.top < 0 || r.right <= r.left || r.bottom <= r.top ||
            static_cast<uint64_t>(r.right) > width || static_cast<uint64_t>(r.bottom) > height) {
            return;
        }
        clear.rects.push_back({static_cast<uint32_t>(r.left), static_cast<uint32_t>(r.top),
                               static_cast<uint32_t>(r.right - r.left),
                               static_cast<uint32_t>(r.bottom - r.top)});
    }
    clear.texture = slot->texture;
    clear.mip = slot->first_mip;
    clear.first_layer = slot->first_layer;
    clear.layer_count = slot->layer_count;
    clear.texel_class = kind == TexelClass::Float ? 1 : (kind == TexelClass::Uint ? 2 : 3);
    stream_->commands.push_back(std::move(clear));
}

void GraphicsCommandList::ClearUnorderedAccessViewUint(D3D12_GPU_DESCRIPTOR_HANDLE,
                                                       D3D12_CPU_DESCRIPTOR_HANDLE ViewCPUHandle,
                                                       ID3D12Resource* pResource,
                                                       const UINT Values[4], UINT NumRects,
                                                       const D3D12_RECT* pRects) {
    if (Values != nullptr) {
        clear_unordered(ViewCPUHandle, pResource, Values, false, NumRects, pRects);
    }
}

void GraphicsCommandList::ClearUnorderedAccessViewFloat(D3D12_GPU_DESCRIPTOR_HANDLE,
                                                        D3D12_CPU_DESCRIPTOR_HANDLE ViewCPUHandle,
                                                        ID3D12Resource* pResource,
                                                        const FLOAT Values[4], UINT NumRects,
                                                        const D3D12_RECT* pRects) {
    if (Values == nullptr) {
        return;
    }
    uint32_t bits[4];
    std::memcpy(bits, Values, sizeof bits);
    clear_unordered(ViewCPUHandle, pResource, bits, true, NumRects, pRects);
}

namespace {

constexpr UINT kWriteStates = D3D12_RESOURCE_STATE_RENDER_TARGET |
                              D3D12_RESOURCE_STATE_UNORDERED_ACCESS |
                              D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_STREAM_OUT |
                              D3D12_RESOURCE_STATE_COPY_DEST | D3D12_RESOURCE_STATE_RESOLVE_DEST;

// A state that includes a write can have nothing else in it.
bool valid_combination(UINT state) {
    if ((state & kWriteStates) == 0) {
        return true;
    }
    return (state & (state - 1)) == 0;
}

} // namespace

void GraphicsCommandList::Barrier(UINT32 NumBarrierGroups,
                                  const D3D12_BARRIER_GROUP* pBarrierGroups) {
    if (is_closed(__func__)) {
        return;
    }
    if (NumBarrierGroups != 0 && pBarrierGroups == nullptr && device().validating()) {
        device().report(D3D12_MESSAGE_CATEGORY_RESOURCE_MANIPULATION, D3D12_MESSAGE_SEVERITY_ERROR,
                        D3D12_MESSAGE_ID_RESOURCE_BARRIER_NULL_POINTER,
                        "Barrier: there are barrier groups but the pointer to them is null");
    }
}

void GraphicsCommandList::ResourceBarrier(UINT NumBarriers,
                                          const D3D12_RESOURCE_BARRIER* pBarriers) {
    if (is_closed(__func__) || pBarriers == nullptr) {
        return;
    }
    if (!device().validating()) {
        return;
    }
    auto complain = [this](D3D12_MESSAGE_ID id, const std::string& text) {
        device().report(D3D12_MESSAGE_CATEGORY_RESOURCE_MANIPULATION, D3D12_MESSAGE_SEVERITY_ERROR,
                        id, "ResourceBarrier: " + text);
    };
    for (UINT i = 0; i < NumBarriers; ++i) {
        const D3D12_RESOURCE_BARRIER& barrier = pBarriers[i];
        const std::string at = "barrier " + std::to_string(i) + ": ";
        // Read as a plain number: a program can pass a value the enumeration does not have.
        UINT type = 0;
        std::memcpy(&type, &barrier.Type, sizeof type);
        if (type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
            if (type != D3D12_RESOURCE_BARRIER_TYPE_ALIASING &&
                type != D3D12_RESOURCE_BARRIER_TYPE_UAV) {
                complain(D3D12_MESSAGE_ID_RESOURCE_BARRIER_INVALID_TYPE, at + "unknown type");
            }
            continue;
        }
        const D3D12_RESOURCE_TRANSITION_BARRIER& move = barrier.Transition;
        auto* resource = dynamic_cast<Resource*>(move.pResource);
        if (resource == nullptr) {
            complain(D3D12_MESSAGE_ID_RESOURCE_BARRIER_NULL_POINTER,
                     at + "the resource is null or not one of this layer's");
            continue;
        }
        const UINT sub = move.Subresource;
        if (sub != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES &&
            sub >= resource->subresource_limit()) {
            complain(D3D12_MESSAGE_ID_RESOURCE_BARRIER_INVALID_SUBRESOURCE,
                     at + "subresource " + std::to_string(sub) + " does not exist");
            continue;
        }
        const UINT flags = barrier.Flags;
        if (flags != D3D12_RESOURCE_BARRIER_FLAG_NONE &&
            flags != D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY &&
            flags != D3D12_RESOURCE_BARRIER_FLAG_END_ONLY) {
            complain(D3D12_MESSAGE_ID_RESOURCE_BARRIER_INVALID_FLAGS, at + "invalid flags");
            continue;
        }
        if (move.StateBefore == move.StateAfter) {
            complain(D3D12_MESSAGE_ID_RESOURCE_BARRIER_MATCHING_STATES,
                     at + "the before and after states are both " + hex(move.StateBefore));
            continue;
        }
        if (!valid_combination(move.StateBefore) || !valid_combination(move.StateAfter)) {
            complain(D3D12_MESSAGE_ID_RESOURCE_BARRIER_INVALID_COMBINATION,
                     at + "a state that writes cannot be combined with other states (before " +
                         hex(move.StateBefore) + ", after " + hex(move.StateAfter) + ")");
            continue;
        }
        TrackedState& known = tracked_[resource->id()];
        // What this list has last moved the subresource to. COMMON means a use may have promoted
        // it to any state, so nothing is known then.
        bool have = false;
        UINT current = 0;
        if (sub == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
            have = known.has_all && known.subresources.empty();
            current = known.all;
        } else if (auto found = known.subresources.find(sub); found != known.subresources.end()) {
            have = true;
            current = found->second;
        } else if (known.has_all) {
            have = true;
            current = known.all;
        }
        if (have && current != D3D12_RESOURCE_STATE_COMMON && current != move.StateBefore) {
            complain(D3D12_MESSAGE_ID_RESOURCE_BARRIER_BEFORE_AFTER_MISMATCH,
                     at + "the before state " + hex(move.StateBefore) +
                         " is not the state this list moved the resource to (" + hex(current) +
                         ")");
        }
        if (flags == D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY) {
            continue; // The change takes place at the matching end.
        }
        if (sub == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
            known.subresources.clear();
            known.all = move.StateAfter;
            known.has_all = true;
        } else {
            known.subresources[sub] = move.StateAfter;
        }
    }
}

void GraphicsCommandList::OMSetRenderTargets(
    UINT NumRenderTargetDescriptors, const D3D12_CPU_DESCRIPTOR_HANDLE* pRenderTargetDescriptors,
    BOOL RTsSingleHandleToDescriptorRange, const D3D12_CPU_DESCRIPTOR_HANDLE* pDepthStencil) {
    if (is_closed(__func__)) {
        return;
    }
    if (NumRenderTargetDescriptors > 8 ||
        (NumRenderTargetDescriptors != 0 && pRenderTargetDescriptors == nullptr)) {
        if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_SET_RENDER_TARGETS_INVALID,
                     __func__,
                     "NumRenderTargetDescriptors is " + std::to_string(NumRenderTargetDescriptors) +
                         (pRenderTargetDescriptors == nullptr ? " and the array is null"
                                                              : "; the most is 8"));
        }
        return;
    }
    backend::SetRenderTargets targets;
    targets_set_ = true;
    target_count_ = NumRenderTargetDescriptors;
    target_depth_format_ = 0;
    bound_depth_ = {};
    for (BoundTarget& target : bound_colors_) {
        target = {};
    }
    for (UINT i = 0; i < NumRenderTargetDescriptors; ++i) {
        const SIZE_T address = RTsSingleHandleToDescriptorRange
                                   ? pRenderTargetDescriptors[0].ptr + i * sizeof(Descriptor)
                                   : pRenderTargetDescriptors[i].ptr;
        const auto* slot = reinterpret_cast<const Descriptor*>(address);
        target_formats_[i] = slot != nullptr ? slot->view_format : 0;
        if (checking()) {
            if (slot == nullptr || (slot->kind != Descriptor::Kind::RenderTarget &&
                                    slot->kind != Descriptor::Kind::None)) {
                complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_SET_RENDER_TARGETS_INVALID,
                         __func__,
                         "render target " + std::to_string(i) +
                             " is not a render target view descriptor");
            }
        }
        bound_colors_[i] =
            slot != nullptr ? BoundTarget{slot->resource_id, slot->subresource} : BoundTarget{};
        targets.colors.push_back(slot != nullptr ? slot->texture : nullptr);
        targets.color_slices.push_back(
            slot != nullptr ? backend::TargetSlice{slot->first_mip, slot->first_layer,
                                                   slot->layer_count, slot->view_format}
                            : backend::TargetSlice{});
    }
    if (pDepthStencil != nullptr) {
        const auto* depth = reinterpret_cast<const Descriptor*>(pDepthStencil->ptr);
        if (depth != nullptr && depth->kind == Descriptor::Kind::DepthStencil) {
            targets.depth = depth->texture;
            targets.depth_slice = {depth->first_mip, depth->first_layer, depth->layer_count};
            target_depth_format_ = depth->view_format;
            bound_depth_ = {depth->resource_id, depth->subresource};
        } else if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_SET_RENDER_TARGETS_INVALID,
                     __func__, "the depth stencil is not a depth stencil view descriptor");
        }
    }
    stream_->commands.push_back(std::move(targets));
}

void GraphicsCommandList::ClearDepthStencilView(D3D12_CPU_DESCRIPTOR_HANDLE DepthStencilView,
                                                D3D12_CLEAR_FLAGS ClearFlags, FLOAT Depth,
                                                UINT8 Stencil, UINT NumRects,
                                                const D3D12_RECT* pRects) {
    const auto* slot = reinterpret_cast<const Descriptor*>(DepthStencilView.ptr);
    if (is_closed(__func__)) {
        return;
    }
    if (slot == nullptr || slot->kind != Descriptor::Kind::DepthStencil) {
        if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_CLEARDEPTHSTENCILVIEW_INVALID,
                     __func__, "the handle is not a depth stencil view descriptor");
        }
        return;
    }
    const uint32_t flags = ClearFlags;
    const bool clear_depth = (flags & D3D12_CLEAR_FLAG_DEPTH) != 0 &&
                             (slot->read_only & D3D12_DSV_FLAG_READ_ONLY_DEPTH) == 0;
    const bool clear_stencil = (flags & D3D12_CLEAR_FLAG_STENCIL) != 0 &&
                               has_stencil(slot->view_format) &&
                               (slot->read_only & D3D12_DSV_FLAG_READ_ONLY_STENCIL) == 0;
    if (!clear_depth && !clear_stencil) {
        return;
    }
    check_use(slot->resource_id, slot->subresource, D3D12_RESOURCE_STATE_DEPTH_WRITE, __func__,
              "clearing a depth stencil");
    // D3D12 clamps the clear value to the range of the depth buffer; NaN becomes 1.
    const float clamped = Depth < 0.0f ? 0.0f : (Depth > 1.0f ? 1.0f : Depth);
    std::vector<backend::ScissorRect> rects = rects_of(NumRects, pRects);
    if (NumRects != 0 && pRects != nullptr && rects.empty()) {
        return;
    }
    stream_->commands.push_back(
        backend::ClearDepth{slot->texture,
                            clamped != clamped ? 1.0f : clamped,
                            Stencil,
                            clear_depth,
                            clear_stencil,
                            {slot->first_mip, slot->first_layer, slot->layer_count},
                            std::move(rects)});
}

// Both textures have one mip level and one layer, so only subresource 0 exists. The resolve format
// has to match the textures, or be unspecified.
void GraphicsCommandList::ResolveSubresource(ID3D12Resource* pDstResource, UINT DstSubresource,
                                             ID3D12Resource* pSrcResource, UINT SrcSubresource,
                                             DXGI_FORMAT Format) {
    auto* destination = dynamic_cast<Resource*>(pDstResource);
    auto* source = dynamic_cast<Resource*>(pSrcResource);
    if (is_closed(__func__) || destination == nullptr || source == nullptr ||
        destination->texture() == nullptr || source->texture() == nullptr) {
        return;
    }
    check_use(destination, DstSubresource, D3D12_RESOURCE_STATE_RESOLVE_DEST, __func__,
              "resolving into a texture");
    check_use(source, SrcSubresource, D3D12_RESOURCE_STATE_RESOLVE_SOURCE, __func__,
              "resolving from a texture");
    resolve_textures(destination, source, Format, DstSubresource, SrcSubresource);
}

void GraphicsCommandList::resolve_textures(Resource* destination, Resource* source,
                                           DXGI_FORMAT Format, UINT destination_subresource,
                                           UINT source_subresource) {
    const D3D12_RESOURCE_DESC from = source->GetDesc();
    const D3D12_RESOURCE_DESC to = destination->GetDesc();
    const uint32_t format = raw(Format);
    const uint32_t from_mips = std::max<uint32_t>(from.MipLevels, 1);
    const uint32_t to_mips = std::max<uint32_t>(to.MipLevels, 1);
    if (from.SampleDesc.Count <= 1 || to.SampleDesc.Count != 1 ||
        source_subresource >= uint64_t{from_mips} * layers_of(from) ||
        destination_subresource >= uint64_t{to_mips} * layers_of(to) ||
        stored_format(from) != stored_format(to) ||
        (format != DXGI_FORMAT_UNKNOWN && format != stored_format(to))) {
        return;
    }
    const uint32_t source_mip = source_subresource % from_mips;
    const uint32_t destination_mip = destination_subresource % to_mips;
    const uint64_t source_width = std::max<uint64_t>(1, from.Width >> source_mip);
    const uint64_t destination_width = std::max<uint64_t>(1, to.Width >> destination_mip);
    const uint32_t source_height = std::max<uint32_t>(1, from.Height >> source_mip);
    const uint32_t destination_height = std::max<uint32_t>(1, to.Height >> destination_mip);
    if (source_width != destination_width || source_height != destination_height) {
        return;
    }
    // A multisampled texture has one mip, so its subresource is its slice; the target's is split.
    backend::ResolveTexture resolve{source->texture(), destination->texture()};
    resolve.source_slice = source_subresource / from_mips;
    resolve.destination_slice = destination_subresource / to_mips;
    resolve.destination_level = destination_mip;
    stream_->commands.push_back(std::move(resolve));
}

void GraphicsCommandList::BeginRenderPass(
    UINT NumRenderTargets, const D3D12_RENDER_PASS_RENDER_TARGET_DESC* pRenderTargets,
    const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC* pDepthStencil, D3D12_RENDER_PASS_FLAGS Flags) {
    if (is_closed(__func__)) {
        return;
    }
    // Access types: discard 0, preserve 1, clear 2 (beginning) or resolve 2 (ending), none 3.
    constexpr uint32_t kClear = 2;
    constexpr uint32_t kResolve = 2;
    if (in_pass_ || NumRenderTargets > 8 || (NumRenderTargets > 0 && pRenderTargets == nullptr) ||
        (raw(Flags) & ~7u) != 0) {
        if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_INVALID_DESCRIPTOR_HANDLE,
                     __func__,
                     in_pass_ ? "a render pass is already open" : "the render pass is not valid");
        }
        return;
    }
    pass_resolves_.clear();
    D3D12_CPU_DESCRIPTOR_HANDLE handles[8] = {};
    for (UINT i = 0; i < NumRenderTargets; ++i) {
        const D3D12_RENDER_PASS_RENDER_TARGET_DESC& target = pRenderTargets[i];
        handles[i] = target.cpuDescriptor;
        if (raw(target.BeginningAccess.Type) == kClear) {
            ClearRenderTargetView(handles[i], target.BeginningAccess.Clear.ClearValue.Color, 0,
                                  nullptr);
        }
        if (raw(target.EndingAccess.Type) == kResolve) {
            const auto& resolve = target.EndingAccess.Resolve;
            if (resolve.pSrcResource != nullptr && resolve.pDstResource != nullptr &&
                resolve.SubresourceCount >= 1 && resolve.pSubresourceParameters != nullptr) {
                for (UINT j = 0; j < resolve.SubresourceCount; ++j) {
                    const D3D12_RENDER_PASS_ENDING_ACCESS_RESOLVE_SUBRESOURCE_PARAMETERS& part =
                        resolve.pSubresourceParameters[j];
                    // Only whole subresources resolve.
                    if (part.DstX != 0 || part.DstY != 0) {
                        me::log("a render pass resolves only whole subresources");
                        continue;
                    }
                    pass_resolves_.push_back({resolve.pSrcResource, resolve.pDstResource,
                                              resolve.Format, part.SrcSubresource,
                                              part.DstSubresource});
                }
            } else {
                me::log("a render pass resolve needs both textures and its subresources");
            }
        }
    }
    if (pDepthStencil != nullptr) {
        const bool clear_depth = raw(pDepthStencil->DepthBeginningAccess.Type) == kClear;
        const bool clear_stencil = raw(pDepthStencil->StencilBeginningAccess.Type) == kClear;
        if (clear_depth || clear_stencil) {
            const uint32_t bits = (clear_depth ? uint32_t{D3D12_CLEAR_FLAG_DEPTH} : 0U) |
                                  (clear_stencil ? uint32_t{D3D12_CLEAR_FLAG_STENCIL} : 0U);
            D3D12_CLEAR_FLAGS which;
            std::memcpy(&which, &bits, sizeof which);
            ClearDepthStencilView(
                pDepthStencil->cpuDescriptor, which,
                pDepthStencil->DepthBeginningAccess.Clear.ClearValue.DepthStencil.Depth,
                pDepthStencil->StencilBeginningAccess.Clear.ClearValue.DepthStencil.Stencil, 0,
                nullptr);
        }
        if (raw(pDepthStencil->DepthEndingAccess.Type) == kResolve ||
            raw(pDepthStencil->StencilEndingAccess.Type) == kResolve) {
            me::log("a render pass cannot resolve depth or stencil yet");
        }
    }
    OMSetRenderTargets(NumRenderTargets, handles, FALSE,
                       pDepthStencil != nullptr ? &pDepthStencil->cpuDescriptor : nullptr);
    in_pass_ = true;
}

void GraphicsCommandList::EndRenderPass() {
    if (is_closed(__func__)) {
        return;
    }
    if (!in_pass_) {
        if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_INVALID_DESCRIPTOR_HANDLE,
                     __func__, "no render pass is open");
        }
        return;
    }
    in_pass_ = false;
    for (const PassResolve& resolve : pass_resolves_) {
        auto* source = dynamic_cast<Resource*>(resolve.source);
        auto* destination = dynamic_cast<Resource*>(resolve.destination);
        if (source != nullptr && destination != nullptr && source->texture() != nullptr &&
            destination->texture() != nullptr) {
            resolve_textures(destination, source, resolve.format, resolve.destination_subresource,
                             resolve.source_subresource);
        }
    }
    pass_resolves_.clear();
}

void GraphicsCommandList::WriteBufferImmediate(UINT Count,
                                               const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER* pParams,
                                               const D3D12_WRITEBUFFERIMMEDIATE_MODE* pModes) {
    if (is_closed(__func__) || Count == 0 || pParams == nullptr) {
        return;
    }
    for (UINT i = 0; i < Count; ++i) {
        // The write goes in order with the commands around it, whichever mode is asked for.
        if (pModes != nullptr && raw(pModes[i]) > D3D12_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT) {
            continue;
        }
        std::shared_ptr<backend::GpuBuffer> target;
        uint64_t offset = 0;
        if (pParams[i].Dest % 4 != 0 ||
            !device().resolve_address(pParams[i].Dest, &target, &offset) ||
            target->size() < offset + 4) {
            if (checking()) {
                complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_INVALID_DESCRIPTOR_HANDLE,
                         __func__, "the address is not four bytes inside a buffer");
            }
            continue;
        }
        auto staging = device().gpu().create_buffer(4);
        if (staging == nullptr) {
            continue;
        }
        std::memcpy(staging->data(), &pParams[i].Value, 4);
        stream_->commands.push_back(backend::CopyBuffer{staging, 0, target, offset, 4});
    }
}

void GraphicsCommandList::OMSetStencilRef(UINT StencilRef) {
    if (!is_closed(__func__)) {
        stream_->commands.push_back(backend::SetStencilReference{StencilRef, StencilRef});
    }
}

void GraphicsCommandList::OMSetFrontAndBackStencilRef(UINT FrontStencilRef, UINT BackStencilRef) {
    if (!is_closed(__func__)) {
        stream_->commands.push_back(backend::SetStencilReference{FrontStencilRef, BackStencilRef});
    }
}

void GraphicsCommandList::OMSetBlendFactor(const FLOAT BlendFactor[4]) {
    if (is_closed(__func__)) {
        return;
    }
    // A null pointer restores the default factor from the pipeline, which is white here.
    backend::SetBlendFactor set{{1.0f, 1.0f, 1.0f, 1.0f}};
    if (BlendFactor != nullptr) {
        std::memcpy(set.color, BlendFactor, sizeof(set.color));
    }
    stream_->commands.push_back(set);
}

void GraphicsCommandList::IASetIndexBuffer(const D3D12_INDEX_BUFFER_VIEW* pView) {
    if (is_closed(__func__)) {
        return;
    }
    if (pView == nullptr) {
        index_set_ = false; // a null view unbinds the index buffer
        return;
    }
    const uint32_t format = raw(pView->Format);
    std::shared_ptr<backend::GpuBuffer> buffer;
    uint64_t offset = 0;
    if (format != DXGI_FORMAT_R16_UINT && format != DXGI_FORMAT_R32_UINT) {
        index_set_ = false;
        if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_SET_INDEX_BUFFER_INVALID_DESC,
                     __func__,
                     "the index format " + std::to_string(format) +
                         " is not DXGI_FORMAT_R16_UINT or DXGI_FORMAT_R32_UINT");
        }
        return;
    }
    if (!device().resolve_address(pView->BufferLocation, &buffer, &offset)) {
        index_set_ = false;
        if (pView->BufferLocation != 0 && checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_SET_INDEX_BUFFER_INVALID,
                     __func__, "the view does not point into a buffer this library made");
        }
        return;
    }
    if (offset > buffer->size() || pView->SizeInBytes > buffer->size() - offset) {
        index_set_ = false;
        if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_SET_INDEX_BUFFER_INVALID_DESC,
                     __func__, "the view's SizeInBytes runs past the end of the buffer");
        }
        return;
    }
    index_set_ = true;
    index_bytes_ = pView->SizeInBytes;
    index_stride_ = format == DXGI_FORMAT_R32_UINT ? 4 : 2;
    stream_->commands.push_back(
        backend::SetIndexBuffer{std::move(buffer), offset, format == DXGI_FORMAT_R32_UINT});
}

void GraphicsCommandList::DrawIndexedInstanced(UINT IndexCountPerInstance, UINT InstanceCount,
                                               UINT StartIndexLocation, INT BaseVertexLocation,
                                               UINT StartInstanceLocation) {
    // D3D12 lets a draw or dispatch of nothing through; Metal stops the program for one.
    if (!is_closed(__func__) && IndexCountPerInstance != 0 && InstanceCount != 0) {
        check_draw(__func__, true, IndexCountPerInstance, StartIndexLocation);
        place_tables(false);
        stream_->commands.push_back(backend::DrawIndexed{IndexCountPerInstance, InstanceCount,
                                                         StartIndexLocation, BaseVertexLocation,
                                                         StartInstanceLocation});
    }
}

GraphicsCommandList::~GraphicsCommandList() {
    drop_binding_state();
}

void GraphicsCommandList::drop_set_state() {
    if (root_signature_ != nullptr) {
        root_signature_->Release();
        root_signature_ = nullptr;
    }
    if (compute_root_signature_ != nullptr) {
        compute_root_signature_->Release();
        compute_root_signature_ = nullptr;
    }
    for (DescriptorHeap* heap : heaps_) {
        heap->Release();
    }
    heaps_.clear();
    graphics_constants_.clear();
    compute_constants_.clear();
    graphics_tables_.clear();
    compute_tables_.clear();
    heaps_pending_ = false;
}

void GraphicsCommandList::drop_binding_state() {
    drop_set_state();
    tables_.clear();
    heap_bindings_.clear();
    indexes_heaps_ = false;
}

void GraphicsCommandList::SetGraphicsRootSignature(ID3D12RootSignature* pRootSignature) {
    auto* root = dynamic_cast<RootSignature*>(pRootSignature);
    if (is_closed(__func__) || root == nullptr) {
        return;
    }
    if (root != root_signature_) {
        graphics_tables_.clear();
    }
    root->AddRef();
    if (root_signature_ != nullptr) {
        root_signature_->Release();
    }
    root_signature_ = root;
    graphics_constants_.clear();
}

void GraphicsCommandList::SetDescriptorHeaps(UINT NumDescriptorHeaps,
                                             ID3D12DescriptorHeap* const* ppDescriptorHeaps) {
    if (is_closed(__func__)) {
        return;
    }
    for (DescriptorHeap* heap : heaps_) {
        heap->Release();
    }
    heaps_.clear();
    if (checking() && NumDescriptorHeaps != 0 && ppDescriptorHeaps == nullptr) {
        complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_SET_DESCRIPTOR_HEAP_INVALID,
                 __func__, "NumDescriptorHeaps is not 0 but the array is null");
    }
    uint32_t seen_types = 0;
    for (UINT i = 0; i < NumDescriptorHeaps && ppDescriptorHeaps != nullptr; ++i) {
        auto* heap = dynamic_cast<DescriptorHeap*>(ppDescriptorHeaps[i]);
        if (heap != nullptr) {
            if (checking()) {
                const D3D12_DESCRIPTOR_HEAP_DESC heap_desc = heap->GetDesc();
                const uint32_t type = raw(heap_desc.Type);
                if ((raw(heap_desc.Flags) & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) == 0 ||
                    type > D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER) {
                    complain(D3D12_MESSAGE_SEVERITY_ERROR,
                             D3D12_MESSAGE_ID_SET_DESCRIPTOR_HEAP_INVALID, __func__,
                             "heap " + std::to_string(i) +
                                 " is not a shader-visible CBV/SRV/UAV or sampler heap");
                } else if ((seen_types & (1u << type)) != 0) {
                    complain(D3D12_MESSAGE_SEVERITY_ERROR,
                             D3D12_MESSAGE_ID_SET_DESCRIPTOR_HEAP_INVALID, __func__,
                             "two heaps of the same type are set; at most one of each");
                }
                seen_types |= 1u << type;
            }
            heap->AddRef();
            heaps_.push_back(heap);
        } else if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_SET_DESCRIPTOR_HEAP_INVALID,
                     __func__,
                     "heap " + std::to_string(i) + " is null or not one this library made");
        }
    }
    heaps_pending_ = !heaps_.empty();
}

DescriptorHeap::DescriptorHeap(Device* device, const D3D12_DESCRIPTOR_HEAP_DESC& desc)
    : Child(device, IID_ID3D12DescriptorHeap), desc_(desc), slots_(desc.NumDescriptors) {
    if ((desc.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) != 0) {
        device->register_heap(this, slots_.data(), slots_.size());
    }
}

DescriptorHeap::~DescriptorHeap() {
    if ((desc_.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) != 0) {
        device().unregister_heap(slots_.data());
    }
}

std::shared_ptr<backend::GpuDescriptorSnapshot> DescriptorHeap::snapshot() {
    const std::lock_guard<std::mutex> lock(slots_mutex_);
    const uint64_t version = version_.load();
    if (snapshot_ != nullptr && snapshot_version_ == version) {
        return snapshot_;
    }
    std::vector<backend::HeapEntry> entries(slots_.size());
    for (size_t i = 0; i < slots_.size(); ++i) {
        const Descriptor& slot = slots_[i];
        backend::HeapEntry& entry = entries[i];
        switch (slot.kind) {
        case Descriptor::Kind::ShaderResource:
            if (slot.texture != nullptr) {
                entry.kind = backend::HeapEntry::Kind::Texture;
                entry.texture = slot.texture;
                entry.format = slot.view_format;
                entry.first_mip = slot.first_mip;
                entry.mip_count = slot.mip_count;
                entry.first_layer = slot.first_layer;
                entry.layer_count = slot.layer_count;
                entry.dimension = slot.dimension;
                entry.swizzle = slot.swizzle;
            } else if (slot.buffer != nullptr && slot.view_format != 0) {
                entry.kind = backend::HeapEntry::Kind::Texture;
                entry.buffer = slot.buffer;
                entry.format = slot.view_format;
                entry.dimension = 5;
                entry.offset = slot.offset;
                entry.size = slot.size;
            } else if (slot.buffer != nullptr && slot.view_format == 0) {
                entry.kind = backend::HeapEntry::Kind::Buffer;
                entry.buffer = slot.buffer;
                entry.offset = slot.offset;
                entry.size = slot.size;
            }
            break;
        case Descriptor::Kind::UnorderedAccess:
            if (slot.texture == nullptr && slot.buffer != nullptr && slot.view_format == 0) {
                entry.kind = backend::HeapEntry::Kind::WritableBuffer;
                entry.buffer = slot.buffer;
                entry.offset = slot.offset;
                entry.size = slot.size;
            } else if (slot.texture == nullptr && slot.buffer != nullptr) {
                entry.kind = backend::HeapEntry::Kind::WritableTexture;
                entry.buffer = slot.buffer;
                entry.format = slot.view_format;
                entry.dimension = 5;
                entry.offset = slot.offset;
                entry.size = slot.size;
            } else if (slot.texture != nullptr && slot.dimension <= 1) {
                entry.kind = backend::HeapEntry::Kind::WritableTexture;
                entry.dimension = slot.dimension;
                entry.layer_count = slot.layer_count;
                entry.texture = slot.texture;
                entry.format = slot.view_format;
                entry.first_mip = slot.first_mip;
                entry.mip_count = 1;
                entry.first_layer = slot.first_layer;
            }
            break;
        case Descriptor::Kind::ConstantBuffer:
            if (slot.buffer != nullptr) {
                entry.kind = backend::HeapEntry::Kind::Constant;
                entry.buffer = slot.buffer;
                entry.offset = slot.offset;
                entry.size = slot.size;
            }
            break;
        case Descriptor::Kind::Sampler:
            if (slot.sampler != nullptr) {
                entry.kind = backend::HeapEntry::Kind::Sampler;
                entry.sampler = slot.sampler;
            }
            break;
        default:
            break;
        }
    }
    snapshot_ = device().gpu().create_descriptor_snapshot(std::move(entries));
    snapshot_version_ = version;
    return snapshot_;
}

namespace {

// Bit 0 is the vertex stage, bit 1 the pixel stage, bit 2 the compute stage, bit 3 the geometry
// stage, bit 4 the amplification stage, bit 5 the hull stage and bit 6 the domain stage.
uint32_t stages_for(D3D12_SHADER_VISIBILITY visibility, bool compute) {
    const uint32_t value = raw(visibility);
    if (compute) {
        return value == D3D12_SHADER_VISIBILITY_ALL ? 4 : 0;
    }
    switch (value) {
    case D3D12_SHADER_VISIBILITY_ALL:
        return 3 | 8 | 16 | 32 | 64;
    case D3D12_SHADER_VISIBILITY_VERTEX:
        return 1;
    case D3D12_SHADER_VISIBILITY_PIXEL:
        return 2;
    case D3D12_SHADER_VISIBILITY_GEOMETRY:
        return 8;
    case D3D12_SHADER_VISIBILITY_HULL:
        return 32;
    case D3D12_SHADER_VISIBILITY_DOMAIN:
        return 64;
    case D3D12_SHADER_VISIBILITY_AMPLIFICATION:
        return 16;
    case D3D12_SHADER_VISIBILITY_MESH:
        return 1; // bound as the vertex stage, which the mesh shader takes the place of
    default:
        return 0;
    }
}

} // namespace

namespace {

// A typed buffer view as a texture command: the buffer is read as texels of the view's format.
backend::SetTexture typed_texture(uint32_t stages, uint32_t slot, const Descriptor& descriptor) {
    return {stages,
            slot,
            nullptr,
            descriptor.view_format,
            0,
            0,
            0,
            1,
            0,
            descriptor.buffer,
            descriptor.offset,
            descriptor.size};
}

} // namespace

namespace {

// The stages that can write unordered access views in a draw: the pixel shader, and the mesh
// (bit 128) and amplification (bit 256) shaders, which have their own bits because bit 1 also
// stands for the vertex buffers' slots.
uint32_t uav_stage_bits(uint32_t stages, bool compute) {
    if (compute) {
        return stages;
    }
    return (stages & 2) | ((stages & 1) != 0 ? 128u : 0u) | ((stages & 16) != 0 ? 256u : 0u);
}

// Turns a table's descriptors, as they are now, into bindings.
void read_table(const TableBinding& binding, std::vector<backend::Command>& out) {
    const uint32_t stages = binding.stages;
    const bool compute = binding.compute;
    // A compute shader's unordered access textures sit above its shader resource textures.
    const uint64_t texture_limit = compute ? kUavTextureBase : kMaxTextures;
    const Descriptor* table = binding.table;
    const size_t available = binding.available;
    uint64_t offset = 0;
    for (const D3D12_DESCRIPTOR_RANGE1& range : binding.ranges) {
        if (range.OffsetInDescriptorsFromTableStart != D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND) {
            offset = range.OffsetInDescriptorsFromTableStart;
        }
        const bool unbounded = range.NumDescriptors == UINT_MAX;
        const uint64_t count = unbounded ? texture_limit : range.NumDescriptors;
        if (range.RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SRV && range.RegisterSpace == 0 &&
            stages != 0) {
            for (uint64_t i = 0; i < count && offset + i < available; ++i) {
                const uint64_t reg = uint64_t{range.BaseShaderRegister} + i;
                const Descriptor& descriptor = table[offset + i];
                if (descriptor.kind == Descriptor::Kind::ShaderResource &&
                    descriptor.buffer != nullptr && descriptor.view_format != 0) {
                    if (reg < texture_limit) {
                        out.push_back(
                            typed_texture(stages, static_cast<uint32_t>(reg), descriptor));
                    }
                    continue;
                }
                if (descriptor.kind == Descriptor::Kind::ShaderResource &&
                    descriptor.buffer != nullptr && reg < kBufferViewRegisters) {
                    out.push_back(backend::SetConstantBuffer{
                        stages, static_cast<uint32_t>(kBufferViewSlot + reg), descriptor.buffer,
                        descriptor.offset});
                    continue;
                }
                if (descriptor.kind != Descriptor::Kind::ShaderResource ||
                    descriptor.texture == nullptr || reg >= texture_limit) {
                    continue;
                }
                out.push_back(backend::SetTexture{
                    stages, static_cast<uint32_t>(reg), descriptor.texture, descriptor.view_format,
                    descriptor.first_mip, descriptor.mip_count, descriptor.first_layer,
                    descriptor.layer_count, descriptor.dimension, nullptr, 0, 0,
                    descriptor.swizzle});
            }
        }
        if (range.RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_CBV && range.RegisterSpace == 0 &&
            stages != 0) {
            for (uint64_t i = 0; i < count && offset + i < available; ++i) {
                const uint64_t reg = uint64_t{range.BaseShaderRegister} + i;
                const Descriptor& descriptor = table[offset + i];
                if (descriptor.kind != Descriptor::Kind::ConstantBuffer ||
                    descriptor.buffer == nullptr || reg >= kMaxConstantBuffers) {
                    continue;
                }
                out.push_back(backend::SetConstantBuffer{
                    stages, static_cast<uint32_t>(kConstantBufferBase + reg), descriptor.buffer,
                    descriptor.offset});
            }
        }
        if (range.RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER && range.RegisterSpace == 0 &&
            stages != 0) {
            for (uint64_t i = 0; i < count && offset + i < available; ++i) {
                const uint64_t reg = uint64_t{range.BaseShaderRegister} + i;
                const Descriptor& descriptor = table[offset + i];
                if (descriptor.kind != Descriptor::Kind::Sampler || descriptor.sampler == nullptr ||
                    reg >= kMaxSamplers) {
                    continue;
                }
                out.push_back(
                    backend::SetSampler{stages, static_cast<uint32_t>(reg), descriptor.sampler});
            }
        }
        // Compute and pixel shaders write unordered access views.
        const uint32_t uav_stages = uav_stage_bits(stages, compute);
        if (range.RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_UAV && range.RegisterSpace == 0 &&
            uav_stages != 0) {
            for (uint64_t i = 0; i < count && offset + i < available; ++i) {
                const uint64_t reg = uint64_t{range.BaseShaderRegister} + i;
                const Descriptor& descriptor = table[offset + i];
                if (descriptor.kind == Descriptor::Kind::UnorderedAccess &&
                    descriptor.texture != nullptr && reg < kMaxUavTextures) {
                    out.push_back(backend::SetTexture{
                        uav_stages, static_cast<uint32_t>(kUavTextureBase + reg),
                        descriptor.texture, 0, descriptor.first_mip, descriptor.mip_count,
                        descriptor.first_layer, descriptor.layer_count, descriptor.dimension,
                        nullptr, 0, 0});
                    continue;
                }
                if (descriptor.kind == Descriptor::Kind::UnorderedAccess &&
                    descriptor.buffer != nullptr && descriptor.view_format != 0) {
                    if (reg < kMaxUavTextures) {
                        out.push_back(typed_texture(
                            uav_stages, static_cast<uint32_t>(kUavTextureBase + reg), descriptor));
                    }
                    continue;
                }
                if (descriptor.kind != Descriptor::Kind::UnorderedAccess ||
                    descriptor.buffer == nullptr || reg >= kMaxUnorderedAccessViews) {
                    continue;
                }
                out.push_back(backend::SetConstantBuffer{
                    uav_stages, static_cast<uint32_t>(reg), descriptor.buffer, descriptor.offset,
                    descriptor.counter, descriptor.counter_offset});
            }
        }
        if (unbounded) {
            break;
        }
        offset += range.NumDescriptors;
    }
}

} // namespace

std::shared_ptr<const backend::CommandStream> GraphicsCommandList::submission() const {
    if (tables_.empty() && heap_bindings_.empty()) {
        return stream_;
    }
    // The recorded commands are shared, not copied; only what the tables turn into is new.
    auto out = std::make_shared<backend::CommandStream>();
    out->base = stream_;
    out->has_timestamps = stream_->has_timestamps;
    out->insertions.reserve(tables_.size());
    for (const TableBinding& binding : tables_) {
        backend::Insertion insertion;
        insertion.position = binding.position;
        // A table turns into one command per descriptor it reads, at most. Reserving for that
        // keeps the list from growing by repeated reallocation, which moves every command in it.
        // The estimate is capped so a huge range cannot make a list reserve huge memory.
        constexpr size_t kMostPerTable = 1024;
        size_t expected = 0;
        for (const D3D12_DESCRIPTOR_RANGE1& range : binding.ranges) {
            expected += std::min<size_t>(range.NumDescriptors, binding.available);
        }
        insertion.commands.reserve(std::min(expected, kMostPerTable));
        read_table(binding, insertion.commands);
        out->insertions.push_back(std::move(insertion));
    }
    // The arrays for shaders that index the heaps, made from the heaps as they are now. At the
    // same position they go first.
    for (const HeapBinding& binding : heap_bindings_) {
        backend::Insertion insertion;
        insertion.position = binding.position;
        backend::SetDescriptorHeaps set;
        if (binding.resources != nullptr) {
            set.resources = binding.resources->snapshot();
        }
        if (binding.samplers != nullptr) {
            set.samplers = binding.samplers->snapshot();
        }
        insertion.commands.push_back(std::move(set));
        out->insertions.push_back(std::move(insertion));
    }
    std::stable_sort(out->insertions.begin(), out->insertions.end(),
                     [](const backend::Insertion& a, const backend::Insertion& b) {
                         return a.position < b.position;
                     });
    return out;
}

void GraphicsCommandList::place_heaps() {
    if (!heaps_pending_ || !indexes_heaps_) {
        return;
    }
    heaps_pending_ = false;
    HeapBinding binding;
    binding.position = stream_->commands.size();
    for (DescriptorHeap* heap : heaps_) {
        const D3D12_DESCRIPTOR_HEAP_DESC desc = heap->GetDesc();
        auto& target = raw(desc.Type) == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER ? binding.samplers
                                                                            : binding.resources;
        heap->AddRef();
        target =
            std::shared_ptr<DescriptorHeap>(heap, [](DescriptorHeap* held) { held->Release(); });
    }
    heap_bindings_.push_back(std::move(binding));
}

void GraphicsCommandList::place_tables(bool compute, bool closing) {
    if (!closing) {
        indexes_heaps_ = indexes_heaps_ || pipeline_.uses_heaps;
        place_heaps(); // only a draw or dispatch needs the descriptor heaps' arrays
    }
    auto& pending = compute ? compute_tables_ : graphics_tables_;
    for (auto& [index, binding] : pending) {
        binding.position = stream_->commands.size();
        tables_.push_back(std::move(binding));
    }
    pending.clear();
}

void GraphicsCommandList::bind_table(const RootSignature* root_signature, bool compute,
                                     UINT RootParameterIndex,
                                     D3D12_GPU_DESCRIPTOR_HANDLE BaseDescriptor) {
    const char* api = compute ? "SetComputeRootDescriptorTable" : "SetGraphicsRootDescriptorTable";
    if (is_closed(api)) {
        return;
    }
    if (root_signature == nullptr ||
        RootParameterIndex >= root_signature->model().parameters.size()) {
        if (checking()) {
            complain(
                D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_SET_DESCRIPTOR_TABLE_INVALID, api,
                root_signature == nullptr
                    ? "no root signature is set"
                    : "root parameter " + std::to_string(RootParameterIndex) + " does not exist");
        }
        return;
    }
    const RootParameter& parameter = root_signature->model().parameters[RootParameterIndex];
    if (parameter.type != D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
        if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_SET_DESCRIPTOR_TABLE_INVALID,
                     api,
                     "root parameter " + std::to_string(RootParameterIndex) +
                         " is not a descriptor table");
        }
        return;
    }

    // The handle has to point into a heap that was set on this list; anything else is ignored.
    for (DescriptorHeap* heap : heaps_) {
        size_t available = 0;
        const Descriptor* table = heap->slot_at(BaseDescriptor.ptr, &available);
        if (table == nullptr) {
            continue;
        }
        heap->AddRef();
        TableBinding binding;
        binding.ranges = parameter.ranges;
        binding.stages = stages_for(parameter.visibility, compute);
        binding.compute = compute;
        binding.heap =
            std::shared_ptr<DescriptorHeap>(heap, [](DescriptorHeap* held) { held->Release(); });
        binding.table = table;
        binding.available = available;
        (compute ? compute_tables_ : graphics_tables_)[RootParameterIndex] = std::move(binding);
        return;
    }
    if (checking()) {
        complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_SET_DESCRIPTOR_TABLE_INVALID, api,
                 "the handle for root parameter " + std::to_string(RootParameterIndex) +
                     " does not point into a descriptor heap set on this list with "
                     "SetDescriptorHeaps");
    }
}

void GraphicsCommandList::SetGraphicsRootDescriptorTable(
    UINT RootParameterIndex, D3D12_GPU_DESCRIPTOR_HANDLE BaseDescriptor) {
    bind_table(root_signature_, false, RootParameterIndex, BaseDescriptor);
}

void GraphicsCommandList::SetComputeRootDescriptorTable(
    UINT RootParameterIndex, D3D12_GPU_DESCRIPTOR_HANDLE BaseDescriptor) {
    bind_table(compute_root_signature_, true, RootParameterIndex, BaseDescriptor);
}

void GraphicsCommandList::bind_root_view(const RootSignature* root_signature, bool compute,
                                         D3D12_ROOT_PARAMETER_TYPE type, UINT RootParameterIndex,
                                         D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) {
    const D3D12_MESSAGE_ID view_id = type == D3D12_ROOT_PARAMETER_TYPE_CBV
                                         ? D3D12_MESSAGE_ID_SET_ROOT_CONSTANT_BUFFER_VIEW_INVALID
                                     : type == D3D12_ROOT_PARAMETER_TYPE_SRV
                                         ? D3D12_MESSAGE_ID_SET_ROOT_SHADER_RESOURCE_VIEW_INVALID
                                         : D3D12_MESSAGE_ID_SET_ROOT_UNORDERED_ACCESS_VIEW_INVALID;
    const char* api = compute ? "SetComputeRootView" : "SetGraphicsRootView";
    if (is_closed(api)) {
        return;
    }
    if (root_signature == nullptr ||
        RootParameterIndex >= root_signature->model().parameters.size()) {
        if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR, view_id, api,
                     root_signature == nullptr
                         ? "no root signature is set"
                         : "root parameter " + std::to_string(RootParameterIndex) +
                               " does not exist");
        }
        return;
    }
    const RootParameter& parameter = root_signature->model().parameters[RootParameterIndex];
    // Unordered access views are for compute, pixel, mesh and amplification shaders, where register
    // uN is buffer slot N.
    const uint32_t visible = stages_for(parameter.visibility, compute);
    const uint32_t stages =
        type == D3D12_ROOT_PARAMETER_TYPE_UAV ? uav_stage_bits(visible, compute) : visible;
    const uint32_t reg = parameter.descriptor.ShaderRegister;
    // Constant buffers keep their slots; buffer views go to the shader resource slots.
    uint32_t slot = 0;
    bool in_range = false;
    switch (type) {
    case D3D12_ROOT_PARAMETER_TYPE_CBV:
        slot = kConstantBufferBase + reg;
        in_range = reg < kMaxConstantBuffers;
        break;
    case D3D12_ROOT_PARAMETER_TYPE_SRV:
        slot = kBufferViewSlot + reg;
        in_range = reg < kBufferViewRegisters;
        break;
    case D3D12_ROOT_PARAMETER_TYPE_UAV:
        slot = reg;
        in_range = reg < kMaxUnorderedAccessViews;
        break;
    default:
        break;
    }
    if (parameter.type != type || parameter.descriptor.RegisterSpace != 0 || !in_range ||
        stages == 0) {
        if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR, view_id, api,
                     parameter.type != type
                         ? "root parameter " + std::to_string(RootParameterIndex) +
                               " is not of the type this call sets"
                         : "root parameter " + std::to_string(RootParameterIndex) +
                               " uses a register space, register or shader visibility this "
                               "library does not support");
        }
        return;
    }
    std::shared_ptr<backend::GpuBuffer> buffer;
    uint64_t offset = 0;
    if (device().resolve_address(BufferLocation, &buffer, &offset)) {
        stream_->commands.push_back(
            backend::SetConstantBuffer{stages, slot, std::move(buffer), offset});
    } else if (checking()) {
        complain(D3D12_MESSAGE_SEVERITY_ERROR, view_id, api,
                 "the address does not point into a buffer this library made");
    }
}

// Root constants live in a shadow copy per parameter, so a partial update keeps the other values.
// The whole block is bound as bytes at the slot of the constant buffer register it stands for.
void GraphicsCommandList::set_root_constants(const RootSignature* root_signature, bool compute,
                                             UINT RootParameterIndex, UINT count, const void* data,
                                             UINT offset) {
    const char* api = compute ? "SetComputeRoot32BitConstants" : "SetGraphicsRoot32BitConstants";
    if (is_closed(api)) {
        return;
    }
    if (root_signature == nullptr || data == nullptr ||
        RootParameterIndex >= root_signature->model().parameters.size()) {
        if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_SET_ROOT_CONSTANT_INVALID, api,
                     root_signature == nullptr ? "no root signature is set"
                     : data == nullptr ? "the data pointer is null"
                                       : "root parameter " + std::to_string(RootParameterIndex) +
                                             " does not exist");
        }
        return;
    }
    const RootParameter& parameter = root_signature->model().parameters[RootParameterIndex];
    const uint32_t stages = stages_for(parameter.visibility, compute);
    const uint32_t size = parameter.constants.Num32BitValues;
    if (parameter.type != D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS ||
        parameter.constants.RegisterSpace != 0 ||
        parameter.constants.ShaderRegister >= kMaxConstantBuffers || stages == 0 || size == 0 ||
        offset > size || count > size - offset) {
        if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_SET_ROOT_CONSTANT_INVALID, api,
                     parameter.type != D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS
                         ? "root parameter " + std::to_string(RootParameterIndex) +
                               " is not a block of 32-bit constants"
                         : "setting " + std::to_string(count) + " values at offset " +
                               std::to_string(offset) + " does not fit the " +
                               std::to_string(size) + " the parameter holds");
        }
        return;
    }
    auto& values = (compute ? compute_constants_ : graphics_constants_)[RootParameterIndex];
    values.resize(size, 0);
    std::memcpy(values.data() + offset, data, size_t{count} * sizeof(uint32_t));

    backend::SetConstantBytes bytes{
        stages, kConstantBufferBase + parameter.constants.ShaderRegister, {}};
    bytes.data.assign(((size_t{size} * 4 + 15) / 16) * 16, 0);
    std::memcpy(bytes.data.data(), values.data(), size_t{size} * sizeof(uint32_t));
    stream_->commands.push_back(std::move(bytes));
}

void GraphicsCommandList::SetGraphicsRootConstantBufferView(
    UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) {
    bind_root_view(root_signature_, false, D3D12_ROOT_PARAMETER_TYPE_CBV, RootParameterIndex,
                   BufferLocation);
}

void GraphicsCommandList::SetComputeRootConstantBufferView(
    UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) {
    bind_root_view(compute_root_signature_, true, D3D12_ROOT_PARAMETER_TYPE_CBV, RootParameterIndex,
                   BufferLocation);
}

void GraphicsCommandList::SetGraphicsRootShaderResourceView(
    UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) {
    bind_root_view(root_signature_, false, D3D12_ROOT_PARAMETER_TYPE_SRV, RootParameterIndex,
                   BufferLocation);
}

void GraphicsCommandList::SetComputeRootShaderResourceView(
    UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) {
    bind_root_view(compute_root_signature_, true, D3D12_ROOT_PARAMETER_TYPE_SRV, RootParameterIndex,
                   BufferLocation);
}

void GraphicsCommandList::SetGraphicsRootUnorderedAccessView(
    UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) {
    bind_root_view(root_signature_, false, D3D12_ROOT_PARAMETER_TYPE_UAV, RootParameterIndex,
                   BufferLocation);
}

void GraphicsCommandList::SetComputeRootUnorderedAccessView(
    UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) {
    bind_root_view(compute_root_signature_, true, D3D12_ROOT_PARAMETER_TYPE_UAV, RootParameterIndex,
                   BufferLocation);
}

void GraphicsCommandList::SetGraphicsRoot32BitConstant(UINT RootParameterIndex, UINT SrcData,
                                                       UINT DestOffsetIn32BitValues) {
    set_root_constants(root_signature_, false, RootParameterIndex, 1, &SrcData,
                       DestOffsetIn32BitValues);
}

void GraphicsCommandList::SetComputeRoot32BitConstant(UINT RootParameterIndex, UINT SrcData,
                                                      UINT DestOffsetIn32BitValues) {
    set_root_constants(compute_root_signature_, true, RootParameterIndex, 1, &SrcData,
                       DestOffsetIn32BitValues);
}

void GraphicsCommandList::SetGraphicsRoot32BitConstants(UINT RootParameterIndex,
                                                        UINT Num32BitValuesToSet,
                                                        const void* pSrcData,
                                                        UINT DestOffsetIn32BitValues) {
    set_root_constants(root_signature_, false, RootParameterIndex, Num32BitValuesToSet, pSrcData,
                       DestOffsetIn32BitValues);
}

void GraphicsCommandList::SetComputeRoot32BitConstants(UINT RootParameterIndex,
                                                       UINT Num32BitValuesToSet,
                                                       const void* pSrcData,
                                                       UINT DestOffsetIn32BitValues) {
    set_root_constants(compute_root_signature_, true, RootParameterIndex, Num32BitValuesToSet,
                       pSrcData, DestOffsetIn32BitValues);
}

void GraphicsCommandList::SetComputeRootSignature(ID3D12RootSignature* pRootSignature) {
    auto* root = dynamic_cast<RootSignature*>(pRootSignature);
    if (is_closed(__func__) || root == nullptr) {
        return;
    }
    if (root != compute_root_signature_) {
        compute_tables_.clear();
    }
    root->AddRef();
    if (compute_root_signature_ != nullptr) {
        compute_root_signature_->Release();
    }
    compute_root_signature_ = root;
    compute_constants_.clear();
}

void GraphicsCommandList::Dispatch(UINT ThreadGroupCountX, UINT ThreadGroupCountY,
                                   UINT ThreadGroupCountZ) {
    if (!is_closed(__func__) && ThreadGroupCountX != 0 && ThreadGroupCountY != 0 &&
        ThreadGroupCountZ != 0) {
        if (oversized_dispatch(__func__, ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ)) {
            return;
        }
        check_dispatch(__func__);
        place_tables(true);
        stream_->commands.push_back(
            backend::Dispatch{ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ});
    }
}

void GraphicsCommandList::SetViewInstanceMask(UINT Mask) {
    if (!is_closed(__func__)) {
        stream_->commands.push_back(backend::SetViewInstanceMask{Mask});
    }
}

void GraphicsCommandList::SOSetTargets(UINT StartSlot, UINT NumViews,
                                       const D3D12_STREAM_OUTPUT_BUFFER_VIEW* pViews) {
    if (is_closed(__func__)) {
        return;
    }
    if (StartSlot >= 4 || NumViews > 4 - StartSlot || (NumViews != 0 && pViews == nullptr)) {
        if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR,
                     D3D12_MESSAGE_ID_SET_STREAM_OUTPUT_BUFFERS_INVALID, __func__,
                     "the slots are not within the four stream output slots");
        }
        return;
    }
    backend::SetStreamOutputTargets set;
    set.first_slot = StartSlot;
    for (UINT i = 0; i < NumViews; ++i) {
        backend::StreamOutputTarget target;
        // A view with no address unbinds its slot.
        if (pViews[i].BufferLocation != 0) {
            if (!device().resolve_address(pViews[i].BufferLocation, &target.buffer,
                                          &target.offset)) {
                if (checking()) {
                    complain(D3D12_MESSAGE_SEVERITY_ERROR,
                             D3D12_MESSAGE_ID_SET_STREAM_OUTPUT_BUFFERS_INVALID, __func__,
                             "the address does not point into a buffer this library made");
                }
                return;
            }
            target.size = pViews[i].SizeInBytes;
            if (pViews[i].BufferFilledSizeLocation != 0 &&
                !device().resolve_address(pViews[i].BufferFilledSizeLocation, &target.filled,
                                          &target.filled_offset)) {
                if (checking()) {
                    complain(D3D12_MESSAGE_SEVERITY_ERROR,
                             D3D12_MESSAGE_ID_SET_STREAM_OUTPUT_BUFFERS_INVALID, __func__,
                             "the filled size address does not point into a buffer this "
                             "library made");
                }
                return;
            }
        }
        set.targets.push_back(std::move(target));
    }
    stream_->commands.push_back(std::move(set));
}

void GraphicsCommandList::DispatchMesh(UINT ThreadGroupCountX, UINT ThreadGroupCountY,
                                       UINT ThreadGroupCountZ) {
    if (!is_closed(__func__) && ThreadGroupCountX != 0 && ThreadGroupCountY != 0 &&
        ThreadGroupCountZ != 0) {
        if (oversized_dispatch(__func__, ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ)) {
            return;
        }
        place_tables(false);
        stream_->commands.push_back(
            backend::DispatchMesh{ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ});
    }
}

void GraphicsCommandList::SetPipelineState(ID3D12PipelineState* pPipelineState) {
    auto* state = dynamic_cast<PipelineState*>(pPipelineState);
    if (is_closed(__func__)) {
        return;
    }
    if (state == nullptr) {
        if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_PIPELINE_STATE_TYPE_MISMATCH,
                     __func__, "the pipeline state is null or not one this library made");
        }
        return;
    }
    pipeline_ = state->traits();
    pipeline_set_ = true;
    ray_addresses_ = false;
    stream_->commands.push_back(backend::SetPipeline{state->pipeline()});
}

void GraphicsCommandList::RSSetViewports(UINT NumViewports, const D3D12_VIEWPORT* pViewports) {
    if (is_closed(__func__) || NumViewports == 0 || pViewports == nullptr) {
        return;
    }
    const D3D12_VIEWPORT& v = pViewports[0];
    backend::SetViewport set{v.TopLeftX, v.TopLeftY, v.Width, v.Height, v.MinDepth, v.MaxDepth};
    const UINT count =
        std::min<UINT>(NumViewports, D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE);
    for (UINT i = 1; i < count; ++i) {
        const D3D12_VIEWPORT& next = pViewports[i];
        set.more.push_back(
            {next.TopLeftX, next.TopLeftY, next.Width, next.Height, next.MinDepth, next.MaxDepth});
    }
    stream_->commands.push_back(std::move(set));
}

void GraphicsCommandList::RSSetScissorRects(UINT NumRects, const D3D12_RECT* pRects) {
    if (is_closed(__func__) || NumRects == 0 || pRects == nullptr) {
        return;
    }
    const D3D12_RECT& r = pRects[0];
    scissor_set_ = true;
    scissor_empty_ = r.right <= r.left || r.bottom <= r.top;
    // A rectangle that is backwards covers nothing.
    const auto rect_of = [](const D3D12_RECT& from) {
        return backend::ScissorRect{
            static_cast<uint32_t>(std::max<LONG>(from.left, 0)),
            static_cast<uint32_t>(std::max<LONG>(from.top, 0)),
            static_cast<uint32_t>(std::max<LONG>(from.right - std::max<LONG>(from.left, 0), 0)),
            static_cast<uint32_t>(std::max<LONG>(from.bottom - std::max<LONG>(from.top, 0), 0))};
    };
    const backend::ScissorRect first = rect_of(r);
    backend::SetScissor set{first.x, first.y, first.width, first.height};
    const UINT count =
        std::min<UINT>(NumRects, D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE);
    for (UINT i = 1; i < count; ++i) {
        set.more.push_back(rect_of(pRects[i]));
    }
    stream_->commands.push_back(std::move(set));
}

// Everything the list has been told is forgotten, and recording goes on. Bundles may not call it.
void GraphicsCommandList::ClearState(ID3D12PipelineState* pPipelineState) {
    if (is_closed(__func__) || type_ == D3D12_COMMAND_LIST_TYPE_BUNDLE) {
        return;
    }
    forget_checked_state();
    // Tables already placed in front of earlier draws stay.
    drop_set_state();
    stream_->commands.push_back(backend::ResetState{});
    if (pPipelineState != nullptr) {
        SetPipelineState(pPipelineState);
    }
}

void GraphicsCommandList::IASetPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY PrimitiveTopology) {
    if (!is_closed(__func__)) {
        topology_ = static_cast<uint32_t>(PrimitiveTopology);
        stream_->commands.push_back(backend::SetTopology{static_cast<uint32_t>(PrimitiveTopology)});
    }
}

void GraphicsCommandList::IASetVertexBuffers(UINT StartSlot, UINT NumViews,
                                             const D3D12_VERTEX_BUFFER_VIEW* pViews) {
    if (is_closed(__func__)) {
        return;
    }
    if (pViews == nullptr && NumViews != 0 && checking()) {
        complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_SET_VERTEX_BUFFERS_INVALID,
                 __func__, "NumViews is " + std::to_string(NumViews) + " but pViews is null");
    }
    // D3D12 has 32 vertex buffer slots; a range past them is invalid as a whole.
    if (StartSlot > 32 || NumViews > 32 - StartSlot) {
        if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_SET_VERTEX_BUFFERS_INVALID,
                     __func__, "the views do not fit in the 32 vertex buffer slots");
        }
        return;
    }
    for (UINT i = 0; i < NumViews; ++i) {
        std::shared_ptr<backend::GpuBuffer> buffer;
        uint64_t offset = 0;
        const uint64_t slot_bit = StartSlot + i < 32 ? uint64_t{1} << (StartSlot + i) : 0;
        if (pViews != nullptr &&
            device().resolve_address(pViews[i].BufferLocation, &buffer, &offset)) {
            vertex_buffers_ |= static_cast<uint32_t>(slot_bit);
            stream_->commands.push_back(backend::SetVertexBuffer{StartSlot + i, std::move(buffer),
                                                                 offset, pViews[i].StrideInBytes});
        } else {
            vertex_buffers_ &= ~static_cast<uint32_t>(slot_bit);
            if (pViews != nullptr && pViews[i].BufferLocation != 0 && checking()) {
                complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_SET_VERTEX_BUFFERS_INVALID,
                         __func__,
                         "view " + std::to_string(i) +
                             " does not point into a buffer this library made");
            }
        }
    }
}

void GraphicsCommandList::DrawInstanced(UINT VertexCountPerInstance, UINT InstanceCount,
                                        UINT StartVertexLocation, UINT StartInstanceLocation) {
    if (!is_closed(__func__) && VertexCountPerInstance != 0 && InstanceCount != 0) {
        check_draw(__func__, false, 0, 0);
        place_tables(false);
        stream_->commands.push_back(backend::Draw{VertexCountPerInstance, InstanceCount,
                                                  StartVertexLocation, StartInstanceLocation});
    }
}

Resource::Resource(Device* device, const D3D12_RESOURCE_DESC& desc,
                   std::shared_ptr<backend::GpuBuffer> buffer)
    : Child(device, IID_ID3D12Resource), desc_(desc), buffer_(std::move(buffer)) {
    va_ = this->device().register_buffer(buffer_);
}

uint64_t Resource::next_id() {
    static std::atomic<uint64_t> counter{1};
    return counter.fetch_add(1);
}

UINT Resource::subresource_limit() const {
    if (desc_.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
        return 1;
    }
    const UINT layers =
        desc_.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1u : desc_.DepthOrArraySize;
    uint64_t count = uint64_t{desc_.MipLevels} * layers;
    switch (desc_.Format) {
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
        count *= 2;
        break;
    default:
        break;
    }
    return static_cast<UINT>(std::min<uint64_t>(count, UINT32_MAX));
}

void Resource::on_named(const std::string& name) {
    if (buffer_ != nullptr) {
        buffer_->set_label(name);
    }
    if (texture_ != nullptr) {
        texture_->set_label(name);
    }
}

Resource::~Resource() {
    if (va_ != 0) {
        device().unregister_buffer(va_);
    }
}

HRESULT Resource::Map(UINT Subresource, const D3D12_RANGE* pReadRange, void** ppData) {
    if (buffer_ == nullptr) {
        return E_NOTIMPL;
    }
    if (Subresource != 0) {
        return E_INVALIDARG;
    }
    // The read range is what the program will read; it has to be a range inside the buffer.
    if (pReadRange != nullptr &&
        (pReadRange->Begin > pReadRange->End || pReadRange->End > buffer_->size())) {
        return E_INVALIDARG;
    }
    // The memory is shared with the GPU, so nothing has to be fetched. Mapping for no data
    // (ppData null) is allowed and only checks the arguments.
    if (ppData != nullptr) {
        *ppData = buffer_->data();
    }
    return S_OK;
}

void Resource::Unmap(UINT, const D3D12_RANGE*) {}

void GraphicsCommandList::CopyBufferRegion(ID3D12Resource* pDstBuffer, UINT64 DstOffset,
                                           ID3D12Resource* pSrcBuffer, UINT64 SrcOffset,
                                           UINT64 NumBytes) {
    auto* destination = dynamic_cast<Resource*>(pDstBuffer);
    auto* source = dynamic_cast<Resource*>(pSrcBuffer);
    if (is_closed(__func__)) {
        return;
    }
    if (checking() && (destination == nullptr || destination->buffer() == nullptr)) {
        complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_COPYBUFFERREGION_NULLDST, __func__,
                 "the destination is null or not a buffer");
    }
    if (checking() && (source == nullptr || source->buffer() == nullptr)) {
        complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_COPYBUFFERREGION_NULLSRC, __func__,
                 "the source is null or not a buffer");
    }
    if (destination == nullptr || source == nullptr || destination->buffer() == nullptr ||
        source->buffer() == nullptr || NumBytes == 0) {
        return;
    }
    check_use(destination, 0, D3D12_RESOURCE_STATE_COPY_DEST, __func__, "copying into a buffer");
    check_use(source, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, __func__, "copying from a buffer");
    // Compare against what remains, so a huge offset cannot overflow the sum.
    const uint64_t source_size = source->buffer()->size();
    const uint64_t destination_size = destination->buffer()->size();
    if (SrcOffset > source_size || NumBytes > source_size - SrcOffset ||
        DstOffset > destination_size || NumBytes > destination_size - DstOffset) {
        if (checking()) {
            const bool dst_bad =
                DstOffset > destination_size || NumBytes > destination_size - DstOffset;
            complain(D3D12_MESSAGE_SEVERITY_ERROR,
                     dst_bad ? D3D12_MESSAGE_ID_COPYBUFFERREGION_DSTRANGEOUTOFBOUNDS
                             : D3D12_MESSAGE_ID_COPYBUFFERREGION_SRCRANGEOUTOFBOUNDS,
                     __func__,
                     std::string("copying ") + std::to_string(NumBytes) +
                         " bytes runs past the end of the " + (dst_bad ? "destination" : "source") +
                         " buffer; nothing is copied");
        }
        return;
    }
    // A copy inside one buffer may not overlap itself.
    if (source->buffer() == destination->buffer() && SrcOffset < DstOffset + NumBytes &&
        DstOffset < SrcOffset + NumBytes) {
        if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR,
                     D3D12_MESSAGE_ID_COPYBUFFERREGION_INVALID_SRC_RESOURCE, __func__,
                     "the source and destination ranges overlap in the same buffer; nothing is "
                     "copied");
        }
        return;
    }
    stream_->commands.push_back(backend::CopyBuffer{source->buffer(), SrcOffset,
                                                    destination->buffer(), DstOffset, NumBytes});
}

// Only buffer to texture copies exist so far. The checks below mirror the D3D12 rules and ignore a
// copy that breaks one, rather than hand Metal a region it would reject.
// Reads a region of one subresource into a buffer laid out by a placed footprint, under the same
// alignment and size rules as the copy the other way. Anything that breaks them is ignored.
void GraphicsCommandList::copy_texture_to_buffer(const D3D12_TEXTURE_COPY_LOCATION& dst,
                                                 const D3D12_TEXTURE_COPY_LOCATION& src,
                                                 const D3D12_BOX* pBox) {
    auto* target = dynamic_cast<Resource*>(dst.pResource);
    auto* texture = dynamic_cast<Resource*>(src.pResource);
    if (target == nullptr || texture == nullptr || target->buffer() == nullptr ||
        texture->texture() == nullptr) {
        return;
    }
    const D3D12_RESOURCE_DESC desc = texture->GetDesc();
    const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& placed = dst.PlacedFootprint;
    const uint32_t format = stored_format(desc);
    FormatInfo info;
    // Depth and stencil textures need Metal's depth blit options, which are not wired up yet.
    if (desc.SampleDesc.Count != 1 ||
        storage_format(raw(placed.Footprint.Format), is_depth_format(format)) != format ||
        is_depth_format(format) || !format_info(format, &info)) {
        return;
    }
    const uint32_t mips = desc.MipLevels;
    if (src.SubresourceIndex >= uint64_t{mips} * layers_of(desc)) {
        return;
    }
    const uint32_t mip = src.SubresourceIndex % mips;
    const uint32_t layer = src.SubresourceIndex / mips;
    const uint32_t mip_width = static_cast<uint32_t>(std::max<uint64_t>(1, desc.Width >> mip));
    const uint32_t mip_height = std::max<uint32_t>(1, desc.Height >> mip);
    const uint32_t mip_depth = depth_at(desc, mip);
    D3D12_BOX box = {0, 0, 0, mip_width, mip_height, mip_depth};
    if (pBox != nullptr) {
        box = *pBox;
    }
    if (box.right <= box.left || box.bottom <= box.top || box.back <= box.front ||
        box.back > mip_depth || box.right > mip_width || box.bottom > mip_height) {
        return;
    }
    const uint32_t slices = box.back - box.front;
    const uint64_t width = box.right - box.left;
    const uint64_t height = box.bottom - box.top;
    const bool aligned = box.left % info.block_width == 0 && box.top % info.block_height == 0 &&
                         (width % info.block_width == 0 || box.right == mip_width) &&
                         (height % info.block_height == 0 || box.bottom == mip_height);
    if (!aligned) {
        return;
    }
    const uint64_t row_bytes =
        (width + info.block_width - 1) / info.block_width * info.bytes_per_block;
    const uint64_t rows = (height + info.block_height - 1) / info.block_height;
    const uint64_t pitch = placed.Footprint.RowPitch;
    const uint64_t buffer_size = target->buffer()->size();
    // The slices of a volume lie one footprint height apart.
    const uint64_t image_rows = std::max<uint64_t>(
        rows, (uint64_t{placed.Footprint.Height} + info.block_height - 1) / info.block_height);
    if (pitch < row_bytes || pitch % D3D12_TEXTURE_DATA_PITCH_ALIGNMENT != 0 ||
        placed.Offset % D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT != 0 ||
        placed.Offset > buffer_size ||
        saturating_add(saturating_mul(saturating_mul(slices - 1, image_rows), pitch),
                       (rows - 1) * pitch + row_bytes) > buffer_size - placed.Offset) {
        return;
    }
    stream_->commands.push_back(backend::CopyTextureToBuffer{
        texture->texture(), mip, layer, box.left, box.top, box.front, static_cast<uint32_t>(width),
        static_cast<uint32_t>(height), slices, target->buffer(), placed.Offset,
        static_cast<uint32_t>(pitch), static_cast<uint32_t>(rows),
        static_cast<uint32_t>(image_rows)});
}

// Copies one region between two textures of the same format. The region has to lie inside both
// subresources and follow the block rules, or it is ignored.
void GraphicsCommandList::copy_texture_to_texture(const D3D12_TEXTURE_COPY_LOCATION& dst,
                                                  UINT dst_x, UINT dst_y, UINT dst_z,
                                                  const D3D12_TEXTURE_COPY_LOCATION& src,
                                                  const D3D12_BOX* pBox) {
    auto* target = dynamic_cast<Resource*>(dst.pResource);
    auto* source = dynamic_cast<Resource*>(src.pResource);
    if (target == nullptr || source == nullptr || target->texture() == nullptr ||
        source->texture() == nullptr ||
        (target == source && dst.SubresourceIndex == src.SubresourceIndex)) {
        return; // D3D12 forbids a copy within one subresource
    }
    const D3D12_RESOURCE_DESC to = target->GetDesc();
    const D3D12_RESOURCE_DESC from = source->GetDesc();
    FormatInfo info;
    if (stored_format(to) != stored_format(from) || to.SampleDesc.Count != from.SampleDesc.Count ||
        !format_info(stored_format(to), &info)) {
        return;
    }
    if (dst.SubresourceIndex >= uint64_t{to.MipLevels} * layers_of(to) ||
        src.SubresourceIndex >= uint64_t{from.MipLevels} * layers_of(from) ||
        is_volume(to) != is_volume(from)) {
        return;
    }
    const uint32_t src_mip = src.SubresourceIndex % from.MipLevels;
    const uint32_t dst_mip = dst.SubresourceIndex % to.MipLevels;
    const uint32_t src_width = static_cast<uint32_t>(std::max<uint64_t>(1, from.Width >> src_mip));
    const uint32_t src_height = std::max<uint32_t>(1, from.Height >> src_mip);
    const uint32_t dst_width = static_cast<uint32_t>(std::max<uint64_t>(1, to.Width >> dst_mip));
    const uint32_t dst_height = std::max<uint32_t>(1, to.Height >> dst_mip);
    const uint32_t src_depth = depth_at(from, src_mip);
    const uint32_t dst_depth = depth_at(to, dst_mip);
    D3D12_BOX box = {0, 0, 0, src_width, src_height, src_depth};
    if (pBox != nullptr) {
        box = *pBox;
    }
    if (box.right <= box.left || box.bottom <= box.top || box.back <= box.front ||
        box.back > src_depth || box.right > src_width || box.bottom > src_height) {
        return;
    }
    const uint64_t width = box.right - box.left;
    const uint64_t height = box.bottom - box.top;
    const uint32_t slices = box.back - box.front;
    if (dst_x > dst_width || width > dst_width - dst_x || dst_y > dst_height ||
        height > dst_height - dst_y || dst_z > dst_depth || slices > dst_depth - dst_z) {
        return;
    }
    // A multisampled texture can only be copied whole.
    if (from.SampleDesc.Count != 1 && (width != src_width || height != src_height ||
                                       width != dst_width || height != dst_height)) {
        return;
    }
    const bool aligned = dst_x % info.block_width == 0 && dst_y % info.block_height == 0 &&
                         box.left % info.block_width == 0 && box.top % info.block_height == 0 &&
                         (width % info.block_width == 0 || box.right == src_width) &&
                         (height % info.block_height == 0 || box.bottom == src_height);
    if (!aligned) {
        return;
    }
    stream_->commands.push_back(backend::CopyTexture{
        source->texture(), src_mip, static_cast<uint32_t>(src.SubresourceIndex / from.MipLevels),
        box.left, box.top, static_cast<uint32_t>(width), static_cast<uint32_t>(height),
        target->texture(), dst_mip, static_cast<uint32_t>(dst.SubresourceIndex / to.MipLevels),
        dst_x, dst_y, box.front, dst_z, slices});
}

// Copies the whole of one resource into another that was created with the same description.
void GraphicsCommandList::CopyResource(ID3D12Resource* pDstResource, ID3D12Resource* pSrcResource) {
    auto* target = dynamic_cast<Resource*>(pDstResource);
    auto* source = dynamic_cast<Resource*>(pSrcResource);
    if (is_closed(__func__) || target == nullptr || source == nullptr || target == source) {
        return;
    }
    check_use(target, 0, D3D12_RESOURCE_STATE_COPY_DEST, __func__, "copying into a resource");
    check_use(source, 0, D3D12_RESOURCE_STATE_COPY_SOURCE, __func__, "copying from a resource");
    if (target->buffer() != nullptr && source->buffer() != nullptr) {
        const uint64_t size = source->buffer()->size();
        if (size == target->buffer()->size() && size != 0) {
            stream_->commands.push_back(
                backend::CopyBuffer{source->buffer(), 0, target->buffer(), 0, size});
        }
        return;
    }
    if (target->texture() == nullptr || source->texture() == nullptr) {
        return;
    }
    const D3D12_RESOURCE_DESC to = target->GetDesc();
    const D3D12_RESOURCE_DESC from = source->GetDesc();
    if (to.Width != from.Width || to.Height != from.Height ||
        to.DepthOrArraySize != from.DepthOrArraySize || to.MipLevels != from.MipLevels ||
        stored_format(to) != stored_format(from) || to.SampleDesc.Count != from.SampleDesc.Count) {
        return;
    }
    const uint64_t subresources = uint64_t{from.MipLevels} * layers_of(from);
    for (uint64_t index = 0; index < subresources; ++index) {
        D3D12_TEXTURE_COPY_LOCATION from_location{};
        from_location.pResource = pSrcResource;
        from_location.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        from_location.SubresourceIndex = static_cast<UINT>(index);
        D3D12_TEXTURE_COPY_LOCATION to_location = from_location;
        to_location.pResource = pDstResource;
        copy_texture_to_texture(to_location, 0, 0, 0, from_location, nullptr);
    }
}

void GraphicsCommandList::CopyTextureRegion(const D3D12_TEXTURE_COPY_LOCATION* pDst, UINT DstX,
                                            UINT DstY, UINT DstZ,
                                            const D3D12_TEXTURE_COPY_LOCATION* pSrc,
                                            const D3D12_BOX* pSrcBox) {
    if (is_closed(__func__)) {
        return;
    }
    if (checking()) {
        if (pDst == nullptr || pSrc == nullptr) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR,
                     pDst == nullptr ? D3D12_MESSAGE_ID_COPYTEXTUREREGION_NULLDST
                                     : D3D12_MESSAGE_ID_COPYTEXTUREREGION_NULLSRC,
                     __func__, "a copy location is null");
        } else {
            auto sub = [](const D3D12_TEXTURE_COPY_LOCATION& where) {
                return raw(where.Type) == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX
                           ? where.SubresourceIndex
                           : 0u;
            };
            check_use(pDst->pResource, sub(*pDst), D3D12_RESOURCE_STATE_COPY_DEST, __func__,
                      "copying into a resource");
            check_use(pSrc->pResource, sub(*pSrc), D3D12_RESOURCE_STATE_COPY_SOURCE, __func__,
                      "copying from a resource");
        }
    }
    if (pDst != nullptr && pSrc != nullptr &&
        raw(pDst->Type) == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT &&
        raw(pSrc->Type) == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX) {
        if (DstX == 0 && DstY == 0 && DstZ == 0) {
            copy_texture_to_buffer(*pDst, *pSrc, pSrcBox);
        }
        return;
    }
    if (pDst != nullptr && pSrc != nullptr &&
        raw(pDst->Type) == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX &&
        raw(pSrc->Type) == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX) {
        copy_texture_to_texture(*pDst, DstX, DstY, DstZ, *pSrc, pSrcBox);
        return;
    }
    if (pDst == nullptr || pSrc == nullptr ||
        raw(pDst->Type) != D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX ||
        raw(pSrc->Type) != D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT) {
        return;
    }
    auto* texture = dynamic_cast<Resource*>(pDst->pResource);
    auto* source = dynamic_cast<Resource*>(pSrc->pResource);
    if (texture == nullptr || source == nullptr || texture->texture() == nullptr ||
        source->buffer() == nullptr) {
        return;
    }

    const D3D12_RESOURCE_DESC desc = texture->GetDesc();
    if (desc.SampleDesc.Count != 1) {
        return; // Metal cannot blit into a multisampled texture
    }
    const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& placed = pSrc->PlacedFootprint;
    const uint32_t format = stored_format(desc);
    FormatInfo info;
    if (storage_format(raw(placed.Footprint.Format), is_depth_format(format)) != format ||
        !format_info(format, &info)) {
        return;
    }
    const uint32_t mips = desc.MipLevels;
    const uint64_t subresources = uint64_t{mips} * layers_of(desc);
    if (pDst->SubresourceIndex >= subresources) {
        return;
    }
    const uint32_t mip = pDst->SubresourceIndex % mips;
    const uint32_t layer = pDst->SubresourceIndex / mips;
    const uint32_t mip_width = static_cast<uint32_t>(std::max<uint64_t>(1, desc.Width >> mip));
    const uint32_t mip_height = std::max<uint32_t>(1, desc.Height >> mip);
    const uint32_t mip_depth = depth_at(desc, mip);

    D3D12_BOX box = {
        0, 0, 0, placed.Footprint.Width, placed.Footprint.Height, placed.Footprint.Depth};
    if (pSrcBox != nullptr) {
        box = *pSrcBox;
    }
    if (box.right <= box.left || box.bottom <= box.top || box.back <= box.front) {
        return;
    }
    const uint64_t width = box.right - box.left;
    const uint64_t height = box.bottom - box.top;
    const uint32_t slices = box.back - box.front;
    if (DstX > mip_width || width > mip_width - DstX || DstY > mip_height ||
        height > mip_height - DstY || DstZ > mip_depth || slices > mip_depth - DstZ) {
        return;
    }
    // Block-compressed copies work in whole blocks, unless they end at the edge of the level.
    const bool aligned = DstX % info.block_width == 0 && DstY % info.block_height == 0 &&
                         box.left % info.block_width == 0 && box.top % info.block_height == 0 &&
                         (width % info.block_width == 0 || DstX + width == mip_width) &&
                         (height % info.block_height == 0 || DstY + height == mip_height);
    if (!aligned) {
        return;
    }

    const uint64_t row_bytes =
        (width + info.block_width - 1) / info.block_width * info.bytes_per_block;
    const uint64_t rows = (height + info.block_height - 1) / info.block_height;
    const uint64_t pitch = placed.Footprint.RowPitch;
    const uint64_t buffer_size = source->buffer()->size();
    // The pitch and the offset must follow the D3D12 alignment rules, and the rows must fit.
    const uint64_t image_rows = std::max<uint64_t>(
        rows, (uint64_t{placed.Footprint.Height} + info.block_height - 1) / info.block_height);
    // Rows start at the box's corner within the footprint, slices at its front.
    const uint64_t offset = saturating_add(
        saturating_add(placed.Offset, saturating_mul(saturating_mul(box.front, image_rows), pitch)),
        uint64_t{box.top / info.block_height} * pitch +
            uint64_t{box.left / info.block_width} * info.bytes_per_block);
    if (pitch < row_bytes || pitch % D3D12_TEXTURE_DATA_PITCH_ALIGNMENT != 0 ||
        placed.Offset % D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT != 0 ||
        placed.Offset > buffer_size || offset > buffer_size ||
        saturating_add(saturating_mul(saturating_mul(slices - 1, image_rows), pitch),
                       (rows - 1) * pitch + row_bytes) > buffer_size - offset) {
        return;
    }
    stream_->commands.push_back(backend::CopyBufferToTexture{
        source->buffer(), offset, static_cast<uint32_t>(pitch), static_cast<uint32_t>(rows),
        texture->texture(), mip, layer, DstX, DstY, DstZ, static_cast<uint32_t>(width),
        static_cast<uint32_t>(height), slices, static_cast<uint32_t>(image_rows)});
}

CommandSignature* make_command_signature(Device* device, const D3D12_COMMAND_SIGNATURE_DESC* desc,
                                         ID3D12RootSignature* root_signature, HRESULT* error) {
    using backend::IndirectBinding;
    using backend::IndirectPiece;
    *error = E_INVALIDARG;
    if (desc == nullptr || desc->NumArgumentDescs == 0 || desc->pArgumentDescs == nullptr) {
        return nullptr;
    }
    const auto* root = dynamic_cast<RootSignature*>(root_signature);
    std::vector<IndirectBinding> bindings;
    std::vector<UINT> parameters;
    uint32_t at = 0; // where the next argument lies in a command
    bool has_action = false;
    backend::ExecuteIndirect::Kind kind = backend::ExecuteIndirect::Kind::Draw;
    uint32_t action_offset = 0;
    for (UINT i = 0; i < desc->NumArgumentDescs; ++i) {
        const D3D12_INDIRECT_ARGUMENT_DESC& argument = desc->pArgumentDescs[i];
        if (has_action) {
            return nullptr; // the draw or dispatch has to be last
        }
        switch (raw(argument.Type)) {
        case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW:
            kind = backend::ExecuteIndirect::Kind::Draw;
            action_offset = at;
            at += sizeof(D3D12_DRAW_ARGUMENTS);
            has_action = true;
            break;
        case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED:
            kind = backend::ExecuteIndirect::Kind::DrawIndexed;
            action_offset = at;
            at += sizeof(D3D12_DRAW_INDEXED_ARGUMENTS);
            has_action = true;
            break;
        case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH:
            kind = backend::ExecuteIndirect::Kind::Dispatch;
            action_offset = at;
            at += sizeof(D3D12_DISPATCH_ARGUMENTS);
            has_action = true;
            break;
        case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS:
            kind = backend::ExecuteIndirect::Kind::DispatchRays;
            action_offset = at;
            at += sizeof(D3D12_DISPATCH_RAYS_DESC);
            has_action = true;
            break;
        case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH:
            kind = backend::ExecuteIndirect::Kind::DispatchMesh;
            action_offset = at;
            at += sizeof(D3D12_DISPATCH_MESH_ARGUMENTS);
            has_action = true;
            break;
        case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT: {
            const UINT index = argument.Constant.RootParameterIndex;
            if (root == nullptr || index >= root->model().parameters.size()) {
                return nullptr;
            }
            const RootParameter& parameter = root->model().parameters[index];
            const UINT count = argument.Constant.Num32BitValuesToSet;
            const UINT dest = argument.Constant.DestOffsetIn32BitValues;
            if (parameter.type != D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS ||
                parameter.constants.RegisterSpace != 0 ||
                parameter.constants.ShaderRegister >= kMaxConstantBuffers || count == 0 ||
                dest > parameter.constants.Num32BitValues ||
                count > parameter.constants.Num32BitValues - dest) {
                return nullptr;
            }
            // Pieces for one parameter go into one block, so that they bind together.
            size_t found = bindings.size();
            for (size_t k = 0; k < bindings.size(); ++k) {
                if (bindings[k].kind == IndirectBinding::Kind::Constants &&
                    parameters[k] == index) {
                    found = k;
                }
            }
            if (found == bindings.size()) {
                IndirectBinding binding;
                binding.kind = IndirectBinding::Kind::Constants;
                binding.stages = 0; // set by the call, which knows if it is a draw or a dispatch
                binding.slot = kConstantBufferBase + parameter.constants.ShaderRegister;
                binding.reg = parameter.constants.ShaderRegister;
                binding.block.assign(
                    ((size_t{parameter.constants.Num32BitValues} * 4 + 15) / 16) * 16, 0);
                bindings.push_back(std::move(binding));
                parameters.push_back(index);
            }
            bindings[found].pieces.push_back({at, count * 4, dest * 4});
            at += count * 4;
            break;
        }
        case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW: {
            const UINT index = argument.ConstantBufferView.RootParameterIndex;
            if (root == nullptr || index >= root->model().parameters.size()) {
                return nullptr;
            }
            const RootParameter& parameter = root->model().parameters[index];
            if (parameter.type != D3D12_ROOT_PARAMETER_TYPE_CBV ||
                parameter.descriptor.RegisterSpace != 0 ||
                parameter.descriptor.ShaderRegister >= kMaxConstantBuffers) {
                return nullptr;
            }
            IndirectBinding binding;
            binding.kind = IndirectBinding::Kind::ConstantBuffer;
            binding.stages = 0;
            binding.slot = kConstantBufferBase + parameter.descriptor.ShaderRegister;
            binding.reg = parameter.descriptor.ShaderRegister;
            binding.pieces.push_back({at, 8, 0});
            bindings.push_back(std::move(binding));
            parameters.push_back(index);
            at += sizeof(D3D12_GPU_VIRTUAL_ADDRESS);
            break;
        }
        case D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW: {
            if (argument.VertexBuffer.Slot >= 32) {
                return nullptr;
            }
            IndirectBinding binding;
            binding.kind = IndirectBinding::Kind::VertexBuffer;
            binding.stages = 0;
            binding.slot = argument.VertexBuffer.Slot;
            binding.reg = 0;
            binding.pieces.push_back({at, sizeof(D3D12_VERTEX_BUFFER_VIEW), 0});
            bindings.push_back(std::move(binding));
            parameters.push_back(0);
            at += sizeof(D3D12_VERTEX_BUFFER_VIEW);
            break;
        }
        case D3D12_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW: {
            IndirectBinding binding;
            binding.kind = IndirectBinding::Kind::IndexBuffer;
            binding.stages = 0;
            binding.slot = 0;
            binding.reg = 0;
            binding.pieces.push_back({at, sizeof(D3D12_INDEX_BUFFER_VIEW), 0});
            bindings.push_back(std::move(binding));
            parameters.push_back(0);
            at += sizeof(D3D12_INDEX_BUFFER_VIEW);
            break;
        }
        case D3D12_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW:
        case D3D12_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW: {
            const bool unordered =
                raw(argument.Type) == D3D12_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW;
            const UINT index = unordered ? argument.UnorderedAccessView.RootParameterIndex
                                         : argument.ShaderResourceView.RootParameterIndex;
            if (root == nullptr || index >= root->model().parameters.size()) {
                return nullptr;
            }
            const RootParameter& parameter = root->model().parameters[index];
            const uint32_t reg = parameter.descriptor.ShaderRegister;
            if (parameter.type !=
                    (unordered ? D3D12_ROOT_PARAMETER_TYPE_UAV : D3D12_ROOT_PARAMETER_TYPE_SRV) ||
                parameter.descriptor.RegisterSpace != 0 ||
                reg >= (unordered ? kMaxUnorderedAccessViews : kBufferViewRegisters)) {
                return nullptr;
            }
            IndirectBinding binding;
            binding.kind = IndirectBinding::Kind::RootView;
            binding.stages = 0;
            binding.slot = unordered ? reg : kBufferViewSlot + reg;
            binding.reg = reg;
            binding.pieces.push_back({at, 8, 0});
            bindings.push_back(std::move(binding));
            parameters.push_back(index);
            at += sizeof(D3D12_GPU_VIRTUAL_ADDRESS);
            break;
        }
        default:
            *error = E_NOTIMPL;
            return nullptr;
        }
    }
    if (!has_action || desc->ByteStride < at || desc->ByteStride % 4 != 0) {
        return nullptr;
    }
    // Which stages see each binding follows the shader visibility of its root parameter.
    for (size_t k = 0; k < bindings.size(); ++k) {
        if (bindings[k].kind == IndirectBinding::Kind::VertexBuffer ||
            bindings[k].kind == IndirectBinding::Kind::IndexBuffer) {
            continue; // these are input assembler state, not seen by a stage
        }
        bindings[k].stages = stages_for(root->model().parameters[parameters[k]].visibility,
                                        kind == backend::ExecuteIndirect::Kind::Dispatch ||
                                            kind == backend::ExecuteIndirect::Kind::DispatchRays);
        // An unordered access view of a graphics draw is for the pixel, mesh or amplification
        // stage.
        if (bindings[k].kind == IndirectBinding::Kind::RootView &&
            root->model().parameters[parameters[k]].type == D3D12_ROOT_PARAMETER_TYPE_UAV &&
            kind != backend::ExecuteIndirect::Kind::Dispatch &&
            kind != backend::ExecuteIndirect::Kind::DispatchRays) {
            bindings[k].stages = uav_stage_bits(bindings[k].stages, false);
        }
        if (bindings[k].stages == 0) {
            return nullptr;
        }
    }
    return new CommandSignature(device, kind, desc->ByteStride, action_offset, at,
                                std::move(bindings), std::move(parameters));
}

} // namespace me::d3d12
