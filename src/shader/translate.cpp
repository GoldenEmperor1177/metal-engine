#include "shader/translate.h"

// The experimental part of the converter's interface includes view instancing.
#define DXIL_SPV_ENABLE_EXPERIMENTAL_MULTIVIEW
#include <dxil_spirv_c.h>
#include <pthread.h>
#include <spirv_cross_c.h>

#include <algorithm>
#include <climits>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <unordered_map>

#include "core/binding.h"
#include "shader/resource_use.h"

namespace me::shader {
using namespace internal;
namespace {

struct Blob {
    dxil_spv_parsed_blob handle = nullptr;
    ~Blob() {
        if (handle != nullptr) {
            dxil_spv_parsed_blob_free(handle);
        }
    }
};

struct Converter {
    dxil_spv_converter handle = nullptr;
    ~Converter() {
        if (handle != nullptr) {
            dxil_spv_converter_free(handle);
        }
    }
};

struct CrossContext {
    spvc_context handle = nullptr;
    ~CrossContext() {
        if (handle != nullptr) {
            spvc_context_destroy(handle);
        }
    }
};

// The converter names a descriptor heap access by this register, space and range size.
constexpr uint32_t kHeapMarker = ~0u;

bool is_heap_access(const dxil_spv_d3d_binding& binding) {
    return binding.register_space == kHeapMarker && binding.register_index == kHeapMarker;
}

// Whether the binding is in a descriptor table of the local root signature of a ray tracing
// shader. Those are read through the descriptor heaps like a heap access, from an index the kernel
// makes from the handle in the shader record.
bool is_local_table(const ResourceUse& use, RtTableRange::Type type,
                    const dxil_spv_d3d_binding& binding) {
    for (const RtTableRange& range : use.local_tables) {
        if (range.type == type && range.register_space == binding.register_space &&
            binding.register_index >= range.register_index &&
            (range.count == UINT_MAX ||
             binding.register_index - range.register_index < range.count)) {
            return true;
        }
    }
    return false;
}

// The Metal texture dimension code of a converter texture kind, or -1.
int heap_dimension(dxil_spv_resource_kind kind) {
    switch (kind) {
    case DXIL_SPV_RESOURCE_KIND_TEXTURE_2D:
        return 0;
    case DXIL_SPV_RESOURCE_KIND_TEXTURE_2D_ARRAY:
        return 1;
    case DXIL_SPV_RESOURCE_KIND_TEXTURE_CUBE:
        return 2;
    case DXIL_SPV_RESOURCE_KIND_TEXTURE_CUBE_ARRAY:
        return 3;
    case DXIL_SPV_RESOURCE_KIND_TEXTURE_2DMS:
        return 4;
    case DXIL_SPV_RESOURCE_KIND_TYPED_BUFFER:
        return static_cast<int>(kHeapTypedBuffer);
    case DXIL_SPV_RESOURCE_KIND_TEXTURE_1D:
        return 6;
    case DXIL_SPV_RESOURCE_KIND_TEXTURE_1D_ARRAY:
        return 7;
    case DXIL_SPV_RESOURCE_KIND_TEXTURE_3D:
        return 8;
    default:
        return -1;
    }
}

// Whether the register is in an array after the first one: the array is bound with that one.
bool inside_array(const std::map<uint32_t, uint32_t>& arrays, uint32_t reg) {
    for (const auto& [first, length] : arrays) {
        if (reg > first && reg < first + length) {
            return true;
        }
    }
    return false;
}

// The binding under its space 0 name, when the root signature gave it one.
dxil_spv_d3d_binding moved(const ResourceUse& use, char kind, const dxil_spv_d3d_binding& binding) {
    dxil_spv_d3d_binding out = binding;
    if (use.moves == nullptr || binding.register_space == 0) {
        return out;
    }
    for (const RegisterMove& move : *use.moves) {
        if (move.kind == kind && move.space == binding.register_space &&
            binding.register_index >= move.first &&
            binding.register_index - move.first < move.count) {
            out.register_space = 0;
            out.register_index = move.to + (binding.register_index - move.first);
            break;
        }
    }
    return out;
}

std::string register_name(char kind, const dxil_spv_d3d_binding& binding) {
    std::string name = kind + std::to_string(binding.register_index);
    if (binding.register_space != 0) {
        name += " space" + std::to_string(binding.register_space);
    }
    if (binding.range_size != 1) {
        name += " (array)";
    }
    return name;
}

// Loads and stores of R11G11B10 texels kept in an R32_UINT view. A channel has 5 exponent bits,
// 6 or 5 mantissa bits and no sign. Packing drops the extra mantissa bits, which gives the same
// bits as the GPU's own writes to this format.
constexpr const char* kPackedR11G11B10 = R"(
inline uint spvPackSmallFloat(float value, uint m)
{
    const uint u = as_type<uint>(value);
    const uint infinity = 31u << m;
    if ((u & 0x7fffffffu) > 0x7f800000u)
        return infinity | 1u;
    if ((u >> 31) != 0u)
        return 0u;
    if (u == 0x7f800000u)
        return infinity;
    if (u < (113u << 23))
    {
        const uint drop = 23u - m + 113u - (u >> 23);
        return drop > 24u ? 0u : ((u & 0x7fffffu) | 0x800000u) >> drop;
    }
    return min((u - (112u << 23)) >> (23u - m), infinity - 1u);
}

inline uint4 spvPackR11G11B10(float4 v)
{
    return uint4(spvPackSmallFloat(v.x, 6u) | (spvPackSmallFloat(v.y, 6u) << 11) |
                 (spvPackSmallFloat(v.z, 5u) << 22));
}

template <typename Image, typename... At>
inline float4 spvLoadR11G11B10(Image image, At... at)
{
    const uint texel = image.read(at...).x;
    return float4(float(as_type<half>(ushort((texel & 0x7ffu) << 4))),
                  float(as_type<half>(ushort(((texel >> 11) & 0x7ffu) << 4))),
                  float(as_type<half>(ushort((texel >> 22) << 5))), 1.0);
}
)";

// Which texture unordered access views the compiled shader loads from. The compiler clears the
// non-readable mark of every image it finds a load for.
uint32_t loaded_images(spvc_compiler compiler) {
    spvc_resources resources = nullptr;
    const spvc_reflected_resource* list = nullptr;
    size_t count = 0;
    if (spvc_compiler_create_shader_resources(compiler, &resources) != SPVC_SUCCESS ||
        spvc_resources_get_resource_list_for_type(resources, SPVC_RESOURCE_TYPE_STORAGE_IMAGE,
                                                  &list, &count) != SPVC_SUCCESS) {
        return 0;
    }
    uint32_t loads = 0;
    for (size_t i = 0; i < count; ++i) {
        const uint32_t reg =
            spvc_compiler_get_decoration(compiler, list[i].id, SpvDecorationBinding);
        if (spvc_compiler_get_decoration(compiler, list[i].id, SpvDecorationDescriptorSet) ==
                kUavTextureSet &&
            reg < kMaxUavTextures &&
            spvc_compiler_has_decoration(compiler, list[i].id, SpvDecorationNonReadable) == 0) {
            loads |= 1U << reg;
        }
    }
    return loads;
}

// The values of one interface of a tessellation stage, laid out the way the converted shader's own
// struct has them: in the order of their locations, each at a multiple of its alignment. Returns
// false for a value this layout does not cover.
bool tess_layout(spvc_compiler compiler, spvc_resource_type kind, bool patch,
                 std::vector<TessAttribute>* out, uint32_t* bytes) {
    spvc_set active = nullptr;
    spvc_resources resources = nullptr;
    const spvc_reflected_resource* list = nullptr;
    size_t count = 0;
    if (spvc_compiler_get_active_interface_variables(compiler, &active) != SPVC_SUCCESS ||
        spvc_compiler_create_shader_resources_for_active_variables(compiler, &resources, active) !=
            SPVC_SUCCESS ||
        spvc_resources_get_resource_list_for_type(resources, kind, &list, &count) != SPVC_SUCCESS) {
        return false;
    }
    out->clear();
    for (size_t i = 0; i < count; ++i) {
        const bool is_patch =
            spvc_compiler_has_decoration(compiler, list[i].id, SpvDecorationPatch);
        if (is_patch != patch ||
            !spvc_compiler_has_decoration(compiler, list[i].id, SpvDecorationLocation)) {
            continue;
        }
        const spvc_type type = spvc_compiler_get_type_handle(compiler, list[i].base_type_id);
        const spvc_basetype base = spvc_type_get_basetype(type);
        if ((base != SPVC_BASETYPE_FP32 && base != SPVC_BASETYPE_UINT32 &&
             base != SPVC_BASETYPE_INT32) ||
            spvc_type_get_columns(type) != 1 || spvc_type_get_num_array_dimensions(type) != 0) {
            return false; // arrays, matrices and narrow or wide numbers are not carried
        }
        out->push_back({spvc_compiler_get_decoration(compiler, list[i].id, SpvDecorationLocation),
                        base == SPVC_BASETYPE_FP32     ? 0u
                        : base == SPVC_BASETYPE_UINT32 ? 1u
                                                       : 2u,
                        spvc_type_get_vector_size(type), 0});
    }
    std::sort(out->begin(), out->end(), [](const TessAttribute& a, const TessAttribute& b) {
        return a.location < b.location;
    });
    uint32_t at = 0;
    uint32_t widest = 4;
    for (TessAttribute& value : *out) {
        // Metal's vectors of three take the room of four.
        const uint32_t size = 4 * (value.components == 3 ? 4 : value.components);
        const uint32_t alignment = size < 4 ? 4 : size;
        at = (at + alignment - 1) / alignment * alignment;
        value.offset = at;
        at += size;
        widest = std::max(widest, alignment);
    }
    *bytes = (at + widest - 1) / widest * widest;
    return true;
}

// Whether a domain shader reads the tessellation factors (SV_TessFactor) in its code.
bool reads_tess_factors(spvc_compiler compiler) {
    spvc_set active = nullptr;
    spvc_resources resources = nullptr;
    const spvc_reflected_builtin_resource* list = nullptr;
    size_t count = 0;
    if (spvc_compiler_get_active_interface_variables(compiler, &active) != SPVC_SUCCESS ||
        spvc_compiler_create_shader_resources_for_active_variables(compiler, &resources, active) !=
            SPVC_SUCCESS ||
        spvc_resources_get_builtin_resource_list_for_type(
            resources, SPVC_BUILTIN_RESOURCE_TYPE_STAGE_INPUT, &list, &count) != SPVC_SUCCESS) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (list[i].builtin == SpvBuiltInTessLevelOuter ||
            list[i].builtin == SpvBuiltInTessLevelInner) {
            return true;
        }
    }
    return false;
}

