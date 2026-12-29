// CheckFeatureSupport: what the device says it can do. Every answer has to be true of this layer on
// this GPU, since a program picks its rendering paths by them.
#include <cstring>

#include "core/format.h"
#include "core/raw.h"
#include "d3d12/device.h"
#include "d3d12/pipeline.h"

namespace me::d3d12 {
namespace {

bool is_srgb(uint32_t format) {
    return format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
           format == DXGI_FORMAT_BC1_UNORM_SRGB || format == DXGI_FORMAT_BC2_UNORM_SRGB ||
           format == DXGI_FORMAT_BC3_UNORM_SRGB || format == DXGI_FORMAT_BC7_UNORM_SRGB;
}

// The answer for one format, from what resource, view and pipeline creation accept.
void format_support(backend::GpuDevice& gpu, uint32_t format, uint32_t* support1,
                    uint32_t* support2) {
    uint32_t first = 0;
    uint32_t second = 0;
    if (vertex_format_size(static_cast<DXGI_FORMAT>(format)) != 0) {
        first |= uint32_t{D3D12_FORMAT_SUPPORT1_BUFFER} | D3D12_FORMAT_SUPPORT1_IA_VERTEX_BUFFER;
    }
    if (format == DXGI_FORMAT_R16_UINT || format == DXGI_FORMAT_R32_UINT) {
        first |= D3D12_FORMAT_SUPPORT1_IA_INDEX_BUFFER;
    }

    // A typeless texture is stored in a concrete format, and only views of that can use it.
    const uint32_t storage = storage_format(format, false);
    FormatInfo info{};
    if (format_info(storage, &info) && gpu.supports_sample_count(storage, 1)) {
        first |= uint32_t{D3D12_FORMAT_SUPPORT1_TEXTURE2D} | D3D12_FORMAT_SUPPORT1_MIP;
        if (!is_depth_format(storage)) {
            first |= uint32_t{D3D12_FORMAT_SUPPORT1_TEXTURE1D} | D3D12_FORMAT_SUPPORT1_TEXTURE3D;
        }
        if (storage == format) {
            const bool plain = info.block_width == 1;
            const TexelClass texels = texel_class(format);
            const bool integer = texels == TexelClass::Uint || texels == TexelClass::Sint;
            const bool multisample = gpu.supports_sample_count(format, 4);
            if (is_depth_format(format)) {
                first |= D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL;
                if (multisample) {
                    first |= D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RENDERTARGET;
                }
            } else {
                first |=
                    uint32_t{D3D12_FORMAT_SUPPORT1_SHADER_LOAD} | D3D12_FORMAT_SUPPORT1_TEXTURECUBE;
                if (!integer) {
                    first |= D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE;
                }
                if (plain && !is_srgb(format) && format != DXGI_FORMAT_R9G9B9E5_SHAREDEXP) {
                    first |= D3D12_FORMAT_SUPPORT1_BUFFER;
                }
                // Compressed and shared-exponent texels cannot be rendered to or written.
                if (texels != TexelClass::None) {
                    first |= D3D12_FORMAT_SUPPORT1_RENDER_TARGET;
                    if (!integer) {
                        first |= D3D12_FORMAT_SUPPORT1_BLENDABLE;
                    } else {
                        // Logic operations: Direct3D 12 GPUs report them for the integer formats
                        // (shader/logicop.h also makes them for normalized ones).
                        second |= D3D12_FORMAT_SUPPORT2_OUTPUT_MERGER_LOGIC_OP;
                    }
                    if (multisample) {
                        first |= uint32_t{D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RENDERTARGET} |
                                 D3D12_FORMAT_SUPPORT1_MULTISAMPLE_LOAD;
                        if (!integer) {
                            first |= D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RESOLVE;
                        }
                    }
                    if (!is_srgb(format)) {
                        first |= D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW;
                        second |= D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE;
                        const uint32_t needed = typed_load_tier(format);
                        if (needed != 0 && needed <= gpu.read_write_tier()) {
                            second |= D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD;
                        }
                    }
                }
            }
        }
    }
    *support1 = first;
    *support2 = second;
}

template <typename T> T* feature_data(void* data, UINT size) {
    return data == nullptr || size != sizeof(T) ? nullptr : static_cast<T*>(data);
}

} // namespace

HRESULT Device::CheckFeatureSupport(D3D12_FEATURE Feature, void* pFeatureSupportData,
                                    UINT FeatureSupportDataSize) {
    switch (raw(Feature)) {
    case D3D12_FEATURE_D3D12_OPTIONS: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS>(pFeatureSupportData,
                                                                    FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        // Everything optional is off unless it is set here.
        *data = {};
        data->TypedUAVLoadAdditionalFormats = gpu_->read_write_tier() >= 2 ? TRUE : FALSE;
        data->ROVsSupported = gpu_->supports_raster_order() ? TRUE : FALSE;
        data->ResourceBindingTier = D3D12_RESOURCE_BINDING_TIER_1;
        data->ResourceHeapTier = D3D12_RESOURCE_HEAP_TIER_1;
        data->TiledResourcesTier = gpu_->supports_sparse_textures()
                                       ? D3D12_TILED_RESOURCES_TIER_1
                                       : D3D12_TILED_RESOURCES_TIER_NOT_SUPPORTED;
        // The largest buffer placement and creation accept is 1 TiB.
        data->MaxGPUVirtualAddressBitsPerResource = 40;
        // Triangles are made larger by half a pixel's diagonal, which is tier 1: every pixel they
        // touch is drawn, and some more may be.
        data->ConservativeRasterizationTier = D3D12_CONSERVATIVE_RASTERIZATION_TIER_1;
        // Logic operations on render targets are made by the pixel shader (shader/logicop.h).
        data->OutputMergerLogicOp = TRUE;
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS1: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS1>(pFeatureSupportData,
                                                                     FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        data->WaveOps = TRUE;
        data->WaveLaneCountMin = gpu_->simd_width();
        data->WaveLaneCountMax = gpu_->simd_width();
        data->TotalLaneCount = 65536;
        data->ExpandedComputeResourceStates = TRUE;
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS2: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS2>(pFeatureSupportData,
                                                                     FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {}; // no depth bounds test, no programmable sample positions
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS3: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS3>(pFeatureSupportData,
                                                                     FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        data->CastingFullyTypedFormatSupported = TRUE;
        // Views are made by drawing once for each: the first tier.
        data->ViewInstancingTier = D3D12_VIEW_INSTANCING_TIER_1;
        // WriteBufferImmediate works on direct and compute lists (a four byte copy in order).
        const uint32_t both = uint32_t{D3D12_COMMAND_LIST_SUPPORT_FLAG_DIRECT} |
                              uint32_t{D3D12_COMMAND_LIST_SUPPORT_FLAG_COMPUTE};
        std::memcpy(&data->WriteBufferImmediateSupportFlags, &both, sizeof(both));
        return S_OK;
    }
    // The later option sets: everything they report is off, so that a program that asks finds out
    // that the library lacks what it describes (ray tracing, mesh shaders, enhanced barriers, ...).
    case D3D12_FEATURE_D3D12_OPTIONS4: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS4>(pFeatureSupportData,
                                                                     FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        // Metal computes in half floats and 16-bit integers on every GPU this layer runs on.
        data->Native16BitShaderOpsSupported = TRUE;
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS5: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS5>(pFeatureSupportData,
                                                                     FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        data->RenderPassesTier = D3D12_RENDER_PASS_TIER_1;
        // Inline ray queries and ray tracing pipelines both run, on a GPU that has ray tracing.
        // What tier 1.1 adds beyond them that is missing is in docs/deviations.md.
        data->RaytracingTier = gpu().supports_raytracing() ? D3D12_RAYTRACING_TIER_1_1
                                                           : D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS6: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS6>(pFeatureSupportData,
                                                                     FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        // The shading rate of a draw is taken and everything is shaded at the full rate, which
        // Direct3D 12 allows: a rate is the most that may be shared, not a number that must be.
        data->VariableShadingRateTier = D3D12_VARIABLE_SHADING_RATE_TIER_1;
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS7: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS7>(pFeatureSupportData,
                                                                     FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        data->MeshShaderTier = gpu_->supports_mesh_shaders() ? D3D12_MESH_SHADER_TIER_1
                                                             : D3D12_MESH_SHADER_TIER_NOT_SUPPORTED;
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS8: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS8>(pFeatureSupportData,
                                                                     FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS9: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS9>(pFeatureSupportData,
                                                                     FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS10: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS10>(pFeatureSupportData,
                                                                      FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS11: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS11>(pFeatureSupportData,
                                                                      FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS12: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS12>(pFeatureSupportData,
                                                                      FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        // Metal tracks hazards itself, so a layout and a sync scope have nothing to do beyond being
        // accepted.
        data->EnhancedBarriersSupported = TRUE;
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS13: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS13>(pFeatureSupportData,
                                                                      FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS14: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS14>(pFeatureSupportData,
                                                                      FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        // The front and the back face have their own references and masks.
        data->IndependentFrontAndBackStencilRefMaskSupported = TRUE;
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS15: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS15>(pFeatureSupportData,
                                                                      FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS16: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS16>(pFeatureSupportData,
                                                                      FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS17: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS17>(pFeatureSupportData,
                                                                      FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS18: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS18>(pFeatureSupportData,
                                                                      FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS19: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS19>(pFeatureSupportData,
                                                                      FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS20: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS20>(pFeatureSupportData,
                                                                      FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS21: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS21>(pFeatureSupportData,
                                                                      FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        return S_OK;
    }
    case D3D12_FEATURE_D3D12_OPTIONS22: {
        auto* data = feature_data<D3D12_FEATURE_DATA_D3D12_OPTIONS22>(pFeatureSupportData,
                                                                      FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        return S_OK;
    }
    case D3D12_FEATURE_SHADER_CACHE: {
        auto* data = feature_data<D3D12_FEATURE_DATA_SHADER_CACHE>(pFeatureSupportData,
                                                                   FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        // Two flags together are valid; the analyzer only accepts single enumerators.
        // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
        data->SupportFlags = static_cast<D3D12_SHADER_CACHE_SUPPORT_FLAGS>(
            int{D3D12_SHADER_CACHE_SUPPORT_SINGLE_PSO} | int{D3D12_SHADER_CACHE_SUPPORT_LIBRARY});
        return S_OK;
    }
    case D3D12_FEATURE_ARCHITECTURE:
    case D3D12_FEATURE_ARCHITECTURE1: {
        const bool second = raw(Feature) == D3D12_FEATURE_ARCHITECTURE1;
        auto* first_data = feature_data<D3D12_FEATURE_DATA_ARCHITECTURE>(pFeatureSupportData,
                                                                         FeatureSupportDataSize);
        auto* second_data = feature_data<D3D12_FEATURE_DATA_ARCHITECTURE1>(pFeatureSupportData,
                                                                           FeatureSupportDataSize);
        const UINT node = second ? (second_data != nullptr ? second_data->NodeIndex : 1)
                                 : (first_data != nullptr ? first_data->NodeIndex : 1);
        if ((second ? second_data == nullptr : first_data == nullptr) || node != 0) {
            return E_INVALIDARG;
        }
        // Apple GPUs render in tiles and share memory with the CPU, coherently.
        if (second) {
            *second_data = {};
            second_data->TileBasedRenderer = TRUE;
            second_data->UMA = TRUE;
            second_data->CacheCoherentUMA = TRUE;
        } else {
            *first_data = {};
            first_data->TileBasedRenderer = TRUE;
            first_data->UMA = TRUE;
            first_data->CacheCoherentUMA = TRUE;
        }
        return S_OK;
    }
    case D3D12_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT: {
        auto* data = feature_data<D3D12_FEATURE_DATA_GPU_VIRTUAL_ADDRESS_SUPPORT>(
            pFeatureSupportData, FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        data->MaxGPUVirtualAddressBitsPerResource = 40;
        data->MaxGPUVirtualAddressBitsPerProcess = 40;
        return S_OK;
    }
    case D3D12_FEATURE_SHADER_MODEL: {
        auto* data = feature_data<D3D12_FEATURE_DATA_SHADER_MODEL>(pFeatureSupportData,
                                                                   FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        uint32_t asked = 0;
        std::memcpy(&asked, &data->HighestShaderModel, sizeof(asked));
        // A model the runtime has never heard of is refused; a higher known one is answered with
        // the highest this device runs, which is how a program finds it by asking from the top.
        if (asked < D3D_SHADER_MODEL_5_1 || asked > 0x69 || (asked & 0xF) > 9) {
            return E_INVALIDARG;
        }
        constexpr uint32_t kHighest = D3D_SHADER_MODEL_6_6;
        const uint32_t answer = asked < kHighest ? asked : kHighest;
        std::memcpy(&data->HighestShaderModel, &answer, sizeof(answer));
        return S_OK;
    }
    case D3D12_FEATURE_FEATURE_LEVELS: {
        auto* data = feature_data<D3D12_FEATURE_DATA_FEATURE_LEVELS>(pFeatureSupportData,
                                                                     FeatureSupportDataSize);
        if (data == nullptr || data->NumFeatureLevels == 0 ||
            data->pFeatureLevelsRequested == nullptr) {
            return E_INVALIDARG;
        }
        // The highest of the levels asked about that this device can give, up to 12.0.
        uint32_t best = 0;
        for (UINT i = 0; i < data->NumFeatureLevels; ++i) {
            uint32_t level = 0;
            std::memcpy(&level, &data->pFeatureLevelsRequested[i], sizeof(level));
            if (level <= D3D_FEATURE_LEVEL_12_0 && level > best &&
                (level == D3D_FEATURE_LEVEL_11_0 || level == D3D_FEATURE_LEVEL_11_1 ||
                 level == D3D_FEATURE_LEVEL_12_0 || level == D3D_FEATURE_LEVEL_10_0 ||
                 level == D3D_FEATURE_LEVEL_10_1 || level == D3D_FEATURE_LEVEL_9_1 ||
                 level == D3D_FEATURE_LEVEL_9_2 || level == D3D_FEATURE_LEVEL_9_3)) {
                best = level;
            }
        }
        if (best == 0) {
            return E_INVALIDARG;
        }
        std::memcpy(&data->MaxSupportedFeatureLevel, &best, sizeof(best));
        return S_OK;
    }
    case D3D12_FEATURE_ROOT_SIGNATURE: {
        auto* data = feature_data<D3D12_FEATURE_DATA_ROOT_SIGNATURE>(pFeatureSupportData,
                                                                     FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        uint32_t asked = 0;
        std::memcpy(&asked, &data->HighestVersion, sizeof(asked));
        if (asked != D3D_ROOT_SIGNATURE_VERSION_1_0 && asked != D3D_ROOT_SIGNATURE_VERSION_1_1) {
            return E_INVALIDARG;
        }
        const uint32_t answer =
            asked; // both formats are read, so the highest asked for is the answer
        std::memcpy(&data->HighestVersion, &answer, sizeof(answer));
        return S_OK;
    }
    case D3D12_FEATURE_FORMAT_INFO: {
        auto* data = feature_data<D3D12_FEATURE_DATA_FORMAT_INFO>(pFeatureSupportData,
                                                                  FeatureSupportDataSize);
        FormatInfo info;
        if (data == nullptr || !format_info(raw(data->Format), &info)) {
            return E_INVALIDARG;
        }
        data->PlaneCount = 1; // no planar formats
        return S_OK;
    }
    case D3D12_FEATURE_COMMAND_QUEUE_PRIORITY: {
        auto* data = feature_data<D3D12_FEATURE_DATA_COMMAND_QUEUE_PRIORITY>(
            pFeatureSupportData, FeatureSupportDataSize);
        const uint32_t type = data != nullptr ? raw(data->CommandListType) : 0;
        if (data == nullptr ||
            (type != D3D12_COMMAND_LIST_TYPE_DIRECT && type != D3D12_COMMAND_LIST_TYPE_COMPUTE &&
             type != D3D12_COMMAND_LIST_TYPE_COPY)) {
            return E_INVALIDARG;
        }
        data->PriorityForTypeIsSupported =
            data->Priority == D3D12_COMMAND_QUEUE_PRIORITY_NORMAL ? TRUE : FALSE;
        return S_OK;
    }
    case D3D12_FEATURE_CROSS_NODE: {
        auto* data = feature_data<D3D12_FEATURE_DATA_CROSS_NODE>(pFeatureSupportData,
                                                                 FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        *data = {};
        return S_OK;
    }
    case D3D12_FEATURE_PROTECTED_RESOURCE_SESSION_SUPPORT: {
        auto* data = feature_data<D3D12_FEATURE_DATA_PROTECTED_RESOURCE_SESSION_SUPPORT>(
            pFeatureSupportData, FeatureSupportDataSize);
        if (data == nullptr || data->NodeIndex != 0) {
            return E_INVALIDARG;
        }
        data->Support = D3D12_PROTECTED_RESOURCE_SESSION_SUPPORT_FLAG_NONE;
        return S_OK;
    }
    case D3D12_FEATURE_EXISTING_HEAPS: {
        auto* data = feature_data<D3D12_FEATURE_DATA_EXISTING_HEAPS>(pFeatureSupportData,
                                                                     FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        data->Supported = FALSE;
        return S_OK;
    }
    case D3D12_FEATURE_FORMAT_SUPPORT: {
        auto* data = feature_data<D3D12_FEATURE_DATA_FORMAT_SUPPORT>(pFeatureSupportData,
                                                                     FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        uint32_t support1 = 0;
        uint32_t support2 = 0;
        format_support(*gpu_, raw(data->Format), &support1, &support2);
        // Copied as bits: a combination of flags is not one of the enumeration's values.
        std::memcpy(&data->Support1, &support1, sizeof(support1));
        std::memcpy(&data->Support2, &support2, sizeof(support2));
        // An unknown format is reported as a failure, with nothing supported.
        return support1 == 0 ? E_FAIL : S_OK;
    }
    case D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS: {
        auto* data = feature_data<D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS>(
            pFeatureSupportData, FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        const uint32_t format = raw(data->Format);
        FormatInfo info;
        if (!format_info(format, &info) ||
            raw(data->Flags) > D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_TILED_RESOURCE) {
            return E_INVALIDARG;
        }
        // One quality level per supported sample count, and none for tiled resources.
        const bool supported =
            data->Flags == D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE &&
            (data->SampleCount == 1 ||
             ((data->SampleCount == 2 || data->SampleCount == 4 || data->SampleCount == 8) &&
              gpu_->supports_sample_count(format, data->SampleCount)));
        data->NumQualityLevels = supported ? 1 : 0;
        return S_OK;
    }
    case D3D12_FEATURE_SERIALIZATION: {
        auto* data = feature_data<D3D12_FEATURE_DATA_SERIALIZATION>(pFeatureSupportData,
                                                                    FeatureSupportDataSize);
        if (data == nullptr || data->NodeIndex != 0) {
            return E_INVALIDARG;
        }
        data->HeapSerializationTier = D3D12_HEAP_SERIALIZATION_TIER_0;
        return S_OK;
    }
    case D3D12_FEATURE_DISPLAYABLE: {
        auto* data = feature_data<D3D12_FEATURE_DATA_DISPLAYABLE>(pFeatureSupportData,
                                                                  FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        data->DisplayableTexture = FALSE;
        data->SharedResourceCompatibilityTier = D3D12_SHARED_RESOURCE_COMPATIBILITY_TIER_0;
        return S_OK;
    }
    case D3D12_FEATURE_QUERY_META_COMMAND: {
        auto* data = feature_data<D3D12_FEATURE_DATA_QUERY_META_COMMAND>(pFeatureSupportData,
                                                                         FeatureSupportDataSize);
        if (data == nullptr) {
            return E_INVALIDARG;
        }
        return DXGI_ERROR_NOT_FOUND; // no meta commands
    }
    case D3D12_FEATURE_PROTECTED_RESOURCE_SESSION_TYPE_COUNT: {
        auto* data = feature_data<D3D12_FEATURE_DATA_PROTECTED_RESOURCE_SESSION_TYPE_COUNT>(
            pFeatureSupportData, FeatureSupportDataSize);
        if (data == nullptr || data->NodeIndex != 0) {
            return E_INVALIDARG;
        }
        data->Count = 0;
        return S_OK;
    }
    case D3D12_FEATURE_PROTECTED_RESOURCE_SESSION_TYPES: {
        auto* data = feature_data<D3D12_FEATURE_DATA_PROTECTED_RESOURCE_SESSION_TYPES>(
            pFeatureSupportData, FeatureSupportDataSize);
        if (data == nullptr || data->NodeIndex != 0 || data->Count != 0) {
            return E_INVALIDARG;
        }
        return S_OK; // there are no types to list
    }
    default:
        return E_INVALIDARG;
    }
}

} // namespace me::d3d12
