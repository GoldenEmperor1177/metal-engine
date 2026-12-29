// Shader model 5.1 and older shaders (DXBC): the front end that turns them into SPIR-V, with the
// resources under the same descriptor sets the DXIL front end uses, so the Metal step is shared.
#include <climits>
#include <cstring>
#include <map>
#include <string>
#include <tuple>
#include <utility>

#include "core/binding.h"
#include "dxbc/dxbc_container.h"
#include "dxbc/dxbc_converter.h"
#include "ir/ir.h"
#include "ir/ir_builder.h"
#include "ir/ir_legalize.h"
#include "ir/passes/ir_pass_lower_io.h"
#include "shader/resource_use.h"
#include "spirv/spirv_builder.h"
#include "spirv/spirv_mapping.h"
#include "util/util_log.h"

namespace me::shader {
using namespace internal;
namespace {

namespace spv = ::dxbc_spv;

// Keeps what the converter says, so a refusal can name its reason.
class Messages final : public spv::util::Logger {
public:
    void message(spv::util::LogLevel severity, const char* text) override {
        if (severity >= spv::util::LogLevel::eError && first_.empty()) {
            first_ = text;
        }
    }
    spv::util::LogLevel getMinimumSeverity() override {
        return spv::util::LogLevel::eError;
    }
    const std::string& first() const {
        return first_;
    }

private:
    std::string first_;
};

// A resource the shader declares, as the converter keeps it.
struct Declared {
    spv::ir::ResourceKind kind = spv::ir::ResourceKind::eBufferTyped;
    uint32_t count = 1; // 0 for a range with no upper bound
    bool counter = false;
    bool seen = false;
};

using Key = std::tuple<spv::ir::ScalarType, uint32_t, uint32_t>; // descriptor type, space, register

char register_letter(spv::ir::ScalarType type) {
    switch (type) {
    case spv::ir::ScalarType::eCbv:
        return 'b';
    case spv::ir::ScalarType::eSrv:
        return 't';
    case spv::ir::ScalarType::eSampler:
        return 's';
    default:
        return 'u';
    }
}

std::string register_name(spv::ir::ScalarType type, uint32_t space, uint32_t index) {
    std::string name = register_letter(type) + std::to_string(index);
    if (space != 0) {
        name += " space" + std::to_string(space);
    }
    return name;
}

// Hands out the descriptor set and binding of each resource, and notes what the shader uses.
class Mapper final : public spv::spirv::ResourceMapping {
public:
    Mapper(ResourceUse* use, std::map<Key, Declared> declared, Stage stage,
           const std::vector<RegisterMove>& moves)
        : use_(use), declared_(std::move(declared)), stage_(stage), moves_(moves) {}

