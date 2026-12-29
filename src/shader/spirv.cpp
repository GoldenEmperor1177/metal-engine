#include "shader/spirv.h"

#include <algorithm>
#include <cstring>
#include <set>
#include <spirv.h>

namespace me::spirv {

namespace {

#include "shader/spirv_grammar.inc"

const InstructionInfo* find_instruction(uint32_t op) {
    const InstructionInfo* end = kInstructions + sizeof(kInstructions) / sizeof(kInstructions[0]);
    const InstructionInfo* at =
        std::lower_bound(kInstructions, end, op, [](const InstructionInfo& info, uint32_t value) {
            return info.opcode < value;
        });
    return at != end && at->opcode == op ? at : nullptr;
}

bool has_zero_byte(uint32_t word) {
    return ((word - 0x01010101u) & ~word & 0x80808080u) != 0;
}

struct Walker {
    const std::vector<uint32_t>& w;
    std::vector<Role>& roles;
    size_t at = 0;

    bool take(Role role) {
        if (at >= w.size()) {
            return false;
        }
        roles[at++] = role;
        return true;
    }

    bool consume(const OperandInfo& info) {
        switch (info.kind) {
        case Kind::ResultType:
            return take(Role::ResultType);
        case Kind::Result:
            return take(Role::Result);
        case Kind::Id:
            return take(Role::Use);
        case Kind::Literal:
            return take(Role::Literal);
        case Kind::Number:
            while (at < w.size()) {
                roles[at++] = Role::Literal;
            }
            return true;
        case Kind::String:
            while (true) {
                if (at >= w.size()) {
                    return false;
                }
                const bool last = has_zero_byte(w[at]);
                roles[at++] = Role::Literal;
                if (last) {
                    return true;
                }
            }
        case Kind::LitId:
            return take(Role::Literal) && take(Role::Use);
        case Kind::IdLit:
            return take(Role::Use) && take(Role::Literal);
        case Kind::IdId:
            return take(Role::Use) && take(Role::Use);
        case Kind::Enum:
        case Kind::Mask: {
            if (at >= w.size()) {
                return false;
            }
            const uint32_t value = w[at];
            roles[at++] = Role::Literal;
            const EnumInfo& kind = kEnums[info.table];
            for (uint16_t i = 0; i < kind.count; ++i) {
                const EnumerantInfo& e = kEnumerants[kind.first + i];
                const bool selected = info.kind == Kind::Enum
                                          ? e.value == value
                                          : e.value != 0 && (value & e.value) == e.value;
                if (!selected) {
                    continue;
                }
                for (uint16_t p = 0; p < e.param_count; ++p) {
                    if (!consume(kParams[e.first_param + p])) {
                        return false;
                    }
                }
                if (info.kind == Kind::Enum) {
                    break;
                }
            }
            return true;
        }
        }
        return false;
    }
};

} // namespace

bool roles_of(const Instruction& inst, std::vector<Role>* roles) {
    const InstructionInfo* info = find_instruction(inst.op);
    if (info == nullptr) {
        return false;
    }
    roles->assign(inst.w.size(), Role::Literal);
    Walker walker{inst.w, *roles};
    for (uint16_t i = 0; i < info->count; ++i) {
        const OperandInfo& operand = kOperands[info->first + i];
        switch (operand.quantifier) {
        case '?':
            if (walker.at < inst.w.size() && !walker.consume(operand)) {
                return false;
            }
            break;
        case '*':
            while (walker.at < inst.w.size()) {
                if (!walker.consume(operand)) {
                    return false;
                }
            }
            break;
        default:
            if (!walker.consume(operand)) {
                return false;
            }
            break;
        }
    }
    if (inst.op == SpvOpSpecConstantOp) {
        // What follows the opcode of the operation is the operation's own ids.
        while (walker.at < inst.w.size()) {
            (*roles)[walker.at++] = Role::Use;
        }
    }
    return walker.at == inst.w.size();
}

bool parse(const uint32_t* words, size_t count, Module* out, std::string* error) {
    if (count < 5 || words[0] != SpvMagicNumber) {
        *error = "not a SPIR-V module";
        return false;
    }
    out->version = words[1];
    out->generator = words[2];
    out->bound = words[3];
    out->insts.clear();
    size_t at = 5;
    while (at < count) {
        const uint32_t length = words[at] >> 16;
        if (length == 0 || at + length > count) {
            *error = "a SPIR-V instruction is cut short";
            return false;
        }
        out->insts.push_back(
            {static_cast<uint16_t>(words[at] & 0xffffu), {words + at + 1, words + at + length}});
        at += length;
    }
    return true;
}

std::vector<uint32_t> serialize(const Module& module) {
    std::vector<uint32_t> out = {SpvMagicNumber, module.version, module.generator, module.bound, 0};
    for (const Instruction& inst : module.insts) {
        out.push_back((static_cast<uint32_t>(inst.w.size() + 1) << 16) | inst.op);
        out.insert(out.end(), inst.w.begin(), inst.w.end());
    }
    return out;
}

namespace {

template <typename Fn> bool map_ids(std::vector<Instruction>* insts, Fn&& fn, std::string* error) {
    std::vector<Role> roles;
    for (Instruction& inst : *insts) {
        if (!roles_of(inst, &roles)) {
            *error = "SPIR-V instruction " + std::to_string(inst.op) + " is not understood";
            return false;
        }
        for (size_t i = 0; i < inst.w.size(); ++i) {
            if (roles[i] != Role::Literal) {
                inst.w[i] = fn(inst.w[i]);
            }
        }
    }
    return true;
}

} // namespace

bool offset_ids(Module* module, uint32_t base, std::string* error) {
    if (!map_ids(&module->insts, [base](uint32_t id) { return id + base; }, error)) {
        return false;
    }
    module->bound += base;
    return true;
}

bool replace_ids(Module* module, const std::unordered_map<uint32_t, uint32_t>& map,
                 std::string* error) {
    return map_ids(
        &module->insts,
        [&map](uint32_t id) {
            const auto found = map.find(id);
            return found == map.end() ? id : found->second;
        },
        error);
}

bool is_type(uint16_t op) {
    return (op >= SpvOpTypeVoid && op <= SpvOpTypeForwardPointer) || op == SpvOpTypeRayQueryKHR ||
           op == SpvOpTypeAccelerationStructureKHR;
}

bool is_constant(uint16_t op) {
    return op >= SpvOpConstantTrue && op <= SpvOpSpecConstantOp;
}

Section section_of(uint16_t op) {
    switch (op) {
    case SpvOpCapability:
        return Section::Capability;
    case SpvOpExtension:
        return Section::Extension;
    case SpvOpExtInstImport:
        return Section::Import;
    case SpvOpMemoryModel:
        return Section::MemoryModel;
    case SpvOpEntryPoint:
        return Section::EntryPoint;
    case SpvOpExecutionMode:
    case SpvOpExecutionModeId:
        return Section::ExecutionMode;
    case SpvOpSourceContinued:
    case SpvOpSource:
    case SpvOpSourceExtension:
    case SpvOpName:
    case SpvOpMemberName:
    case SpvOpString:
    case SpvOpModuleProcessed:
        return Section::Debug;
    case SpvOpDecorate:
    case SpvOpMemberDecorate:
    case SpvOpDecorationGroup:
    case SpvOpGroupDecorate:
    case SpvOpGroupMemberDecorate:
    case SpvOpDecorateId:
    case SpvOpDecorateString:
    case SpvOpMemberDecorateString:
        return Section::Annotation;
    default:
        return is_type(op) || is_constant(op) || op == SpvOpVariable || op == SpvOpUndef
                   ? Section::Global
                   : Section::Function;
    }
}

std::vector<uint32_t> string_words(const std::string& text) {
    std::vector<uint32_t> words((text.size() + 4) / 4, 0);
    std::memcpy(words.data(), text.data(), text.size());
    return words;
}

Builder::Builder() {
    memory_model_ = {SpvOpMemoryModel, {SpvAddressingModelLogical, SpvMemoryModelGLSL450}};
}

namespace {

std::string key_of(uint16_t op, const std::vector<uint32_t>& operands, const std::string& extra) {
    std::string key = std::to_string(op);
    for (uint32_t word : operands) {
        key += ',';
        key += std::to_string(word);
    }
    key += '|';
    key += extra;
    return key;
}

} // namespace

uint32_t Builder::find_or_add(uint16_t op, const std::vector<uint32_t>& operands,
                              bool has_result_type, const std::string& decoration_key) {
    const std::string key = key_of(op, operands, decoration_key);
    const auto found = canonical_.find(key);
    if (found != canonical_.end()) {
        return found->second;
    }
    const uint32_t id = bound_++;
    Instruction inst{op, {}};
    if (has_result_type) {
        inst.w.push_back(operands[0]);
        inst.w.push_back(id);
        inst.w.insert(inst.w.end(), operands.begin() + 1, operands.end());
    } else {
        inst.w.push_back(id);
        inst.w.insert(inst.w.end(), operands.begin(), operands.end());
    }
    globals_.push_back(std::move(inst));
    canonical_[key] = id;
    return id;
}

uint32_t Builder::type(uint16_t op, const std::vector<uint32_t>& operands) {
    return find_or_add(op, operands, false, "");
}
uint32_t Builder::type_void() {
    return type(SpvOpTypeVoid, {});
}
uint32_t Builder::type_bool() {
    return type(SpvOpTypeBool, {});
}
uint32_t Builder::type_uint() {
    return type(SpvOpTypeInt, {32, 0});
}
uint32_t Builder::type_int() {
    return type(SpvOpTypeInt, {32, 1});
}
uint32_t Builder::type_float() {
    return type(SpvOpTypeFloat, {32});
}
uint32_t Builder::type_uint64() {
    return type(SpvOpTypeInt, {64, 0});
}
uint32_t Builder::constant_uint64(uint64_t value) {
    return find_or_add(
        SpvOpConstant,
        {type_uint64(), static_cast<uint32_t>(value), static_cast<uint32_t>(value >> 32)}, true,
        "");
}
uint32_t Builder::new_type(uint16_t op, const std::vector<uint32_t>& operands) {
    const uint32_t id = bound_++;
    Instruction inst{op, {id}};
    inst.w.insert(inst.w.end(), operands.begin(), operands.end());
    globals_.push_back(std::move(inst));
    return id;
}
void Builder::decorate_member(uint32_t type_id, uint32_t member, uint32_t decoration,
                              const std::vector<uint32_t>& args) {
    Instruction inst{SpvOpMemberDecorate, {type_id, member, decoration}};
    inst.w.insert(inst.w.end(), args.begin(), args.end());
    annotations_.push_back(std::move(inst));
}
uint32_t Builder::type_vector(uint32_t component, uint32_t count) {
    return type(SpvOpTypeVector, {component, count});
}
uint32_t Builder::type_pointer(uint32_t storage_class, uint32_t pointee) {
    return type(SpvOpTypePointer, {storage_class, pointee});
}
uint32_t Builder::type_function(uint32_t result, const std::vector<uint32_t>& parameters) {
    std::vector<uint32_t> operands = {result};
    operands.insert(operands.end(), parameters.begin(), parameters.end());
    return type(SpvOpTypeFunction, operands);
}
uint32_t Builder::constant_uint(uint32_t value) {
    return find_or_add(SpvOpConstant, {type_uint(), value}, true, "");
}
uint32_t Builder::constant_int(int32_t value) {
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof bits);
    return find_or_add(SpvOpConstant, {type_int(), bits}, true, "");
}
uint32_t Builder::constant_float(float value) {
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof bits);
    return find_or_add(SpvOpConstant, {type_float(), bits}, true, "");
}
uint32_t Builder::constant_bool(bool value) {
    return find_or_add(value ? SpvOpConstantTrue : SpvOpConstantFalse, {type_bool()}, true, "");
}
uint32_t Builder::constant_null(uint32_t type_id) {
    return find_or_add(SpvOpConstantNull, {type_id}, true, "");
}
uint32_t Builder::constant_composite(uint32_t type_id, const std::vector<uint32_t>& parts) {
    std::vector<uint32_t> operands = {type_id};
    operands.insert(operands.end(), parts.begin(), parts.end());
    return find_or_add(SpvOpConstantComposite, operands, true, "");
}

