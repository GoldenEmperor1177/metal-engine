#include "shader/raytracing.h"

#include <dxil_spirv_c.h>
#include <spirv.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <unordered_map>

#include "shader/resource_use.h"
#include "shader/spirv.h"

namespace me::shader {

namespace {

using spirv::Instruction;
using spirv::Role;

RtKind kind_of(dxil_spv_shader_stage stage, bool* known) {
    *known = true;
    switch (stage) {
    case DXIL_SPV_STAGE_RAY_GENERATION:
        return RtKind::RayGen;
    case DXIL_SPV_STAGE_MISS:
        return RtKind::Miss;
    case DXIL_SPV_STAGE_CLOSEST_HIT:
        return RtKind::ClosestHit;
    case DXIL_SPV_STAGE_ANY_HIT:
        return RtKind::AnyHit;
    case DXIL_SPV_STAGE_INTERSECTION:
        return RtKind::Intersection;
    case DXIL_SPV_STAGE_CALLABLE:
        return RtKind::Callable;
    default:
        *known = false;
        return RtKind::RayGen;
    }
}

// The built-in values a ray tracing shader reads, by SPIR-V number.
constexpr uint32_t kBuiltInInstanceIndex = SpvBuiltInInstanceId;
constexpr uint32_t kBuiltInPrimitive = SpvBuiltInPrimitiveId;

// What a shader leaves behind when an any-hit shader ends it early.
constexpr uint32_t kStatusAccept = 0;
constexpr uint32_t kStatusIgnore = 1;
constexpr uint32_t kStatusAcceptAndEnd = 2;

constexpr uint32_t kSkipClosestHitFlag = 0x8; // RAY_FLAG_SKIP_CLOSEST_HIT_SHADER

// A shader after conversion, changed to be a function of the kernel: the ray tracing storage
// classes are private variables the kernel sets, the calls that need the kernel are calls to
// functions that do not exist yet (placeholders, ids the kernel gives the real ones later), and the
// entry point is gone.
struct Prepared {
    spirv::Module module;
    RtKind kind = RtKind::RayGen;
    uint32_t function = 0;
    // For each built-in the shader reads: its variable and the type of what it holds.
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> builtins;
    uint32_t payload_in = 0; // the incoming payload variable, and the type it holds
    uint32_t payload_in_type = 0;
    uint32_t attribute = 0; // the hit attributes variable, and the type it holds
    uint32_t attribute_type = 0;
    std::map<uint32_t, uint32_t> trace_sites; // payload type -> the function TraceRay calls
    uint32_t callable_in = 0; // the incoming callable data variable, and the type it holds
    uint32_t callable_in_type = 0;
    std::map<uint32_t, uint32_t>
        callable_sites;       // callable data type -> the function CallShader calls
    uint32_t report_site = 0; // the function ReportHit calls
    // The shader table record the shader reads its arguments from: a variable holding a pointer to
    // it, and the type of that pointer. And the function that turns an address of the program's
    // into one of the GPU's, which the shader calls on a root descriptor it finds there.
    uint32_t record_holder = 0;
    uint32_t record_pointer_type = 0;
    uint32_t translate_site = 0;
    uint32_t heap_index_site = 0; // the function that turns a table's handle into a heap index
    uint32_t status = 0, accept = 0, ignore = 0, end = 0; // placeholders for any-hit control

    bool calls() const {
        return !trace_sites.empty() || !callable_sites.empty();
    }

    void shift(uint32_t by) {
        const auto up = [by](uint32_t& id) {
            if (id != 0) {
                id += by;
            }
        };
        up(function);
        for (auto& entry : builtins) {
            up(entry.second.first);
            up(entry.second.second);
        }
        up(payload_in);
        up(payload_in_type);
        up(attribute);
        up(attribute_type);
        up(callable_in);
        up(callable_in_type);
        std::map<uint32_t, uint32_t> sites;
        for (const auto& entry : trace_sites) {
            sites[entry.first + by] = entry.second + by;
        }
        trace_sites = std::move(sites);
        std::map<uint32_t, uint32_t> calls;
        for (const auto& entry : callable_sites) {
            calls[entry.first + by] = entry.second + by;
        }
        callable_sites = std::move(calls);
        up(report_site);
        up(record_holder);
        up(record_pointer_type);
        up(translate_site);
        up(heap_index_site);
        up(status);
        up(accept);
        up(ignore);
        up(end);
    }