// The settings the shader names for the tessellator.
void tess_modes(spvc_compiler compiler, TessInfo* info) {
    const SpvExecutionMode* modes = nullptr;
    size_t count = 0;
    if (spvc_compiler_get_execution_modes(compiler, &modes, &count) != SPVC_SUCCESS) {
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        switch (modes[i]) {
        case SpvExecutionModeTriangles:
            info->domain = 1;
            break;
        case SpvExecutionModeQuads:
            info->domain = 2;
            break;
        case SpvExecutionModeIsolines:
            info->domain = 3;
            break;
        case SpvExecutionModeSpacingEqual:
            info->spacing = 1;
            break;
        case SpvExecutionModeSpacingFractionalOdd:
            info->spacing = 2;
            break;
        case SpvExecutionModeSpacingFractionalEven:
            info->spacing = 3;
            break;
        case SpvExecutionModePointMode:
            info->point_mode = true;
            break;
        case SpvExecutionModeVertexOrderCw:
            info->order = 1;
            break;
        case SpvExecutionModeVertexOrderCcw:
            info->order = 2;
            break;
        case SpvExecutionModeOutputVertices:
            info->output_vertices =
                spvc_compiler_get_execution_mode_argument(compiler, SpvExecutionModeOutputVertices);
            break;
        default:
            break;
        }
    }
}

// The bytes each constant buffer the shader reads declares, in the order of `registers`.
std::vector<uint32_t> declared_sizes(spvc_compiler compiler,
                                     const std::vector<uint32_t>& registers) {
    std::vector<uint32_t> sizes(registers.size(), 0);
    spvc_resources resources = nullptr;
    const spvc_reflected_resource* list = nullptr;
    size_t count = 0;
    if (spvc_compiler_create_shader_resources(compiler, &resources) != SPVC_SUCCESS ||
        spvc_resources_get_resource_list_for_type(resources, SPVC_RESOURCE_TYPE_UNIFORM_BUFFER,
                                                  &list, &count) != SPVC_SUCCESS) {
        return sizes;
    }
    for (size_t i = 0; i < count; ++i) {
        const uint32_t reg =
            spvc_compiler_get_decoration(compiler, list[i].id, SpvDecorationBinding);
        size_t size = 0;
        if (spvc_compiler_get_decoration(compiler, list[i].id, SpvDecorationDescriptorSet) != 0 ||
            spvc_compiler_get_declared_struct_size(
                compiler, spvc_compiler_get_type_handle(compiler, list[i].base_type_id), &size) !=
                SPVC_SUCCESS) {
            continue;
        }
        for (size_t k = 0; k < registers.size(); ++k) {
            if (registers[k] == reg) {
                sizes[k] = static_cast<uint32_t>(size);
            }
        }
    }
    return sizes;
}

// When the compiler cannot tell how big a constant buffer is, because the shader indexes it with a
// value it does not know, it declares 64 KiB. Metal checks that a buffer bound to a reference of
// that type is as big, and an application's buffer is often smaller: Direct3D 12 only needs the
// part the shader reads to be there. A pointer is not checked; the buffer is read through it as
// the reference would have been.
void relax_constant_buffer_sizes(std::string* msl) {
    const std::string whole = "    float4 _m0[4096];\n};";
    for (size_t at = msl->find(whole); at != std::string::npos; at = msl->find(whole, at + 1)) {
        const size_t begin = msl->rfind("struct ", at);
        if (begin == std::string::npos) {
            continue;
        }
        const size_t name_end = msl->find('\n', begin);
        const std::string type = msl->substr(begin + 7, name_end - begin - 7);
        const std::string reference = "constant " + type + "& ";
        const size_t parameter = msl->find(reference, at);
        if (parameter == std::string::npos) {
            continue;
        }
        const size_t variable = parameter + reference.size();
        const size_t variable_end = msl->find(' ', variable);
        const std::string name = msl->substr(variable, variable_end - variable);
        const size_t body = msl->find("\n{\n", parameter);
        if (variable_end == std::string::npos || body == std::string::npos) {
            continue;
        }
        // The body first, so that the parameter's position does not move.
        std::string alias = "    constant ";
        alias.append(type).append("& ").append(name);
        alias.append(" = *reinterpret_cast<constant ").append(type).append("*>(");
        alias.append(name).append("_pointer);\n");
        msl->insert(body + 3, alias);
        msl->replace(parameter, variable_end - parameter, "constant float4* " + name + "_pointer");
    }
}

// Buffers (structured ones may have a counter) and two-dimensional textures are supported as
// unordered access views.
dxil_spv_bool remap_uav(void* userdata, const dxil_spv_uav_d3d_binding* d3d,
                        dxil_spv_uav_vulkan_binding* vulkan) {
    auto& use = *static_cast<ResourceUse*>(userdata);
    const bool heap = is_heap_access(d3d->d3d_binding) ||
                      is_local_table(use, RtTableRange::Type::UnorderedAccess, d3d->d3d_binding);
    const dxil_spv_d3d_binding binding =
        heap ? d3d->d3d_binding : moved(use, 'u', d3d->d3d_binding);
    if (heap) {
        *vulkan = {};
        const bool texel = binding.kind == DXIL_SPV_RESOURCE_KIND_TYPED_BUFFER;
        const bool array = binding.kind == DXIL_SPV_RESOURCE_KIND_TEXTURE_2D_ARRAY;
        if (texel || array || binding.kind == DXIL_SPV_RESOURCE_KIND_TEXTURE_2D) {
            use.heap_writable_textures.insert(texel ? kHeapTypedBuffer : array ? 1 : 0);
            vulkan->buffer_binding.set = texel   ? kHeapWritableTexelSet
                                         : array ? kHeapWritableArraySet
                                                 : kHeapWritableTextureSet;
            vulkan->buffer_binding.binding = 0;
            vulkan->buffer_binding.bindless.use_heap = DXIL_SPV_TRUE;
            vulkan->buffer_binding.descriptor_type =
                texel ? DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_TEXEL_BUFFER
                      : DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
            return DXIL_SPV_TRUE;
        }
        if (binding.kind != DXIL_SPV_RESOURCE_KIND_STRUCTURED_BUFFER &&
            binding.kind != DXIL_SPV_RESOURCE_KIND_RAW_BUFFER) {
            use.refused.insert("a resource of this kind written through the descriptor heap");
            return DXIL_SPV_TRUE;
        }
        use.heap_writable_buffers = true;
        vulkan->buffer_binding.set = kHeapWritableBufferSet;
        vulkan->buffer_binding.binding = 0;
        vulkan->buffer_binding.bindless.use_heap = DXIL_SPV_TRUE;
        vulkan->buffer_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO;
        return DXIL_SPV_TRUE;
    }
    if (binding.kind == DXIL_SPV_RESOURCE_KIND_TEXTURE_2D ||
        binding.kind == DXIL_SPV_RESOURCE_KIND_TEXTURE_2D_ARRAY ||
        binding.kind == DXIL_SPV_RESOURCE_KIND_TEXTURE_1D ||
        binding.kind == DXIL_SPV_RESOURCE_KIND_TEXTURE_1D_ARRAY ||
        binding.kind == DXIL_SPV_RESOURCE_KIND_TEXTURE_3D ||
        binding.kind == DXIL_SPV_RESOURCE_KIND_TYPED_BUFFER) {
        if (d3d->has_counter || binding.register_space != 0 ||
            binding.register_index >= kMaxUavTextures || binding.range_size != 1) {
            use.refused.insert(register_name('u', binding) + " texture");
        }
        use.uav_textures.insert(binding.register_index);
        *vulkan = {};
        vulkan->buffer_binding.set = kUavTextureSet;
        vulkan->buffer_binding.binding = binding.register_index;
        // A typed buffer is a Metal texture over a buffer, in the same slots as a texture.
        vulkan->buffer_binding.descriptor_type = binding.kind == DXIL_SPV_RESOURCE_KIND_TYPED_BUFFER
                                                     ? DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_TEXEL_BUFFER
                                                     : DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
        return DXIL_SPV_TRUE;
    }
    if ((binding.kind != DXIL_SPV_RESOURCE_KIND_STRUCTURED_BUFFER &&
         binding.kind != DXIL_SPV_RESOURCE_KIND_RAW_BUFFER) ||
        (d3d->has_counter && binding.kind != DXIL_SPV_RESOURCE_KIND_STRUCTURED_BUFFER) ||
        binding.register_space != 0 || binding.register_index >= kMaxUnorderedAccessViews) {
        use.refused.insert(register_name('u', binding));
    }
    // An array takes consecutive slots, as the arrays of other resources do; a counter cannot be
    // shared by its elements.
    uint32_t length = binding.range_size;
    if (length == 0 || length == UINT_MAX) {
        length = binding.register_index < kMaxUnorderedAccessViews
                     ? kMaxUnorderedAccessViews - binding.register_index
                     : 0;
    }
    if (length == 0 || length > kMaxUnorderedAccessViews - binding.register_index ||
        (length > 1 && d3d->has_counter)) {
        use.refused.insert(register_name('u', binding));
        length = 1;
    }
    for (uint32_t i = 0; i < length && binding.register_index + i < kMaxUnorderedAccessViews; ++i) {
        use.unordered_access_views.insert(binding.register_index + i);
    }
    if (length > 1) {
        use.uav_arrays[binding.register_index] = length;
    }
    *vulkan = {};
    vulkan->buffer_binding.set = kUavSet;
    vulkan->buffer_binding.binding = binding.register_index;
    vulkan->buffer_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO;
    if (d3d->has_counter) {
        use.uav_counters.insert(binding.register_index);
        vulkan->counter_binding.set = kUavCounterSet;
        vulkan->counter_binding.binding = binding.register_index;
        vulkan->counter_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO;
    }
    return DXIL_SPV_TRUE;
}