uint32_t Builder::variable(uint32_t pointer_type, uint32_t storage_class, uint32_t initializer) {
    const uint32_t id = bound_++;
    Instruction inst{SpvOpVariable, {pointer_type, id, storage_class}};
    if (initializer != 0) {
        inst.w.push_back(initializer);
    }
    globals_.push_back(std::move(inst));
    return id;
}

void Builder::decorate(uint32_t target, uint32_t decoration, const std::vector<uint32_t>& args) {
    Instruction inst{SpvOpDecorate, {target, decoration}};
    inst.w.insert(inst.w.end(), args.begin(), args.end());
    annotations_.push_back(std::move(inst));
}

void Builder::name(uint32_t target, const std::string& text) {
    Instruction inst{SpvOpName, {target}};
    const std::vector<uint32_t> words = string_words(text);
    inst.w.insert(inst.w.end(), words.begin(), words.end());
    debug_.push_back(std::move(inst));
}

void Builder::add_function(std::vector<Instruction> body) {
    for (Instruction& inst : body) {
        functions_.push_back(std::move(inst));
    }
}

void Builder::add_capability(uint32_t capability) {
    for (const Instruction& inst : capabilities_) {
        if (inst.w[0] == capability) {
            return;
        }
    }
    capabilities_.push_back({SpvOpCapability, {capability}});
}