    // Types may have become other ids when the module was merged with the others.
    void follow(const std::unordered_map<uint32_t, uint32_t>& moved) {
        const auto go = [&moved](uint32_t& id) {
            const auto found = moved.find(id);
            if (found != moved.end()) {
                id = found->second;
            }
        };
        for (auto& entry : builtins) {
            go(entry.second.second);
        }
        go(payload_in_type);
        go(attribute_type);
        go(callable_in_type);
        go(record_pointer_type);
        std::map<uint32_t, uint32_t> sites;
        for (const auto& entry : trace_sites) {
            uint32_t type = entry.first;
            go(type);
            sites[type] = entry.second;
        }
        trace_sites = std::move(sites);
        std::map<uint32_t, uint32_t> calls;
        for (const auto& entry : callable_sites) {
            uint32_t type = entry.first;
            go(type);
            calls[type] = entry.second;
        }
        callable_sites = std::move(calls);
    }
};

bool is_rewritten_class(uint32_t storage) {
    return storage == SpvStorageClassInput || storage == SpvStorageClassRayPayloadKHR ||
           storage == SpvStorageClassHitAttributeKHR ||
           storage == SpvStorageClassIncomingRayPayloadKHR ||
           storage == SpvStorageClassCallableDataKHR ||
           storage == SpvStorageClassIncomingCallableDataKHR;
}

std::string string_at(const std::vector<uint32_t>& w, size_t from) {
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

// Turns the module of one shader into what the kernel can take in.
bool prepare(spirv::Module* m, RtKind kind, Prepared* out, std::string* error) {
    out->kind = kind;
    std::unordered_map<uint32_t, size_t> defs;
    std::vector<Role> roles;
    for (size_t i = 0; i < m->insts.size(); ++i) {
        if (!spirv::roles_of(m->insts[i], &roles)) {
            *error = "a ray tracing shader has an instruction this does not know";
            return false;
        }
        for (size_t k = 0; k < roles.size(); ++k) {
            if (roles[k] == Role::Result) {
                defs[m->insts[i].w[k]] = i;
            }
        }
    }
    std::unordered_map<uint32_t, uint32_t> constants; // 32-bit constants by id
    for (const Instruction& inst : m->insts) {
        if (inst.op == SpvOpConstant && inst.w.size() == 3) {
            constants[inst.w[1]] = inst.w[2];
        }
    }
    const auto type_of = [&](uint32_t id) -> uint32_t {
        const auto found = defs.find(id);
        return found == defs.end() ? 0 : m->insts[found->second].w[0];
    };
    const auto pointee_of = [&](uint32_t pointer_type) -> uint32_t {
        const auto found = defs.find(pointer_type);
        if (found == defs.end() || m->insts[found->second].op != SpvOpTypePointer) {
            return 0;
        }
        return m->insts[found->second].w[2];
    };

    uint32_t entry_function = 0;
    int entries = 0;
    std::unordered_map<uint32_t, uint32_t> builtin_of; // variable -> built-in
    for (const Instruction& inst : m->insts) {
        if (inst.op == SpvOpEntryPoint) {
            ++entries;
            entry_function = inst.w[1];
        } else if (inst.op == SpvOpDecorate && inst.w.size() >= 3 &&
                   inst.w[1] == SpvDecorationBuiltIn) {
            builtin_of[inst.w[0]] = inst.w[2];
        }
    }
    if (entries != 1) {
        *error = "a ray tracing shader does not have exactly one entry point";
        return false;
    }
    out->function = entry_function;
    uint32_t void_type = 0;
    {
        const auto found = defs.find(entry_function);
        if (found == defs.end()) {
            *error = "the entry point of a ray tracing shader has no function";
            return false;
        }
        void_type = m->insts[found->second].w[0];
    }

    // The variables whose storage class changes.
    std::set<uint32_t> rewritten;
    uint32_t record_variable = 0; // the shader table record, if the shader has arguments
    uint32_t record_type = 0;     // the type of the variable
    uint32_t record_holder_type = 0;
    for (const Instruction& inst : m->insts) {
        if (inst.op != SpvOpVariable) {
            continue;
        }
        const uint32_t id = inst.w[1];
        const uint32_t storage = inst.w[2];
        const uint32_t pointee = pointee_of(inst.w[0]);
        if (storage == SpvStorageClassShaderRecordBufferKHR) {
            record_variable = id;
            record_type = inst.w[0];
            continue;
        }
        if (storage == SpvStorageClassOutput) {
            *error = "a ray tracing shader writes an output";
            return false;
        }
        if (storage == SpvStorageClassInput) {
            const auto found = builtin_of.find(id);
            if (found == builtin_of.end()) {
                *error = "a ray tracing shader reads an input that is not a built-in";
                return false;
            }
            out->builtins[found->second] = {id, pointee};
            rewritten.insert(id);
        } else if (storage == SpvStorageClassIncomingRayPayloadKHR) {
            out->payload_in = id;
            out->payload_in_type = pointee;
            rewritten.insert(id);
        } else if (storage == SpvStorageClassHitAttributeKHR) {
            out->attribute = id;
            out->attribute_type = pointee;
            rewritten.insert(id);
        } else if (storage == SpvStorageClassIncomingCallableDataKHR) {
            out->callable_in = id;
            out->callable_in_type = pointee;
            rewritten.insert(id);
        } else if (storage == SpvStorageClassRayPayloadKHR ||
                   storage == SpvStorageClassCallableDataKHR) {
            rewritten.insert(id);
        }
    }

    // The new module: no entry point, the storage classes of ray tracing made private, and the
    // calls that need the kernel replaced.
    std::vector<Instruction> insts;
    insts.reserve(m->insts.size());
    uint32_t function = 0;
    uint32_t bound = m->bound;
    std::vector<Role> use_roles;
    for (const Instruction& original : m->insts) {
        Instruction inst = original;
        // Inside a function, what used the variable that was the record uses a pointer loaded
        // from the one that replaces it.
        if (record_variable != 0 && function != 0 && inst.op != SpvOpFunction &&
            inst.op != SpvOpName && spirv::roles_of(inst, &use_roles)) {
            for (size_t k = 0; k < inst.w.size(); ++k) {
                if (use_roles[k] == Role::Use && inst.w[k] == record_variable) {
                    const uint32_t loaded = bound++;
                    insts.push_back({SpvOpLoad, {record_type, loaded, out->record_holder}});
                    inst.w[k] = loaded;
                }
            }
        }
        switch (inst.op) {
        case SpvOpEntryPoint:
        case SpvOpExecutionMode:
        case SpvOpExecutionModeId:
            continue;
        case SpvOpCapability:
            if (inst.w[0] == SpvCapabilityRayTracingKHR) {
                continue;
            }
            break;
        case SpvOpExtension:
            if (string_at(inst.w, 0) == "SPV_KHR_ray_tracing") {
                continue;
            }
            break;
        case SpvOpName:
            if (inst.w[0] == entry_function ||
                (inst.w[0] == record_variable && record_variable != 0)) {
                continue;
            }
            break;
        case SpvOpDecorate:
            if (rewritten.count(inst.w[0]) != 0 ||
                (inst.w[0] == record_variable && record_variable != 0)) {
                continue;
            }
            break;
        case SpvOpTypePointer:
            if (is_rewritten_class(inst.w[1])) {
                inst.w[1] = SpvStorageClassPrivate;
            } else if (inst.w[1] == SpvStorageClassShaderRecordBufferKHR) {
                // The record is read through the address of the GPU, which makes its pointers
                // physical storage buffer pointers. The variable that was the record becomes one
                // that holds the address of the record the kernel is running a shader for.
                inst.w[1] = SpvStorageClassPhysicalStorageBuffer;
                const bool is_record = inst.w[0] == record_type;
                insts.push_back(std::move(inst));
                if (is_record) {
                    record_holder_type = bound++;
                    out->record_pointer_type = record_type;
                    insts.push_back({SpvOpTypePointer,
                                     {record_holder_type, SpvStorageClassPrivate, record_type}});
                }
                continue;
            }
            break;
        case SpvOpVariable:
            if (inst.w[1] == record_variable && record_variable != 0) {
                out->record_holder = bound++;
                inst = {SpvOpVariable,
                        {record_holder_type, out->record_holder, SpvStorageClassPrivate}};
            } else if (rewritten.count(inst.w[1]) != 0) {
                inst.w[2] = SpvStorageClassPrivate;
            }
            break;
        case SpvOpShiftRightLogical: {
            // The converter turns a descriptor table's handle in the record into a heap index with
            // a shift whose amount was set to 29 for resources and 30 for samplers (the options of
            // the conversion). The kernel does it from the heaps' addresses instead.
            const auto amount = constants.find(inst.w[3]);
            if (amount != constants.end() && (amount->second == 29 || amount->second == 30) &&
                record_variable != 0) {
                if (out->heap_index_site == 0) {
                    out->heap_index_site = bound++;
                }
                inst = {SpvOpFunctionCall,
                        {inst.w[0], inst.w[1], out->heap_index_site, inst.w[2], inst.w[3]}};
            }
            break;
        }
        case SpvOpBitcast: {
            // A root descriptor read from the record is an address of the program's; a call turns
            // it into one the GPU can read.
            const auto result = defs.find(inst.w[0]);
            const auto operand = defs.find(inst.w[2]);
            if (result != defs.end() && operand != defs.end() &&
                m->insts[result->second].op == SpvOpTypePointer &&
                m->insts[result->second].w[1] == SpvStorageClassPhysicalStorageBuffer) {
                if (out->translate_site == 0) {
                    out->translate_site = bound++;
                }
                const uint32_t address_type = type_of(inst.w[2]);
                const uint32_t translated = bound++;
                insts.push_back({SpvOpFunctionCall,
                                 {address_type, translated, out->translate_site, inst.w[2]}});
                inst.w[2] = translated;
            }
            break;
        }
        case SpvOpFunction:
            function = inst.w[1];
            break;
        case SpvOpTraceRayKHR: {
            const uint32_t pointer_type = type_of(inst.w[10]);
            const uint32_t payload_type = pointee_of(pointer_type);
            if (payload_type == 0) {
                *error = "TraceRay is given a payload that is not a variable";
                return false;
            }
            uint32_t& site = out->trace_sites[payload_type];
            if (site == 0) {
                site = bound++;
            }
            Instruction call{SpvOpFunctionCall, {void_type, bound++, site}};
            call.w.insert(call.w.end(), inst.w.begin(), inst.w.end());
            inst = std::move(call);
            break;
        }
        case SpvOpExecuteCallableKHR: {
            const uint32_t pointer_type = type_of(inst.w[1]);
            const uint32_t data_type = pointee_of(pointer_type);
            if (data_type == 0) {
                *error = "CallShader is given data that is not a variable";
                return false;
            }
            uint32_t& site = out->callable_sites[data_type];
            if (site == 0) {
                site = bound++;
            }
            inst = {SpvOpFunctionCall, {void_type, bound++, site, inst.w[0], inst.w[1]}};
            break;
        }
        case SpvOpReportIntersectionKHR: {
            if (out->report_site == 0) {
                out->report_site = bound++;
            }
            inst = {SpvOpFunctionCall,
                    {inst.w[0], inst.w[1], out->report_site, inst.w[2], inst.w[3]}};
            break;
        }
        case SpvOpIgnoreIntersectionKHR:
        case SpvOpTerminateRayKHR: {
            if (function != entry_function) {
                *error = "IgnoreHit or AcceptHitAndEndSearch is called outside the shader itself";
                return false;
            }
            if (out->status == 0) {
                out->status = bound++;
                out->accept = bound++;
                out->ignore = bound++;
                out->end = bound++;
            }
            const uint32_t value = inst.op == SpvOpIgnoreIntersectionKHR ? out->ignore : out->end;
            insts.push_back({SpvOpStore, {out->status, value}});
            inst = {SpvOpReturn, {}};
            break;
        }
        default:
            break;
        }
        insts.push_back(std::move(inst));
    }
    m->insts = std::move(insts);
    m->bound = bound;
    out->module = std::move(*m);
    return true;
}

// ---------------------------------------------------------------------------------------------
// Writing the functions of the kernel.

class Fn {
public:
    Fn(spirv::Builder& b, uint32_t result, const std::vector<uint32_t>& parameter_types) : b_(b) {
        id = b.new_id();
        const uint32_t type = b.type_function(result, parameter_types);
        insts_.push_back({SpvOpFunction, {result, id, SpvFunctionControlMaskNone, type}});
        for (uint32_t parameter_type : parameter_types) {
            const uint32_t parameter = b.new_id();
            insts_.push_back({SpvOpFunctionParameter, {parameter_type, parameter}});
            params.push_back(parameter);
        }
    }

    uint32_t new_label() {
        return b_.new_id();
    }
    void label(uint32_t id_of_label) {
        insts_.push_back({SpvOpLabel, {id_of_label}});
        if (first_label_ == SIZE_MAX) {
            first_label_ = insts_.size() - 1;
        }
    }
    // An instruction with a result: its type and its other operands.
    uint32_t op(uint16_t code, uint32_t type, const std::vector<uint32_t>& operands) {
        const uint32_t result = b_.new_id();
        Instruction inst{code, {type, result}};
        inst.w.insert(inst.w.end(), operands.begin(), operands.end());
        insts_.push_back(std::move(inst));
        return result;
    }
    void op_no_result(uint16_t code, const std::vector<uint32_t>& operands) {
        insts_.push_back({code, operands});
    }
    uint32_t local(uint32_t pointee) {
        const uint32_t pointer = b_.type_pointer(SpvStorageClassFunction, pointee);
        const uint32_t variable = b_.new_id();
        locals_.push_back({SpvOpVariable, {pointer, variable, SpvStorageClassFunction}});
        return variable;
    }
    void finish() {
        insts_.push_back({SpvOpFunctionEnd, {}});
        std::vector<Instruction> body;
        for (size_t i = 0; i < insts_.size(); ++i) {
            body.push_back(insts_[i]);
            if (i == first_label_) {
                body.insert(body.end(), locals_.begin(), locals_.end());
            }
        }
        b_.add_function(std::move(body));
    }

    // Control flow, structured as SPIRV-Cross needs it.
    void branch(uint32_t target) {
        op_no_result(SpvOpBranch, {target});
    }
    void if_then(uint32_t condition, const std::function<void()>& then_body) {
        const uint32_t then_label = new_label();
        const uint32_t merge = new_label();
        op_no_result(SpvOpSelectionMerge, {merge, SpvSelectionControlMaskNone});
        op_no_result(SpvOpBranchConditional, {condition, then_label, merge});
        label(then_label);
        then_body();
        branch(merge);
        label(merge);
    }
    void if_else(uint32_t condition, const std::function<void()>& then_body,
                 const std::function<void()>& else_body) {
        const uint32_t then_label = new_label();
        const uint32_t else_label = new_label();
        const uint32_t merge = new_label();
        op_no_result(SpvOpSelectionMerge, {merge, SpvSelectionControlMaskNone});
        op_no_result(SpvOpBranchConditional, {condition, then_label, else_label});
        label(then_label);
        then_body();
        branch(merge);
        label(else_label);
        else_body();
        branch(merge);
        label(merge);
    }
    // switch (selector) { case value: body(value); } for each of the values.
    void switch_on(uint32_t selector, const std::vector<uint32_t>& values,
                   const std::function<void(uint32_t)>& body) {
        if (values.empty()) {
            return;
        }
        const uint32_t merge = new_label();
        std::vector<uint32_t> labels;
        labels.reserve(values.size());
        for (size_t i = 0; i < values.size(); ++i) {
            labels.push_back(new_label());
        }
        op_no_result(SpvOpSelectionMerge, {merge, SpvSelectionControlMaskNone});
        std::vector<uint32_t> operands = {selector, merge};
        for (size_t i = 0; i < values.size(); ++i) {
            operands.push_back(values[i]);
            operands.push_back(labels[i]);
        }
        op_no_result(SpvOpSwitch, operands);
        for (size_t i = 0; i < values.size(); ++i) {
            label(labels[i]);
            body(values[i]);
            branch(merge);
        }
        label(merge);
    }

    uint32_t id = 0;
    std::vector<uint32_t> params;

private:
    spirv::Builder& b_;
    std::vector<Instruction> insts_;
    std::vector<Instruction> locals_;
    size_t first_label_ = SIZE_MAX;
};

// One copy of a shader in the kernel.
struct Instance {
    Prepared shader;
    uint32_t stage = 0;
    RtKind kind = RtKind::RayGen;
};

class Kernel {
public:
    Kernel(const RtProgram& program, internal::ResourceUse& use) : program_(program), use_(use) {}

    bool build(spirv::Module* out, std::string* error) {
        error_ = error;
        if (!convert_stages()) {
            return false;
        }
        setup();
        bool has_callable = false;
        std::vector<Instance*> raygens;
        std::vector<Instance*> callers;
        for (size_t s = 0; s < program_.stages.size(); ++s) {
            const RtKind kind = program_.stages[s].kind;
            has_callable = has_callable || kind == RtKind::Callable;
            if (kind == RtKind::RayGen) {
                Instance* instance = add_instance(s);
                if (instance == nullptr) {
                    return false;
                }
                raygens.push_back(instance);
                if (instance->shader.calls()) {
                    callers.push_back(instance);
                }
            }
        }
        if (raygens.empty()) {
            *error = "the pipeline has no ray generation shader";
            return false;
        }
        // The shaders that never trace or call are copied once; the hit shaders that run inside
        // the traversal are made first, since the traversal's code needs them.
        for (size_t s = 0; s < program_.stages.size(); ++s) {
            const RtKind kind = program_.stages[s].kind;
            if (kind == RtKind::AnyHit || kind == RtKind::Intersection) {
                Instance* instance = add_instance(s);
                if (instance == nullptr) {
                    return false;
                }
                if (kind == RtKind::Intersection && instance->shader.attribute != 0) {
                    ensure_attribute_stores(instance->shader.attribute_type);
                }
            }
        }

        // The levels of recursion: the shaders called at one level call TraceRay or CallShader for
        // the next. Callable shaders may nest on top of the trace depth.
        const uint32_t levels = std::max<uint32_t>(program_.max_depth, 1) + (has_callable ? 2 : 0);
        for (uint32_t level = 1; level <= levels && !callers.empty(); ++level) {
            std::set<uint32_t> trace_types;
            std::set<uint32_t> callable_types;
            for (const Instance* caller : callers) {
                for (const auto& site : caller->shader.trace_sites) {
                    trace_types.insert(site.first);
                }
                for (const auto& site : caller->shader.callable_sites) {
                    callable_types.insert(site.first);
                }
            }
            std::vector<Instance*> next;
            std::vector<Instance*> level_instances;
            for (size_t s = 0; s < program_.stages.size(); ++s) {
                const RtKind kind = program_.stages[s].kind;
                if (kind != RtKind::Miss && kind != RtKind::ClosestHit &&
                    kind != RtKind::Callable) {
                    continue;
                }
                Instance* instance = add_instance(s, level);
                if (instance == nullptr) {
                    return false;
                }
                level_instances.push_back(instance);
                if (instance->shader.calls()) {
                    next.push_back(instance);
                }
            }
            std::unordered_map<uint32_t, uint32_t> sites;
            for (uint32_t type : trace_types) {
                const uint32_t function = make_trace(level, type, level_instances);
                if (function == 0) {
                    return false;
                }
                for (const Instance* caller : callers) {
                    const auto found = caller->shader.trace_sites.find(type);
                    if (found != caller->shader.trace_sites.end()) {
                        sites[found->second] = function;
                    }
                }
            }
            for (uint32_t type : callable_types) {
                const uint32_t function = make_callable(level, type, level_instances);
                if (function == 0) {
                    return false;
                }
                for (const Instance* caller : callers) {
                    const auto found = caller->shader.callable_sites.find(type);
                    if (found != caller->shader.callable_sites.end()) {
                        sites[found->second] = function;
                    }
                }
            }
            if (!b_.replace(sites, error)) {
                return false;
            }
            callers = next;
        }
        // Where the recursion ends, TraceRay and CallShader do nothing.
        if (!callers.empty()) {
            std::unordered_map<uint32_t, uint32_t> sites;
            for (const Instance* caller : callers) {
                for (const auto& site : caller->shader.trace_sites) {
                    sites[site.second] = make_stub(trace_parameter_types(site.first));
                }
                for (const auto& site : caller->shader.callable_sites) {
                    sites[site.second] = make_stub(callable_parameter_types(site.first));
                }
            }
            if (!b_.replace(sites, error)) {
                return false;
            }
        }
        if (!make_report_hit_functions() || !make_main(raygens)) {
            return false;
        }
        std::unordered_map<uint32_t, uint32_t> control;
        for (const auto& entry : pending_control_) {
            control[entry.first] = entry.second;
        }
        if (!b_.replace(control, error)) {
            return false;
        }
        *out = b_.finish();
        return true;
    }

private:
    bool convert_stages() {
        prepared_.resize(program_.stages.size());
        for (size_t s = 0; s < program_.stages.size(); ++s) {
            const RtStage& stage = program_.stages[s];
            std::vector<uint32_t> words;
            if (!internal::library_entry_to_spirv(stage.dxil, stage.size, stage.entry, stage.record,
                                                  use_, &words, error_)) {
                return false;
            }
            spirv::Module module;
            if (!spirv::parse(words.data(), words.size(), &module, error_) ||
                !prepare(&module, stage.kind, &prepared_[s], error_)) {
                return false;
            }
        }
        return true;
    }

    uint32_t private_variable(uint32_t type) {
        return b_.variable(b_.type_pointer(SpvStorageClassPrivate, type), SpvStorageClassPrivate);
    }

    void setup() {
        b_.set_version(0x10300);
        b_.add_capability(SpvCapabilityShader);
        b_.add_capability(SpvCapabilityInt64);
        b_.add_capability(SpvCapabilityRayQueryKHR);
        b_.add_capability(SpvCapabilityPhysicalStorageBufferAddresses);
        b_.add_extension("SPV_KHR_ray_query");
        b_.add_extension("SPV_KHR_physical_storage_buffer");
        b_.set_addressing_model(SpvAddressingModelPhysicalStorageBuffer64, SpvMemoryModelGLSL450);
        u32_ = b_.type_uint();
        f32_ = b_.type_float();
        u64_ = b_.type_uint64();
        bool_ = b_.type_bool();
        void_ = b_.type_void();
        v3u_ = b_.type_vector(u32_, 3);
        v3f_ = b_.type_vector(f32_, 3);
        v2f_ = b_.type_vector(f32_, 2);
        m43_ = b_.type(SpvOpTypeMatrix, {v3f_, 4});
        ray_query_ = b_.type(SpvOpTypeRayQueryKHR, {});
        psb_u32_ = b_.type_pointer(SpvStorageClassPhysicalStorageBuffer, u32_);
        c_[0] = b_.constant_uint(0);
        c_[1] = b_.constant_uint(1);

        // The arguments of the dispatch.
        std::vector<uint32_t> members;
        const uint32_t layout[][2] = {{0, 0},  {0, 8},  {0, 16}, {0, 24}, {1, 32}, {1, 36},
                                      {1, 40}, {1, 44}, {1, 48}, {1, 52}, {1, 56}, {1, 60},
                                      {0, 64}, {0, 72}, {1, 80}, {1, 84}, {1, 88}};
        for (const auto& member : layout) {
            members.push_back(member[0] == 0 ? u64_ : u32_);
        }
        args_type_ = b_.new_type(SpvOpTypeStruct, members);
        b_.decorate(args_type_, SpvDecorationBlock);
        for (uint32_t i = 0; i < members.size(); ++i) {
            b_.decorate_member(args_type_, i, SpvDecorationOffset, {layout[i][1]});
            b_.decorate_member(args_type_, i, SpvDecorationNonWritable);
        }
        args_ = b_.variable(b_.type_pointer(SpvStorageClassStorageBuffer, args_type_),
                            SpvStorageClassStorageBuffer);
        b_.decorate(args_, SpvDecorationDescriptorSet, {internal::kRayTracingSet});
        b_.decorate(args_, SpvDecorationBinding, {0});
        b_.decorate(args_, SpvDecorationNonWritable);
        b_.name(args_, "rt_arguments");

        launch_id_ = private_variable(v3u_);
        launch_size_ = private_variable(v3u_);
        status_ = private_variable(u32_);
        // What an intersection shader and ReportHit leave for the traversal.
        ray_min_ = private_variable(f32_);
        current_t_ = private_variable(f32_);
        reported_t_ = private_variable(f32_);
        reported_kind_ = private_variable(u32_);
        committed_kind_ = private_variable(u32_);
        reported_ = private_variable(u32_);
        pending_control_.clear();
        use_.ray_tracing = true;
        use_.ray_tracing_arguments = true;
    }

    // The attributes an intersection shader reports are kept in a variable of their type until
    // the hit is accepted, and then in another for the shaders that run after.
    void ensure_attribute_stores(uint32_t type) {
        if (reported_attributes_.count(type) == 0) {
            reported_attributes_[type] = private_variable(type);
            committed_attributes_[type] = private_variable(type);
        }
    }

    // Copies a prepared shader into the kernel, moved clear of the others. A shader that never
    // traces a ray or calls another is only copied once, whatever the level.
    Instance* add_instance(size_t stage, uint32_t level = 0) {
        const bool leaf = !prepared_[stage].calls();
        const auto key = std::make_pair(static_cast<uint32_t>(stage), leaf ? 0u : level);
        const auto found = instances_.find(key);
        if (found != instances_.end()) {
            return found->second.get();
        }
        auto instance = std::make_unique<Instance>();
        instance->stage = static_cast<uint32_t>(stage);
        instance->kind = program_.stages[stage].kind;
        instance->shader = prepared_[stage];
        const uint32_t offset = b_.bound() - 1;
        if (!spirv::offset_ids(&instance->shader.module, offset, error_)) {
            return nullptr;
        }
        instance->shader.shift(offset);
        std::unordered_map<uint32_t, uint32_t> moved;
        if (!b_.add(instance->shader.module, &moved, error_)) {
            return nullptr;
        }
        instance->shader.follow(moved);
        instance->shader.module = spirv::Module{};
        b_.name(instance->shader.function,
                "stage" + std::to_string(stage) + "_level" + std::to_string(level));
        if (instance->shader.translate_site != 0) {
            if (translate_function_ == 0) {
                translate_function_ = make_translate();
            }
            pending_control_.push_back({instance->shader.translate_site, translate_function_});
            uses_addresses_ = true;
        }
        if (instance->shader.heap_index_site != 0) {
            if (heap_index_function_ == 0) {
                heap_index_function_ = make_heap_index();
            }
            pending_control_.push_back({instance->shader.heap_index_site, heap_index_function_});
        }
        if (instance->shader.status != 0) {
            pending_control_.push_back({instance->shader.status, status_});
            pending_control_.push_back({instance->shader.accept, b_.constant_uint(kStatusAccept)});
            pending_control_.push_back({instance->shader.ignore, b_.constant_uint(kStatusIgnore)});
            pending_control_.push_back(
                {instance->shader.end, b_.constant_uint(kStatusAcceptAndEnd)});
        }
        Instance* result = instance.get();
        instances_[key] = std::move(instance);
        return result;
    }

    std::vector<Instance*> instances_of_kind(RtKind kind) {
        std::vector<Instance*> list;
        for (size_t s = 0; s < program_.stages.size(); ++s) {
            if (program_.stages[s].kind == kind) {
                const auto found = instances_.find({static_cast<uint32_t>(s), 0u});
                if (found != instances_.end()) {
                    list.push_back(found->second.get());
                }
            }
        }
        return list;
    }

    // ---- small helpers for the code that is written -------------------------------------------

    uint32_t load_u32(Fn& f, uint32_t address) {
        const uint32_t pointer = f.op(SpvOpConvertUToPtr, psb_u32_, {address});
        return f.op(SpvOpLoad, u32_, {pointer, SpvMemoryAccessAlignedMask, 4});
    }
    uint32_t add64(Fn& f, uint32_t a, uint32_t b) {
        return f.op(SpvOpIAdd, u64_, {a, b});
    }
    uint32_t add_imm(Fn& f, uint32_t a, uint64_t immediate) {
        return add64(f, a, b_.constant_uint64(immediate));
    }
    uint32_t wide(Fn& f, uint32_t value) {
        return f.op(SpvOpUConvert, u64_, {value});
    }
    // The address of record `index` of a table, from the table's address and stride.
    uint32_t record(Fn& f, uint32_t table, uint32_t index, uint32_t stride) {
        const uint32_t offset = f.op(SpvOpIMul, u64_, {wide(f, index), wide(f, stride)});
        return add64(f, table, offset);
    }
    uint32_t arg_member(Fn& f, uint32_t member, uint32_t type) {
        const uint32_t pointer =
            f.op(SpvOpAccessChain, b_.type_pointer(SpvStorageClassStorageBuffer, type),
                 {args_, b_.constant_uint(member)});
        return f.op(SpvOpLoad, type, {pointer});
    }
    uint32_t arg_u64(Fn& f, uint32_t member) {
        return arg_member(f, member, u64_);
    }
    uint32_t arg_u32(Fn& f, uint32_t member) {
        return arg_member(f, member, u32_);
    }
    uint32_t load(Fn& f, uint32_t variable, uint32_t type) {
        return f.op(SpvOpLoad, type, {variable});
    }
    void store(Fn& f, uint32_t variable, uint32_t value) {
        f.op_no_result(SpvOpStore, {variable, value});
    }

    // Is this the type of a struct of one two-component float, the triangle hit attributes?
    bool is_triangle_attributes(uint32_t type) {
        const spirv::Instruction* t = global(type);
        if (t == nullptr || t->op != SpvOpTypeStruct || t->w.size() != 2) {
            return false;
        }
        return t->w[1] == v2f_;
    }
    const spirv::Instruction* global(uint32_t id) {
        for (; indexed_ < b_.globals().size(); ++indexed_) {
            const Instruction& inst = b_.globals()[indexed_];
            if (spirv::is_type(inst.op)) {
                by_id_[inst.w[0]] = indexed_;
            } else if (inst.w.size() > 1) {
                by_id_[inst.w[1]] = indexed_;
            }
        }
        const auto found = by_id_.find(id);
        return found == by_id_.end() ? nullptr : &b_.globals()[found->second];
    }

    // The values of one trace, as ids in the function that makes it.
    struct TraceContext {
        uint32_t query = 0, flags = 0, origin = 0, dir = 0, tmin = 0, tmax = 0;
        uint32_t sbt_offset = 0, sbt_stride = 0;
        uint32_t generated = 0; // a bool: the committed hit came from an intersection shader
        // For a procedural hit that is only a candidate, what the intersection shader reported.
        bool reported = false;
        uint32_t reported_t = 0, reported_kind = 0;
    };
    enum class Where { RayGen, Miss, Candidate, Committed };

    uint32_t query_get(Fn& f, uint16_t op, uint32_t type, const TraceContext& c, Where where) {
        return f.op(op, type, {c.query, c_[where == Where::Candidate ? 0 : 1]});
    }

    // Stores into the variables of a shader the built-in values it reads.
    bool set_builtins(Fn& f, const Instance& in, Where where, const TraceContext& c) {
        const bool hit = where == Where::Candidate || where == Where::Committed;
        for (const auto& entry : in.shader.builtins) {
            const uint32_t builtin = entry.first;
            const uint32_t variable = entry.second.first;
            const uint32_t held = entry.second.second;
            uint32_t value = 0;
            uint32_t type = 0;
            switch (builtin) {
            case SpvBuiltInLaunchIdKHR:
                type = v3u_;
                value = load(f, launch_id_, v3u_);
                break;
            case SpvBuiltInLaunchSizeKHR:
                type = v3u_;
                value = load(f, launch_size_, v3u_);
                break;
            case SpvBuiltInWorldRayOriginKHR:
                type = v3f_;
                value = c.origin;
                break;
            case SpvBuiltInWorldRayDirectionKHR:
                type = v3f_;
                value = c.dir;
                break;
            case SpvBuiltInRayTminKHR:
                type = f32_;
                value = c.tmin;
                break;
            case SpvBuiltInRayTmaxKHR:
            case SpvBuiltInHitTNV:
                type = f32_;
                if (!hit) {
                    value = c.tmax;
                } else if (in.kind == RtKind::Intersection) {
                    value = load(f, current_t_, f32_); // the nearest hit so far
                } else if (c.reported) {
                    value = c.reported_t;
                } else {
                    value = query_get(f, SpvOpRayQueryGetIntersectionTKHR, f32_, c, where);
                }
                break;
            case SpvBuiltInIncomingRayFlagsKHR:
                type = u32_;
                value = c.flags;
                break;
            case SpvBuiltInObjectRayOriginKHR:
                type = v3f_;
                value = hit ? query_get(f, SpvOpRayQueryGetIntersectionObjectRayOriginKHR, v3f_, c,
                                        where)
                            : c.origin;
                break;
            case SpvBuiltInObjectRayDirectionKHR:
                type = v3f_;
                value = hit ? query_get(f, SpvOpRayQueryGetIntersectionObjectRayDirectionKHR, v3f_,
                                        c, where)
                            : c.dir;
                break;
            case SpvBuiltInInstanceCustomIndexKHR:
                type = u32_;
                value = hit ? query_get(f, SpvOpRayQueryGetIntersectionInstanceCustomIndexKHR, u32_,
                                        c, where)
                            : c_[0];
                break;
            case kBuiltInInstanceIndex:
                type = u32_;
                value =
                    hit ? query_get(f, SpvOpRayQueryGetIntersectionInstanceIdKHR, u32_, c, where)
                        : c_[0];
                break;
            case kBuiltInPrimitive:
                type = u32_;
                value = hit ? query_get(f, SpvOpRayQueryGetIntersectionPrimitiveIndexKHR, u32_, c,
                                        where)
                            : c_[0];
                break;
            case SpvBuiltInRayGeometryIndexKHR:
                type = u32_;
                value =
                    hit ? query_get(f, SpvOpRayQueryGetIntersectionGeometryIndexKHR, u32_, c, where)
                        : c_[0];
                break;
            case SpvBuiltInObjectToWorldKHR:
            case SpvBuiltInWorldToObjectKHR:
                type = m43_;
                if (hit) {
                    value = query_get(f,
                                      builtin == SpvBuiltInObjectToWorldKHR
                                          ? SpvOpRayQueryGetIntersectionObjectToWorldKHR
                                          : SpvOpRayQueryGetIntersectionWorldToObjectKHR,
                                      m43_, c, where);
                }
                break;
            case SpvBuiltInHitKindKHR:
                type = u32_;
                if (!hit) {
                    break;
                }
                if (c.reported) {
                    value = c.reported_kind;
                } else {
                    const uint32_t front =
                        query_get(f, SpvOpRayQueryGetIntersectionFrontFaceKHR, bool_, c, where);
                    value = f.op(SpvOpSelect, u32_,
                                 {front, b_.constant_uint(254), b_.constant_uint(255)});
                    if (c.generated != 0) {
                        value = f.op(SpvOpSelect, u32_,
                                     {c.generated, load(f, committed_kind_, u32_), value});
                    }
                }
                break;
            default:
                *error_ = "a ray tracing shader reads built-in " + std::to_string(builtin) +
                          ", which is not supported";
                return false;
            }
            if (value == 0) {
                continue; // nothing to give it here
            }
            if (held != type) {
                *error_ = "built-in " + std::to_string(builtin) +
                          " has a type the kernel does not expect";
                return false;
            }
            store(f, variable, value);
        }
        return true;
    }

    // Runs a shader of the kernel: the data in, the built-ins, the call, the data back out. For a
    // callable shader `callable` says the data is what CallShader passes.
    bool call_shader(Fn& f, const Instance& in, uint32_t record, uint32_t payload,
                     uint32_t payload_type, Where where, const TraceContext& c,
                     bool callable = false) {
        const uint32_t in_variable = callable ? in.shader.callable_in : in.shader.payload_in;
        const uint32_t in_type = callable ? in.shader.callable_in_type : in.shader.payload_in_type;
        if (in_variable != 0) {
            if (in_type != payload_type) {
                return true; // not the data this call carries: left out
            }
            store(f, in_variable, load(f, payload, payload_type));
        }
        const bool hit = where == Where::Candidate || where == Where::Committed;
        if (in.shader.attribute != 0 && hit && in.kind != RtKind::Intersection) {
            const uint32_t type = in.shader.attribute_type;
            const auto stored = (c.reported ? reported_attributes_ : committed_attributes_);
            const auto found = stored.find(type);
            const auto from_store = [&]() {
                store(f, in.shader.attribute, load(f, found->second, type));
            };
            const auto from_barycentrics = [&]() {
                const uint32_t barycentrics =
                    query_get(f, SpvOpRayQueryGetIntersectionBarycentricsKHR, v2f_, c, where);
                store(f, in.shader.attribute, f.op(SpvOpCompositeConstruct, type, {barycentrics}));
            };
            const bool has_store = found != stored.end();
            const bool triangle = is_triangle_attributes(type);
            if (where == Where::Candidate) {
                if (c.reported && has_store) {
                    from_store();
                } else if (!c.reported && triangle) {
                    from_barycentrics();
                }
            } else if (has_store && triangle && c.generated != 0) {
                f.if_else(c.generated, from_store, from_barycentrics);
            } else if (has_store && c.generated != 0) {
                from_store();
            } else if (triangle) {
                from_barycentrics();
            }
        }
        if (!set_builtins(f, in, where, c)) {
            return false;
        }
        if (in.shader.record_holder != 0) {
            // The arguments of the shader follow the identifier in its record.
            store(f, in.shader.record_holder,
                  f.op(SpvOpConvertUToPtr, in.shader.record_pointer_type,
                       {add_imm(f, record, kRtIdentifierBytes)}));
        }
        f.op(SpvOpFunctionCall, void_, {in.shader.function});
        if (in_variable != 0) {
            store(f, payload, load(f, in_variable, payload_type));
        }
        return true;
    }

    // The address of the hit group record of a hit, from the ray's offsets and the geometry.
    uint32_t hit_record(Fn& f, const TraceContext& c, Where where) {
        const uint32_t scene = arg_u64(f, 12);
        const uint32_t instance =
            query_get(f, SpvOpRayQueryGetIntersectionInstanceIdKHR, u32_, c, where);
        const uint32_t offset_address =
            add64(f, scene, f.op(SpvOpIMul, u64_, {wide(f, instance), b_.constant_uint64(4)}));
        const uint32_t instance_offset = load_u32(f, offset_address);
        const uint32_t geometry =
            query_get(f, SpvOpRayQueryGetIntersectionGeometryIndexKHR, u32_, c, where);
        const uint32_t index =
            f.op(SpvOpIAdd, u32_,
                 {c.sbt_offset,
                  f.op(SpvOpIAdd, u32_,
                       {f.op(SpvOpIMul, u32_, {c.sbt_stride, geometry}), instance_offset})});
        return record(f, arg_u64(f, 2), index, arg_u32(f, 5));
    }

    uint32_t make_stub(const std::vector<uint32_t>& parameters) {
        Fn f(b_, void_, parameters);
        f.label(f.new_label());
        f.op_no_result(SpvOpReturn, {});
        f.finish();
        return f.id;
    }

    std::vector<uint32_t> trace_parameter_types(uint32_t payload_type) {
        if (accel_type_ == 0) {
            accel_type_ = b_.type(SpvOpTypeAccelerationStructureKHR, {});
        }
        return {accel_type_,
                u32_,
                u32_,
                u32_,
                u32_,
                u32_,
                v3f_,
                f32_,
                v3f_,
                f32_,
                b_.type_pointer(SpvStorageClassPrivate, payload_type)};
    }

    std::vector<uint32_t> callable_parameter_types(uint32_t data_type) {
        return {u32_, b_.type_pointer(SpvStorageClassPrivate, data_type)};
    }

    // A candidate hit the traversal found: the any-hit shader of its hit group, if it has one,
    // says whether to keep it; `accept` runs when it is kept, with what the shader left behind
    // (0 to keep it, 2 to keep it and end the search).
    bool candidate(Fn& f, const TraceContext& c, uint32_t payload, uint32_t payload_type,
                   uint32_t address, const std::function<void(uint32_t)>& accept) {
        bool ok = true;
        const uint32_t any = load_u32(f, add_imm(f, address, 12));
        f.if_else(
            f.op(SpvOpINotEqual, bool_, {any, c_[0]}),
            [&]() {
                store(f, status_, c_[0]);
                std::vector<uint32_t> cases;
                for (Instance* in : instances_of_kind(RtKind::AnyHit)) {
                    cases.push_back(in->stage + 1);
                }
                f.switch_on(any, cases, [&](uint32_t value) {
                    ok = ok && call_shader(f, *instances_.at({value - 1, 0}), address, payload,
                                           payload_type, Where::Candidate, c);
                });
                const uint32_t status = load(f, status_, u32_);
                const uint32_t ignored =
                    f.op(SpvOpIEqual, bool_, {status, b_.constant_uint(kStatusIgnore)});
                f.if_then(f.op(SpvOpLogicalNot, bool_, {ignored}), [&]() { accept(status); });
            },
            [&]() { accept(c_[0]); });
        return ok;
    }

    // The function TraceRay calls at one level of recursion, for one payload type.
    uint32_t make_trace(uint32_t level, uint32_t payload_type,
                        const std::vector<Instance*>& instances) {
        Fn f(b_, void_, trace_parameter_types(payload_type));
        b_.name(f.id, "trace_level" + std::to_string(level));
        TraceContext c;
        c.flags = f.params[1];
        c.sbt_offset = f.params[3];
        c.sbt_stride = f.params[4];
        c.origin = f.params[6];
        c.tmin = f.params[7];
        c.dir = f.params[8];
        c.tmax = f.params[9];
        const uint32_t payload = f.params[10];
        f.label(f.new_label());
        const uint32_t query = f.local(ray_query_);
        c.query = query;
        f.op_no_result(SpvOpRayQueryInitializeKHR, {query, f.params[0], f.params[1], f.params[2],
                                                    c.origin, c.tmin, c.dir, c.tmax});
        const bool procedural = !instances_of_kind(RtKind::Intersection).empty();
        bool ok = true;

        // Every candidate hit the query finds. A triangle of non-opaque geometry goes to the
        // any-hit shader of its hit group, if it has one, and is kept unless that says otherwise;
        // a box goes to the intersection shader, whose reported hit goes the same way.
        const uint32_t header = f.new_label();
        const uint32_t check = f.new_label();
        const uint32_t body = f.new_label();
        const uint32_t cont = f.new_label();
        const uint32_t merge = f.new_label();
        f.branch(header);
        f.label(header);
        f.op_no_result(SpvOpLoopMerge, {merge, cont, SpvLoopControlMaskNone});
        f.branch(check);
        f.label(check);
        const uint32_t more = f.op(SpvOpRayQueryProceedKHR, bool_, {query});
        f.op_no_result(SpvOpBranchConditional, {more, body, merge});
        f.label(body);
        {
            const uint32_t type =
                query_get(f, SpvOpRayQueryGetIntersectionTypeKHR, u32_, c, Where::Candidate);
            const uint32_t is_triangle = f.op(SpvOpIEqual, bool_, {type, c_[0]});
            const auto triangle = [&]() {
                const uint32_t address = hit_record(f, c, Where::Candidate);
                ok = ok && candidate(f, c, payload, payload_type, address, [&](uint32_t status) {
                         f.op_no_result(SpvOpRayQueryConfirmIntersectionKHR, {query});
                         f.if_then(f.op(SpvOpIEqual, bool_,
                                        {status, b_.constant_uint(kStatusAcceptAndEnd)}),
                                   [&]() { f.op_no_result(SpvOpRayQueryTerminateKHR, {query}); });
                     });
            };
            const auto box = [&]() {
                const uint32_t address = hit_record(f, c, Where::Candidate);
                const uint32_t shader = load_u32(f, add_imm(f, address, 16));
                f.if_then(f.op(SpvOpINotEqual, bool_, {shader, c_[0]}), [&]() {
                    // What ReportHit judges a hit by: not before the ray starts, not behind the
                    // nearest hit so far.
                    store(f, ray_min_, c.tmin);
                    const uint32_t committed_type = query_get(
                        f, SpvOpRayQueryGetIntersectionTypeKHR, u32_, c, Where::Committed);
                    const uint32_t have = f.op(SpvOpINotEqual, bool_, {committed_type, c_[0]});
                    store(f, current_t_,
                          f.op(SpvOpSelect, f32_,
                               {have,
                                query_get(f, SpvOpRayQueryGetIntersectionTKHR, f32_, c,
                                          Where::Committed),
                                c.tmax}));
                    store(f, reported_, c_[0]);
                    std::vector<uint32_t> cases;
                    for (Instance* in : instances_of_kind(RtKind::Intersection)) {
                        cases.push_back(in->stage + 1);
                    }
                    f.switch_on(shader, cases, [&](uint32_t value) {
                        ok = ok && call_shader(f, *instances_.at({value - 1, 0}), address, 0, 0,
                                               Where::Candidate, c);
                    });
                    f.if_then(
                        f.op(SpvOpINotEqual, bool_, {load(f, reported_, u32_), c_[0]}), [&]() {
                            TraceContext reported = c;
                            reported.reported = true;
                            reported.reported_t = load(f, reported_t_, f32_);
                            reported.reported_kind = load(f, reported_kind_, u32_);
                            ok = ok &&
                                 candidate(
                                     f, reported, payload, payload_type, address,
                                     [&](uint32_t status) {
                                         for (const auto& entry : reported_attributes_) {
                                             store(f, committed_attributes_[entry.first],
                                                   load(f, entry.second, entry.first));
                                         }
                                         store(f, committed_kind_, reported.reported_kind);
                                         f.op_no_result(SpvOpRayQueryGenerateIntersectionKHR,
                                                        {query, reported.reported_t});
                                         f.if_then(
                                             f.op(SpvOpIEqual, bool_,
                                                  {status, b_.constant_uint(kStatusAcceptAndEnd)}),
                                             [&]() {
                                                 f.op_no_result(SpvOpRayQueryTerminateKHR, {query});
                                             });
                                     });
                        });
                });
            };
            if (procedural) {
                f.if_else(is_triangle, triangle, box);
            } else {
                f.if_then(is_triangle, triangle);
            }
        }
        if (!ok) {
            return 0;
        }
        f.branch(cont);
        f.label(cont);
        f.branch(header);
        f.label(merge);

        // What the query ended with: a hit, which runs the closest-hit shader, or none, a miss.
        const uint32_t committed =
            query_get(f, SpvOpRayQueryGetIntersectionTypeKHR, u32_, c, Where::Committed);
        const uint32_t hit = f.op(SpvOpINotEqual, bool_, {committed, c_[0]});
        c.generated = f.op(SpvOpIEqual, bool_, {committed, b_.constant_uint(2)});
        f.if_else(
            hit,
            [&]() {
                const uint32_t skipped = f.op(
                    SpvOpINotEqual, bool_,
                    {f.op(SpvOpBitwiseAnd, u32_, {c.flags, b_.constant_uint(kSkipClosestHitFlag)}),
                     c_[0]});
                f.if_then(f.op(SpvOpLogicalNot, bool_, {skipped}), [&]() {
                    const uint32_t address = hit_record(f, c, Where::Committed);
                    const uint32_t closest = load_u32(f, add_imm(f, address, 8));
                    std::vector<uint32_t> cases;
                    for (Instance* in : instances) {
                        if (in->kind == RtKind::ClosestHit) {
                            cases.push_back(in->stage + 1);
                        }
                    }
                    f.switch_on(closest, cases, [&](uint32_t value) {
                        for (Instance* in : instances) {
                            if (in->stage + 1 == value) {
                                ok = ok && call_shader(f, *in, address, payload, payload_type,
                                                       Where::Committed, c);
                            }
                        }
                    });
                });
            },
            [&]() {
                const uint32_t address = record(f, arg_u64(f, 1), f.params[5], arg_u32(f, 4));
                const uint32_t index = load_u32(f, add_imm(f, address, 8));
                std::vector<uint32_t> cases;
                for (Instance* in : instances) {
                    if (in->kind == RtKind::Miss) {
                        cases.push_back(in->stage + 1);
                    }
                }
                f.switch_on(index, cases, [&](uint32_t value) {
                    for (Instance* in : instances) {
                        if (in->stage + 1 == value) {
                            ok = ok && call_shader(f, *in, address, payload, payload_type,
                                                   Where::Miss, c);
                        }
                    }
                });
            });
        if (!ok) {
            return 0;
        }
        f.op_no_result(SpvOpReturn, {});
        f.finish();
        return f.id;
    }

    // The function CallShader calls at one level, for one kind of callable data.
    uint32_t make_callable(uint32_t level, uint32_t data_type,
                           const std::vector<Instance*>& instances) {
        Fn f(b_, void_, callable_parameter_types(data_type));
        b_.name(f.id, "callable_level" + std::to_string(level));
        f.label(f.new_label());
        const uint32_t address = record(f, arg_u64(f, 3), f.params[0], arg_u32(f, 6));
        const uint32_t index = load_u32(f, add_imm(f, address, 8));
        std::vector<uint32_t> cases;
        for (Instance* in : instances) {
            if (in->kind == RtKind::Callable) {
                cases.push_back(in->stage + 1);
            }
        }
        bool ok = true;
        TraceContext none;
        f.switch_on(index, cases, [&](uint32_t value) {
            for (Instance* in : instances) {
                if (in->stage + 1 == value) {
                    ok = ok && call_shader(f, *in, address, f.params[1], data_type, Where::RayGen,
                                           none, true);
                }
            }
        });
        if (!ok) {
            return 0;
        }
        f.op_no_result(SpvOpReturn, {});
        f.finish();
        return f.id;
    }

    // Turns an address of the program's, as two words, into the address the GPU reads that memory
    // at, by looking for the buffer it points into in the table the launch gives. An address in no
    // buffer becomes 0.
    // The index in its heap of the slot a handle in a shader record names, from the low 32 bits of
    // the handle: the shift of the converter's output is replaced by a call to this, with the
    // amount it was given (29 for a resource, 30 for a sampler).
    uint32_t make_heap_index() {
        Fn f(b_, u32_, {u32_, u32_});
        b_.name(f.id, "heap_index");
        f.label(f.new_label());
        const uint32_t is_sampler = f.op(SpvOpIEqual, bool_, {f.params[1], b_.constant_uint(30)});
        const uint32_t base = f.op(SpvOpSelect, u32_, {is_sampler, arg_u32(f, 15), arg_u32(f, 14)});
        const uint32_t difference = f.op(SpvOpISub, u32_, {f.params[0], base});
        f.op_no_result(SpvOpReturnValue, {f.op(SpvOpUDiv, u32_, {difference, arg_u32(f, 16)})});
        f.finish();
        return f.id;
    }

    uint32_t make_translate() {
        const uint32_t v2u = b_.type_vector(u32_, 2);
        const uint32_t psb_u64 = b_.type_pointer(SpvStorageClassPhysicalStorageBuffer, u64_);
        Fn f(b_, v2u, {v2u});
        b_.name(f.id, "translate_address");
        f.label(f.new_label());
        const uint32_t low = f.local(u32_);
        const uint32_t high = f.local(u32_);
        const uint32_t result = f.local(v2u);
        const uint32_t address = f.op(SpvOpBitcast, u64_, {f.params[0]});
        const uint32_t table = arg_u64(f, 13);
        store(f, low, c_[0]);
        store(f, high, arg_u32(f, 7));
        store(f, result, b_.constant_null(v2u));
        const auto entry = [&](uint32_t index) {
            return add64(f, table, f.op(SpvOpIMul, u64_, {wide(f, index), b_.constant_uint64(24)}));
        };
        const auto load64 = [&](uint32_t at) {
            return f.op(SpvOpLoad, u64_,
                        {f.op(SpvOpConvertUToPtr, psb_u64, {at}), SpvMemoryAccessAlignedMask, 8});
        };
        // The last entry that starts at or before the address.
        const uint32_t header = f.new_label();
        const uint32_t check = f.new_label();
        const uint32_t body = f.new_label();
        const uint32_t cont = f.new_label();
        const uint32_t merge = f.new_label();
        f.branch(header);
        f.label(header);
        f.op_no_result(SpvOpLoopMerge, {merge, cont, SpvLoopControlMaskNone});
        f.branch(check);
        f.label(check);
        const uint32_t l = load(f, low, u32_);
        const uint32_t h = load(f, high, u32_);
        f.op_no_result(SpvOpBranchConditional, {f.op(SpvOpULessThan, bool_, {l, h}), body, merge});
        f.label(body);
        const uint32_t middle =
            f.op(SpvOpShiftRightLogical, u32_, {f.op(SpvOpIAdd, u32_, {l, h}), c_[1]});
        const uint32_t start = load64(entry(middle));
        f.if_else(
            f.op(SpvOpULessThanEqual, bool_, {start, address}),
            [&]() { store(f, low, f.op(SpvOpIAdd, u32_, {middle, c_[1]})); },
            [&]() { store(f, high, middle); });
        f.branch(cont);
        f.label(cont);
        f.branch(header);
        f.label(merge);
        const uint32_t found = load(f, low, u32_);
        f.if_then(f.op(SpvOpINotEqual, bool_, {found, c_[0]}), [&]() {
            const uint32_t at = entry(f.op(SpvOpISub, u32_, {found, c_[1]}));
            const uint32_t base = load64(at);
            const uint32_t size = load64(add_imm(f, at, 8));
            const uint32_t real = load64(add_imm(f, at, 16));
            const uint32_t offset = f.op(SpvOpISub, u64_, {address, base});
            f.if_then(f.op(SpvOpULessThan, bool_, {offset, size}), [&]() {
                store(f, result, f.op(SpvOpBitcast, v2u, {add64(f, real, offset)}));
            });
        });
        f.op_no_result(SpvOpReturnValue, {load(f, result, v2u)});
        f.finish();
        return f.id;
    }

public:
    // Whether a shader reads an address from a record, so that the launch has to give it the table.
    bool uses_addresses() const {
        return uses_addresses_;
    }

private:
    // What an intersection shader calls when it reports a hit: the hit counts if it is between the
    // start of the ray and the nearest hit so far, and then waits, with its attributes, for the
    // traversal to run the hit group's any-hit shader on it.
    bool make_report_hit_functions() {
        for (const auto& entry : instances_) {
            const Instance& in = *entry.second;
            if (in.shader.report_site == 0) {
                continue;
            }
            Fn f(b_, bool_, {f32_, u32_});
            b_.name(f.id, "report_hit");
            f.label(f.new_label());
            const uint32_t t = f.params[0];
            const uint32_t kind = f.params[1];
            const uint32_t after_start =
                f.op(SpvOpFOrdGreaterThanEqual, bool_, {t, load(f, ray_min_, f32_)});
            const uint32_t before_nearest =
                f.op(SpvOpFOrdLessThanEqual, bool_, {t, load(f, current_t_, f32_)});
            const uint32_t accepted = f.op(SpvOpLogicalAnd, bool_, {after_start, before_nearest});
            f.if_then(accepted, [&]() {
                store(f, current_t_, t);
                store(f, reported_t_, t);
                store(f, reported_kind_, kind);
                store(f, reported_, c_[1]);
                if (in.shader.attribute != 0) {
                    store(f, reported_attributes_.at(in.shader.attribute_type),
                          load(f, in.shader.attribute, in.shader.attribute_type));
                }
            });
            f.op_no_result(SpvOpReturnValue, {accepted});
            f.finish();
            pending_control_.push_back({in.shader.report_site, f.id});
        }
        return true;
    }

    bool make_main(const std::vector<Instance*>& raygens) {
        Fn f(b_, void_, {});
        b_.name(f.id, "main");
        const uint32_t gid_var =
            b_.variable(b_.type_pointer(SpvStorageClassInput, v3u_), SpvStorageClassInput);
        b_.decorate(gid_var, SpvDecorationBuiltIn, {SpvBuiltInGlobalInvocationId});
        f.label(f.new_label());
        const uint32_t gid = load(f, gid_var, v3u_);
        const uint32_t width = arg_u32(f, 8);
        const uint32_t height = arg_u32(f, 9);
        const uint32_t depth = arg_u32(f, 10);
        const uint32_t x = f.op(SpvOpCompositeExtract, u32_, {gid, 0});
        const uint32_t y = f.op(SpvOpCompositeExtract, u32_, {gid, 1});
        const uint32_t z = f.op(SpvOpCompositeExtract, u32_, {gid, 2});
        const uint32_t inside = f.op(SpvOpLogicalAnd, bool_,
                                     {f.op(SpvOpLogicalAnd, bool_,
                                           {f.op(SpvOpULessThan, bool_, {x, width}),
                                            f.op(SpvOpULessThan, bool_, {y, height})}),
                                      f.op(SpvOpULessThan, bool_, {z, depth})});
        bool ok = true;
        f.if_then(inside, [&]() {
            store(f, launch_id_, gid);
            store(f, launch_size_, f.op(SpvOpCompositeConstruct, v3u_, {width, height, depth}));
            const uint32_t address = arg_u64(f, 0);
            const uint32_t index = load_u32(f, add_imm(f, address, 8));
            std::vector<uint32_t> cases;
            cases.reserve(raygens.size());
            for (const Instance* in : raygens) {
                cases.push_back(in->stage + 1);
            }
            f.switch_on(index, cases, [&](uint32_t value) {
                for (Instance* in : raygens) {
                    if (in->stage + 1 == value) {
                        TraceContext none;
                        ok = ok && set_builtins(f, *in, Where::RayGen, none);
                        if (in->shader.record_holder != 0) {
                            store(f, in->shader.record_holder,
                                  f.op(SpvOpConvertUToPtr, in->shader.record_pointer_type,
                                       {add_imm(f, address, kRtIdentifierBytes)}));
                        }
                        f.op(SpvOpFunctionCall, void_, {in->shader.function});
                    }
                }
            });
        });
        if (!ok) {
            return false;
        }
        f.op_no_result(SpvOpReturn, {});
        f.finish();
        b_.set_entry(SpvExecutionModelGLCompute, f.id, "main", {gid_var});
        b_.add_mode(f.id, SpvExecutionModeLocalSize, {8, 4, 1});
        return true;
    }

    const RtProgram& program_;
    internal::ResourceUse& use_;
    std::string* error_ = nullptr;
    spirv::Builder b_;
    std::vector<Prepared> prepared_;
    std::map<std::pair<uint32_t, uint32_t>, std::unique_ptr<Instance>> instances_;
    std::vector<std::pair<uint32_t, uint32_t>> pending_control_;
    std::unordered_map<uint32_t, size_t> by_id_;
    size_t indexed_ = 0;

    uint32_t u32_ = 0, f32_ = 0, u64_ = 0, bool_ = 0, void_ = 0, v3u_ = 0, v3f_ = 0, v2f_ = 0,
             m43_ = 0, ray_query_ = 0, psb_u32_ = 0, accel_type_ = 0;
    uint32_t c_[2] = {0, 0};
    uint32_t args_type_ = 0, args_ = 0, launch_id_ = 0, launch_size_ = 0, status_ = 0;
    uint32_t ray_min_ = 0, current_t_ = 0, reported_t_ = 0, reported_kind_ = 0, committed_kind_ = 0,
             reported_ = 0;
    uint32_t translate_function_ = 0;
    uint32_t heap_index_function_ = 0;
    bool uses_addresses_ = false;
    std::map<uint32_t, uint32_t> reported_attributes_;  // by type
    std::map<uint32_t, uint32_t> committed_attributes_; // by type
};

} // namespace

bool rt_library_entries(const void* dxil, size_t size, std::vector<RtEntry>* out,
                        std::string* error) {
    dxil_spv_parsed_blob blob = nullptr;
    if (dxil_spv_parse_dxil_blob(dxil, size, &blob) != DXIL_SPV_SUCCESS) {
        *error = "the shader library is not a valid DXIL container";
        return false;
    }
    unsigned count = 0;
    bool ok = dxil_spv_parsed_blob_get_num_entry_points(blob, &count) == DXIL_SPV_SUCCESS;
    for (unsigned i = 0; ok && i < count; ++i) {
        const char* name = nullptr;
        const char* display = nullptr;
        if (dxil_spv_parsed_blob_get_entry_point_name(blob, i, &name) != DXIL_SPV_SUCCESS ||
            dxil_spv_parsed_blob_get_entry_point_demangled_name(blob, i, &display) !=
                DXIL_SPV_SUCCESS) {
            ok = false;
            break;
        }
        bool known = false;
        const RtKind kind =
            kind_of(dxil_spv_parsed_blob_get_shader_stage_for_entry(blob, name), &known);
        if (known) {
            out->push_back({name, display, kind});
        }
    }
    dxil_spv_parsed_blob_free(blob);
    if (!ok) {
        *error = "the entry points of the shader library could not be read";
    }
    return ok;
}

bool rt_library_subobjects(const void* dxil, size_t size, std::vector<RtLibrarySubobject>* out,
                           std::string* error) {
    dxil_spv_parsed_blob blob = nullptr;
    if (dxil_spv_parse_dxil_blob(dxil, size, &blob) != DXIL_SPV_SUCCESS) {
        *error = "the shader library is not a valid DXIL container";
        return false;
    }
    const unsigned count = dxil_spv_parsed_blob_get_num_rdat_subobjects(blob);
    for (unsigned i = 0; i < count; ++i) {
        dxil_spv_rdat_subobject found{};
        dxil_spv_parsed_blob_get_rdat_subobject(blob, i, &found);
        RtLibrarySubobject made;
        made.name = found.subobject_name != nullptr ? found.subobject_name : "";
        switch (found.kind) {
        case DXIL_SPV_RDAT_SUBOBJECT_KIND_HIT_GROUP:
            made.kind = RtLibrarySubobject::Kind::HitGroup;
            if (found.num_exports == 3) {
                made.any = found.exports[0];
                made.closest = found.exports[1];
                made.intersection = found.exports[2];
            }
            break;
        case DXIL_SPV_RDAT_SUBOBJECT_KIND_RAYTRACING_PIPELINE_CONFIG:
        case DXIL_SPV_RDAT_SUBOBJECT_KIND_RAYTRACING_PIPELINE_CONFIG1:
            made.kind = RtLibrarySubobject::Kind::PipelineConfig;
            made.max_depth = found.args[0];
            break;
        case DXIL_SPV_RDAT_SUBOBJECT_KIND_GLOBAL_ROOT_SIGNATURE:
        case DXIL_SPV_RDAT_SUBOBJECT_KIND_LOCAL_ROOT_SIGNATURE:
            made.kind = RtLibrarySubobject::Kind::RootSignature;
            made.local = found.kind == DXIL_SPV_RDAT_SUBOBJECT_KIND_LOCAL_ROOT_SIGNATURE;
            if (found.payload != nullptr && found.payload_size != 0) {
                const auto* bytes = static_cast<const uint8_t*>(found.payload);
                made.blob.assign(bytes, bytes + found.payload_size);
            }
            break;
        case DXIL_SPV_RDAT_SUBOBJECT_KIND_SUBOBJECT_TO_EXPORTS_ASSOCIATION:
            made.kind = RtLibrarySubobject::Kind::Association;
            if (found.num_exports != 0 && found.exports != nullptr) {
                made.associated = found.exports[0] != nullptr ? found.exports[0] : "";
                for (unsigned k = 1; k < found.num_exports; ++k) {
                    made.exports_of.push_back(found.exports[k] != nullptr ? found.exports[k] : "");
                }
            }
            break;
        default:
            break;
        }
        out->push_back(std::move(made));
    }
    dxil_spv_parsed_blob_free(blob);
    return true;
}

RtIdentifier rt_shader_identifier(RtKind kind, uint32_t stage) {
    RtIdentifier id;
    id.words[0] = kRtIdentifierMagic;
    id.words[1] = static_cast<uint32_t>(kind);
    id.words[2] = stage + 1;
    return id;
}

RtIdentifier rt_group_identifier(const RtGroup& group) {
    RtIdentifier id;
    id.words[0] = kRtIdentifierMagic;
    id.words[1] = 0xffu; // a hit group
    id.words[2] = static_cast<uint32_t>(group.closest + 1);
    id.words[3] = static_cast<uint32_t>(group.any + 1);
    id.words[4] = static_cast<uint32_t>(group.intersection + 1);
    return id;
}

bool rt_to_msl(const RtProgram& program, Translation* out, std::string* error) {
    bool ok = false;
    // The converter recurses deeply on a large shader, so this runs on a large stack, as every
    // other conversion does.
    if (!internal::run_guarded(
            [&] {
                internal::ResourceUse use;
                use.moves = &program.moves;
                spirv::Module module;
                Kernel kernel(program, use);
                if (!kernel.build(&module, error)) {
                    return;
                }
                const std::vector<uint32_t> words = spirv::serialize(module);
                if (!internal::finish_msl(words.data(), words.size(), use, Stage::Compute,
                                          program.static_samplers, out, error, 0, 0xffffffffu, 0)) {
                    return;
                }
                out->ray_addresses = kernel.uses_addresses();
                ok = true;
            },
            error)) {
        return false;
    }
    return ok;
}

} // namespace me::shader
