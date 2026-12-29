#include "shader/logicop.h"

#include <spirv.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <set>

#include "shader/spirv.h"

namespace me::shader {

namespace {

using spirv::Instruction;
using spirv::Module;

constexpr uint32_t kGlslClamp = 43;         // FClamp in GLSL.std.450
constexpr uint32_t kGlslName = 0x4c534c47U; // "GLSL" in the first word of "GLSL.std.450"
constexpr uint32_t kVersionWithAllGlobals = 0x10400U;

bool is_op(const Instruction& inst, uint32_t op) {
    return inst.op == op;
}

uint32_t float_bits(float value) {
    uint32_t bits = 0;
    static_assert(sizeof bits == sizeof value);
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}

// Finds or adds the types and constants the new code needs, in the global section.
class Pool {
public:
    explicit Pool(Module* module) : m_(module) {}

    uint32_t id() {
        return m_->bound++;
    }

    // The index of the first function: where new globals go.
    size_t globals_end() const {
        for (size_t i = 0; i < m_->insts.size(); ++i) {
            if (is_op(m_->insts[i], SpvOpFunction)) {
                return i;
            }
        }
        return m_->insts.size();
    }

    // A type whose words are the result id and then the operands.
    uint32_t type(uint16_t op, const std::vector<uint32_t>& operands) {
        for (const Instruction& inst : m_->insts) {
            if (inst.op == op && inst.w.size() == operands.size() + 1 &&
                std::equal(operands.begin(), operands.end(), inst.w.begin() + 1)) {
                return inst.w[0];
            }
        }
        const uint32_t result = id();
        Instruction made{op, {result}};
        made.w.insert(made.w.end(), operands.begin(), operands.end());
        m_->insts.insert(m_->insts.begin() + static_cast<std::ptrdiff_t>(globals_end()),
                         std::move(made));
        return result;
    }

    // A 32-bit scalar constant: the words are the type, the result id and the value.
    uint32_t constant(uint32_t type_id, uint32_t value) {
        for (const Instruction& inst : m_->insts) {
            if (inst.op == SpvOpConstant && inst.w.size() == 3 && inst.w[0] == type_id &&
                inst.w[2] == value) {
                return inst.w[1];
            }
        }
        const uint32_t result = id();
        m_->insts.insert(m_->insts.begin() + static_cast<std::ptrdiff_t>(globals_end()),
                         Instruction{SpvOpConstant, {type_id, result, value}});
        return result;
    }

    uint32_t constant_pair(uint32_t type_id, uint32_t a, uint32_t b) {
        for (const Instruction& inst : m_->insts) {
            if (inst.op == SpvOpConstantComposite && inst.w.size() == 4 && inst.w[0] == type_id &&
                inst.w[2] == a && inst.w[3] == b) {
                return inst.w[1];
            }
        }
        const uint32_t result = id();
        m_->insts.insert(m_->insts.begin() + static_cast<std::ptrdiff_t>(globals_end()),
                         Instruction{SpvOpConstantComposite, {type_id, result, a, b}});
        return result;
    }

