#include "d3d12/pipeline_stream.h"

#include "core/raw.h"

#include <cstdint>
#include <cstring>

#include "core/log.h"

namespace me::d3d12 {
namespace {

constexpr HRESULT kUnsupported = static_cast<HRESULT>(0x887A0004);

// One subobject in the stream is a type, then its data, each starting at the alignment its own
// type needs, and the next subobject starts at pointer alignment.
struct Reader {
    const uint8_t* bytes;
    size_t size;
    size_t at = 0;

    static size_t align_up(size_t value, size_t alignment) {
        return (value + alignment - 1) / alignment * alignment;
    }
    // Copies a T out of the stream, as plain bytes: the stream is the program's and may hold
    // anything, so no value is read through an enum or a pointer type here.
    template <typename T> bool take(T* out) {
        const size_t start = align_up(at + sizeof(uint32_t), alignof(T));
        if (start > size || sizeof(T) > size - start) {
            return false;
        }
        std::memcpy(static_cast<void*>(out), bytes + start, sizeof(T));
        at = align_up(start + sizeof(T), alignof(void*));
        return true;
    }
};

// Flat copies of the enums a subobject holds, so they are read as integers.
template <typename T> bool take_enum(Reader* reader, uint32_t* out) {
    static_assert(sizeof(T) == sizeof(uint32_t));
    return reader->take(out);
}

enum Type : uint32_t {
    kRootSignature = 0,
    kVs,
    kPs,
    kDs,
    kHs,
    kGs,
    kCs,
    kStreamOutput,
    kBlend,
    kSampleMask,
    kRasterizer,
    kDepthStencil,
    kInputLayout,
    kIbStripCut,
    kPrimitiveTopology,
    kRenderTargetFormats,
    kDepthStencilFormat,
    kSampleDesc,
    kNodeMask,
    kCachedPso,
    kFlags,
    kDepthStencil1,
    kViewInstancing,
    kAs = 24,
    kMs,
    kDepthStencil2,
    kRasterizer1,
    kRasterizer2,
};

// Copies one field as bytes. The stream is the program's, so a field of enum type may hold a
// value the enum does not have, and reading it as that type would be undefined; the checks that
// come later read these fields as plain integers.
template <typename D, typename S> void put(D* to, const S& from) {
    static_assert(sizeof(D) == sizeof(S));
    std::memcpy(static_cast<void*>(to), &from, sizeof(D));
}

void face_of(const D3D12_DEPTH_STENCILOP_DESC1& from, D3D12_DEPTH_STENCILOP_DESC* to) {
    put(&to->StencilFailOp, from.StencilFailOp);
    put(&to->StencilDepthFailOp, from.StencilDepthFailOp);
    put(&to->StencilPassOp, from.StencilPassOp);
    put(&to->StencilFunc, from.StencilFunc);
}

template <typename R> void rasterizer_of(const R& r, D3D12_RASTERIZER_DESC* to) {
    put(&to->FillMode, r.FillMode);
    put(&to->CullMode, r.CullMode);
    to->FrontCounterClockwise = r.FrontCounterClockwise;
    to->DepthBiasClamp = r.DepthBiasClamp;
    to->SlopeScaledDepthBias = r.SlopeScaledDepthBias;
    to->DepthClipEnable = r.DepthClipEnable;
    to->ForcedSampleCount = r.ForcedSampleCount;
    put(&to->ConservativeRaster, r.ConservativeRaster);
}

} // namespace

HRESULT parse_pipeline_stream(const D3D12_PIPELINE_STATE_STREAM_DESC& stream, ParsedStream* out) {
    *out = {};
    if (stream.pPipelineStateSubobjectStream == nullptr || stream.SizeInBytes == 0 ||
        stream.SizeInBytes > (size_t{1} << 20)) {
        return E_INVALIDARG;
    }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC& g = out->graphics;
    D3D12_COMPUTE_PIPELINE_STATE_DESC& c = out->compute_desc;
    // Defaults a stream leaves out are the zero state, except for these.
    g.SampleMask = UINT_MAX;
    g.SampleDesc.Count = 1;
    g.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    g.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
    g.RasterizerState.DepthClipEnable = TRUE;
    g.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    for (auto& target : g.BlendState.RenderTarget) {
        target.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    }
    // Depth testing is off unless the stream asks for it, so a stream with no depth target works.
    g.DepthStencilState.DepthEnable = FALSE;
    g.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    g.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    g.DepthStencilState.StencilReadMask = 0xff;
    g.DepthStencilState.StencilWriteMask = 0xff;
    g.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;

    Reader reader{static_cast<const uint8_t*>(stream.pPipelineStateSubobjectStream),
                  stream.SizeInBytes};
    bool graphics_part = false;
    bool compute_part = false;
    while (reader.at + sizeof(uint32_t) <= reader.size) {
        uint32_t type = 0;
        std::memcpy(&type, reader.bytes + reader.at, sizeof type);
        bool ok = true;
        switch (type) {
        case kRootSignature: {
            ID3D12RootSignature* root = nullptr;
            ok = reader.take(&root);
            g.pRootSignature = root;
            c.pRootSignature = root;
            break;
        }
        case kVs:
            ok = reader.take(&g.VS);
            graphics_part = true;
            break;
        case kPs:
            ok = reader.take(&g.PS);
            graphics_part = true;
            break;
        case kDs:
            ok = reader.take(&g.DS);
            graphics_part = true;
            break;
        case kHs:
            ok = reader.take(&g.HS);
            graphics_part = true;
            break;
        case kGs:
            ok = reader.take(&g.GS);
            graphics_part = true;
            break;
        case kCs:
            ok = reader.take(&c.CS);
            compute_part = true;
            break;
        case kStreamOutput:
            ok = reader.take(&g.StreamOutput);
            graphics_part = true;
            break;
        case kBlend:
            ok = reader.take(&g.BlendState);
            break;
        case kSampleMask:
            ok = reader.take(&g.SampleMask);
            break;
        case kRasterizer:
            out->has_float_depth_bias = false;
            ok = reader.take(&g.RasterizerState);
            break;
        case kRasterizer1: {
            D3D12_RASTERIZER_DESC1 r;
            ok = reader.take(&r);
            if (ok) {
                rasterizer_of(r, &g.RasterizerState);
                out->has_float_depth_bias = true;
                out->float_depth_bias = r.DepthBias;
                g.RasterizerState.MultisampleEnable = r.MultisampleEnable;
                g.RasterizerState.AntialiasedLineEnable = r.AntialiasedLineEnable;
            }
            break;
        }
        case kRasterizer2: {
            D3D12_RASTERIZER_DESC2 r;
            ok = reader.take(&r);
            if (ok) {
                rasterizer_of(r, &g.RasterizerState);
                out->has_float_depth_bias = true;
                out->float_depth_bias = r.DepthBias;
            }
            break;
        }
        case kDepthStencil:
            ok = reader.take(&g.DepthStencilState);
            break;
        case kDepthStencil1: {
            D3D12_DEPTH_STENCIL_DESC1 d;
            ok = reader.take(&d);
            if (ok) {
                if (d.DepthBoundsTestEnable != FALSE) {
                    me::log("a pipeline state stream asks for the depth bounds test, which is "
                            "not supported");
                    return kUnsupported;
                }
                D3D12_DEPTH_STENCIL_DESC& to = g.DepthStencilState;
                to.DepthEnable = d.DepthEnable;
                put(&to.DepthWriteMask, d.DepthWriteMask);
                put(&to.DepthFunc, d.DepthFunc);
                to.StencilEnable = d.StencilEnable;
                to.StencilReadMask = d.StencilReadMask;
                to.StencilWriteMask = d.StencilWriteMask;
                std::memcpy(&to.FrontFace, &d.FrontFace, sizeof to.FrontFace);
                std::memcpy(&to.BackFace, &d.BackFace, sizeof to.BackFace);
            }
            break;
        }
        case kDepthStencil2: {
            D3D12_DEPTH_STENCIL_DESC2 d;
            ok = reader.take(&d);
            if (ok) {
                if (d.DepthBoundsTestEnable != FALSE) {
                    me::log("a pipeline state stream asks for the depth bounds test, which is "
                            "not supported");
                    return kUnsupported;
                }
                if (d.FrontFace.StencilReadMask != d.BackFace.StencilReadMask ||
                    d.FrontFace.StencilWriteMask != d.BackFace.StencilWriteMask) {
                    out->views.separate_stencil_masks = true;
                    out->views.back_stencil_read_mask = d.BackFace.StencilReadMask;
                    out->views.back_stencil_write_mask = d.BackFace.StencilWriteMask;
                }
                D3D12_DEPTH_STENCIL_DESC& to = g.DepthStencilState;
                to.DepthEnable = d.DepthEnable;
                put(&to.DepthWriteMask, d.DepthWriteMask);
                put(&to.DepthFunc, d.DepthFunc);
                to.StencilEnable = d.StencilEnable;
                to.StencilReadMask = d.FrontFace.StencilReadMask;
                to.StencilWriteMask = d.FrontFace.StencilWriteMask;
                face_of(d.FrontFace, &to.FrontFace);
                face_of(d.BackFace, &to.BackFace);
            }
            break;
        }
        case kInputLayout:
            ok = reader.take(&g.InputLayout);
            graphics_part = true;
            break;
        case kIbStripCut:
            ok = reader.take(reinterpret_cast<uint32_t*>(&g.IBStripCutValue));
            break;
        case kPrimitiveTopology:
            ok = reader.take(reinterpret_cast<uint32_t*>(&g.PrimitiveTopologyType));
            break;
        case kRenderTargetFormats: {
            D3D12_RT_FORMAT_ARRAY formats;
            ok = reader.take(&formats);
            if (ok) {
                if (formats.NumRenderTargets > 8) {
                    return E_INVALIDARG;
                }
                g.NumRenderTargets = formats.NumRenderTargets;
                std::memcpy(g.RTVFormats, formats.RTFormats, sizeof g.RTVFormats);
            }
            graphics_part = true;
            break;
        }
        case kDepthStencilFormat:
            ok = reader.take(reinterpret_cast<uint32_t*>(&g.DSVFormat));
            break;
        case kSampleDesc:
            ok = reader.take(&g.SampleDesc);
            break;
        case kNodeMask: {
            UINT mask = 0;
            ok = reader.take(&mask);
            if (ok && mask != 0 && mask != 1) {
                return E_INVALIDARG;
            }
            break;
        }
        case kCachedPso: {
            D3D12_CACHED_PIPELINE_STATE cached;
            ok = reader.take(&cached);
            g.CachedPSO = cached;
            c.CachedPSO = cached;
            break;
        }
        case kFlags: {
            uint32_t flags = 0;
            ok = reader.take(&flags);
            std::memcpy(&g.Flags, &flags, sizeof flags);
            std::memcpy(&c.Flags, &flags, sizeof flags);
            break;
        }
        case kViewInstancing: {
            D3D12_VIEW_INSTANCING_DESC view;
            ok = reader.take(&view);
            if (ok && view.ViewInstanceCount > 1) {
                if (view.ViewInstanceCount > D3D12_MAX_VIEW_INSTANCE_COUNT ||
                    view.pViewInstanceLocations == nullptr) {
                    return E_INVALIDARG;
                }
                out->views.count = view.ViewInstanceCount;
                for (UINT i = 0; i < view.ViewInstanceCount; ++i) {
                    out->views.layers.push_back(
                        view.pViewInstanceLocations[i].RenderTargetArrayIndex);
                    if (view.pViewInstanceLocations[i].ViewportArrayIndex != 0) {
                        me::log("a view instance's viewport array index is ignored");
                    }
                }
                out->views.masking = (raw(view.Flags) &
                                      D3D12_VIEW_INSTANCING_FLAG_ENABLE_VIEW_INSTANCE_MASKING) != 0;
            }
            break;
        }
        case kMs:
            ok = reader.take(&out->mesh);
            break;
        case kAs:
            ok = reader.take(&out->amplification);
            break;
        default:
            return E_INVALIDARG; // a type that does not exist, or whose size is not known
        }
        if (!ok) {
            return E_INVALIDARG;
        }
    }
    // A shader named with a length and no bytes would be read through a null pointer.
    for (const D3D12_SHADER_BYTECODE* code :
         {&out->mesh, &out->amplification, &g.VS, &g.PS, &g.DS, &g.HS, &g.GS, &c.CS}) {
        if (code->BytecodeLength != 0 && code->pShaderBytecode == nullptr) {
            return E_INVALIDARG;
        }
    }
    if (reader.at != reader.size && reader.size - reader.at >= sizeof(uint32_t)) {
        return E_INVALIDARG;
    }
    if (compute_part == graphics_part) {
        return E_INVALIDARG; // neither a compute shader nor graphics state, or both
    }
    out->compute = compute_part;
    return S_OK;
}

} // namespace me::d3d12
