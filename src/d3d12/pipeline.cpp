#include "d3d12/pipeline.h"

#include <algorithm>
#include <initializer_list>
#include <map>
#include <strings.h>

#include <string>
#include <system_error>
#include <thread>

#include "core/binding.h"
#include "core/format.h"
#include "core/log.h"
#include "core/raw.h"
#include "d3d12/objects.h"
#include "shader/geometry.h"
#include "shader/raytracing.h"
#include "shader/signature.h"
#include "shader/translate.h"

namespace me::d3d12 {

// Size in bytes of the supported vertex formats, 0 for any other.
uint32_t vertex_format_size(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_UINT:
    case DXGI_FORMAT_R32G32B32A32_SINT:
        return 16;
    case DXGI_FORMAT_R32G32B32_FLOAT:
    case DXGI_FORMAT_R32G32B32_UINT:
    case DXGI_FORMAT_R32G32B32_SINT:
        return 12;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R16G16B16A16_SNORM:
    case DXGI_FORMAT_R16G16B16A16_SINT:
    case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_R32G32_UINT:
    case DXGI_FORMAT_R32G32_SINT:
        return 8;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UINT:
    case DXGI_FORMAT_R8G8B8A8_SNORM:
    case DXGI_FORMAT_R8G8B8A8_SINT:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R16G16_UNORM:
    case DXGI_FORMAT_R16G16_UINT:
    case DXGI_FORMAT_R16G16_SNORM:
    case DXGI_FORMAT_R16G16_SINT:
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R32_SINT:
        return 4;
    case DXGI_FORMAT_R8G8_UNORM:
    case DXGI_FORMAT_R8G8_UINT:
    case DXGI_FORMAT_R8G8_SNORM:
    case DXGI_FORMAT_R8G8_SINT:
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R16_SNORM:
    case DXGI_FORMAT_R16_SINT:
        return 2;
    case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_R8_UINT:
    case DXGI_FORMAT_R8_SNORM:
    case DXGI_FORMAT_R8_SINT:
        return 1;
    default:
        return 0;
    }
}

namespace {

// The way a logic operation sees a render target of this format: normalized values are turned to
// integers of the channel's size, integer targets are used as they are. False for a format
// Direct3D 12 allows no logic operation on.
bool logic_op_format(DXGI_FORMAT format, shader::LogicOpTarget* out) {
    struct Entry {
        uint32_t format;
        uint32_t kind;
        uint32_t max[4];
    };
    static constexpr uint32_t k32 = 0xffffffffU;
    static constexpr Entry kFormats[] = {
        {DXGI_FORMAT_R8G8B8A8_UNORM, 0, {255, 255, 255, 255}},
        {DXGI_FORMAT_B8G8R8A8_UNORM, 0, {255, 255, 255, 255}},
        {DXGI_FORMAT_B8G8R8X8_UNORM, 0, {255, 255, 255, 255}},
        {DXGI_FORMAT_R8G8_UNORM, 0, {255, 255, 255, 255}},
        {DXGI_FORMAT_R8_UNORM, 0, {255, 255, 255, 255}},
        {DXGI_FORMAT_R16G16B16A16_UNORM, 0, {65535, 65535, 65535, 65535}},
        {DXGI_FORMAT_R16G16_UNORM, 0, {65535, 65535, 65535, 65535}},
        {DXGI_FORMAT_R16_UNORM, 0, {65535, 65535, 65535, 65535}},
        {DXGI_FORMAT_R10G10B10A2_UNORM, 0, {1023, 1023, 1023, 3}},
        {DXGI_FORMAT_R8G8B8A8_UINT, 1, {255, 255, 255, 255}},
        {DXGI_FORMAT_R8G8_UINT, 1, {255, 255, 255, 255}},
        {DXGI_FORMAT_R8_UINT, 1, {255, 255, 255, 255}},
        {DXGI_FORMAT_R16G16B16A16_UINT, 1, {65535, 65535, 65535, 65535}},
        {DXGI_FORMAT_R16G16_UINT, 1, {65535, 65535, 65535, 65535}},
        {DXGI_FORMAT_R16_UINT, 1, {65535, 65535, 65535, 65535}},
        {DXGI_FORMAT_R32G32B32A32_UINT, 1, {k32, k32, k32, k32}},
        {DXGI_FORMAT_R32G32_UINT, 1, {k32, k32, k32, k32}},
        {DXGI_FORMAT_R32_UINT, 1, {k32, k32, k32, k32}},
        {DXGI_FORMAT_R10G10B10A2_UINT, 1, {1023, 1023, 1023, 3}},
        {DXGI_FORMAT_R8G8B8A8_SINT, 2, {0, 0, 0, 0}},
        {DXGI_FORMAT_R8G8_SINT, 2, {0, 0, 0, 0}},
        {DXGI_FORMAT_R8_SINT, 2, {0, 0, 0, 0}},
        {DXGI_FORMAT_R16G16B16A16_SINT, 2, {0, 0, 0, 0}},
        {DXGI_FORMAT_R16G16_SINT, 2, {0, 0, 0, 0}},
        {DXGI_FORMAT_R16_SINT, 2, {0, 0, 0, 0}},
        {DXGI_FORMAT_R32G32B32A32_SINT, 2, {0, 0, 0, 0}},
        {DXGI_FORMAT_R32G32_SINT, 2, {0, 0, 0, 0}},
        {DXGI_FORMAT_R32_SINT, 2, {0, 0, 0, 0}},
    };
    for (const Entry& entry : kFormats) {
        if (entry.format == static_cast<uint32_t>(format)) {
            out->kind = entry.kind;
            std::copy(std::begin(entry.max), std::end(entry.max), out->max);
            return true;
        }
    }
    return false;
} // namespace

} // namespace