// Constant buffer bN becomes uniform binding N of set 0; the MSL step then places it in a slot.
dxil_spv_bool remap_cbv(void* userdata, const dxil_spv_d3d_binding* d3d,
                        dxil_spv_cbv_vulkan_binding* vulkan) {
    auto& use = *static_cast<ResourceUse*>(userdata);
    const bool heap =
        is_heap_access(*d3d) || is_local_table(use, RtTableRange::Type::ConstantBuffer, *d3d);
    const dxil_spv_d3d_binding renamed = heap ? *d3d : moved(use, 'b', *d3d);
    d3d = &renamed;
    if (heap) {
        use.heap_constants = true;
        *vulkan = {};
        vulkan->push_constant = DXIL_SPV_FALSE;
        vulkan->vulkan.uniform_binding.set = kHeapConstantSet;
        vulkan->vulkan.uniform_binding.binding = 0;
        vulkan->vulkan.uniform_binding.bindless.use_heap = DXIL_SPV_TRUE;
        vulkan->vulkan.uniform_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_UBO;
        return DXIL_SPV_TRUE;
    }
    if (d3d->range_size == kHeapMarker) {
        // The converter also asks about an unbounded range of constant buffers when it is in its
        // bindless mode; one the shader really uses is found out after the conversion.
        use.unbounded_constant_buffers = true;
        *vulkan = {};
        vulkan->push_constant = DXIL_SPV_FALSE;
        vulkan->vulkan.uniform_binding.set = kHeapUnboundedConstantSet;
        vulkan->vulkan.uniform_binding.binding = 0;
        vulkan->vulkan.uniform_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_UBO;
        return DXIL_SPV_TRUE;
    }
    // An array of constant buffers takes consecutive slots from its first register; a range with
    // no upper bound takes every slot that is left.
    uint32_t length = d3d->range_size;
    if (length == 0 || length == UINT_MAX) {
        length = d3d->register_index < kMaxConstantBuffers
                     ? kMaxConstantBuffers - d3d->register_index
                     : 0;
    }
    if (d3d->register_space != 0 || d3d->register_index >= kMaxConstantBuffers || length == 0 ||
        length > kMaxConstantBuffers - d3d->register_index) {
        use.refused.insert(register_name('b', *d3d));
        length = 1;
    }
    for (uint32_t i = 0; i < length && d3d->register_index + i < kMaxConstantBuffers; ++i) {
        use.constant_buffers.insert(d3d->register_index + i);
    }
    if (length > 1) {
        use.constant_buffer_arrays[d3d->register_index] = length;
    }
    vulkan->push_constant = DXIL_SPV_FALSE;
    vulkan->vulkan.uniform_binding = {};
    vulkan->vulkan.uniform_binding.set = 0;
    vulkan->vulkan.uniform_binding.binding = d3d->register_index;
    vulkan->vulkan.uniform_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_UBO;
    return DXIL_SPV_TRUE;
}

// Other texture kinds fail the conversion.
dxil_spv_bool remap_srv(void* userdata, const dxil_spv_d3d_binding* d3d,
                        dxil_spv_srv_vulkan_binding* vulkan) {
    auto& use = *static_cast<ResourceUse*>(userdata);
    const bool heap =
        is_heap_access(*d3d) || is_local_table(use, RtTableRange::Type::ShaderResource, *d3d);
    const dxil_spv_d3d_binding renamed = heap ? *d3d : moved(use, 't', *d3d);
    d3d = &renamed;
    *vulkan = {};
    if (heap) {
        const bool buffer = d3d->kind == DXIL_SPV_RESOURCE_KIND_STRUCTURED_BUFFER ||
                            d3d->kind == DXIL_SPV_RESOURCE_KIND_RAW_BUFFER;
        const int dimension = heap_dimension(d3d->kind);
        if (!buffer && dimension < 0) {
            use.refused.insert("a resource of this kind read through the descriptor heap");
            return DXIL_SPV_TRUE;
        }
        if (buffer) {
            use.heap_buffers = true;
            vulkan->buffer_binding.set = kHeapBufferSet;
            vulkan->buffer_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO;
        } else {
            use.heap_textures.insert(static_cast<uint32_t>(dimension));
            // The sets the heap arrays can have, as argument buffers, are few: each kind of
            // texture the shader reads takes the next.
            auto set = use.heap_texture_sets.find(static_cast<uint32_t>(dimension));
            if (set == use.heap_texture_sets.end()) {
                const uint32_t next =
                    kHeapTextureSet + static_cast<uint32_t>(use.heap_texture_sets.size());
                if (next > kHeapTextureSet + 5) {
                    use.refused.insert(
                        "more than six kinds of texture read through the descriptor heap");
                }
                set = use.heap_texture_sets.emplace(static_cast<uint32_t>(dimension), next).first;
            }
            vulkan->buffer_binding.set = set->second;
            vulkan->buffer_binding.descriptor_type =
                d3d->kind == DXIL_SPV_RESOURCE_KIND_TYPED_BUFFER
                    ? DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_TEXEL_BUFFER
                    : DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
        }
        vulkan->buffer_binding.binding = 0;
        vulkan->buffer_binding.bindless.use_heap = DXIL_SPV_TRUE;
        return DXIL_SPV_TRUE;
    }
    // An acceleration structure takes one of the buffer view slots; the draw or dispatch puts the
    // structure of the buffer range bound there into it.
    if (d3d->kind == DXIL_SPV_RESOURCE_KIND_RT_ACCELERATION_STRUCTURE) {
        if (d3d->register_space != 0 || d3d->register_index >= kBufferViewRegisters ||
            d3d->range_size != 1) {
            use.refused.insert(register_name('t', *d3d) + " acceleration structure");
        }
        use.buffer_views.insert(d3d->register_index);
        use.ray_tracing = true;
        vulkan->buffer_binding.set = kBufferViewSet;
        vulkan->buffer_binding.binding = d3d->register_index;
        vulkan->buffer_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
        return DXIL_SPV_TRUE;
    }
    // Structured and raw buffers become device buffers in their own descriptor set.
    if (d3d->kind == DXIL_SPV_RESOURCE_KIND_STRUCTURED_BUFFER ||
        d3d->kind == DXIL_SPV_RESOURCE_KIND_RAW_BUFFER) {
        // An array takes consecutive buffer view slots; one with no upper bound takes as many as
        // a shader can have.
        uint32_t length = d3d->range_size;
        if (length == 0 || length == UINT_MAX) {
            length = kMaxBufferViews;
        }
        if (d3d->register_space != 0 || d3d->register_index >= kBufferViewRegisters ||
            length > kBufferViewRegisters - d3d->register_index) {
            use.refused.insert(register_name('t', *d3d) + " buffer");
            length = 1;
        }
        for (uint32_t i = 0; i < length && d3d->register_index + i < kBufferViewRegisters; ++i) {
            use.buffer_views.insert(d3d->register_index + i);
        }
        if (length > 1) {
            use.buffer_view_arrays[d3d->register_index] = length;
        }
        vulkan->buffer_binding.set = kBufferViewSet;
        vulkan->buffer_binding.binding = d3d->register_index;
        vulkan->buffer_binding.descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO;
        return DXIL_SPV_TRUE;
    }
    // Two-dimensional textures (multisampled too), their arrays and cube maps; the Metal texture
    // type follows from
    // the shader, and the view bound at run time has to match it.
    const bool texture_kind = d3d->kind == DXIL_SPV_RESOURCE_KIND_TEXTURE_2D ||
                              d3d->kind == DXIL_SPV_RESOURCE_KIND_TEXTURE_2D_ARRAY ||
                              d3d->kind == DXIL_SPV_RESOURCE_KIND_TEXTURE_CUBE ||
                              d3d->kind == DXIL_SPV_RESOURCE_KIND_TEXTURE_CUBE_ARRAY ||
                              d3d->kind == DXIL_SPV_RESOURCE_KIND_TEXTURE_2DMS ||
                              d3d->kind == DXIL_SPV_RESOURCE_KIND_TEXTURE_1D ||
                              d3d->kind == DXIL_SPV_RESOURCE_KIND_TEXTURE_1D_ARRAY ||
                              d3d->kind == DXIL_SPV_RESOURCE_KIND_TEXTURE_3D ||
                              d3d->kind == DXIL_SPV_RESOURCE_KIND_TYPED_BUFFER;
    // An array of textures, indexed by the shader, takes consecutive texture slots from its first
    // register. A range with no upper bound takes every slot left.
    const uint32_t limit = d3d->stage == DXIL_SPV_STAGE_COMPUTE ? kUavTextureBase : kMaxTextures;
    uint32_t length = d3d->range_size;
    if (length == 0 || length == UINT_MAX) {
        length = d3d->register_index < limit ? limit - d3d->register_index : 0;
    }
    if (!texture_kind || d3d->register_space != 0 || d3d->register_index >= limit || length == 0 ||
        length > limit - d3d->register_index ||
        (length != 1 && d3d->kind == DXIL_SPV_RESOURCE_KIND_TYPED_BUFFER)) {
        use.refused.insert(register_name('t', *d3d) + " texture");
        length = 1;
    }
    if (d3d->register_index < limit) {
        for (uint32_t i = 0; i < length; ++i) {
            use.textures.insert(d3d->register_index + i);
        }
        if (length > 1) {
            use.texture_arrays[d3d->register_index] = length;
        }
    }
    vulkan->buffer_binding.set = kTextureSet;
    vulkan->buffer_binding.binding = d3d->register_index;
    vulkan->buffer_binding.descriptor_type = d3d->kind == DXIL_SPV_RESOURCE_KIND_TYPED_BUFFER
                                                 ? DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_TEXEL_BUFFER
                                                 : DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
    return DXIL_SPV_TRUE;
}

dxil_spv_bool remap_sampler(void* userdata, const dxil_spv_d3d_binding* d3d,
                            dxil_spv_vulkan_binding* vulkan) {
    auto& use = *static_cast<ResourceUse*>(userdata);
    const bool heap =
        is_heap_access(*d3d) || is_local_table(use, RtTableRange::Type::Sampler, *d3d);
    const dxil_spv_d3d_binding renamed = heap ? *d3d : moved(use, 's', *d3d);
    d3d = &renamed;
    if (heap) {
        use.heap_samplers = true;
        *vulkan = {};
        vulkan->set = kHeapSamplerSet;
        vulkan->binding = 0;
        vulkan->bindless.use_heap = DXIL_SPV_TRUE;
        vulkan->descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
        return DXIL_SPV_TRUE;
    }
    uint32_t length = d3d->range_size;
    if (length == 0 || length == UINT_MAX) {
        length = d3d->register_index < kMaxSamplers ? kMaxSamplers - d3d->register_index : 0;
    }
    if (d3d->register_space != 0 || d3d->register_index >= kMaxSamplers || length == 0 ||
        length > kMaxSamplers - d3d->register_index) {
        use.refused.insert(register_name('s', *d3d));
        length = 1;
    }
    for (uint32_t i = 0; i < length && d3d->register_index + i < kMaxSamplers; ++i) {
        use.samplers.insert(d3d->register_index + i);
    }
    if (length > 1) {
        use.sampler_arrays[d3d->register_index] = length;
    }
    *vulkan = {};
    vulkan->set = kSamplerSet;
    vulkan->binding = d3d->register_index;
    vulkan->descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
    return DXIL_SPV_TRUE;
}

