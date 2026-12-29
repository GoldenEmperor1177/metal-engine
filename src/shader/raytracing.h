#pragma once

// Ray tracing shaders (a DXIL library of ray generation, miss, hit and callable shaders) run on
// Metal as one compute kernel. Each shader is converted to SPIR-V by itself; here they are joined:
// every shader becomes a function, a function for TraceRay walks the acceleration structure with a
// ray query and calls the shaders the shader tables name, and the kernel starts the ray generation
// shader of each thread. A shader that traces rays is copied once for each level of recursion the
// pipeline allows, since Metal has no recursion.
//
// What a shader table holds is the same as in Direct3D 12: a record is an identifier of 32 bytes
// and then the arguments of the shader's local root signature. The identifiers are made here.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/binding.h"
#include "shader/translate.h"

namespace me::shader {

enum class RtKind : uint32_t { RayGen, Miss, ClosestHit, AnyHit, Intersection, Callable };

// One shader of a DXIL library.
struct RtEntry {
    std::string name;    // as the library holds it (decorated by the compiler)
    std::string display; // as the application names it
    RtKind kind;
};
bool rt_library_entries(const void* dxil, size_t size, std::vector<RtEntry>* out,
                        std::string* error);

// One range of a descriptor table in a local root signature.
struct RtTableRange {
    enum class Type : uint8_t { ShaderResource, UnorderedAccess, ConstantBuffer, Sampler };
    Type type = Type::ShaderResource;
    uint32_t register_index = 0;
    uint32_t register_space = 0;
    uint32_t count = 1;  // descriptors, UINT_MAX with no upper bound
    uint32_t offset = 0; // of the first descriptor, in the table
};

// One parameter of the local root signature of a shader, in the order of the root signature. The
// arguments the shader table holds for a shader follow its identifier in this order.
struct RtLocalParameter {
    enum class Kind : uint8_t { Constants, ConstantBuffer, ShaderResource, UnorderedAccess, Table };
    Kind kind = Kind::Constants;
    uint32_t register_index = 0;
    uint32_t register_space = 0;
    uint32_t words = 0;               // of a Constants parameter
    std::vector<RtTableRange> ranges; // of a Table parameter
};

// What a library declares beside its shaders (HLSL subobjects): hit groups, the recursion depth
// and root signatures.
struct RtLibrarySubobject {
    enum class Kind { HitGroup, PipelineConfig, RootSignature, Association, Other };
    Kind kind = Kind::Other;
    std::string name;
    std::string any, closest, intersection; // of a hit group, empty for a shader it lacks
    uint32_t max_depth = 0;                 // of a pipeline configuration
    bool local = false;                     // of a root signature: a local one
    std::vector<uint8_t> blob;              // of a root signature: its serialized form
    // Of an association: the subobject it is for, then the exports it is associated with.
    std::string associated;
    std::vector<std::string> exports_of;
};
bool rt_library_subobjects(const void* dxil, size_t size, std::vector<RtLibrarySubobject>* out,
                           std::string* error);

// One shader of the pipeline: a library, and the name of the shader in it.
struct RtStage {
    const void* dxil = nullptr;
    size_t size = 0;
    std::string entry;
    RtKind kind = RtKind::RayGen;
    std::vector<RtLocalParameter> record; // its local root signature
};

// A hit group names its shaders by index into the stages; -1 for one it does not have.
struct RtGroup {
    int closest = -1;
    int any = -1;
    int intersection = -1;
};

struct RtProgram {
    std::vector<RtStage> stages;
    std::vector<RtGroup> groups;
    uint32_t max_depth = 1; // how deep TraceRay may be called from a shader: 1 is from raygen only
    std::vector<StaticSampler> static_samplers;
    std::vector<RegisterMove> moves;
};

using RtArguments = RayTracingArguments;

inline constexpr uint32_t kRtIdentifierBytes = 32;
inline constexpr uint32_t kRtIdentifierMagic = 0x5452454du; // 'MERT'

// The identifier of a shader or hit group, as eight words.
struct RtIdentifier {
    uint32_t words[kRtIdentifierBytes / 4] = {};
};
// Of a ray generation, miss or callable shader: its index in the pipeline's stages.
RtIdentifier rt_shader_identifier(RtKind kind, uint32_t stage);
// Of a hit group: the stages it has (-1 for none).
RtIdentifier rt_group_identifier(const RtGroup& group);

// The kernel as Metal Shading Language, with the registers it reads.
bool rt_to_msl(const RtProgram& program, Translation* out, std::string* error);

} // namespace me::shader