namespace {

constexpr HRESULT kUnsupported = static_cast<HRESULT>(0x887A0004);

// Turns the stream output declaration of a pipeline into where the words of a captured vertex
// record go. The record holds the position in words 0 to 3 and the output of register N in words
// 4 + 4 * N to 7 + 4 * N.
bool stream_output_of(const D3D12_STREAM_OUTPUT_DESC& so,
                      const D3D12_SHADER_BYTECODE& vertex_shader, bool geometry_shader,
                      backend::StreamOutputDesc* out, std::string* error) {
    std::vector<shader::SignatureElement> signature;
    if (!shader::output_signature(vertex_shader.pShaderBytecode, vertex_shader.BytecodeLength,
                                  &signature)) {
        *error = "the vertex shader has no output signature";
        return false;
    }
    uint32_t cursor[4] = {0, 0, 0, 0};
    uint32_t slot_stream[4] = {0, 0, 0, 0};
    uint32_t slots_used = 0;
    for (UINT i = 0; i < so.NumEntries; ++i) {
        const D3D12_SO_DECLARATION_ENTRY& e = so.pSODeclaration[i];
        if (e.OutputSlot >= 4 || e.ComponentCount == 0 || e.ComponentCount > 4 ||
            e.StartComponent > 3 || e.StartComponent + e.ComponentCount > 4) {
            *error = "an entry has a slot or components that Direct3D 12 does not have";
            return false;
        }
        if (e.Stream >= 4 || (e.Stream != 0 && !geometry_shader)) {
            *error = "only a geometry shader has streams 1 to 3";
            return false;
        }
        // A buffer takes the output of one stream.
        if ((slots_used & (1u << e.OutputSlot)) != 0 && slot_stream[e.OutputSlot] != e.Stream) {
            *error = "a stream output buffer is written by more than one stream";
            return false;
        }
        slot_stream[e.OutputSlot] = e.Stream;
        slots_used |= 1u << e.OutputSlot;
        // No semantic name makes a hole of that many components.
        if (e.SemanticName == nullptr || e.SemanticName[0] == '\0') {
            cursor[e.OutputSlot] += uint32_t{e.ComponentCount} * 4;
            continue;
        }
        const shader::SignatureElement* found = nullptr;
        for (const shader::SignatureElement& element : signature) {
            if (element.semantic_index == e.SemanticIndex && element.stream == e.Stream &&
                strcasecmp(element.semantic.c_str(), e.SemanticName) == 0) {
                found = &element;
                break;
            }
        }
        if (found == nullptr) {
            *error = std::string("the vertex shader has no output ") + e.SemanticName +
                     std::to_string(e.SemanticIndex);
            return false;
        }
        const uint32_t base = found->system_value == 1 ? 0 : 4 + 4 * found->reg;
        out->entries.push_back({e.OutputSlot, cursor[e.OutputSlot], base + e.StartComponent,
                                e.ComponentCount, e.Stream});
        cursor[e.OutputSlot] += uint32_t{e.ComponentCount} * 4;
    }
    for (uint32_t slot = 0; slot < 4; ++slot) {
        if ((slots_used & (1u << slot)) == 0) {
            continue;
        }
        const uint32_t stride = slot < so.NumStrides && so.pBufferStrides != nullptr
                                    ? so.pBufferStrides[slot]
                                    : cursor[slot];
        if (stride < cursor[slot] || stride == 0 || stride % 4 != 0) {
            *error = "the stride of slot " + std::to_string(slot) +
                     " is not a multiple of 4 that holds its entries";
            return false;
        }
        out->strides[slot] = stride;
    }
    return !out->entries.empty();
}

bool has_bytecode(const D3D12_SHADER_BYTECODE& b) {
    return b.pShaderBytecode != nullptr && b.BytecodeLength != 0;
}

bool address_of(uint32_t mode, shader::AddressMode* out) {
    switch (mode) {
    case D3D12_TEXTURE_ADDRESS_MODE_WRAP:
        *out = shader::AddressMode::Repeat;
        return true;
    case D3D12_TEXTURE_ADDRESS_MODE_MIRROR:
        *out = shader::AddressMode::MirroredRepeat;
        return true;
    case D3D12_TEXTURE_ADDRESS_MODE_CLAMP:
        *out = shader::AddressMode::ClampToEdge;
        return true;
    case D3D12_TEXTURE_ADDRESS_MODE_BORDER:
        *out = shader::AddressMode::ClampToBorder;
        return true;
    case D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE:
        *out = shader::AddressMode::MirrorOnce;
        return true;
    default:
        return false;
    }
}

shader::FilterMode filter_of(uint32_t type) {
    return type == D3D12_FILTER_TYPE_POINT ? shader::FilterMode::Point : shader::FilterMode::Linear;
}

// A static sampler that has to be a sampler object, by register.
struct BoundSampler {
    uint32_t register_index;
    backend::SamplerDesc desc;
};

// The root signature's static samplers that a stage sees: those a constant in the shader can
// express in the form the converter takes, the others as sampler objects to bind. Returns false
// when a description holds a value that is not one of the enumerators.
// How the shaders' register spaces are renamed for this root signature.
const std::vector<shader::RegisterMove>& moves_of(const RootSignature* root) {
    static const std::vector<shader::RegisterMove> kNone;
    return root != nullptr ? root->model().moves : kNone;
}

bool static_samplers_of(const RootSignature* root, D3D12_SHADER_VISIBILITY stage,
                        std::vector<shader::StaticSampler>* out, std::vector<BoundSampler>* bound) {
    if (root == nullptr) {
        return true;
    }
    for (const D3D12_STATIC_SAMPLER_DESC& d : root->model().static_samplers) {
        const uint32_t visibility = raw(d.ShaderVisibility);
        if (visibility != D3D12_SHADER_VISIBILITY_ALL && visibility != raw(stage)) {
            continue;
        }
        const uint32_t filter = raw(d.Filter);
        const uint32_t border = raw(d.BorderColor);
        const uint32_t comparison = raw(d.ComparisonFunc);
        const uint32_t address[3] = {raw(d.AddressU), raw(d.AddressV), raw(d.AddressW)};
        backend::SamplerDesc object;
        if (border > D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE ||
            comparison > D3D12_COMPARISON_FUNC_ALWAYS ||
            !sampler_desc_of(filter, address, d.MipLODBias, d.MaxAnisotropy, comparison, d.MinLOD,
                             d.MaxLOD, &object)) {
            return false;
        }
        object.border = border;
        const bool mirrors_once = address[0] == D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE ||
                                  address[1] == D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE ||
                                  address[2] == D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE;
        if (d.RegisterSpace == 0 &&
            (object.lod_bias != 0.0f || mirrors_once || object.reduction != 0)) {
            bound->push_back({d.ShaderRegister, object});
            continue;
        }
        shader::StaticSampler s{};
        address_of(address[0], &s.address_u);
        address_of(address[1], &s.address_v);
        address_of(address[2], &s.address_w);
        const auto filter_enum = static_cast<D3D12_FILTER>(filter);
        s.register_index = d.ShaderRegister;
        s.register_space = d.RegisterSpace;
        s.min_filter = filter_of(D3D12_DECODE_MIN_FILTER(filter_enum));
        s.mag_filter = filter_of(D3D12_DECODE_MAG_FILTER(filter_enum));
        s.mip_filter = filter_of(D3D12_DECODE_MIP_FILTER(filter_enum));
        s.anisotropic = object.anisotropic;
        s.max_anisotropy = d.MaxAnisotropy;
        s.compare = object.compare;
        s.compare_function = comparison;
        s.min_lod = d.MinLOD;
        s.max_lod = d.MaxLOD;
        s.border = static_cast<shader::BorderColor>(border);
        out->push_back(s);
    }
    return true;
}

// Makes the sampler objects a converted shader reads among those that have to be bound.
bool bind_samplers(backend::GpuDevice& gpu, const std::vector<BoundSampler>& bound,
                   const std::vector<uint32_t>& used, uint32_t stages,
                   std::vector<backend::SetSampler>* out) {
    for (const BoundSampler& sampler : bound) {
        if (std::find(used.begin(), used.end(), sampler.register_index) == used.end()) {
            continue;
        }
        std::shared_ptr<backend::GpuSampler> made = gpu.create_sampler(sampler.desc);
        if (made == nullptr) {
            return false;
        }
        out->push_back({stages, sampler.register_index, std::move(made)});
    }
    return true;
}

} // namespace