spvc_msl_sampler_filter filter_of(FilterMode mode) {
    return mode == FilterMode::Point ? SPVC_MSL_SAMPLER_FILTER_NEAREST
                                     : SPVC_MSL_SAMPLER_FILTER_LINEAR;
}

// Returns false for a mode that a Metal constant sampler cannot express.
bool address_of(AddressMode mode, spvc_msl_sampler_address* out) {
    switch (mode) {
    case AddressMode::Repeat:
        *out = SPVC_MSL_SAMPLER_ADDRESS_REPEAT;
        return true;
    case AddressMode::MirroredRepeat:
        *out = SPVC_MSL_SAMPLER_ADDRESS_MIRRORED_REPEAT;
        return true;
    case AddressMode::ClampToEdge:
        *out = SPVC_MSL_SAMPLER_ADDRESS_CLAMP_TO_EDGE;
        return true;
    case AddressMode::ClampToBorder:
        *out = SPVC_MSL_SAMPLER_ADDRESS_CLAMP_TO_BORDER;
        return true;
    case AddressMode::MirrorOnce:
        return false;
    }
    return false;
}

bool constexpr_sampler_of(const StaticSampler& s, spvc_msl_constexpr_sampler* out) {
    spvc_msl_constexpr_sampler_init(out);
    out->min_filter = filter_of(s.min_filter);
    out->mag_filter = filter_of(s.mag_filter);
    out->mip_filter = s.mip_filter == FilterMode::Point ? SPVC_MSL_SAMPLER_MIP_FILTER_NEAREST
                                                        : SPVC_MSL_SAMPLER_MIP_FILTER_LINEAR;
    if (!address_of(s.address_u, &out->s_address) || !address_of(s.address_v, &out->t_address) ||
        !address_of(s.address_w, &out->r_address)) {
        return false;
    }
    static constexpr spvc_msl_sampler_compare_func kCompare[] = {
        SPVC_MSL_SAMPLER_COMPARE_FUNC_NEVER,         SPVC_MSL_SAMPLER_COMPARE_FUNC_LESS,
        SPVC_MSL_SAMPLER_COMPARE_FUNC_EQUAL,         SPVC_MSL_SAMPLER_COMPARE_FUNC_LESS_EQUAL,
        SPVC_MSL_SAMPLER_COMPARE_FUNC_GREATER,       SPVC_MSL_SAMPLER_COMPARE_FUNC_NOT_EQUAL,
        SPVC_MSL_SAMPLER_COMPARE_FUNC_GREATER_EQUAL, SPVC_MSL_SAMPLER_COMPARE_FUNC_ALWAYS};
    if (s.compare) {
        if (s.compare_function < 1 || s.compare_function > 8) {
            return false;
        }
        out->compare_enable = SPVC_TRUE;
        out->compare_func = kCompare[s.compare_function - 1];
    }
    out->lod_clamp_enable = SPVC_TRUE;
    out->lod_clamp_min = s.min_lod;
    out->lod_clamp_max = s.max_lod;
    if (s.anisotropic) {
        out->anisotropy_enable = SPVC_TRUE;
        out->max_anisotropy = static_cast<int>(s.max_anisotropy < 1 ? 1 : s.max_anisotropy);
    }
    switch (s.border) {
    case BorderColor::TransparentBlack:
        out->border_color = SPVC_MSL_SAMPLER_BORDER_COLOR_TRANSPARENT_BLACK;
        break;
    case BorderColor::OpaqueBlack:
        out->border_color = SPVC_MSL_SAMPLER_BORDER_COLOR_OPAQUE_BLACK;
        break;
    case BorderColor::OpaqueWhite:
        out->border_color = SPVC_MSL_SAMPLER_BORDER_COLOR_OPAQUE_WHITE;
        break;
    }
    return true;
}

dxil_spv_bool remap_vertex_input(void* userdata, const dxil_spv_d3d_vertex_input* input,
                                 dxil_spv_vulkan_vertex_input* output) {
    const auto& inputs = *static_cast<const std::vector<VertexInput>*>(userdata);
    for (const auto& candidate : inputs) {
        if (candidate.semantic == input->semantic &&
            candidate.semantic_index == input->semantic_index) {
            output->location = candidate.location;
            return DXIL_SPV_TRUE;
        }
    }
    return DXIL_SPV_FALSE;
}

// SPIRV-Cross walks expression chains recursively, so a long chain from an odd shader needs far
// more stack than a caller's thread usually has. The conversion runs on a thread with a large one.
constexpr size_t kConversionStackBytes = size_t(128) << 20;

void* run_job(void* job) {
    (*static_cast<std::function<void()>*>(job))();
    return nullptr;
}

void run_on_large_stack(const std::function<void()>& job) {
    pthread_attr_t attributes;
    pthread_t thread;
    if (pthread_attr_init(&attributes) == 0) {
        const bool started = pthread_attr_setstacksize(&attributes, kConversionStackBytes) == 0 &&
                             pthread_create(&thread, &attributes, run_job,
                                            const_cast<std::function<void()>*>(&job)) == 0;
        pthread_attr_destroy(&attributes);
        if (started) {
            pthread_join(thread, nullptr);
            return;
        }
    }
    job();
}

// Runs a conversion on a large stack, and turns what it throws, an allocation that cannot be made
// for a damaged shader above all, into a failure with a message.
bool guarded(const std::function<void()>& job, std::string* error) {
    bool threw = false;
    std::string what;
    run_on_large_stack([&] {
        try {
            job();
        } catch (const std::exception& e) {
            threw = true;
            what = e.what();
        } catch (...) {
            threw = true;
            what = "an unknown error";
        }
    });
    if (threw) {
        *error = "the shader could not be converted: " + what;
        return false;
    }
    return true;
}

// The options of the three stages of a tessellated draw. A vertex shader runs as a compute kernel
// that writes its outputs for every vertex, a hull shader as one that reads those and writes the
// control points, the patch values and the tessellation factors of every patch, and a domain
// shader as the post-tessellation vertex function that reads them. They share the buffer slots
// below, which are the ones the shader's buffer views would take: such a shader has no views.
void configure_tessellation(spvc_compiler_options options, Stage stage, uint32_t index_type) {
    spvc_compiler_options_set_uint(options, SPVC_COMPILER_OPTION_MSL_INDIRECT_PARAMS_BUFFER_INDEX,
                                   kTessParamsBuffer);
    spvc_compiler_options_set_uint(options, SPVC_COMPILER_OPTION_MSL_SHADER_OUTPUT_BUFFER_INDEX,
                                   kTessOutputBuffer);
    spvc_compiler_options_set_uint(
        options, SPVC_COMPILER_OPTION_MSL_SHADER_PATCH_OUTPUT_BUFFER_INDEX, kTessPatchBuffer);
    spvc_compiler_options_set_uint(options,
                                   SPVC_COMPILER_OPTION_MSL_SHADER_TESS_FACTOR_OUTPUT_BUFFER_INDEX,
                                   kTessFactorBuffer);
    spvc_compiler_options_set_uint(options, SPVC_COMPILER_OPTION_MSL_SHADER_INPUT_BUFFER_INDEX,
                                   kTessInputBuffer);
    spvc_compiler_options_set_uint(options, SPVC_COMPILER_OPTION_MSL_SHADER_INDEX_BUFFER_INDEX,
                                   kTessIndexBuffer);
    if (stage == Stage::TessVertex) {
        spvc_compiler_options_set_bool(options, SPVC_COMPILER_OPTION_MSL_VERTEX_FOR_TESSELLATION,
                                       SPVC_TRUE);
        spvc_compiler_options_set_bool(options, SPVC_COMPILER_OPTION_MSL_CAPTURE_OUTPUT_TO_BUFFER,
                                       SPVC_TRUE);
        spvc_compiler_options_set_uint(options, SPVC_COMPILER_OPTION_MSL_VERTEX_INDEX_TYPE,
                                       index_type == 1   ? SPVC_MSL_INDEX_TYPE_UINT16
                                       : index_type == 2 ? SPVC_MSL_INDEX_TYPE_UINT32
                                                         : SPVC_MSL_INDEX_TYPE_NONE);
    } else if (stage == Stage::Hull) {
        spvc_compiler_options_set_bool(options, SPVC_COMPILER_OPTION_MSL_CAPTURE_OUTPUT_TO_BUFFER,
                                       SPVC_TRUE);
        spvc_compiler_options_set_bool(options, SPVC_COMPILER_OPTION_MSL_MULTI_PATCH_WORKGROUP,
                                       SPVC_TRUE);
    }
}

// What every conversion sets: where the resources of the shader go, and the options that do not
// depend on the stage.
void setup_converter(Converter& converter, ResourceUse& use) {
    dxil_spv_converter_set_cbv_remapper(converter.handle, remap_cbv, &use);
    dxil_spv_converter_set_srv_remapper(converter.handle, remap_srv, &use);
    dxil_spv_converter_set_sampler_remapper(converter.handle, remap_sampler, &use);
    dxil_spv_converter_set_uav_remapper(converter.handle, remap_uav, &use);
    // Metal binds buffers at a multiple of four bytes, which is all the shader may assume.
    dxil_spv_option_ssbo_alignment alignment{};
    alignment.base.type = DXIL_SPV_OPTION_SSBO_ALIGNMENT;
    alignment.alignment = 4;
    dxil_spv_converter_add_option(converter.handle, &alignment.base);
    // The converter indexes the heaps only in its bindless mode, which wants root constant words to
    // hold descriptor table offsets. None is used: heap accesses index the heap from its start.
    dxil_spv_converter_set_root_constant_word_count(converter.handle, 4);
    // A shader may write or read a shading rate, which Metal has no such value for: the rate is
    // left out, and the shader shades at the full rate.
    dxil_spv_option_shader_quirk ignore_rate{};
    ignore_rate.base.type = DXIL_SPV_OPTION_SHADER_QUIRK;
    ignore_rate.quirk = DXIL_SPV_SHADER_QUIRK_IGNORE_PRIMITIVE_SHADING_RATE;
    dxil_spv_converter_add_option(converter.handle, &ignore_rate.base);
}