    spv::spirv::DescriptorBinding mapDescriptor(spv::ir::ScalarType type, uint32_t space,
                                                uint32_t index) override {
        using spv::ir::ResourceKind;
        using spv::ir::ScalarType;
        const auto found = declared_.find({type, space, index});
        Declared info;
        if (found != declared_.end()) {
            info = found->second;
        }
        const char letter = register_letter(type);
        uint32_t reg = index;
        uint32_t where = space;
        for (const RegisterMove& move : moves_) {
            if (move.kind == letter && move.space == space && index >= move.first &&
                index - move.first < move.count) {
                where = 0;
                reg = move.to + (index - move.first);
                break;
            }
        }
        const std::string name = register_name(type, space, index);
        const bool texture_kind =
            info.kind != ResourceKind::eBufferRaw && info.kind != ResourceKind::eBufferStructured;
        const auto refuse = [&](const std::string& what) { use_->refused.insert(what); };
        const bool single = info.count == 1;
        switch (type) {
        case ScalarType::eCbv:
            array_of(name, info, where, reg, kMaxConstantBuffers, &use_->constant_buffers,
                     &use_->constant_buffer_arrays);
            return {0, reg};
        case ScalarType::eSampler:
            array_of(name + " sampler", info, where, reg, kMaxSamplers, &use_->samplers,
                     &use_->sampler_arrays);
            return {kSamplerSet, reg};
        case ScalarType::eSrv:
            if (!texture_kind) {
                // Raw and structured buffers become device buffers in their own set.
                Declared sized = info;
                if (sized.count == 0 || sized.count == UINT_MAX) {
                    sized.count = kMaxBufferViews;
                }
                array_of(name + " buffer", sized, where, reg, kBufferViewRegisters,
                         &use_->buffer_views, &use_->buffer_view_arrays);
                return {kBufferViewSet, reg};
            }
            texture(name, info, where, reg);
            return {kTextureSet, reg};
        case ScalarType::eUav:
            if (!texture_kind) {
                array_of(name, info, where, reg, kMaxUnorderedAccessViews,
                         &use_->unordered_access_views, &use_->uav_arrays);
                return {kUavSet, reg};
            }
            if (!supported_texture(info.kind) || where != 0 || reg >= kMaxUavTextures || !single) {
                refuse(name + " texture");
            }
            use_->uav_textures.insert(reg);
            return {kUavTextureSet, reg};
        case ScalarType::eUavCounter:
            use_->uav_counters.insert(reg);
            return {kUavCounterSet, reg};
        default:
            refuse(name);
            return {0, 0};
        }
    }

    uint32_t mapPushData(spv::ir::ShaderStageMask) override {
        return 0;
    }

private:
    static bool supported_texture(spv::ir::ResourceKind kind) {
        using spv::ir::ResourceKind;
        return kind != ResourceKind::eImage2DMSArray && kind != ResourceKind::eBufferRaw &&
               kind != ResourceKind::eBufferStructured;
    }

    // A constant buffer or sampler, or an array of them: consecutive slots from the first
    // register, and a range with no upper bound takes every slot that is left.
    void array_of(const std::string& name, const Declared& info, uint32_t space, uint32_t reg,
                  uint32_t limit, std::set<uint32_t>* used, std::map<uint32_t, uint32_t>* arrays) {
        uint32_t length = info.count;
        if (length == 0 || length == UINT_MAX) {
            length = reg < limit ? limit - reg : 0;
        }
        if (space != 0 || reg >= limit || length == 0 || length > limit - reg) {
            use_->refused.insert(name);
            length = 1;
        }
        for (uint32_t i = 0; i < length && reg + i < limit; ++i) {
            used->insert(reg + i);
        }
        if (length > 1) {
            (*arrays)[reg] = length;
        }
    }

    // A shader resource view of a texture kind. An array of textures takes consecutive slots from
    // its first register, and a range with no upper bound takes every slot that is left.
    void texture(const std::string& name, const Declared& info, uint32_t space, uint32_t reg) {
        const uint32_t limit = stage_ == Stage::Compute ? kUavTextureBase : kMaxTextures;
        uint32_t length = info.count;
        if (length == 0 || length == UINT_MAX) {
            length = reg < limit ? limit - reg : 0;
        }
        if (!supported_texture(info.kind) || space != 0 || reg >= limit || length == 0 ||
            length > limit - reg ||
            (length != 1 && info.kind == spv::ir::ResourceKind::eBufferTyped)) {
            use_->refused.insert(name + " texture");
            length = 1;
        }
        if (reg < limit) {
            for (uint32_t i = 0; i < length; ++i) {
                use_->textures.insert(reg + i);
            }
            if (length > 1) {
                use_->texture_arrays[reg] = length;
            }
        }
    }