namespace {

// The descriptor heap arrays a converted shader indexes, as the backend names them.
// The bytes each constant buffer register is declared to hold; where shaders disagree, the most.
std::vector<std::pair<uint32_t, uint32_t>>
declared_constant_bytes(std::initializer_list<const shader::Translation*> translations) {
    std::map<uint32_t, uint32_t> most;
    for (const shader::Translation* translation : translations) {
        for (size_t i = 0; i < translation->constant_buffers.size() &&
                           i < translation->constant_buffer_bytes.size();
             ++i) {
            uint32_t& bytes = most[translation->constant_buffers[i]];
            bytes = std::max(bytes, translation->constant_buffer_bytes[i]);
        }
    }
    return {most.begin(), most.end()};
}

std::vector<backend::HeapArraySpec> heap_specs_of(const shader::Translation& translation) {
    std::vector<backend::HeapArraySpec> specs;
    for (const shader::HeapArray& array : translation.heap_arrays) {
        backend::HeapArraySpec spec;
        spec.kind = array.kind == shader::HeapKind::Texture  ? backend::HeapArraySpec::Kind::Texture
                    : array.kind == shader::HeapKind::Buffer ? backend::HeapArraySpec::Kind::Buffer
                    : array.kind == shader::HeapKind::WritableBuffer
                        ? backend::HeapArraySpec::Kind::WritableBuffer
                    : array.kind == shader::HeapKind::WritableTexture
                        ? backend::HeapArraySpec::Kind::WritableTexture
                    : array.kind == shader::HeapKind::Constant
                        ? backend::HeapArraySpec::Kind::Constant
                        : backend::HeapArraySpec::Kind::Sampler;
        spec.dimension = array.dimension;
        spec.slot = array.slot;
        specs.push_back(spec);
    }
    return specs;
}

} // namespace

bool sampler_desc_of(uint32_t filter, const uint32_t address[3], float lod_bias,
                     uint32_t max_anisotropy, uint32_t comparison, float min_lod, float max_lod,
                     backend::SamplerDesc* out) {
    // The filter is bit fields: three filter types, anisotropy, and in bits 7 and 8 whether texels
    // are averaged, compared, or the least or greatest is taken.
    constexpr uint32_t kTypes = (D3D12_FILTER_TYPE_MASK << D3D12_MIN_FILTER_SHIFT) |
                                (D3D12_FILTER_TYPE_MASK << D3D12_MAG_FILTER_SHIFT) |
                                (D3D12_FILTER_TYPE_MASK << D3D12_MIP_FILTER_SHIFT) |
                                D3D12_ANISOTROPIC_FILTERING_BIT;
    constexpr uint32_t kReductions = 3U << D3D12_FILTER_REDUCTION_TYPE_SHIFT;
    if ((filter & ~(kTypes | kReductions)) != 0) {
        return false;
    }
    const uint32_t reduction = filter >> D3D12_FILTER_REDUCTION_TYPE_SHIFT;
    // Taking the least or the greatest of the texels is a Metal sampler setting on macOS 26 and
    // later; the backend refuses the sampler where it does not exist.
    out->reduction = reduction == D3D12_FILTER_REDUCTION_TYPE_MINIMUM   ? 1
                     : reduction == D3D12_FILTER_REDUCTION_TYPE_MAXIMUM ? 2
                                                                        : 0;
    for (int i = 0; i < 3; ++i) {
        if (address[i] < D3D12_TEXTURE_ADDRESS_MODE_WRAP ||
            address[i] > D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE) {
            return false;
        }
        out->address[i] = address[i];
    }
    const bool compare = reduction == D3D12_FILTER_REDUCTION_TYPE_COMPARISON;
    if (compare &&
        (comparison < D3D12_COMPARISON_FUNC_NEVER || comparison > D3D12_COMPARISON_FUNC_ALWAYS)) {
        return false;
    }
    const bool anisotropic = (filter & D3D12_ANISOTROPIC_FILTERING_BIT) != 0;
    // Metal asserts on a clamp that is backwards and on anisotropy outside 1 to 16, as D3D12 does.
    if (!(min_lod <= max_lod) || (anisotropic && (max_anisotropy < 1 || max_anisotropy > 16))) {
        return false;
    }
    const auto linear = [filter](uint32_t shift) {
        return ((filter >> shift) & D3D12_FILTER_TYPE_MASK) != D3D12_FILTER_TYPE_POINT;
    };
    out->min_linear = linear(D3D12_MIN_FILTER_SHIFT);
    out->mag_linear = linear(D3D12_MAG_FILTER_SHIFT);
    out->mip_linear = linear(D3D12_MIP_FILTER_SHIFT);
    out->anisotropic = anisotropic;
    out->max_anisotropy = max_anisotropy;
    out->compare = compare;
    out->compare_function = comparison;
    out->min_lod = min_lod;
    out->max_lod = max_lod;
    out->lod_bias = lod_bias == lod_bias ? std::clamp(lod_bias, -16.0f, 15.99f) : 0.0f;
    return true;
}

namespace {

// Checks that the three tessellation stages pass their values on in records of one shape, and
// fills what the draw needs from them.
HRESULT link_tessellation(const shader::Translation& vs, const shader::Translation& hs,
                          const shader::Translation& ds, backend::TessellationDesc* out) {
    const shader::TessInfo& v = vs.tess;
    const shader::TessInfo& h = hs.tess;
    const shader::TessInfo& d = ds.tess;
    const uint32_t domain = h.domain != 0 ? h.domain : d.domain;
    if (domain != 1 && domain != 2 && domain != 3) {
        log("tessellation: the domain is not a triangle, a quad or isolines");
        return kUnsupported;
    }
    if (!vs.heap_arrays.empty() || !hs.heap_arrays.empty()) {
        log("tessellation: the vertex and hull shaders cannot index the descriptor heaps");
        return kUnsupported;
    }
    if (h.output_vertices == 0 || h.output_vertices > 32) {
        log("tessellation: the hull shader makes no control points, or more than 32");
        return E_INVALIDARG;
    }
    if (v.point_bytes != h.input_bytes || v.points.size() != h.inputs.size()) {
        log("tessellation: the vertex shader's outputs are not what the hull shader reads");
        return kUnsupported;
    }
    out->vertex_bytes = v.point_bytes;
    out->point_bytes = h.point_bytes;
    out->patch_bytes = h.patch_bytes;
    out->output_points = h.output_vertices;
    out->domain = domain;
    out->spacing = h.spacing != 0 ? h.spacing : d.spacing != 0 ? d.spacing : 1;
    out->clockwise = (h.order != 0 ? h.order : d.order) != 2;
    out->point_mode = h.point_mode || d.point_mode;
    // What the domain shader reads is laid out as the hull shader wrote it.
    const auto place = [](const std::vector<shader::TessAttribute>& wanted,
                          const std::vector<shader::TessAttribute>& written,
                          std::vector<backend::TessValue>* values) {
        for (const shader::TessAttribute& value : wanted) {
            const auto found =
                std::find_if(written.begin(), written.end(), [&](const shader::TessAttribute& w) {
                    return w.location == value.location;
                });
            if (found == written.end() || found->kind != value.kind ||
                found->components != value.components) {
                return false;
            }
            values->push_back({value.location, value.kind, value.components, found->offset});
        }
        return true;
    };
    if (!place(d.points, h.points, &out->point_values) ||
        !place(d.patch, h.patch, &out->patch_values)) {
        log("tessellation: the domain shader reads a value the hull shader does not write");
        return E_INVALIDARG;
    }
    return S_OK;
}

} // namespace