bool convert(const void* dxil, size_t size, Stage stage,
             const std::vector<VertexInput>& vertex_inputs,
             const std::vector<StaticSampler>& static_samplers, Translation* out,
             std::string* error, uint32_t packed_uavs, uint32_t sample_mask,
             uint32_t geometry_input_words, const std::vector<RegisterMove>& moves,
             uint32_t view_instances, bool dual_source,
             const std::vector<LogicOpTarget>& logic_ops) {
    if (looks_like_dxbc(dxil, size)) {
        return convert_dxbc(dxil, size, stage, vertex_inputs, static_samplers, out, error,
                            packed_uavs, sample_mask, geometry_input_words, moves, dual_source,
                            logic_ops);
    }
    // A domain shader that is run as a kernel is converted as the domain shader it is, and
    // rewritten afterwards.
    const Stage source = stage == Stage::DomainCapture ? Stage::Domain : stage;
    Blob blob;
    if (dxil_spv_parse_dxil_blob(dxil, size, &blob.handle) != DXIL_SPV_SUCCESS) {
        *error = "the shader is not a valid DXIL container";
        return false;
    }
    const dxil_spv_shader_stage found = dxil_spv_parsed_blob_get_shader_stage(blob.handle);
    const dxil_spv_shader_stage wanted =
        source == Stage::Vertex || source == Stage::VertexCapture || source == Stage::TessVertex
            ? DXIL_SPV_STAGE_VERTEX
        : source == Stage::Hull          ? DXIL_SPV_STAGE_HULL
        : source == Stage::Domain        ? DXIL_SPV_STAGE_DOMAIN
        : source == Stage::Pixel         ? DXIL_SPV_STAGE_PIXEL
        : source == Stage::Geometry      ? DXIL_SPV_STAGE_GEOMETRY
        : source == Stage::Mesh          ? DXIL_SPV_STAGE_MESH
        : source == Stage::Amplification ? DXIL_SPV_STAGE_AMPLIFICATION
                                         : DXIL_SPV_STAGE_COMPUTE;
    if (found != wanted) {
        *error = "the shader is for a different stage than the one it was given for";
        return false;
    }

    Converter converter;
    if (dxil_spv_create_converter(blob.handle, &converter.handle) != DXIL_SPV_SUCCESS) {
        *error = "could not create a DXIL converter";
        return false;
    }
    ResourceUse use;
    use.moves = &moves;
    use.dual_source = dual_source;
    use.logic_ops = logic_ops;
    setup_converter(converter, use);
    // With view instancing the draw is made once for each view, and the view number and the layer
    // of the view are read from a buffer the draw sets.
    if (view_instances > 1) {
        dxil_spv_option_view_instancing views{};
        views.base.type = DXIL_SPV_OPTION_VIEW_INSTANCING;
        views.enabled = DXIL_SPV_TRUE;
        // With a geometry shader the vertex shader that captures is not the last stage before the
        // rasterizer: the geometry shader is, and it writes the layer.
        views.last_pre_rasterization_stage =
            stage != Stage::Pixel && stage != Stage::VertexCapture ? DXIL_SPV_TRUE : DXIL_SPV_FALSE;
        views.view_index_to_view_instance_spec_id = UINT_MAX;
        views.view_instance_to_viewport_spec_id = UINT_MAX;
        dxil_spv_converter_add_option(converter.handle, &views.base);
        dxil_spv_converter_set_meta_descriptor(
            converter.handle, DXIL_SPV_META_DESCRIPTOR_DYNAMIC_VIEW_INSTANCING_OFFSETS,
            DXIL_SPV_META_DESCRIPTOR_KIND_UBO_CONTAINING_CONSTANT, kViewInstanceSet, 0);
        use.view_instancing = true;
    }
    if (stage == Stage::Vertex || stage == Stage::VertexCapture || stage == Stage::TessVertex) {
        dxil_spv_converter_set_vertex_input_remapper(
            converter.handle, remap_vertex_input,
            const_cast<std::vector<VertexInput>*>(&vertex_inputs));
    }
    if (dxil_spv_converter_run(converter.handle) != DXIL_SPV_SUCCESS) {
        *error = "the DXIL converter rejected the shader";
        return false;
    }
    dxil_spv_compiled_spirv spirv{};
    if (dxil_spv_converter_get_compiled_spirv(converter.handle, &spirv) != DXIL_SPV_SUCCESS) {
        *error = "the DXIL converter produced no SPIR-V";
        return false;
    }

    return internal::finish_msl(static_cast<const uint32_t*>(spirv.data),
                                spirv.size / sizeof(uint32_t), use, stage, static_samplers, out,
                                error, packed_uavs, sample_mask, geometry_input_words);
}

} // namespace