void Builder::add_extension(const std::string& text) {
    const std::vector<uint32_t> words = string_words(text);
    for (const Instruction& inst : extensions_) {
        if (inst.w == words) {
            return;
        }
    }
    extensions_.push_back({SpvOpExtension, words});
}

void Builder::set_entry(uint32_t model, uint32_t function, const std::string& name,
                        const std::vector<uint32_t>& interface_ids) {
    Instruction inst{SpvOpEntryPoint, {model, function}};
    const std::vector<uint32_t> words = string_words(name);
    inst.w.insert(inst.w.end(), words.begin(), words.end());
    inst.w.insert(inst.w.end(), interface_ids.begin(), interface_ids.end());
    entries_.push_back(std::move(inst));
}

void Builder::add_mode(uint32_t function, uint32_t mode, const std::vector<uint32_t>& args) {
    Instruction inst{SpvOpExecutionMode, {function, mode}};
    inst.w.insert(inst.w.end(), args.begin(), args.end());
    modes_.push_back(std::move(inst));
}

uint32_t Builder::ext_inst_import(const std::string& name) {
    const auto found = imported_.find(name);
    if (found != imported_.end()) {
        return found->second;
    }
    const uint32_t id = bound_++;
    Instruction inst{SpvOpExtInstImport, {id}};
    const std::vector<uint32_t> words = string_words(name);
    inst.w.insert(inst.w.end(), words.begin(), words.end());
    imports_.push_back(std::move(inst));
    imported_[name] = id;
    return id;
}