HRESULT build_graphics_pipeline(backend::GpuDevice& gpu,
                                const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d,
                                std::shared_ptr<backend::GpuPipeline>* out,
                                const float* float_depth_bias, const D3D12_SHADER_BYTECODE* mesh,
                                const D3D12_SHADER_BYTECODE* amplification,
                                const ViewInstancing* views) {
    const uint32_t view_count = views != nullptr && views->count > 1 ? views->count : 0;
    const uint32_t cull = raw(d.RasterizerState.CullMode);
    const uint32_t fill = raw(d.RasterizerState.FillMode);
    const uint32_t topology = raw(d.PrimitiveTopologyType);
    // A mesh shader takes the vertex shader's place and says itself what it draws.
    if ((mesh == nullptr && (amplification != nullptr || !has_bytecode(d.VS))) ||
        (mesh != nullptr && (has_bytecode(d.VS) || has_bytecode(d.GS) ||
                             d.InputLayout.NumElements != 0 || !gpu.supports_mesh_shaders())) ||
        cull < D3D12_CULL_MODE_NONE || cull > D3D12_CULL_MODE_BACK ||
        fill < D3D12_FILL_MODE_WIREFRAME || fill > D3D12_FILL_MODE_SOLID ||
        (mesh == nullptr && topology < D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT) ||
        topology > D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH) {
        return E_INVALIDARG;
    }
    // Hull and domain shaders come together, and a patch draw needs them.
    const bool tessellated = has_bytecode(d.HS) && has_bytecode(d.DS);
    if (has_bytecode(d.HS) != has_bytecode(d.DS) ||
        (mesh == nullptr && tessellated != (topology == D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH)) ||
        (tessellated && (mesh != nullptr || has_bytecode(d.GS)))) {
        return tessellated && has_bytecode(d.GS) && mesh == nullptr ? kUnsupported : E_INVALIDARG;
    }
    if (d.NumRenderTargets > 8) {
        log("graphics pipeline uses a feature that is not supported yet");
        return kUnsupported;
    }
    // Stream output works from a vertex shader, a geometry shader or a domain shader, and the
    // primitives may be drawn too. Only stream 0 does either. A mesh pipeline has no stream output
    // in Direct3D 12.
    const bool streaming = d.StreamOutput.NumEntries != 0;
    // View instancing draws the pipeline once for each view, which a pipeline with a geometry
    // shader can do too, but not one with tessellation, a mesh shader or stream output.
    if (view_count > 1 && (tessellated || mesh != nullptr || streaming)) {
        log("view instancing is supported with a vertex shader, a geometry shader and a pixel "
            "shader only");
        return kUnsupported;
    }
    const bool rasterized_stream = d.StreamOutput.RasterizedStream != D3D12_SO_NO_RASTERIZED_STREAM;
    if (streaming &&
        (mesh != nullptr || (rasterized_stream && d.StreamOutput.RasterizedStream != 0 &&
                             (!has_bytecode(d.GS) || d.StreamOutput.RasterizedStream > 3)))) {
        log("stream output can rasterize a stream other than 0 from a geometry shader only, and "
            "not from a mesh pipeline");
        return kUnsupported;
    }
    // Metal has no conservative rasterization: a pipeline that asks for it for triangles draws
    // them larger by half a pixel's diagonal, made by a kernel between the vertex and the pixel
    // shader (see conservative_kernel_source).
    const bool conservative =
        raw(d.RasterizerState.ConservativeRaster) != D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;
    if (conservative && (has_bytecode(d.GS) || tessellated || mesh != nullptr || streaming ||
                         view_count > 1 || has_bytecode(d.HS) || has_bytecode(d.DS) ||
                         raw(d.PrimitiveTopologyType) != D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE)) {
        log("conservative rasterization is supported for triangles drawn by a vertex shader and a "
            "pixel shader only");
        return kUnsupported;
    }
    // Forcing a sample count would need Metal to run the pixel shader once for each pixel with no
    // target to draw into, and it runs it once for each sample.
    const UINT forced = d.RasterizerState.ForcedSampleCount;
    if (forced != 0 && forced != d.SampleDesc.Count) {
        log("graphics pipeline forces a sample count, which is not supported");
        return kUnsupported;
    }
    std::vector<backend::BlendTarget> blend;
    std::vector<shader::LogicOpTarget> logic_ops;
    bool dual_source = false;
    for (UINT i = 0; i < d.NumRenderTargets; ++i) {
        const auto& rt = d.BlendState.RenderTarget[d.BlendState.IndependentBlendEnable ? i : 0];
        shader::LogicOpTarget logic;
        if (rt.LogicOpEnable) {
            if (rt.BlendEnable) {
                return E_INVALIDARG; // Direct3D 12 refuses both on one target
            }
            const uint32_t operation = raw(rt.LogicOp);
            if (operation > D3D12_LOGIC_OP_OR_INVERTED ||
                !logic_op_format(d.RTVFormats[i], &logic)) {
                log("graphics pipeline uses a logic operation on a render target format that "
                    "does not have one");
                return E_INVALIDARG;
            }
            logic.target = i;
            logic.op = operation;
            logic_ops.push_back(logic);
        }
        backend::BlendTarget target;
        target.enable = rt.BlendEnable != FALSE;
        target.write_mask = rt.RenderTargetWriteMask;
        if ((target.write_mask & ~uint32_t{D3D12_COLOR_WRITE_ENABLE_ALL}) != 0) {
            return E_INVALIDARG;
        }
        if (target.enable) {
            target.source_color = raw(rt.SrcBlend);
            target.destination_color = raw(rt.DestBlend);
            target.color_op = raw(rt.BlendOp);
            target.source_alpha = raw(rt.SrcBlendAlpha);
            target.destination_alpha = raw(rt.DestBlendAlpha);
            target.alpha_op = raw(rt.BlendOpAlpha);
            const uint32_t factors[] = {target.source_color, target.destination_color,
                                        target.source_alpha, target.destination_alpha};
            for (const uint32_t factor : factors) {
                if (factor < D3D12_BLEND_ZERO || factor > D3D12_BLEND_INV_SRC1_ALPHA ||
                    factor == 12 || factor == 13) {
                    return E_INVALIDARG;
                }
                if (factor >= D3D12_BLEND_SRC1_COLOR) {
                    // The second source is the pixel shader's target 1.
                    dual_source = true;
                }
            }
            if (target.color_op < D3D12_BLEND_OP_ADD || target.color_op > D3D12_BLEND_OP_MAX ||
                target.alpha_op < D3D12_BLEND_OP_ADD || target.alpha_op > D3D12_BLEND_OP_MAX) {
                return E_INVALIDARG;
            }
        }
        blend.push_back(target);
    }

    std::vector<std::pair<uint32_t, uint32_t>> object_constant_bytes;
    backend::RenderPipelineDesc desc;
    std::vector<shader::VertexInput> inputs;
    std::map<UINT, uint32_t> next_offset;
    for (UINT i = 0; i < d.InputLayout.NumElements; ++i) {
        const D3D12_INPUT_ELEMENT_DESC& e = d.InputLayout.pInputElementDescs[i];
        const uint32_t slot_class = raw(e.InputSlotClass);
        if (slot_class > D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA) {
            return E_INVALIDARG;
        }
        const uint32_t size = vertex_format_size(e.Format);
        if (size == 0) {
            log("input layout uses a vertex format that is not supported yet");
            return kUnsupported;
        }
        // An appended element starts at the next multiple of its size, or of 4 if it is larger.
        uint32_t offset = e.AlignedByteOffset;
        if (offset == D3D12_APPEND_ALIGNED_ELEMENT) {
            const uint32_t alignment = size < 4 ? size : 4;
            offset = (next_offset[e.InputSlot] + alignment - 1) / alignment * alignment;
        }
        next_offset[e.InputSlot] = offset + size;
        inputs.push_back({e.SemanticName, e.SemanticIndex, i});
        desc.attributes.push_back({i, static_cast<uint32_t>(e.Format), offset, e.InputSlot});
        bool known = false;
        for (const auto& b : desc.bindings) {
            known = known || b.slot == e.InputSlot;
        }
        if (!known) {
            desc.bindings.push_back({e.InputSlot,
                                     slot_class == D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA,
                                     e.InstanceDataStepRate});
        }
    }

    const auto* root = dynamic_cast<RootSignature*>(d.pRootSignature);
    std::vector<shader::StaticSampler> samplers;
    std::vector<shader::StaticSampler> pixel_samplers;
    std::vector<BoundSampler> vertex_bound;
    std::vector<BoundSampler> pixel_bound;
    std::vector<shader::StaticSampler> hull_samplers;
    std::vector<shader::StaticSampler> domain_samplers;
    std::vector<BoundSampler> hull_bound;
    std::vector<BoundSampler> domain_bound;
    std::vector<shader::StaticSampler> geometry_samplers;
    std::vector<BoundSampler> geometry_bound;
    if (!static_samplers_of(
            root, mesh != nullptr ? D3D12_SHADER_VISIBILITY_MESH : D3D12_SHADER_VISIBILITY_VERTEX,
            &samplers, &vertex_bound) ||
        !static_samplers_of(root, D3D12_SHADER_VISIBILITY_PIXEL, &pixel_samplers, &pixel_bound) ||
        (tessellated &&
         (!static_samplers_of(root, D3D12_SHADER_VISIBILITY_HULL, &hull_samplers, &hull_bound) ||
          !static_samplers_of(root, D3D12_SHADER_VISIBILITY_DOMAIN, &domain_samplers,
                              &domain_bound)))) {
        return E_INVALIDARG;
    }
    if (has_bytecode(d.GS) && !static_samplers_of(root, D3D12_SHADER_VISIBILITY_GEOMETRY,
                                                  &geometry_samplers, &geometry_bound)) {
        return E_INVALIDARG;
    }

    shader::Translation vs;
    shader::Translation ps;
    std::string error;
    std::string ps_error;
    // The samples the mask lets through, of those the target has. Metal has no such state on the
    // pipeline, so a mask that leaves some out is applied by the pixel shader.
    const UINT count = d.SampleDesc.Count;
    const uint32_t every = count >= 1 && count < 32 ? (1U << count) - 1 : 0xffffffffU;
    const uint32_t sample_mask =
        (d.SampleMask & every) == every ? 0xffffffffU : d.SampleMask & every;
    // The two shaders are converted side by side. Without a pixel shader the pipeline only writes
    // depth and stencil.
    bool ps_ok = true;
    const auto convert_pixel = [&] {
        ps_ok = !has_bytecode(d.PS) ||
                shader::dxil_to_msl(d.PS.pShaderBytecode, d.PS.BytecodeLength, shader::Stage::Pixel,
                                    {}, pixel_samplers, &ps, &ps_error, 0, sample_mask, 0,
                                    moves_of(root), view_count, dual_source, logic_ops);
    };
    std::thread pixel_thread;
    if (has_bytecode(d.PS)) {
        try {
            pixel_thread = std::thread(convert_pixel);
        } catch (const std::system_error&) {
            log("no thread for the pixel shader, converting it after the vertex shader");
        }
    }
    // With a geometry shader, the vertex shader only captures its outputs for it.
    const bool geometry = has_bytecode(d.GS);
    const D3D12_SHADER_BYTECODE& first = mesh != nullptr ? *mesh : d.VS;
    shader::Stage first_stage = geometry || streaming || conservative ? shader::Stage::VertexCapture
                                                                      : shader::Stage::Vertex;
    // A vertex shader that streams out and also draws needs a second conversion: the shader that
    // captures is not the one that draws.
    const bool capture_and_draw = streaming && !geometry && !tessellated && rasterized_stream;
    if (tessellated) {
        first_stage = shader::Stage::TessVertex;
    }
    if (mesh != nullptr) {
        first_stage = shader::Stage::Mesh;
    }
    shader::Translation drawn;
    const bool vs_ok =
        shader::dxil_to_msl(first.pShaderBytecode, first.BytecodeLength, first_stage, inputs,
                            samplers, &vs, &error, 0, 0xffffffff, 0, moves_of(root), view_count) &&
        (!capture_and_draw ||
         shader::dxil_to_msl(first.pShaderBytecode, first.BytecodeLength, shader::Stage::Vertex,
                             inputs, samplers, &drawn, &error, 0, 0xffffffff, 0, moves_of(root),
                             view_count));
    // The vertex shader that captures is kept apart from the one that draws.
    std::string capture_msl;
    std::string capture_entry;
    const uint32_t capture_record_words = vs.capture.record_words;
    if (vs_ok && capture_and_draw) {
        capture_msl = std::move(vs.msl);
        capture_entry = std::move(vs.entry);
        vs = std::move(drawn);
    }
    shader::Translation gs;
    if (vs_ok && geometry) {
        std::string gs_error;
        if (!shader::dxil_to_msl(d.GS.pShaderBytecode, d.GS.BytecodeLength, shader::Stage::Geometry,
                                 {}, geometry_samplers, &gs, &gs_error, 0, 0xffffffff,
                                 vs.capture.record_words, moves_of(root), view_count)) {
            if (pixel_thread.joinable()) {
                pixel_thread.join();
            }
            log("geometry shader: " + gs_error);
            return E_INVALIDARG;
        }
    }
    // Where the vertex shader's outputs go in the stream output buffers.
    backend::StreamOutputDesc stream_output;
    if (vs_ok && streaming) {
        std::string so_error;
        if (!stream_output_of(d.StreamOutput,
                              geometry      ? d.GS
                              : tessellated ? d.DS
                                            : d.VS,
                              geometry, &stream_output, &so_error)) {
            if (pixel_thread.joinable()) {
                pixel_thread.join();
            }
            log("stream output: " + so_error);
            return E_INVALIDARG;
        }
    }
    // The hull and domain shaders of a tessellated draw.
    std::vector<std::pair<uint32_t, uint32_t>> tess_constant_bytes;
    shader::Translation hs;
    shader::Translation ds;
    if (vs_ok && tessellated) {
        std::string stage_error;
        const bool done = shader::dxil_to_msl(d.HS.pShaderBytecode, d.HS.BytecodeLength,
                                              shader::Stage::Hull, {}, hull_samplers, &hs,
                                              &stage_error, 0, 0xffffffff, 0, moves_of(root)) &&
                          shader::dxil_to_msl(d.DS.pShaderBytecode, d.DS.BytecodeLength,
                                              shader::Stage::Domain, {}, domain_samplers, &ds,
                                              &stage_error, 0, 0xffffffff, 0, moves_of(root));
        if (!done) {
            if (pixel_thread.joinable()) {
                pixel_thread.join();
            }
            log("tessellation shader: " + stage_error);
            return E_INVALIDARG;
        }
    }
    if (pixel_thread.joinable()) {
        pixel_thread.join();
    } else {
        convert_pixel();
    }
    if (!vs_ok) {
        log("vertex shader: " + error);
        return E_INVALIDARG;
    }
    if (!ps_ok) {
        log("pixel shader: " + ps_error);
        return E_INVALIDARG;
    }
    if (!bind_samplers(gpu, vertex_bound, vs.samplers, 1, &desc.samplers) ||
        !bind_samplers(gpu, pixel_bound, ps.samplers, 2, &desc.samplers)) {
        log("graphics pipeline has a static sampler that could not be made");
        return E_FAIL;
    }
    if (geometry && !bind_samplers(gpu, geometry_bound, gs.samplers, 8, &desc.samplers)) {
        log("graphics pipeline has a static sampler that could not be made");
        return E_FAIL;
    }
    if (tessellated) {
        if (!bind_samplers(gpu, vertex_bound, vs.samplers, 1, &desc.samplers) ||
            !bind_samplers(gpu, hull_bound, hs.samplers, 32, &desc.samplers) ||
            !bind_samplers(gpu, domain_bound, ds.samplers, 64, &desc.samplers)) {
            return E_FAIL;
        }
        backend::TessellationDesc tess;
        tess_constant_bytes = declared_constant_bytes({&vs, &hs});
        const HRESULT linked = link_tessellation(vs, hs, ds, &tess);
        if (FAILED(linked)) {
            return linked;
        }
        // The converter does not know how many control points a patch has: the hull shader says.
        for (const char* kind : {"patch(triangle, 0)", "patch(quad, 0)"}) {
            const size_t at = ds.msl.find(kind);
            if (at != std::string::npos) {
                ds.msl.replace(at + std::string(kind).size() - 2, 1,
                               std::to_string(tess.output_points));
            }
        }
        // The grid size the vertex kernel is given reads as zero in a kernel with stage input, so
        // the draw passes it, in the params slot, as a constant.
        const std::string grid = "uint3 spvStageInputSize [[grid_size]]";
        const size_t grid_at = vs.msl.find(grid);
        if (grid_at != std::string::npos) {
            vs.msl.replace(grid_at, grid.size(),
                           "constant uint3& spvStageInputSize [[buffer(" +
                               std::to_string(kTessParamsBuffer) + ")]]");
        }
        tess.vertex_msl = std::move(vs.msl);
        tess.vertex_entry = std::move(vs.entry);
        tess.hull_msl = std::move(hs.msl);
        tess.hull_entry = std::move(hs.entry);
        // Metal cannot draw isolines, nor a domain shader that reads the factors: those patches
        // are tessellated on the CPU and drawn from the captured vertices.
        const bool isolines = tess.domain == 3 || ds.tess.reads_factors;
        if (streaming || isolines) {
            // The domain shader again, as a kernel that writes its outputs for the points of a
            // tessellator that runs on the CPU, with the stream output kernels after it.
            shader::Translation capture;
            std::string capture_error;
            if (!shader::dxil_to_msl(d.DS.pShaderBytecode, d.DS.BytecodeLength,
                                     shader::Stage::DomainCapture, {}, domain_samplers, &capture,
                                     &capture_error, 0, 0xffffffff, 0, moves_of(root))) {
                log("stream output from the domain shader: " + capture_error);
                return E_INVALIDARG;
            }
            if (tess.point_mode && rasterized_stream) {
                log("a domain shader that makes points cannot be drawn and streamed out");
                return kUnsupported;
            }
            if (!capture.heap_arrays.empty()) {
                log("stream output from a domain shader that indexes the descriptor heaps is not "
                    "supported");
                return kUnsupported;
            }
            for (const auto* list : {&tess.point_values, &tess.patch_values}) {
                for (const backend::TessValue& value : *list) {
                    if (value.location >= shader::kDomainTableLocations) {
                        log("stream output from a domain shader that reads a location above 31 "
                            "is not supported");
                        return kUnsupported;
                    }
                }
            }
            if (isolines) {
                // Metal cannot draw isolines: the lines the kernel makes are drawn from the
                // captured vertices, with the pipeline's pixel shader.
                shader::GeometryInfo info;
                info.record_words = capture.capture.record_words;
                info.position = capture.capture.position;
                info.varyings = capture.capture.varyings;
                tess.passthrough_msl = shader::passthrough_vertex_source(info);
                tess.passthrough_entry = "gs_passthrough";
            }
            tess.capture_msl = std::move(capture.msl);
            tess.capture_entry = std::move(capture.entry);
            tess.capture_words = capture.capture.record_words;
            if (streaming) {
                stream_output.rasterize = rasterized_stream;
                tess.stream_output = stream_output;
            }
        }
        desc.tessellation = std::move(tess);
        // The domain shader is the pipeline's own vertex function.
        vs = std::move(ds);
    }
    if (views != nullptr && views->count > 1) {
        desc.view_layers = views->layers;
        desc.view_masking = views->masking;
    }
    desc.mesh = mesh != nullptr;
    for (int axis = 0; axis < 3 && desc.mesh; ++axis) {
        desc.mesh_threads[axis] = vs.threads[axis];
    }
    desc.vertex_msl = std::move(vs.msl);
    desc.vertex_entry = std::move(vs.entry);
    desc.fragment_msl = std::move(ps.msl);
    desc.fragment_entry = std::move(ps.entry);
    desc.vertex_heap = heap_specs_of(vs);
    desc.fragment_heap = heap_specs_of(ps);
    desc.vertex_views = std::move(vs.buffer_views);
    desc.fragment_views = std::move(ps.buffer_views);
    if (amplification != nullptr) {
        std::vector<shader::StaticSampler> object_samplers;
        std::vector<BoundSampler> object_bound;
        shader::Translation as;
        std::string as_error;
        if (!static_samplers_of(root, D3D12_SHADER_VISIBILITY_AMPLIFICATION, &object_samplers,
                                &object_bound) ||
            !shader::dxil_to_msl(amplification->pShaderBytecode, amplification->BytecodeLength,
                                 shader::Stage::Amplification, {}, object_samplers, &as, &as_error,
                                 0, 0xffffffff, 0, moves_of(root)) ||
            !bind_samplers(gpu, object_bound, as.samplers, 16, &desc.samplers)) {
            log("amplification shader: " + as_error);
            return E_INVALIDARG;
        }
        for (int axis = 0; axis < 3; ++axis) {
            desc.object_threads[axis] = as.threads[axis];
        }
        desc.object_heap = heap_specs_of(as);
        desc.object_views = std::move(as.buffer_views);
        for (const auto& entry : declared_constant_bytes({&as})) {
            object_constant_bytes.push_back(entry);
        }
        desc.object_msl = std::move(as.msl);
        desc.object_entry = std::move(as.entry);
    }
    desc.constant_bytes = declared_constant_bytes({&vs, &ps, &gs});
    desc.constant_bytes.insert(desc.constant_bytes.end(), tess_constant_bytes.begin(),
                               tess_constant_bytes.end());
    desc.constant_bytes.insert(desc.constant_bytes.end(), object_constant_bytes.begin(),
                               object_constant_bytes.end());
    if (geometry) {
        backend::GeometryStageDesc stage;
        stage.kernel_msl = std::move(gs.msl);
        stage.kernel_entry = std::move(gs.entry);
        stage.views = std::move(gs.buffer_views);
        stage.heap = heap_specs_of(gs);
        stage.passthrough_msl = shader::passthrough_vertex_source(gs.geometry);
        stage.passthrough_entry = "gs_passthrough";
        if (streaming && rasterized_stream && d.StreamOutput.RasterizedStream != 0) {
            const uint32_t chosen = d.StreamOutput.RasterizedStream;
            if (gs.geometry.streams[chosen - 1].record_words == 0 ||
                !gs.geometry.streams[chosen - 1].position) {
                log("stream output: the geometry shader writes no position to stream " +
                    std::to_string(chosen) + ", which is rasterized");
                return E_INVALIDARG;
            }
            stage.raster_stream = chosen;
            stage.passthrough_msl = shader::raster_stream_vertex_source(gs.geometry, chosen);
        }
        stage.capture_words = capture_record_words;
        stage.input_vertices = gs.geometry.input_vertices;
        stage.output_kind = gs.geometry.output_kind;
        stage.max_vertices = gs.geometry.max_vertices;
        stage.max_primitives = gs.geometry.max_primitives;
        stage.record_words = gs.geometry.record_words;
        stage.invocations = gs.geometry.invocations;
        for (uint32_t k = 0; k < 3; ++k) {
            stage.stream_words[k] = gs.geometry.streams[k].record_words;
        }
        if (streaming) {
            for (const backend::StreamOutputEntry& entry : stream_output.entries) {
                if (entry.stream != 0 && stage.stream_words[entry.stream - 1] == 0) {
                    log("stream output: the geometry shader writes nothing to stream " +
                        std::to_string(entry.stream));
                    return E_INVALIDARG;
                }
            }
            stream_output.rasterize = rasterized_stream;
            stage.stream_output = std::move(stream_output);
        }
        desc.geometry = std::move(stage);
    } else if (conservative) {
        // The vertex shader captures, and a kernel makes every triangle larger.
        shader::GeometryInfo info;
        info.input_vertices = 3;
        info.output_kind = 2;
        info.max_vertices = 7;
        info.max_primitives = 5;
        info.record_words = vs.capture.record_words;
        info.position = true;
        info.varyings = vs.capture.varyings;
        backend::GeometryStageDesc stage;
        stage.kernel_msl = shader::conservative_kernel_source(vs.capture);
        stage.kernel_entry = "conservative";
        stage.passthrough_msl = shader::passthrough_vertex_source(info);
        stage.passthrough_entry = "gs_passthrough";
        stage.capture_words = capture_record_words;
        stage.input_vertices = 3;
        stage.output_kind = 2;
        stage.max_vertices = 7;
        stage.max_primitives = 5;
        stage.record_words = vs.capture.record_words;
        stage.conservative = true;
        desc.geometry = std::move(stage);
    } else if (streaming && !tessellated) {
        backend::GeometryStageDesc stage;
        stream_output.rasterize = rasterized_stream;
        stage.stream_output = std::move(stream_output);
        if (capture_and_draw) {
            stage.capture_msl = std::move(capture_msl);
            stage.capture_entry = std::move(capture_entry);
        }
        stage.capture_words = capture_record_words;
        stage.input_vertices = topology == D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT  ? 1
                               : topology == D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE ? 2
                                                                                : 3;
        desc.geometry = std::move(stage);
    }
    for (UINT i = 0; i < d.NumRenderTargets; ++i) {
        const uint32_t format = raw(d.RTVFormats[i]);
        if (format > DXGI_FORMAT_A4B4G4R4_UNORM) {
            return E_INVALIDARG;
        }
        desc.color_formats.push_back(format);
    }
    const uint32_t depth_format = raw(d.DSVFormat);
    const uint32_t depth_function = raw(d.DepthStencilState.DepthFunc);
    const uint32_t depth_mask = raw(d.DepthStencilState.DepthWriteMask);
    if (depth_format != DXGI_FORMAT_UNKNOWN && !is_depth_format(depth_format)) {
        log("depth format " + std::to_string(depth_format) + " is not supported yet");
        return kUnsupported;
    }
    if (d.DepthStencilState.StencilEnable) {
        if (!has_stencil(depth_format)) {
            return E_INVALIDARG; // stencil test without a stencil format
        }
        const D3D12_DEPTH_STENCILOP_DESC* faces[] = {&d.DepthStencilState.FrontFace,
                                                     &d.DepthStencilState.BackFace};
        backend::StencilFace* targets[] = {&desc.stencil_front, &desc.stencil_back};
        for (int i = 0; i < 2; ++i) {
            const uint32_t ops[] = {raw(faces[i]->StencilFailOp), raw(faces[i]->StencilDepthFailOp),
                                    raw(faces[i]->StencilPassOp)};
            const uint32_t function = raw(faces[i]->StencilFunc);
            for (const uint32_t op : ops) {
                if (op < D3D12_STENCIL_OP_KEEP || op > D3D12_STENCIL_OP_DECR) {
                    return E_INVALIDARG;
                }
            }
            if (function < D3D12_COMPARISON_FUNC_NEVER || function > D3D12_COMPARISON_FUNC_ALWAYS) {
                return E_INVALIDARG;
            }
            *targets[i] = {ops[0], ops[1], ops[2], function};
        }
        desc.stencil_test = true;
        desc.stencil_read_mask = d.DepthStencilState.StencilReadMask;
        desc.stencil_write_mask = d.DepthStencilState.StencilWriteMask;
        desc.stencil_back_read_mask = views != nullptr && views->separate_stencil_masks
                                          ? views->back_stencil_read_mask
                                          : desc.stencil_read_mask;
        desc.stencil_back_write_mask = views != nullptr && views->separate_stencil_masks
                                           ? views->back_stencil_write_mask
                                           : desc.stencil_write_mask;
    }
    if (d.DepthStencilState.DepthEnable &&
        (depth_format == DXGI_FORMAT_UNKNOWN || depth_function < D3D12_COMPARISON_FUNC_NEVER ||
         depth_function > D3D12_COMPARISON_FUNC_ALWAYS ||
         depth_mask > D3D12_DEPTH_WRITE_MASK_ALL)) {
        return E_INVALIDARG;
    }
    desc.depth_format = depth_format;
    desc.depth_test = d.DepthStencilState.DepthEnable != FALSE;
    desc.depth_write = depth_mask == D3D12_DEPTH_WRITE_MASK_ALL;
    desc.depth_function = depth_function;
    const uint32_t samples = d.SampleDesc.Count;
    if (samples != 1 && samples != 2 && samples != 4 && samples != 8) {
        return E_INVALIDARG;
    }
    if (samples > 1 && !gpu.supports_sample_count(
                           d.NumRenderTargets > 0 ? raw(d.RTVFormats[0]) : depth_format, samples)) {
        log("graphics pipeline uses a sample count this GPU does not support");
        return kUnsupported;
    }
    desc.sample_count = samples;
    if (sample_mask != 0xffffffffU && !has_bytecode(d.PS)) {
        // Without a pixel shader there is nothing to apply the mask: with no sample let through,
        // nothing is written, and a partial one is applied by a pixel shader that writes the
        // coverage and nothing else.
        if (sample_mask != 0) {
            desc.fragment_msl = "#include <metal_stdlib>\n"
                                "using namespace metal;\n"
                                "struct Coverage { uint mask [[sample_mask]]; };\n"
                                "fragment Coverage main0() {\n"
                                "    Coverage out;\n"
                                "    out.mask = " +
                                std::to_string(sample_mask) +
                                "u;\n"
                                "    return out;\n"
                                "}\n";
            desc.fragment_entry = "main0";
        } else {
            desc.depth_write = false;
            desc.stencil_write_mask = 0;
            desc.stencil_back_write_mask = 0;
        }
    }
    desc.alpha_to_coverage = d.BlendState.AlphaToCoverageEnable != FALSE;
    desc.blend = std::move(blend);
    desc.cull_mode = cull;
    desc.topology_type = topology;
    desc.front_counter_clockwise = d.RasterizerState.FrontCounterClockwise != FALSE;
    desc.wireframe = fill == D3D12_FILL_MODE_WIREFRAME;
    desc.depth_bias = float_depth_bias != nullptr ? *float_depth_bias
                                                  : static_cast<float>(d.RasterizerState.DepthBias);
    desc.depth_bias_slope = d.RasterizerState.SlopeScaledDepthBias;
    desc.depth_bias_clamp = d.RasterizerState.DepthBiasClamp;
    desc.depth_clip = d.RasterizerState.DepthClipEnable != FALSE;

    *out = gpu.create_render_pipeline(desc, &error);
    if (*out == nullptr) {
        log("pipeline: " + error);
        return E_FAIL;
    }
    return S_OK;
}