namespace internal {

bool run_guarded(const std::function<void()>& job, std::string* error) {
    return guarded(job, error);
}

bool library_entry_to_spirv(const void* dxil, size_t size, const std::string& entry,
                            const std::vector<RtLocalParameter>& record, ResourceUse& use,
                            std::vector<uint32_t>* spirv_out, std::string* error) {
    Blob blob;
    if (dxil_spv_parse_dxil_blob(dxil, size, &blob.handle) != DXIL_SPV_SUCCESS) {
        *error = "the shader library is not a valid DXIL container";
        return false;
    }
    Converter converter;
    if (dxil_spv_create_converter(blob.handle, &converter.handle) != DXIL_SPV_SUCCESS) {
        *error = "could not create a DXIL converter";
        return false;
    }
    setup_converter(converter, use);
    dxil_spv_converter_set_entry_point(converter.handle, entry.c_str());
    // The handle of a descriptor table in a record is turned into a heap index by a shift, whose
    // amount is a marker the kernel finds (see raytracing.cpp): 29 for resources, 30 for samplers.
    dxil_spv_option_sbt_descriptor_size_log2 sbt_sizes{};
    sbt_sizes.base = {DXIL_SPV_OPTION_SBT_DESCRIPTOR_SIZE_LOG2};
    sbt_sizes.size_log2_srv_uav_cbv = 29;
    sbt_sizes.size_log2_sampler = 30;
    dxil_spv_converter_add_option(converter.handle, &sbt_sizes.base);
    use.local_tables.clear();
    // The arguments in the shader table record, which the shader reads at these registers.
    for (const RtLocalParameter& parameter : record) {
        switch (parameter.kind) {
        case RtLocalParameter::Kind::Table:
            dxil_spv_converter_begin_local_root_descriptor_table(converter.handle);
            for (const RtTableRange& range : parameter.ranges) {
                use.local_tables.push_back(range);
                dxil_spv_converter_add_local_root_descriptor_table(
                    converter.handle,
                    range.type == RtTableRange::Type::ShaderResource ? DXIL_SPV_RESOURCE_CLASS_SRV
                    : range.type == RtTableRange::Type::UnorderedAccess
                        ? DXIL_SPV_RESOURCE_CLASS_UAV
                    : range.type == RtTableRange::Type::ConstantBuffer
                        ? DXIL_SPV_RESOURCE_CLASS_CBV
                        : DXIL_SPV_RESOURCE_CLASS_SAMPLER,
                    range.register_space, range.register_index, range.count, range.offset);
            }
            dxil_spv_converter_end_local_root_descriptor_table(converter.handle);
            break;
        case RtLocalParameter::Kind::Constants:
            dxil_spv_converter_add_local_root_constants(converter.handle, parameter.register_space,
                                                        parameter.register_index, parameter.words);
            break;
        case RtLocalParameter::Kind::ConstantBuffer:
        case RtLocalParameter::Kind::ShaderResource:
        case RtLocalParameter::Kind::UnorderedAccess:
            dxil_spv_converter_add_local_root_descriptor(
                converter.handle,
                parameter.kind == RtLocalParameter::Kind::ConstantBuffer
                    ? DXIL_SPV_RESOURCE_CLASS_CBV
                : parameter.kind == RtLocalParameter::Kind::ShaderResource
                    ? DXIL_SPV_RESOURCE_CLASS_SRV
                    : DXIL_SPV_RESOURCE_CLASS_UAV,
                parameter.register_space, parameter.register_index);
            break;
        }
    }
    if (dxil_spv_converter_run(converter.handle) != DXIL_SPV_SUCCESS) {
        *error = "the DXIL converter rejected the ray tracing shader " + entry;
        return false;
    }
    dxil_spv_compiled_spirv spirv{};
    if (dxil_spv_converter_get_compiled_spirv(converter.handle, &spirv) != DXIL_SPV_SUCCESS) {
        *error = "the DXIL converter produced no SPIR-V for " + entry;
        return false;
    }
    const auto* words = static_cast<const uint32_t*>(spirv.data);
    const size_t count = spirv.size / sizeof(uint32_t);
    spirv_out->assign(words, words + count);
    return true;
}

bool finish_msl(const uint32_t* spirv_words, size_t spirv_count, ResourceUse& use, Stage stage,
                const std::vector<StaticSampler>& static_samplers, Translation* out,
                std::string* error, uint32_t packed_uavs, uint32_t sample_mask,
                uint32_t geometry_input_words) {
    // Metal has no isolines. The hull and domain shaders of a set of them are converted as if they
    // were for quads, which only changes the structure of the factors the hull shader writes; the
    // tessellator that makes the lines runs on the CPU. The settings still say isolines.
    std::vector<uint32_t> as_quads;
    bool isolines = false;
    if (stage == Stage::Hull || stage == Stage::Domain || stage == Stage::DomainCapture) {
        for (size_t at = 5; at < spirv_count;) {
            const uint32_t length = spirv_words[at] >> 16;
            if (length == 0 || at + length > spirv_count) {
                break;
            }
            if ((spirv_words[at] & 0xffffU) == SpvOpExecutionMode && length >= 3 &&
                spirv_words[at + 2] == SpvExecutionModeIsolines) {
                if (!isolines) {
                    as_quads.assign(spirv_words, spirv_words + spirv_count);
                    isolines = true;
                }
                as_quads[at + 2] = SpvExecutionModeQuads;
            }
            at += length;
        }
        if (isolines) {
            spirv_words = as_quads.data();
        }
    }
    // A logic operation reads the target back as the shader writes it.
    std::vector<uint32_t> with_logic;
    if (stage == Stage::Pixel && !use.logic_ops.empty()) {
        if (!apply_logic_ops(spirv_words, spirv_count, use.logic_ops, &with_logic, error)) {
            return false;
        }
        spirv_words = with_logic.data();
        spirv_count = with_logic.size();
    }
    // Capture and the geometry kernel add the scratch buffer to the shader.
    std::vector<uint32_t> rewritten;
    if (stage == Stage::VertexCapture || stage == Stage::Geometry ||
        stage == Stage::DomainCapture) {
        const bool done =
            stage == Stage::VertexCapture
                ? capture_vertex_outputs(spirv_words, spirv_count, &rewritten, &out->capture, error)
            : stage == Stage::DomainCapture
                ? domain_capture(spirv_words, spirv_count, &rewritten, &out->capture, error)
                : geometry_to_compute(spirv_words, spirv_count, geometry_input_words, &rewritten,
                                      &out->geometry, error);
        if (!done) {
            return false;
        }
        spirv_words = rewritten.data();
        spirv_count = rewritten.size();
    }

    // Compute and pixel shaders write unordered access views. A pixel shader has no counters: its
    // buffer slots are the ones a counter would use.
    const bool writes_uavs = stage == Stage::Compute || stage == Stage::Pixel ||
                             stage == Stage::Mesh || stage == Stage::Amplification;
    if (!writes_uavs && (!use.unordered_access_views.empty() || !use.uav_textures.empty())) {
        use.refused.insert("unordered access outside a compute, pixel, mesh or amplification "
                           "shader");
    }
    if (stage != Stage::Compute && !use.uav_counters.empty()) {
        use.refused.insert("a counter on an unordered access view outside a compute shader");
    }
    for (const uint32_t reg : use.uav_counters) {
        // reg is below kMaxUnorderedAccessViews unless the shader was already refused.
        if (reg <= kUavCounterTop && use.unordered_access_views.count(kUavCounterTop - reg) != 0) {
            use.refused.insert("a counter on u" + std::to_string(reg) +
                               ", whose slot another view has");
        }
    }
    const bool scratch = stage == Stage::VertexCapture || stage == Stage::Geometry;
    // The scratch buffer of a geometry draw takes the slot the sixth buffer view would have.
    const bool tessellated = stage == Stage::TessVertex || stage == Stage::Hull ||
                             stage == Stage::Domain || stage == Stage::DomainCapture;
    const size_t max_views = tessellated                            ? 0
                             : (scratch && use.view_instancing)     ? kMaxBufferViews - 2
                             : scratch || use.ray_tracing_arguments ? kMaxBufferViews - 1
                                                                    : kMaxBufferViews;
    if (use.buffer_views.size() > max_views) {
        use.refused.insert("more than " + std::to_string(max_views) + " buffer views");
    }
    if (!use.refused.empty()) {
        *error = "the shader uses resources this version cannot bind:";
        const char* separator = " ";
        for (const std::string& name : use.refused) {
            *error += separator + name;
            separator = ", ";
        }
        return false;
    }

    CrossContext context;
    if (spvc_context_create(&context.handle) != SPVC_SUCCESS) {
        *error = "could not create a SPIR-V cross compiler context";
        return false;
    }
    spvc_parsed_ir ir = nullptr;
    spvc_compiler compiler = nullptr;
    spvc_compiler_options options = nullptr;
    const char* source = nullptr;
    if (spvc_context_parse_spirv(context.handle, spirv_words, spirv_count, &ir) != SPVC_SUCCESS ||
        spvc_context_create_compiler(context.handle, SPVC_BACKEND_MSL, ir,
                                     SPVC_CAPTURE_MODE_TAKE_OWNERSHIP, &compiler) != SPVC_SUCCESS ||
        spvc_compiler_create_compiler_options(compiler, &options) != SPVC_SUCCESS) {
        *error = spvc_context_get_last_error_string(context.handle);
        return false;
    }
    // Typed buffers are Metal texture buffers, not two-dimensional textures with a folded index.
    spvc_compiler_options_set_bool(options, SPVC_COMPILER_OPTION_MSL_TEXTURE_BUFFER_NATIVE,
                                   SPVC_TRUE);
    spvc_compiler_options_set_uint(options, SPVC_COMPILER_OPTION_MSL_VERSION,
                                   stage == Stage::Mesh || stage == Stage::Amplification ||
                                           use.ray_tracing
                                       ? SPVC_MAKE_MSL_VERSION(3, 0, 0)
                                       : SPVC_MAKE_MSL_VERSION(2, 3, 0));
    spvc_compiler_options_set_uint(options, SPVC_COMPILER_OPTION_MSL_PLATFORM,
                                   SPVC_MSL_PLATFORM_MACOS);
    if (stage == Stage::Pixel && !use.logic_ops.empty()) {
        spvc_compiler_options_set_bool(options, SPVC_COMPILER_OPTION_MSL_FRAMEBUFFER_FETCH_SUBPASS,
                                       SPVC_TRUE);
    }
    // D3D12 lets a pixel shader write fewer components than its render target has, leaving the
    // rest undefined. Metal refuses the pipeline, so every color output is widened to four.
    if (stage == Stage::Pixel) {
        spvc_compiler_options_set_uint(
            options, SPVC_COMPILER_OPTION_MSL_ADDITIONAL_FIXED_SAMPLE_MASK, sample_mask);
        spvc_compiler_options_set_bool(
            options, SPVC_COMPILER_OPTION_MSL_PAD_FRAGMENT_OUTPUT_COMPONENTS, SPVC_TRUE);
        for (unsigned target = 0; target < 8u /* D3D12 render targets */; ++target) {
            if (spvc_compiler_msl_set_fragment_output_components(compiler, target, 4) !=
                SPVC_SUCCESS) {
                *error = spvc_context_get_last_error_string(context.handle);
                return false;
            }
        }
    }
    // Dual source blending: Direct3D writes the second source to target 1, Metal as index 1 of
    // target 0.
    if (stage == Stage::Pixel && use.dual_source) {
        spvc_resources outputs = nullptr;
        const spvc_reflected_resource* list = nullptr;
        size_t count = 0;
        if (spvc_compiler_create_shader_resources(compiler, &outputs) != SPVC_SUCCESS ||
            spvc_resources_get_resource_list_for_type(outputs, SPVC_RESOURCE_TYPE_STAGE_OUTPUT,
                                                      &list, &count) != SPVC_SUCCESS) {
            *error = spvc_context_get_last_error_string(context.handle);
            return false;
        }
        for (size_t i = 0; i < count; ++i) {
            if (spvc_compiler_get_decoration(compiler, list[i].id, SpvDecorationLocation) == 1) {
                spvc_compiler_set_decoration(compiler, list[i].id, SpvDecorationLocation, 0);
                spvc_compiler_set_decoration(compiler, list[i].id, SpvDecorationIndex, 1);
            }
        }
    }
    if (stage == Stage::TessVertex || stage == Stage::Hull || stage == Stage::Domain) {
        configure_tessellation(options, stage, geometry_input_words);
    }
    const SpvExecutionModel model =
        stage == Stage::Vertex || stage == Stage::VertexCapture || stage == Stage::TessVertex
            ? SpvExecutionModelVertex
        : stage == Stage::Hull          ? SpvExecutionModelTessellationControl
        : stage == Stage::Domain        ? SpvExecutionModelTessellationEvaluation
        : stage == Stage::Pixel         ? SpvExecutionModelFragment
        : stage == Stage::Mesh          ? SpvExecutionModelMeshEXT
        : stage == Stage::Amplification ? SpvExecutionModelTaskEXT
                                        : SpvExecutionModelGLCompute;
    if (stage == Stage::VertexCapture || stage == Stage::Geometry) {
        spvc_msl_resource_binding_2 binding;
        spvc_msl_resource_binding_init_2(&binding);
        binding.stage = model;
        binding.desc_set = kGeometrySet;
        binding.binding = 0;
        binding.count = 1;
        binding.msl_buffer = kGeometryBuffer;
        if (spvc_compiler_msl_add_resource_binding_2(compiler, &binding) != SPVC_SUCCESS) {
            *error = spvc_context_get_last_error_string(context.handle);
            return false;
        }
    }
    if (stage == Stage::DomainCapture) {
        // The scratch buffer, and the two the hull shader wrote.
        const struct {
            uint32_t set, slot;
        } buffers[] = {{kGeometrySet, kGeometryBuffer},
                       {kDomainPointsSet, kTessOutputBuffer},
                       {kDomainPatchSet, kTessPatchBuffer}};
        for (const auto& buffer : buffers) {
            spvc_msl_resource_binding_2 binding;
            spvc_msl_resource_binding_init_2(&binding);
            binding.stage = model;
            binding.desc_set = buffer.set;
            binding.binding = 0;
            binding.count = 1;
            binding.msl_buffer = buffer.slot;
            if (spvc_compiler_msl_add_resource_binding_2(compiler, &binding) != SPVC_SUCCESS) {
                *error = spvc_context_get_last_error_string(context.handle);
                return false;
            }
        }
    }
    if (use.view_instancing) {
        spvc_msl_resource_binding_2 binding;
        spvc_msl_resource_binding_init_2(&binding);
        binding.stage = model;
        binding.desc_set = kViewInstanceSet;
        binding.binding = 0;
        binding.count = 1;
        binding.msl_buffer = stage == Stage::VertexCapture || stage == Stage::Geometry
                                 ? kGeometryViewInstanceBuffer
                                 : kViewInstanceBuffer;
        if (spvc_compiler_msl_add_resource_binding_2(compiler, &binding) != SPVC_SUCCESS) {
            *error = spvc_context_get_last_error_string(context.handle);
            return false;
        }
    }
    if (use.ray_tracing_arguments) {
        spvc_msl_resource_binding_2 binding;
        spvc_msl_resource_binding_init_2(&binding);
        binding.stage = model;
        binding.desc_set = kRayTracingSet;
        binding.binding = 0;
        binding.count = 1;
        binding.msl_buffer = kRayTracingBuffer;
        if (spvc_compiler_msl_add_resource_binding_2(compiler, &binding) != SPVC_SUCCESS) {
            *error = spvc_context_get_last_error_string(context.handle);
            return false;
        }
    }
    for (const uint32_t reg : use.constant_buffers) {
        if (inside_array(use.constant_buffer_arrays, reg)) {
            continue;
        }
        const auto array = use.constant_buffer_arrays.find(reg);
        spvc_msl_resource_binding_2 binding;
        spvc_msl_resource_binding_init_2(&binding);
        binding.stage = model;
        binding.desc_set = 0;
        binding.binding = reg;
        binding.count = array == use.constant_buffer_arrays.end() ? 1 : array->second;
        binding.msl_buffer = kConstantBufferBase + reg;
        if (spvc_compiler_msl_add_resource_binding_2(compiler, &binding) != SPVC_SUCCESS) {
            *error = spvc_context_get_last_error_string(context.handle);
            return false;
        }
    }
    uint32_t view_slot = kBufferViewBase;
    for (const uint32_t reg : use.buffer_views) {
        if (inside_array(use.buffer_view_arrays, reg)) {
            ++view_slot; // the array's first binding covers this one
            continue;
        }
        const auto array = use.buffer_view_arrays.find(reg);
        spvc_msl_resource_binding_2 binding;
        spvc_msl_resource_binding_init_2(&binding);
        binding.stage = model;
        binding.desc_set = kBufferViewSet;
        binding.binding = reg;
        binding.count = array == use.buffer_view_arrays.end() ? 1 : array->second;
        binding.msl_buffer = view_slot++;
        if (spvc_compiler_msl_add_resource_binding_2(compiler, &binding) != SPVC_SUCCESS) {
            *error = spvc_context_get_last_error_string(context.handle);
            return false;
        }
    }
    for (const uint32_t reg : use.unordered_access_views) {
        if (inside_array(use.uav_arrays, reg)) {
            continue;
        }
        const auto array = use.uav_arrays.find(reg);
        spvc_msl_resource_binding_2 binding;
        spvc_msl_resource_binding_init_2(&binding);
        binding.stage = model;
        binding.desc_set = kUavSet;
        binding.binding = reg;
        binding.count = array == use.uav_arrays.end() ? 1 : array->second;
        binding.msl_buffer = reg;
        if (spvc_compiler_msl_add_resource_binding_2(compiler, &binding) != SPVC_SUCCESS) {
            *error = spvc_context_get_last_error_string(context.handle);
            return false;
        }
    }
    for (const uint32_t reg : use.uav_counters) {
        spvc_msl_resource_binding_2 binding;
        spvc_msl_resource_binding_init_2(&binding);
        binding.stage = model;
        binding.desc_set = kUavCounterSet;
        binding.binding = reg;
        binding.count = 1;
        binding.msl_buffer = kUavCounterTop - reg;
        if (spvc_compiler_msl_add_resource_binding_2(compiler, &binding) != SPVC_SUCCESS) {
            *error = spvc_context_get_last_error_string(context.handle);
            return false;
        }
    }
    for (const uint32_t reg : use.uav_textures) {
        spvc_msl_resource_binding_2 binding;
        spvc_msl_resource_binding_init_2(&binding);
        binding.stage = model;
        binding.desc_set = kUavTextureSet;
        binding.binding = reg;
        binding.count = 1;
        binding.msl_texture = kUavTextureBase + reg;
        if (spvc_compiler_msl_add_resource_binding_2(compiler, &binding) != SPVC_SUCCESS) {
            *error = spvc_context_get_last_error_string(context.handle);
            return false;
        }
    }
    for (const uint32_t reg : use.uav_textures) {
        if ((packed_uavs & (1U << reg)) != 0 &&
            spvc_compiler_msl_add_packed_r11g11b10_image(compiler, kUavTextureSet, reg) !=
                SPVC_SUCCESS) {
            *error = spvc_context_get_last_error_string(context.handle);
            return false;
        }
    }
    for (const uint32_t reg : use.textures) {
        bool inside_array = false; // after the first register of an array: bound with that one
        for (const auto& [first, length] : use.texture_arrays) {
            inside_array = inside_array || (reg > first && reg < first + length);
        }
        if (inside_array) {
            continue;
        }
        const auto array = use.texture_arrays.find(reg);
        spvc_msl_resource_binding_2 binding;
        spvc_msl_resource_binding_init_2(&binding);
        binding.stage = model;
        binding.desc_set = kTextureSet;
        binding.binding = reg;
        binding.count = array == use.texture_arrays.end() ? 1 : array->second;
        binding.msl_texture = reg;
        if (spvc_compiler_msl_add_resource_binding_2(compiler, &binding) != SPVC_SUCCESS) {
            *error = spvc_context_get_last_error_string(context.handle);
            return false;
        }
    }
    for (const uint32_t reg : use.samplers) {
        if (inside_array(use.sampler_arrays, reg)) {
            continue;
        }
        const auto array = use.sampler_arrays.find(reg);
        const StaticSampler* declared = nullptr;
        for (const StaticSampler& candidate : static_samplers) {
            if (candidate.register_index == reg && candidate.register_space == 0) {
                declared = &candidate;
            }
        }
        // A sampler with no static sampler is read from a descriptor heap at run time and sits in
        // the Metal sampler slot of its register.
        spvc_msl_constexpr_sampler sampler;
        if (declared != nullptr && array != use.sampler_arrays.end()) {
            *error = "static sampler s" + std::to_string(reg) + " is inside an array of samplers";
            return false;
        }
        if (declared != nullptr && !constexpr_sampler_of(*declared, &sampler)) {
            *error = "static sampler s" + std::to_string(reg) + " uses a mode Metal cannot express";
            return false;
        }
        spvc_msl_resource_binding_2 binding;
        spvc_msl_resource_binding_init_2(&binding);
        binding.stage = model;
        binding.desc_set = kSamplerSet;
        binding.binding = reg;
        binding.count = array == use.sampler_arrays.end() ? 1 : array->second;
        binding.msl_sampler = reg;
        if (spvc_compiler_msl_add_resource_binding_2(compiler, &binding) != SPVC_SUCCESS ||
            (declared != nullptr && spvc_compiler_msl_remap_constexpr_sampler_by_binding(
                                        compiler, kSamplerSet, reg, &sampler) != SPVC_SUCCESS)) {
            *error = spvc_context_get_last_error_string(context.handle);
            return false;
        }
    }
    // Heap arrays are device argument buffers, which take Metal 3. Every other set stays a plain
    // set of slots, so a shader that does not index the heaps is converted as before.
    const bool uses_heap = use.heap_constants || use.heap_buffers || use.heap_writable_buffers ||
                           use.heap_samplers || !use.heap_textures.empty() ||
                           !use.heap_writable_textures.empty();
    if (uses_heap) {
        spvc_compiler_options_set_uint(options, SPVC_COMPILER_OPTION_MSL_VERSION,
                                       SPVC_MAKE_MSL_VERSION(3, 0, 0));
        spvc_compiler_options_set_bool(options, SPVC_COMPILER_OPTION_MSL_ARGUMENT_BUFFERS,
                                       SPVC_TRUE);
        spvc_compiler_options_set_uint(options, SPVC_COMPILER_OPTION_MSL_ARGUMENT_BUFFERS_TIER, 2);
    }
    if (spvc_compiler_install_compiler_options(compiler, options) != SPVC_SUCCESS) {
        *error = spvc_context_get_last_error_string(context.handle);
        return false;
    }
    // Heap arrays are device argument buffers, which take Metal 3. Every other set stays a plain
    // set of slots, so a shader that does not index the heaps is converted as before.
    if (uses_heap) {
        for (uint32_t set = 0; set <= kUavCounterSet; ++set) {
            spvc_compiler_msl_add_discrete_descriptor_set(compiler, set);
        }
        // The Metal buffer slots the shader's own bindings do not use, from the top.
        std::set<uint32_t> taken;
        if (scratch) {
            taken.insert(kGeometryBuffer);
            if (use.view_instancing) {
                taken.insert(kGeometryViewInstanceBuffer);
            }
        }
        if (use.ray_tracing_arguments) {
            taken.insert(kRayTracingBuffer);
        }
        for (const uint32_t reg : use.constant_buffers) {
            taken.insert(kConstantBufferBase + reg);
        }
        for (uint32_t i = 0; i < use.buffer_views.size(); ++i) {
            taken.insert(kBufferViewBase + i);
        }
        for (const uint32_t reg : use.unordered_access_views) {
            taken.insert(reg);
        }
        for (const uint32_t reg : use.uav_counters) {
            taken.insert(kUavCounterTop - reg);
        }
        uint32_t next = 30;
        auto claim = [&](uint32_t set, HeapKind kind, uint32_t dimension) {
            while (next >= kConstantBufferBase && taken.count(next) != 0) {
                --next;
            }
            if (next < kConstantBufferBase) {
                *error = "the shader indexes the descriptor heaps and has no buffer slot left";
                return false;
            }
            spvc_msl_resource_binding_2 binding;
            spvc_msl_resource_binding_init_2(&binding);
            binding.stage = model;
            binding.desc_set = set;
            binding.binding = SPVC_MSL_ARGUMENT_BUFFER_BINDING; // the argument buffer itself
            binding.count = 1;
            binding.msl_buffer = next;
            if (spvc_compiler_msl_add_resource_binding_2(compiler, &binding) != SPVC_SUCCESS ||
                spvc_compiler_msl_set_argument_buffer_device_address_space(
                    compiler, set, SPVC_TRUE) != SPVC_SUCCESS) {
                *error = spvc_context_get_last_error_string(context.handle);
                return false;
            }
            if (kind == HeapKind::Sampler || kind == HeapKind::WritableBuffer ||
                kind == HeapKind::WritableTexture) {
                // Samplers and written resources are not wrapped in an argument buffer: the array
                // is the buffer, and the count of 0 leaves it unsized.
                binding.binding = 0;
                binding.count = 0;
                binding.msl_sampler = next; // read for a sampler array, whatever it is bound as
                binding.msl_texture = next; // and this for a texture array
                if (spvc_compiler_msl_add_resource_binding_2(compiler, &binding) != SPVC_SUCCESS) {
                    *error = spvc_context_get_last_error_string(context.handle);
                    return false;
                }
            }
            out->heap_arrays.push_back({kind, dimension, next});
            --next;
            return true;
        };
        for (const uint32_t dimension : use.heap_textures) {
            if (!claim(use.heap_texture_sets.at(dimension), HeapKind::Texture, dimension)) {
                return false;
            }
        }
        for (const uint32_t dimension : use.heap_writable_textures) {
            const uint32_t set = dimension == kHeapTypedBuffer ? kHeapWritableTexelSet
                                 : dimension == 1              ? kHeapWritableArraySet
                                                               : kHeapWritableTextureSet;
            if (!claim(set, HeapKind::WritableTexture, dimension)) {
                return false;
            }
        }
        if ((use.heap_constants && !claim(kHeapConstantSet, HeapKind::Constant, 0)) ||
            (use.heap_buffers && !claim(kHeapBufferSet, HeapKind::Buffer, 0)) ||
            (use.heap_writable_buffers &&
             !claim(kHeapWritableBufferSet, HeapKind::WritableBuffer, 0)) ||
            (use.heap_samplers && !claim(kHeapSamplerSet, HeapKind::Sampler, 0))) {
            return false;
        }
    }
    if (spvc_compiler_compile(compiler, &source) != SPVC_SUCCESS) {
        *error = spvc_context_get_last_error_string(context.handle);
        return false;
    }
    if (stage == Stage::Compute || stage == Stage::Geometry || stage == Stage::Mesh ||
        stage == Stage::Amplification) {
        for (unsigned axis = 0; axis < 3; ++axis) {
            out->threads[axis] = spvc_compiler_get_execution_mode_argument_by_index(
                compiler, SpvExecutionModeLocalSize, axis);
        }
        if (out->threads[0] == 0 || out->threads[1] == 0 || out->threads[2] == 0) {
            *error = "the compute shader has no fixed thread group size";
            return false;
        }
    }
    out->msl = source;
    relax_constant_buffer_sizes(&out->msl);
    if (use.unbounded_constant_buffers &&
        out->msl.find("spvDescriptorSet" + std::to_string(kHeapUnboundedConstantSet)) !=
            std::string::npos) {
        *error = "the shader uses an unbounded array of constant buffers or one from the heap";
        return false;
    }
    if (packed_uavs != 0) {
        const std::string anchor = "using namespace metal;\n";
        const size_t at = out->msl.find(anchor);
        if (at == std::string::npos) {
            *error = "the converted shader has no place for the packing functions";
            return false;
        }
        out->msl.insert(at + anchor.size(), kPackedR11G11B10);
    }
    if (stage == Stage::TessVertex || stage == Stage::Hull || stage == Stage::Domain) {
        TessInfo& tess = out->tess;
        tess_modes(compiler, &tess);
        const bool laid_out =
            stage == Stage::TessVertex ? tess_layout(compiler, SPVC_RESOURCE_TYPE_STAGE_OUTPUT,
                                                     false, &tess.points, &tess.point_bytes)
            : stage == Stage::Hull ? tess_layout(compiler, SPVC_RESOURCE_TYPE_STAGE_OUTPUT, false,
                                                 &tess.points, &tess.point_bytes) &&
                                         tess_layout(compiler, SPVC_RESOURCE_TYPE_STAGE_OUTPUT,
                                                     true, &tess.patch, &tess.patch_bytes) &&
                                         tess_layout(compiler, SPVC_RESOURCE_TYPE_STAGE_INPUT,
                                                     false, &tess.inputs, &tess.input_bytes)
                                   : tess_layout(compiler, SPVC_RESOURCE_TYPE_STAGE_INPUT, false,
                                                 &tess.points, &tess.point_bytes) &&
                                         tess_layout(compiler, SPVC_RESOURCE_TYPE_STAGE_INPUT, true,
                                                     &tess.patch, &tess.patch_bytes);
        if (!laid_out) {
            *error = "a tessellation stage passes a value that is not a scalar or a vector";
            return false;
        }
        if (isolines) {
            tess.domain = 3;
        }
        tess.reads_factors = stage == Stage::Domain && reads_tess_factors(compiler);
        // The domain shader takes the patch's size from the hull shader, which the converter does
        // not know: the draw puts it in.
    }
    out->uav_loads = loaded_images(compiler);
    out->entry = "main0";
    out->constant_buffers.assign(use.constant_buffers.begin(), use.constant_buffers.end());
    out->constant_buffer_bytes = declared_sizes(compiler, out->constant_buffers);
    out->textures.assign(use.textures.begin(), use.textures.end());
    out->samplers.assign(use.samplers.begin(), use.samplers.end());
    out->buffer_views.assign(use.buffer_views.begin(), use.buffer_views.end());
    out->unordered_access_views.assign(use.unordered_access_views.begin(),
                                       use.unordered_access_views.end());
    out->uav_textures.assign(use.uav_textures.begin(), use.uav_textures.end());
    out->uav_counters.assign(use.uav_counters.begin(), use.uav_counters.end());
    return true;
}

} // namespace internal