namespace {

std::string string_of(const std::vector<uint32_t>& w, size_t from) {
    std::string text;
    for (size_t i = from; i < w.size(); ++i) {
        char bytes[4];
        std::memcpy(bytes, &w[i], 4);
        for (char c : bytes) {
            if (c == 0) {
                return text;
            }
            text.push_back(c);
        }
    }
    return text;
}

// The decoration instructions of a module, grouped by the id they are for, as text to compare.
std::unordered_map<uint32_t, std::vector<std::string>>
decorations_of(const std::vector<Instruction>& insts) {
    std::unordered_map<uint32_t, std::vector<std::string>> by_target;
    for (const Instruction& inst : insts) {
        if (section_of(inst.op) != Section::Annotation || inst.w.empty()) {
            continue;
        }
        std::string text = std::to_string(inst.op);
        for (size_t i = 1; i < inst.w.size(); ++i) {
            text += ',' + std::to_string(inst.w[i]);
        }
        by_target[inst.w[0]].push_back(std::move(text));
    }
    for (auto& entry : by_target) {
        std::sort(entry.second.begin(), entry.second.end());
    }
    return by_target;
}

} // namespace

bool Builder::add(const Module& module, std::unordered_map<uint32_t, uint32_t>* moved,
                  std::string* error) {
    reserve_bound(module.bound);
    const auto decorations = decorations_of(module.insts);
    std::unordered_map<uint32_t, uint32_t> map;
    std::set<uint32_t> dropped;
    std::vector<const Instruction*> late; // names and decorations, filtered once the globals are
    std::vector<Role> roles;
    const auto follow = [&map](uint32_t id) {
        const auto found = map.find(id);
        return found == map.end() ? id : found->second;
    };
    const auto remapped = [&](const Instruction& inst) -> bool { return roles_of(inst, &roles); };

    bool in_function = false;
    for (const Instruction& inst : module.insts) {
        // A variable inside a function is a local of it, not a global.
        const Section section = in_function ? Section::Function : section_of(inst.op);
        if (inst.op == SpvOpFunction) {
            in_function = true;
        } else if (inst.op == SpvOpFunctionEnd) {
            in_function = false;
        }
        switch (section) {
        case Section::Capability:
            add_capability(inst.w[0]);
            break;
        case Section::Extension:
            add_extension(string_of(inst.w, 0));
            break;
        case Section::Import:
            map[inst.w[0]] = ext_inst_import(string_of(inst.w, 1));
            dropped.insert(inst.w[0]);
            break;
        case Section::MemoryModel:
        case Section::EntryPoint:
        case Section::ExecutionMode:
            break;
        case Section::Debug:
        case Section::Annotation:
            late.push_back(&inst);
            break;
        case Section::Global: {
            if (!remapped(inst)) {
                *error = "SPIR-V instruction " + std::to_string(inst.op) + " is not understood";
                return false;
            }
            Instruction copy = inst;
            for (size_t i = 0; i < copy.w.size(); ++i) {
                if (roles[i] == Role::Use || roles[i] == Role::ResultType) {
                    copy.w[i] = follow(copy.w[i]);
                }
            }
            const bool type_like = is_type(inst.op) && inst.op != SpvOpTypeForwardPointer;
            const bool constant_like =
                is_constant(inst.op) && inst.op != SpvOpSpecConstantTrue &&
                inst.op != SpvOpSpecConstantFalse && inst.op != SpvOpSpecConstant &&
                inst.op != SpvOpSpecConstantComposite && inst.op != SpvOpSpecConstantOp;
            std::string key;
            uint32_t id = 0;
            if (type_like || constant_like) {
                std::vector<uint32_t> operands;
                if (type_like) {
                    id = copy.w[0];
                    operands.assign(copy.w.begin() + 1, copy.w.end());
                } else {
                    id = copy.w[1];
                    operands.push_back(copy.w[0]);
                    operands.insert(operands.end(), copy.w.begin() + 2, copy.w.end());
                }
                std::string extra;
                const auto decorated = decorations.find(id);
                if (decorated != decorations.end()) {
                    for (const std::string& text : decorated->second) {
                        extra += text + ';';
                    }
                }
                key = key_of(inst.op, operands, extra);
            } else if (inst.op == SpvOpVariable) {
                id = copy.w[1];
                const auto decorated = decorations.find(id);
                bool bound_resource = false;
                std::string extra;
                if (decorated != decorations.end()) {
                    for (const std::string& text : decorated->second) {
                        extra += text + ';';
                        bound_resource = bound_resource || text.rfind("71,33,", 0) == 0;
                    }
                }
                const uint32_t storage = copy.w[2];
                if (bound_resource && (storage == SpvStorageClassUniformConstant ||
                                       storage == SpvStorageClassStorageBuffer ||
                                       storage == SpvStorageClassUniform)) {
                    key = key_of(inst.op, {copy.w[0], storage}, extra);
                }
            }
            if (!key.empty()) {
                const auto found = canonical_.find(key);
                if (found != canonical_.end()) {
                    map[id] = found->second;
                    dropped.insert(id);
                    break;
                }
                canonical_[key] = id;
            }
            globals_.push_back(std::move(copy));
            break;
        }
        case Section::Function: {
            if (!remapped(inst)) {
                *error = "SPIR-V instruction " + std::to_string(inst.op) + " is not understood";
                return false;
            }
            Instruction copy = inst;
            for (size_t i = 0; i < copy.w.size(); ++i) {
                if (roles[i] == Role::Use || roles[i] == Role::ResultType) {
                    copy.w[i] = follow(copy.w[i]);
                }
            }
            functions_.push_back(std::move(copy));
            break;
        }
        }
    }

    for (const Instruction* inst : late) {
        if (!remapped(*inst)) {
            *error = "SPIR-V instruction " + std::to_string(inst->op) + " is not understood";
            return false;
        }
        if (!inst->w.empty() && dropped.count(inst->w[0]) != 0) {
            continue; // about something that was merged with another
        }
        Instruction copy = *inst;
        for (size_t i = 0; i < copy.w.size(); ++i) {
            if (roles[i] == Role::Use || roles[i] == Role::ResultType) {
                copy.w[i] = follow(copy.w[i]);
            }
        }
        (section_of(inst->op) == Section::Debug ? debug_ : annotations_).push_back(std::move(copy));
    }
    if (moved != nullptr) {
        for (const auto& entry : map) {
            if (entry.first != entry.second) {
                (*moved)[entry.first] = entry.second;
            }
        }
    }
    return true;
}

bool Builder::replace(const std::unordered_map<uint32_t, uint32_t>& map, std::string* error) {
    for (std::vector<Instruction>* list :
         {&entries_, &modes_, &debug_, &annotations_, &globals_, &functions_}) {
        if (!map_ids(
                list,
                [&map](uint32_t id) {
                    const auto found = map.find(id);
                    return found == map.end() ? id : found->second;
                },
                error)) {
            return false;
        }
    }
    return true;
}

Module Builder::finish() const {
    Module out;
    out.version = version_;
    out.generator = 0;
    out.bound = bound_;
    for (const auto* list : {&capabilities_, &extensions_, &imports_}) {
        out.insts.insert(out.insts.end(), list->begin(), list->end());
    }
    out.insts.push_back(memory_model_);
    for (const auto* list : {&entries_, &modes_, &debug_, &annotations_, &globals_, &functions_}) {
        out.insts.insert(out.insts.end(), list->begin(), list->end());
    }
    return out;
}

} // namespace me::spirv