HRESULT build_raytracing_pipeline(backend::GpuDevice& gpu, shader::RtProgram& program,
                                  const RootSignature* root,
                                  std::shared_ptr<backend::GpuPipeline>* out, bool* addresses) {
    std::vector<shader::StaticSampler> samplers;
    std::vector<BoundSampler> bound;
    if (!static_samplers_of(root, D3D12_SHADER_VISIBILITY_ALL, &samplers, &bound)) {
        return E_INVALIDARG;
    }
    program.static_samplers = std::move(samplers);
    program.moves = moves_of(root);
    shader::Translation cs;
    std::string error;
    if (!shader::rt_to_msl(program, &cs, &error)) {
        log("ray tracing pipeline: " + error);
        return kUnsupported;
    }
    backend::ComputePipelineDesc desc;
    if (!bind_samplers(gpu, bound, cs.samplers, 4, &desc.samplers)) {
        log("ray tracing pipeline has a static sampler that could not be made");
        return E_FAIL;
    }
    desc.msl = std::move(cs.msl);
    desc.entry = std::move(cs.entry);
    for (int axis = 0; axis < 3; ++axis) {
        desc.threads[axis] = cs.threads[axis];
    }
    desc.views = std::move(cs.buffer_views);
    desc.constant_bytes = declared_constant_bytes({&cs});
    desc.heap = heap_specs_of(cs);
    for (const uint32_t reg : cs.uav_counters) {
        desc.counters |= 1U << reg;
    }
    desc.uav_loads = cs.uav_loads;
    *addresses = cs.ray_addresses;
    *out = gpu.create_compute_pipeline(desc, &error);
    if (*out == nullptr) {
        log("ray tracing pipeline: " + error);
        return E_FAIL;
    }
    return S_OK;
}