namespace {

// Games build many pipelines from few shaders, so a finished translation is kept and handed out
// again for the same bytes, inputs and samplers. The key holds every input, so equal keys always
// mean equal results. Failures are not kept. The oldest entries go first once the total is over
// the limit.
constexpr size_t kCacheLimitBytes = size_t(96) << 20;

struct CacheEntry {
    Translation translation;
    size_t bytes = 0;
};

struct Cache {
    std::mutex mutex;
    std::unordered_map<std::string, CacheEntry> entries;
    std::deque<std::string> order;
    size_t bytes = 0;
    uint64_t hits = 0;
    uint64_t misses = 0;
};

Cache& cache() {
    static Cache instance;
    return instance;
}

template <typename T> void put(std::string* key, const T& value) {
    key->append(reinterpret_cast<const char*>(&value), sizeof value);
}

std::string cache_key(const void* dxil, size_t size, Stage stage,
                      const std::vector<VertexInput>& vertex_inputs,
                      const std::vector<StaticSampler>& static_samplers, uint32_t packed_uavs,
                      uint32_t sample_mask, uint32_t geometry_input_words) {
    std::string key;
    key.reserve(size + 64);
    put(&key, static_cast<uint32_t>(stage));
    put(&key, packed_uavs);
    put(&key, sample_mask);
    put(&key, geometry_input_words);
    put(&key, static_cast<uint64_t>(size));
    key.append(static_cast<const char*>(dxil), size);
    put(&key, static_cast<uint64_t>(vertex_inputs.size()));
    for (const VertexInput& input : vertex_inputs) {
        put(&key, static_cast<uint64_t>(input.semantic.size()));
        key += input.semantic;
        put(&key, input.semantic_index);
        put(&key, input.location);
    }
    put(&key, static_cast<uint64_t>(static_samplers.size()));
    for (const StaticSampler& s : static_samplers) {
        // Field by field: the struct has padding whose bytes are not defined.
        put(&key, s.register_index);
        put(&key, s.register_space);
        put(&key, s.min_filter);
        put(&key, s.mag_filter);
        put(&key, s.mip_filter);
        put(&key, s.address_u);
        put(&key, s.address_v);
        put(&key, s.address_w);
        put(&key, s.anisotropic);
        put(&key, s.max_anisotropy);
        put(&key, s.compare);
        put(&key, s.compare_function);
        put(&key, s.min_lod);
        put(&key, s.max_lod);
        put(&key, s.border);
    }
    return key;
}

size_t translation_bytes(const Translation& t) {
    return t.msl.size() + t.entry.size() + sizeof t +
           sizeof(uint32_t) * (t.constant_buffers.size() + t.textures.size() + t.samplers.size() +
                               t.buffer_views.size() + t.unordered_access_views.size() +
                               t.uav_textures.size() + t.uav_counters.size()) +
           sizeof(HeapArray) * t.heap_arrays.size();
}

} // namespace