    ResourceUse* use_;
    std::map<Key, Declared> declared_;
    Stage stage_;
    const std::vector<RegisterMove>& moves_;
};

// Gives every input and output of a shader its own location, four to a register: the register's
// location times four plus the first component. The tessellation stages pass values through buffers
// laid out by the Metal step, which cannot take two values at one location in different components,
// as a packed register has. Every tessellation stage does the same on the sides that face another
// tessellation stage, so the two ends of a boundary agree; the vertex input and the domain shader's
// output keep their locations, which the input layout and the pixel shader know.
void spread_components(spv::ir::Builder* builder, bool inputs, bool outputs) {
    namespace ir = spv::ir;
    std::vector<ir::SsaDef> declarations;
    auto [first, last] = builder->getDeclarations();
    for (auto op = first; op != last; ++op) {
        if ((inputs && op->getOpCode() == ir::OpCode::eDclInput) ||
            (outputs && op->getOpCode() == ir::OpCode::eDclOutput)) {
            declarations.push_back(op->getDef());
        }
    }
    for (const ir::SsaDef def : declarations) {
        const ir::Op op = builder->getOp(def);
        const uint32_t at = op.getFirstLiteralOperandIndex();
        const auto location = static_cast<uint32_t>(op.getOperand(at));
        const auto component = static_cast<uint32_t>(op.getOperand(at + 1));
        builder->rewriteOp(
            def, ir::Op(op).setOperand(at, location * 4 + component).setOperand(at + 1, 0u));
    }
}

uint32_t four_chars(const char* text) {
    uint32_t value;
    std::memcpy(&value, text, sizeof value);
    return value;
}

uint32_t read32(const unsigned char* bytes) {
    uint32_t value;
    std::memcpy(&value, bytes, sizeof value);
    return value;
}

} // namespace

namespace internal {

bool looks_like_dxbc(const void* data, size_t size) {
    // A container that holds DXIL has a DXIL part; one that holds a shader model 5 program has
    // SHDR or SHEX, and not DXIL.
    const auto* bytes = static_cast<const unsigned char*>(data);
    if (size < 32 || std::memcmp(bytes, "DXBC", 4) != 0) {
        return false;
    }
    const uint32_t count = read32(bytes + 28);
    if (count > (size - 32) / 4) {
        return false;
    }
    bool program = false;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t offset = read32(bytes + 32 + size_t{i} * 4);
        if (offset > size || size - offset < 8) {
            return false;
        }
        const uint32_t tag = read32(bytes + offset);
        if (tag == four_chars("DXIL")) {
            return false;
        }
        program = program || tag == four_chars("SHDR") || tag == four_chars("SHEX");
    }
    return program;
}

bool convert_dxbc(const void* data, size_t size, Stage stage,
                  const std::vector<VertexInput>& vertex_inputs,
                  const std::vector<StaticSampler>& static_samplers, Translation* out,
                  std::string* error, uint32_t packed_uavs, uint32_t sample_mask,
                  uint32_t geometry_input_words, const std::vector<RegisterMove>& moves,
                  bool dual_source, const std::vector<LogicOpTarget>& logic_ops) {
    namespace ir = spv::ir;
    if (stage == Stage::Mesh || stage == Stage::Amplification) {
        *error = "mesh and amplification shaders need shader model 6";
        return false;
    }
    // A domain shader that is run as a kernel is converted as the domain shader it is.
    const Stage source = stage == Stage::DomainCapture ? Stage::Domain : stage;
    const bool vertex =
        stage == Stage::Vertex || stage == Stage::VertexCapture || stage == Stage::TessVertex;
    Messages messages;
    spv::dxbc::Container container(data, size);
    if (!container) {
        *error = "the shader is not a valid DXBC container";
        return false;
    }
    spv::dxbc::Converter::Options options;
    options.includeDebugNames = false;
    ir::Builder builder;
    {
        spv::dxbc::Converter converter(std::move(container), options);
        if (!converter.convertShader(builder)) {
            *error = "the DXBC converter rejected the shader" +
                     (messages.first().empty() ? std::string() : ": " + messages.first());
            return false;
        }
    }
    const ir::ShaderStage found = ir::IoMap::getStageForBuilder(builder);
    const ir::ShaderStage wanted = vertex                     ? ir::ShaderStage::eVertex
                                   : stage == Stage::Hull     ? ir::ShaderStage::eHull
                                   : source == Stage::Domain  ? ir::ShaderStage::eDomain
                                   : stage == Stage::Pixel    ? ir::ShaderStage::ePixel
                                   : stage == Stage::Geometry ? ir::ShaderStage::eGeometry
                                                              : ir::ShaderStage::eCompute;
    if (found != wanted) {
        *error = "the shader is for a different stage than the one it was given for";
        return false;
    }

    ir::CompileOptions compile;
    compile.bufferOptions.useTypedForSparseFeedback = true;
    compile.bufferIndexing.allowDynamicIndexing = true;
    compile.cseOptions.relocateDescriptorLoad = true;
    compile.cseOptions.resolveOverlappingLoads = true;
    compile.descriptorIndexing.optimizeDescriptorIndexing = true;
    ir::legalizeIr(builder, compile);

    if (vertex) {
        // The input layout names each attribute by semantic; a register the layout does not give
        // reads zero.
        ir::IoMap layout;
        for (const VertexInput& input : vertex_inputs) {
            layout.add(ir::IoLocation(ir::IoEntryType::ePerVertex,
                                      static_cast<uint8_t>(input.location), 0xf),
                       ir::IoSemantic{input.semantic, input.semantic_index});
        }
        ir::LowerIoPass pass(builder);
        pass.resolveSemanticIo(layout);
    }

    if (source == Stage::TessVertex || source == Stage::Hull || source == Stage::Domain) {
        spread_components(&builder, source != Stage::TessVertex, source != Stage::Domain);
    }

    ResourceUse use;
    use.dual_source = dual_source;
    use.logic_ops = logic_ops;
    use.moves = &moves;
    std::map<Key, Declared> declared;
    {
        auto [first, last] = builder.getDeclarations();
        for (auto op = first; op != last; ++op) {
            const ir::OpCode code = op->getOpCode();
            if (code == ir::OpCode::eDclSampler || code == ir::OpCode::eDclCbv ||
                code == ir::OpCode::eDclSrv || code == ir::OpCode::eDclUav) {
                const ir::ScalarType type = code == ir::OpCode::eDclSampler
                                                ? ir::ScalarType::eSampler
                                            : code == ir::OpCode::eDclCbv ? ir::ScalarType::eCbv
                                            : code == ir::OpCode::eDclSrv ? ir::ScalarType::eSrv
                                                                          : ir::ScalarType::eUav;
                Declared info;
                info.count = static_cast<uint32_t>(op->getOperand(3));
                if (code == ir::OpCode::eDclSrv || code == ir::OpCode::eDclUav) {
                    info.kind = ir::ResourceKind(static_cast<uint32_t>(op->getOperand(4)));
                }
                declared[{type, static_cast<uint32_t>(op->getOperand(1)),
                          static_cast<uint32_t>(op->getOperand(2))}] = info;
            }
        }
    }
    Mapper mapper(&use, std::move(declared), source, moves);

    spv::spirv::SpirvBuilder::Options spirv_options;
    spirv_options.includeDebugNames = false;
    spirv_options.supportedRoundModesF16 = spirv_options.supportedRoundModesF32 =
        spirv_options.supportedRoundModesF64 = ir::RoundMode::eNearestEven | ir::RoundMode::eZero;
    spirv_options.supportedDenormModesF16 = spirv_options.supportedDenormModesF32 =
        spirv_options.supportedDenormModesF64 = ir::DenormMode::eFlush | ir::DenormMode::ePreserve;
    spv::spirv::SpirvBuilder spirv(builder, mapper, spirv_options);
    spirv.buildSpirvBinary();
    const std::vector<uint32_t> words = spirv.getSpirvBinary();
    if (words.empty()) {
        *error = "the DXBC converter produced no SPIR-V";
        return false;
    }
    return finish_msl(words.data(), words.size(), use, stage, static_samplers, out, error,
                      packed_uavs, sample_mask, geometry_input_words);
}

} // namespace internal
} // namespace me::shader