HRESULT build_compute_pipeline(backend::GpuDevice& gpu, const D3D12_COMPUTE_PIPELINE_STATE_DESC& d,
                               std::shared_ptr<backend::GpuPipeline>* out) {
    if (!has_bytecode(d.CS)) {
        return E_INVALIDARG;
    }
    if (raw(d.Flags) != D3D12_PIPELINE_STATE_FLAG_NONE) {
        log("compute pipeline uses a feature that is not supported yet");
        return kUnsupported;
    }
    std::vector<shader::StaticSampler> samplers;
    std::vector<BoundSampler> bound;
    const auto* root = dynamic_cast<RootSignature*>(d.pRootSignature);
    if (!static_samplers_of(root, D3D12_SHADER_VISIBILITY_ALL, &samplers, &bound)) {
        return E_INVALIDARG;
    }
    shader::Translation cs;
    std::string error;
    if (!shader::dxil_to_msl(d.CS.pShaderBytecode, d.CS.BytecodeLength, shader::Stage::Compute, {},
                             samplers, &cs, &error, 0, 0xffffffff, 0, moves_of(root))) {
        log("compute shader: " + error);
        return E_INVALIDARG;
    }
    backend::ComputePipelineDesc desc;
    if (!bind_samplers(gpu, bound, cs.samplers, 4, &desc.samplers)) {
        log("compute pipeline has a static sampler that could not be made");
        return E_FAIL;
    }
    desc.msl = std::move(cs.msl);
    desc.entry = std::move(cs.entry);
    for (int axis = 0; axis < 3; ++axis) {
        desc.threads[axis] = cs.threads[axis];
    }
    desc.views = std::move(cs.buffer_views);
    desc.constant_bytes = declared_constant_bytes({&cs});
    desc.heap = heap_specs_of(cs);
    for (const uint32_t reg : cs.uav_counters) {
        desc.counters |= 1U << reg;
    }
    desc.uav_loads = cs.uav_loads;
    if (cs.uav_loads != 0) {
        // The shader is converted again if a bound view turns out to need it.
        const auto* first = static_cast<const uint8_t*>(d.CS.pShaderBytecode);
        desc.repack = [code = std::vector<uint8_t>(first, first + d.CS.BytecodeLength), samplers,
                       moves = moves_of(root)](uint32_t packed, std::string* msl,
                                               std::string* failure) {
            shader::Translation again;
            if (!shader::dxil_to_msl(code.data(), code.size(), shader::Stage::Compute, {}, samplers,
                                     &again, failure, packed, 0xffffffff, 0, moves)) {
                return false;
            }
            *msl = std::move(again.msl);
            return true;
        };
    }
    *out = gpu.create_compute_pipeline(desc, &error);
    if (*out == nullptr) {
        log("compute pipeline: " + error);
        return E_FAIL;
    }
    return S_OK;
}

} // namespace me::d3d12