bool dxil_to_msl(const void* dxil, size_t size, Stage stage,
                 const std::vector<VertexInput>& vertex_inputs,
                 const std::vector<StaticSampler>& static_samplers, Translation* out,
                 std::string* error, uint32_t packed_uavs, uint32_t sample_mask,
                 uint32_t geometry_input_words, const std::vector<RegisterMove>& moves,
                 uint32_t view_instances, bool dual_source,
                 const std::vector<LogicOpTarget>& logic_ops) {
    std::string key = cache_key(dxil, size, stage, vertex_inputs, static_samplers, packed_uavs,
                                sample_mask, geometry_input_words);
    key.append(reinterpret_cast<const char*>(&view_instances), sizeof view_instances);
    key.push_back(dual_source ? 1 : 0);
    for (const LogicOpTarget& logic : logic_ops) {
        for (const uint32_t value : {logic.target, logic.op, logic.kind, logic.max[0], logic.max[1],
                                     logic.max[2], logic.max[3]}) {
            key.append(reinterpret_cast<const char*>(&value), sizeof value);
        }
    }
    for (const RegisterMove& move : moves) {
        // Field by field, for the padding.
        for (const uint32_t value :
             {static_cast<uint32_t>(move.kind), move.space, move.first, move.count, move.to}) {
            key.append(reinterpret_cast<const char*>(&value), sizeof value);
        }
    }
    Cache& shared = cache();
    {
        const std::lock_guard<std::mutex> lock(shared.mutex);
        const auto found = shared.entries.find(key);
        if (found != shared.entries.end()) {
            ++shared.hits;
            *out = found->second.translation;
            return true;
        }
        ++shared.misses;
    }
    bool ok = false;
    if (!guarded(
            [&] {
                ok = convert(dxil, size, stage, vertex_inputs, static_samplers, out, error,
                             packed_uavs, sample_mask, geometry_input_words, moves, view_instances,
                             dual_source, logic_ops);
            },
            error)) {
        return false;
    }
    if (!ok) {
        return false;
    }
    const size_t bytes = key.size() + translation_bytes(*out);
    if (bytes <= kCacheLimitBytes / 4) {
        const std::lock_guard<std::mutex> lock(shared.mutex);
        if (shared.entries.find(key) == shared.entries.end()) {
            shared.order.push_back(key);
            shared.bytes += bytes;
            shared.entries.emplace(std::move(key), CacheEntry{*out, bytes});
            while (shared.bytes > kCacheLimitBytes && !shared.order.empty()) {
                const auto oldest = shared.entries.find(shared.order.front());
                if (oldest != shared.entries.end()) {
                    shared.bytes -= oldest->second.bytes;
                    shared.entries.erase(oldest);
                }
                shared.order.pop_front();
            }
        }
    }
    return true;
}

CacheStats translation_cache_stats() {
    Cache& shared = cache();
    const std::lock_guard<std::mutex> lock(shared.mutex);
    return {shared.hits, shared.misses, shared.entries.size(), shared.bytes};
}

void clear_translation_cache() {
    Cache& shared = cache();
    const std::lock_guard<std::mutex> lock(shared.mutex);
    shared.entries.clear();
    shared.order.clear();
    shared.bytes = 0;
    shared.hits = 0;
    shared.misses = 0;
}

} // namespace me::shader