    void add_global(Instruction inst) {
        m_->insts.insert(m_->insts.begin() + static_cast<std::ptrdiff_t>(globals_end()),
                         std::move(inst));
    }

private:
    Module* m_;
};

size_t index_of_section_end(const Module& m, spirv::Section last) {
    size_t at = 0;
    for (size_t i = 0; i < m.insts.size(); ++i) {
        if (spirv::section_of(m.insts[i].op) <= last) {
            at = i + 1;
        }
    }
    return at;
}

struct Found {
    const LogicOpTarget* target = nullptr;
    uint32_t variable = 0;
    uint32_t pointer_type = 0;
    uint32_t value_type = 0;
    uint32_t component = 0;
    uint32_t components = 1;
    uint32_t output = 0; // the new output variable
    uint32_t image = 0;  // the input attachment
};

} // namespace

bool apply_logic_ops(const uint32_t* words, size_t count, const std::vector<LogicOpTarget>& targets,
                     std::vector<uint32_t>* out, std::string* error) {
    Module m;
    if (!spirv::parse(words, count, &m, error)) {
        return false;
    }
    uint32_t function = 0;
    for (const Instruction& inst : m.insts) {
        if (is_op(inst, SpvOpEntryPoint) && inst.w.size() >= 3 &&
            inst.w[0] == SpvExecutionModelFragment) {
            function = inst.w[1];
            break;
        }
    }
    if (function == 0) {
        *error = "logic operation: the shader has no fragment entry point";
        return false;
    }

    std::map<uint32_t, uint32_t> location_of; // variable -> location
    std::set<uint32_t> has_index;             // variables with an Index decoration
    for (const Instruction& inst : m.insts) {
        if (is_op(inst, SpvOpDecorate) && inst.w.size() >= 3) {
            if (inst.w[1] == SpvDecorationLocation) {
                location_of[inst.w[0]] = inst.w[2];
            } else if (inst.w[1] == SpvDecorationIndex) {
                has_index.insert(inst.w[0]);
            }
        }
    }
    std::vector<Found> found;
    for (const LogicOpTarget& target : targets) {
        for (const Instruction& inst : m.insts) {
            if (!is_op(inst, SpvOpVariable) || inst.w.size() < 3 ||
                inst.w[2] != SpvStorageClassOutput) {
                continue;
            }
            const auto at = location_of.find(inst.w[1]);
            if (at == location_of.end() || at->second != target.target ||
                has_index.count(inst.w[1]) != 0) {
                continue;
            }
            Found f;
            f.target = &target;
            f.variable = inst.w[1];
            f.pointer_type = inst.w[0];
            for (const Instruction& type : m.insts) {
                if (is_op(type, SpvOpTypePointer) && type.w[0] == f.pointer_type) {
                    f.value_type = type.w[2];
                }
            }
            for (const Instruction& type : m.insts) {
                if (type.w.empty() || type.w[0] != f.value_type) {
                    continue;
                }
                if (is_op(type, SpvOpTypeVector)) {
                    f.component = type.w[1];
                    f.components = type.w[2];
                } else if (is_op(type, SpvOpTypeFloat) || is_op(type, SpvOpTypeInt)) {
                    f.component = f.value_type;
                    f.components = 1;
                }
            }
            if (f.component == 0 || f.components == 0 || f.components > 4) {
                *error = "logic operation: a render target the shader writes has a type this "
                         "cannot handle";
                return false;
            }
            found.push_back(f);
            break;
        }
    }
    if (found.empty()) {
        *out = spirv::serialize(m);
        return true;
    }

    Pool pool(&m);
    const uint32_t void_type = pool.type(SpvOpTypeVoid, {});
    const uint32_t uint_type = pool.type(SpvOpTypeInt, {32, 0});
    const uint32_t int_type = pool.type(SpvOpTypeInt, {32, 1});
    const uint32_t function_type = pool.type(SpvOpTypeFunction, {void_type});
    uint32_t glsl = 0;
    for (const Instruction& inst : m.insts) {
        if (is_op(inst, SpvOpExtInstImport) && inst.w.size() >= 2 && inst.w[1] == kGlslName) {
            glsl = inst.w[0];
        }
    }
    if (glsl == 0 && std::any_of(found.begin(), found.end(),
                                 [](const Found& f) { return f.target->kind == 0; })) {
        glsl = pool.id();
        std::vector<uint32_t> import = {glsl};
        const std::vector<uint32_t> name = spirv::string_words("GLSL.std.450");
        import.insert(import.end(), name.begin(), name.end());
        const size_t at = index_of_section_end(m, spirv::Section::Extension);
        m.insts.insert(m.insts.begin() + static_cast<std::ptrdiff_t>(at),
                       Instruction{SpvOpExtInstImport, std::move(import)});
    }
    const bool has_capability =
        std::any_of(m.insts.begin(), m.insts.end(), [](const Instruction& inst) {
            return is_op(inst, SpvOpCapability) && inst.w[0] == SpvCapabilityInputAttachment;
        });
    if (!has_capability) {
        m.insts.insert(m.insts.begin() + static_cast<std::ptrdiff_t>(
                                             index_of_section_end(m, spirv::Section::Capability)),
                       Instruction{SpvOpCapability, {SpvCapabilityInputAttachment}});
    }

    // The old variables become private ones the old function still writes.
    std::set<uint32_t> old_variables;
    std::map<uint32_t, uint32_t> private_pointer; // an old output pointer type -> its private twin
    for (Found& f : found) {
        old_variables.insert(f.variable);
        if (private_pointer.count(f.pointer_type) == 0) {
            private_pointer[f.pointer_type] =
                pool.type(SpvOpTypePointer, {SpvStorageClassPrivate, f.value_type});
        }
        f.output = pool.id();
    }
    // Chains into them, in the function, give pointers of the private class: find the types first,
    // since adding types moves the instructions.
    std::map<uint32_t, uint32_t> chain_type; // result id -> the pointer type it needs
    {
        std::set<uint32_t> derived = old_variables;
        std::map<uint32_t, uint32_t> pointee_of; // output pointer type -> pointee
        for (const Instruction& type : m.insts) {
            if (is_op(type, SpvOpTypePointer) && type.w[1] == SpvStorageClassOutput) {
                pointee_of[type.w[0]] = type.w[2];
            }
        }
        std::vector<std::pair<uint32_t, uint32_t>> wanted; // result id, pointee
        for (const Instruction& inst : m.insts) {
            if ((is_op(inst, SpvOpAccessChain) || is_op(inst, SpvOpInBoundsAccessChain)) &&
                inst.w.size() >= 3 && derived.count(inst.w[2]) != 0) {
                const auto pointee = pointee_of.find(inst.w[0]);
                if (pointee != pointee_of.end()) {
                    wanted.emplace_back(inst.w[1], pointee->second);
                }
                derived.insert(inst.w[1]);
            }
        }
        for (const auto& [result, pointee] : wanted) {
            chain_type[result] = pool.type(SpvOpTypePointer, {SpvStorageClassPrivate, pointee});
        }
    }
    for (Instruction& inst : m.insts) {
        if (is_op(inst, SpvOpVariable) && old_variables.count(inst.w[1]) != 0) {
            inst.w[0] = private_pointer[inst.w[0]];
            inst.w[2] = SpvStorageClassPrivate;
        } else if ((is_op(inst, SpvOpAccessChain) || is_op(inst, SpvOpInBoundsAccessChain)) &&
                   inst.w.size() >= 3 && chain_type.count(inst.w[1]) != 0) {
            inst.w[0] = chain_type[inst.w[1]];
        }
    }

    // Locations move to the new output variables.
    std::map<uint32_t, uint32_t> output_of;
    for (const Found& f : found) {
        output_of[f.variable] = f.output;
    }
    std::vector<Instruction> annotations;
    m.insts.erase(std::remove_if(m.insts.begin(), m.insts.end(),
                                 [&](const Instruction& inst) {
                                     if (is_op(inst, SpvOpDecorate) && inst.w.size() >= 2 &&
                                         old_variables.count(inst.w[0]) != 0 &&
                                         (inst.w[1] == SpvDecorationLocation ||
                                          inst.w[1] == SpvDecorationComponent)) {
                                         Instruction copy = inst;
                                         copy.w[0] = output_of[inst.w[0]];
                                         annotations.push_back(std::move(copy));
                                         return true;
                                     }
                                     return false;
                                 }),
                  m.insts.end());

    // The new variables: an output for each, and an input attachment of the same target.
    std::vector<Instruction> variables;
    for (Found& f : found) {
        const uint32_t output_pointer =
            pool.type(SpvOpTypePointer, {SpvStorageClassOutput, f.value_type});
        variables.push_back(
            Instruction{SpvOpVariable, {output_pointer, f.output, SpvStorageClassOutput}});
        const uint32_t image =
            pool.type(SpvOpTypeImage, {f.component, SpvDimSubpassData, 0, 0, 0, 2, 0});
        const uint32_t image_pointer =
            pool.type(SpvOpTypePointer, {SpvStorageClassUniformConstant, image});
        f.image = pool.id();
        variables.push_back(
            Instruction{SpvOpVariable, {image_pointer, f.image, SpvStorageClassUniformConstant}});
        annotations.push_back(Instruction{SpvOpDecorate, {f.image, SpvDecorationDescriptorSet, 0}});
        annotations.push_back(
            Instruction{SpvOpDecorate, {f.image, SpvDecorationBinding, f.target->target}});
        annotations.push_back(Instruction{
            SpvOpDecorate, {f.image, SpvDecorationInputAttachmentIndex, f.target->target}});
    }
    m.insts.insert(m.insts.begin() + static_cast<std::ptrdiff_t>(
                                         index_of_section_end(m, spirv::Section::Annotation)),
                   annotations.begin(), annotations.end());
    for (Instruction& inst : variables) {
        pool.add_global(std::move(inst));
    }

    // The new entry function: call the old one, then combine what it wrote with the target.
    const uint32_t wrapper = pool.id();
    const uint32_t label = pool.id();
    std::vector<Instruction> body;
    body.push_back(Instruction{SpvOpFunction, {void_type, wrapper, 0, function_type}});
    body.push_back(Instruction{SpvOpLabel, {label}});
    body.push_back(Instruction{SpvOpFunctionCall, {void_type, pool.id(), function}});
    const uint32_t int2 = pool.type(SpvOpTypeVector, {int_type, 2});
    const uint32_t int_zero = pool.constant(int_type, 0);
    const uint32_t origin = pool.constant_pair(int2, int_zero, int_zero);
    const auto uint_constant = [&](uint32_t value) { return pool.constant(uint_type, value); };
    for (const Found& f : found) {
        const bool is_float = f.target->kind == 0;
        const uint32_t integer = f.target->kind == 2 ? int_type : uint_type;
        const uint32_t vector4 = pool.type(SpvOpTypeVector, {f.component, 4});
        const uint32_t image_type =
            pool.type(SpvOpTypeImage, {f.component, SpvDimSubpassData, 0, 0, 0, 2, 0});
        const uint32_t source = pool.id();
        body.push_back(Instruction{SpvOpLoad, {f.value_type, source, f.variable}});
        const uint32_t image_value = pool.id();
        body.push_back(Instruction{SpvOpLoad, {image_type, image_value, f.image}});
        const uint32_t dst4 = pool.id();
        body.push_back(Instruction{SpvOpImageRead, {vector4, dst4, image_value, origin}});

        std::vector<uint32_t> results;
        for (uint32_t c = 0; c < f.components; ++c) {
            uint32_t s = source;
            if (f.components > 1) {
                s = pool.id();
                body.push_back(Instruction{SpvOpCompositeExtract, {f.component, s, source, c}});
            }
            const uint32_t d = pool.id();
            body.push_back(Instruction{SpvOpCompositeExtract, {f.component, d, dst4, c}});
            uint32_t a = s;
            uint32_t b = d;
            uint32_t mask = 0;
            uint32_t scale = 0;
            if (is_float) {
                // The source is clamped to [0, 1], then both are turned to integers of the
                // channel's size, rounded as the hardware rounds.
                const uint32_t zero = pool.constant(f.component, float_bits(0.0F));
                const uint32_t one = pool.constant(f.component, float_bits(1.0F));
                const uint32_t half = pool.constant(f.component, float_bits(0.5F));
                scale =
                    pool.constant(f.component, float_bits(static_cast<float>(f.target->max[c])));
                const uint32_t clamped = pool.id();
                body.push_back(Instruction{SpvOpExtInst,
                                           {f.component, clamped, glsl, kGlslClamp, s, zero, one}});
                const auto to_integer = [&](uint32_t value) {
                    const uint32_t scaled = pool.id();
                    body.push_back(Instruction{SpvOpFMul, {f.component, scaled, value, scale}});
                    const uint32_t rounded = pool.id();
                    body.push_back(Instruction{SpvOpFAdd, {f.component, rounded, scaled, half}});
                    const uint32_t converted = pool.id();
                    body.push_back(Instruction{SpvOpConvertFToU, {uint_type, converted, rounded}});
                    return converted;
                };
                a = to_integer(clamped);
                b = to_integer(d);
                mask = uint_constant(f.target->max[c]);
            } else if (f.target->kind == 1) {
                mask = uint_constant(f.target->max[c]);
            }
            const auto bitwise = [&](uint32_t op, uint32_t x, uint32_t y) {
                const uint32_t r = pool.id();
                body.push_back(Instruction{static_cast<uint16_t>(op), {integer, r, x, y}});
                return r;
            };
            const auto invert = [&](uint32_t x) {
                const uint32_t r = pool.id();
                body.push_back(Instruction{SpvOpNot, {integer, r, x}});
                return r;
            };
            uint32_t result = 0;
            switch (f.target->op) {
            case 0: // clear
                result = bitwise(SpvOpBitwiseAnd, a, pool.constant(integer, 0));
                break;
            case 1: // set
                result = invert(bitwise(SpvOpBitwiseAnd, a, pool.constant(integer, 0)));
                break;
            case 2: // copy
                result = a;
                break;
            case 3: // copy inverted
                result = invert(a);
                break;
            case 4: // no op
                result = b;
                break;
            case 5: // invert
                result = invert(b);
                break;
            case 6: // and
                result = bitwise(SpvOpBitwiseAnd, a, b);
                break;
            case 7: // nand
                result = invert(bitwise(SpvOpBitwiseAnd, a, b));
                break;
            case 8: // or
                result = bitwise(SpvOpBitwiseOr, a, b);
                break;
            case 9: // nor
                result = invert(bitwise(SpvOpBitwiseOr, a, b));
                break;
            case 10: // xor
                result = bitwise(SpvOpBitwiseXor, a, b);
                break;
            case 11: // equivalent
                result = invert(bitwise(SpvOpBitwiseXor, a, b));
                break;
            case 12: // and reverse: source and not destination
                result = bitwise(SpvOpBitwiseAnd, a, invert(b));
                break;
            case 13: // and inverted: not source and destination
                result = bitwise(SpvOpBitwiseAnd, invert(a), b);
                break;
            case 14: // or reverse
                result = bitwise(SpvOpBitwiseOr, a, invert(b));
                break;
            case 15: // or inverted
                result = bitwise(SpvOpBitwiseOr, invert(a), b);
                break;
            default:
                *error = "logic operation: unknown operation";
                return false;
            }
            if (mask != 0) {
                result = bitwise(SpvOpBitwiseAnd, result, mask);
            }
            uint32_t value = result;
            if (is_float) {
                const uint32_t back = pool.id();
                body.push_back(Instruction{SpvOpConvertUToF, {f.component, back, result}});
                value = pool.id();
                body.push_back(Instruction{SpvOpFDiv, {f.component, value, back, scale}});
            } else if (f.target->kind == 2) {
                // Signed channels keep their type: the result is already of the integer's type.
            }
            results.push_back(value);
        }
        uint32_t packed = results[0];
        if (f.components > 1) {
            packed = pool.id();
            Instruction construct{SpvOpCompositeConstruct, {f.value_type, packed}};
            construct.w.insert(construct.w.end(), results.begin(), results.end());
            body.push_back(std::move(construct));
        }
        body.push_back(Instruction{SpvOpStore, {f.output, packed}});
    }
    body.push_back(Instruction{SpvOpReturn, {}});
    body.push_back(Instruction{SpvOpFunctionEnd, {}});
    m.insts.insert(m.insts.end(), body.begin(), body.end());

    // The entry point is the new function, and the execution modes follow it.
    for (Instruction& inst : m.insts) {
        if (is_op(inst, SpvOpEntryPoint) && inst.w.size() >= 3 &&
            inst.w[0] == SpvExecutionModelFragment && inst.w[1] == function) {
            inst.w[1] = wrapper;
            if (m.version < kVersionWithAllGlobals) {
                // Only Input and Output variables are listed: the old outputs leave it.
                inst.w.erase(
                    std::remove_if(inst.w.begin() + 2, inst.w.end(),
                                   [&](uint32_t id) { return old_variables.count(id) != 0; }),
                    inst.w.end());
            }
            for (const Found& f : found) {
                inst.w.push_back(f.output);
                if (m.version >= kVersionWithAllGlobals) {
                    inst.w.push_back(f.image);
                }
            }
        } else if ((is_op(inst, SpvOpExecutionMode) || is_op(inst, SpvOpExecutionModeId)) &&
                   !inst.w.empty() && inst.w[0] == function) {
            inst.w[0] = wrapper;
        }
    }
    // The old function keeps its code but not the name the entry point goes by.
    for (Instruction& inst : m.insts) {
        if (is_op(inst, SpvOpName) && !inst.w.empty() && inst.w[0] == function) {
            inst.w.resize(1);
            const std::vector<uint32_t> name = spirv::string_words("logic_body");
            inst.w.insert(inst.w.end(), name.begin(), name.end());
        }
    }
    *out = spirv::serialize(m);
    return true;
}

} // namespace me::shader
