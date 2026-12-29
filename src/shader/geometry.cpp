#include "shader/geometry.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <spirv.h>

namespace me::shader {

namespace {

struct Inst {
    uint32_t op;
    std::vector<uint32_t> w; // the operands, the first word with the opcode and length left out
};

// A SPIR-V module held as a list of instructions, with room to add new ones.
class Module {
public:
    // The fewest operands an instruction can have for the code here to index into it.
    static size_t min_operands(uint32_t op) {
        switch (op) {
        case SpvOpFunction:
            return 4;
        case SpvOpEntryPoint:
        case SpvOpVariable:
        case SpvOpTypeInt:
        case SpvOpTypeVector:
        case SpvOpTypePointer:
        case SpvOpTypeArray:
        case SpvOpMemberDecorate:
        case SpvOpSpecConstantOp:
            return 3;
        case SpvOpDecorate:
        case SpvOpExecutionMode:
        case SpvOpTypeFloat:
            return 2;
        case SpvOpCapability:
        case SpvOpEmitStreamVertex:
        case SpvOpEndStreamPrimitive:
            return 1;
        default:
            break;
        }
        if ((op >= SpvOpTypeVoid && op < SpvOpTypeForwardPointer) || op == SpvOpLabel) {
            return 1;
        }
        if ((op >= SpvOpConstantTrue && op <= SpvOpSpecConstantOp) || op == SpvOpUndef) {
            return 2;
        }
        return 0;
    }

    bool parse(const uint32_t* words, size_t count) {
        if (count < 5 || words[0] != SpvMagicNumber) {
            return false;
        }
        std::copy(words, words + 5, header_);
        size_t at = 5;
        while (at < count) {
            const uint32_t length = words[at] >> 16;
            if (length == 0 || at + length > count) {
                return false;
            }
            // Every operand the rewrites below read by position has to be there.
            if (length - 1 < min_operands(words[at] & 0xffffu)) {
                return false;
            }
            insts.push_back({words[at] & 0xffffu, {words + at + 1, words + at + length}});
            at += length;
        }
        return true;
    }

    std::vector<uint32_t> serialize() const {
        std::vector<uint32_t> out(header_, header_ + 5);
        out[3] = bound();
        const auto put = [&out](const Inst& inst) {
            out.push_back((static_cast<uint32_t>(inst.w.size() + 1) << 16) | inst.op);
            out.insert(out.end(), inst.w.begin(), inst.w.end());
        };
        // New declarations go before the first function, and new decorations before the first
        // type, where SPIR-V wants them.
        bool decorated = annotations.empty();
        bool declared = globals.empty();
        for (const Inst& inst : insts) {
            if (!decorated && is_type_or_value(inst.op)) {
                std::for_each(annotations.begin(), annotations.end(), put);
                decorated = true;
            }
            if (!declared && inst.op == SpvOpFunction) {
                std::for_each(globals.begin(), globals.end(), put);
                declared = true;
            }
            put(inst);
        }
        return out;
    }

    uint32_t bound() const {
        return header_[3] > next_ ? header_[3] : next_;
    }
    uint32_t new_id() {
        if (next_ < header_[3]) {
            next_ = header_[3];
        }
        return next_++;
    }

    static bool is_type_or_value(uint32_t op) {
        return (op >= SpvOpTypeVoid && op <= SpvOpTypeForwardPointer) ||
               (op >= SpvOpConstantTrue && op <= SpvOpSpecConstantOp) || op == SpvOpVariable ||
               op == SpvOpUndef;
    }

    // The definition of a type, constant or variable id, new ones included.
    const Inst* definition(uint32_t id) const {
        for (const std::vector<Inst>* list : {&insts, &globals}) {
            for (const Inst& inst : *list) {
                if (defines(inst) && inst.w[result_index(inst.op)] == id) {
                    return &inst;
                }
            }
        }
        return nullptr;
    }

    static bool defines(const Inst& inst) {
        const uint32_t op = inst.op;
        return (op >= SpvOpTypeVoid && op < SpvOpTypeForwardPointer) ||
               (op >= SpvOpConstantTrue && op <= SpvOpSpecConstantOp) || op == SpvOpVariable ||
               op == SpvOpUndef;
    }
    // Where a defining instruction has its result id: types have no result type.
    static size_t result_index(uint32_t op) {
        return (op >= SpvOpTypeVoid && op < SpvOpTypeForwardPointer) ? 0 : 1;
    }

    uint32_t type_int(uint32_t sign) {
        for (const std::vector<Inst>* list : {&insts, &globals}) {
            for (const Inst& inst : *list) {
                if (inst.op == SpvOpTypeInt && inst.w[1] == 32 && inst.w[2] == sign) {
                    return inst.w[0];
                }
            }
        }
        const uint32_t id = new_id();
        globals.push_back({SpvOpTypeInt, {id, 32, sign}});
        return id;
    }

    uint32_t type_bool() {
        for (const std::vector<Inst>* list : {&insts, &globals}) {
            for (const Inst& inst : *list) {
                if (inst.op == SpvOpTypeBool) {
                    return inst.w[0];
                }
            }
        }
        const uint32_t id = new_id();
        globals.push_back({SpvOpTypeBool, {id}});
        return id;
    }

    uint32_t type_pointer(uint32_t storage, uint32_t pointee) {
        for (const std::vector<Inst>* list : {&insts, &globals}) {
            for (const Inst& inst : *list) {
                if (inst.op == SpvOpTypePointer && inst.w[1] == storage && inst.w[2] == pointee) {
                    return inst.w[0];
                }
            }
        }
        const uint32_t id = new_id();
        globals.push_back({SpvOpTypePointer, {id, storage, pointee}});
        return id;
    }

    uint32_t type_vector(uint32_t component, uint32_t count) {
        for (const std::vector<Inst>* list : {&insts, &globals}) {
            for (const Inst& inst : *list) {
                if (inst.op == SpvOpTypeVector && inst.w[1] == component && inst.w[2] == count) {
                    return inst.w[0];
                }
            }
        }
        const uint32_t id = new_id();
        globals.push_back({SpvOpTypeVector, {id, component, count}});
        return id;
    }

    uint32_t constant_uint(uint32_t value) {
        const uint32_t type = type_int(0);
        for (const std::vector<Inst>* list : {&insts, &globals}) {
            for (const Inst& inst : *list) {
                if (inst.op == SpvOpConstant && inst.w[0] == type && inst.w.size() == 3 &&
                    inst.w[2] == value) {
                    return inst.w[1];
                }
            }
        }
        const uint32_t id = new_id();
        globals.push_back({SpvOpConstant, {type, id, value}});
        return id;
    }

    uint32_t add_variable(uint32_t pointer_type, uint32_t storage, uint32_t initializer = 0) {
        const uint32_t id = new_id();
        Inst inst{SpvOpVariable, {pointer_type, id, storage}};
        if (initializer != 0) {
            inst.w.push_back(initializer);
        }
        globals.push_back(std::move(inst));
        return id;
    }

    void decorate(uint32_t target, uint32_t decoration, std::vector<uint32_t> args = {}) {
        Inst inst{SpvOpDecorate, {target, decoration}};
        inst.w.insert(inst.w.end(), args.begin(), args.end());
        annotations.push_back(std::move(inst));
    }

    std::vector<Inst> insts;
    std::vector<Inst> globals;     // new types, constants and variables
    std::vector<Inst> annotations; // new decorations

private:
    uint32_t header_[5] = {0, 0, 0, 0, 0};
    uint32_t next_ = 0;
};

// What a shader variable holds, when it is plain enough for the scratch buffer: one to four
// 32-bit scalars.
struct Shape {
    uint32_t component_type = 0; // the id of the scalar type
    uint32_t components = 0;
    uint32_t kind = 0; // 0 float, 1 unsigned, 2 signed
    uint32_t type = 0; // the id of the whole type
};

bool shape_of(const Module& m, uint32_t type, Shape* out) {
    const Inst* t = m.definition(type);
    if (t == nullptr) {
        return false;
    }
    out->type = type;
    uint32_t scalar = type;
    out->components = 1;
    if (t->op == SpvOpTypeVector) {
        scalar = t->w[1];
        out->components = t->w[2];
        t = m.definition(scalar);
        if (t == nullptr) {
            return false;
        }
    }
    out->component_type = scalar;
    if (out->components < 1 || out->components > 4) {
        return false;
    }
    if (t->op == SpvOpTypeFloat && t->w[1] == 32) {
        out->kind = 0;
        return true;
    }
    if (t->op == SpvOpTypeInt && t->w[1] == 32) {
        out->kind = t->w[2] == 0 ? 1 : 2;
        return true;
    }
    return false;
}

// Decorations of one id.
struct Decorations {
    std::map<uint32_t, std::vector<uint32_t>> by_decoration;
    bool has(uint32_t d) const {
        return by_decoration.count(d) != 0;
    }
    uint32_t arg(uint32_t d) const {
        const auto found = by_decoration.find(d);
        return found == by_decoration.end() || found->second.empty() ? 0 : found->second[0];
    }
};

std::map<uint32_t, Decorations> decorations_of(const Module& m) {
    std::map<uint32_t, Decorations> all;
    for (const Inst& inst : m.insts) {
        if (inst.op == SpvOpDecorate && inst.w.size() >= 2) {
            all[inst.w[0]].by_decoration[inst.w[1]].assign(inst.w.begin() + 2, inst.w.end());
        }
    }
    return all;
}

// One variable of a shader's inputs or outputs.
struct Interface {
    uint32_t id = 0;
    uint32_t type = 0;     // the pointer type
    uint32_t pointee = 0;  // what it points to
    uint32_t location = 0; // when it has one
    bool is_builtin = false;
    uint32_t builtin = 0;
    size_t index = 0; // in Module::insts
};

std::vector<Interface> variables_of(const Module& m, uint32_t storage,
                                    const std::map<uint32_t, Decorations>& decorations) {
    std::vector<Interface> list;
    for (size_t i = 0; i < m.insts.size(); ++i) {
        const Inst& inst = m.insts[i];
        if (inst.op != SpvOpVariable || inst.w[2] != storage) {
            continue;
        }
        Interface v;
        v.id = inst.w[1];
        v.type = inst.w[0];
        const Inst* pointer = m.definition(v.type);
        if (pointer == nullptr || pointer->op != SpvOpTypePointer) {
            continue;
        }
        v.pointee = pointer->w[2];
        v.index = i;
        const auto found = decorations.find(v.id);
        if (found != decorations.end()) {
            v.is_builtin = found->second.has(SpvDecorationBuiltIn);
            v.builtin = found->second.arg(SpvDecorationBuiltIn);
            v.location = found->second.arg(SpvDecorationLocation);
        }
        list.push_back(v);
    }
    return list;
}

// Index of the entry point's function and its first and last instruction.
struct EntryFunction {
    size_t entry = 0; // the OpEntryPoint
    size_t first = 0; // the OpFunction
    size_t body = 0;  // after the OpLabel and the variables that follow it
    size_t last = 0;  // the OpFunctionEnd
};

bool find_entry(const Module& m, uint32_t model, EntryFunction* out, std::string* error) {
    bool found = false;
    for (size_t i = 0; i < m.insts.size(); ++i) {
        if (m.insts[i].op == SpvOpEntryPoint) {
            if (found) {
                *error = "the shader has more than one entry point";
                return false;
            }
            if (m.insts[i].w[0] != model) {
                *error = "the shader is not the stage it was given for";
                return false;
            }
            out->entry = i;
            found = true;
        }
    }
    if (!found) {
        *error = "the shader has no entry point";
        return false;
    }
    const uint32_t function = m.insts[out->entry].w[1];
    for (size_t i = 0; i < m.insts.size(); ++i) {
        if (m.insts[i].op == SpvOpFunction && m.insts[i].w[1] == function) {
            out->first = i;
            size_t at = i + 1;
            while (at < m.insts.size() && m.insts[at].op != SpvOpLabel) {
                ++at;
            }
            ++at;
            while (at < m.insts.size() && m.insts[at].op == SpvOpVariable) {
                ++at;
            }
            out->body = at;
            while (at < m.insts.size() && m.insts[at].op != SpvOpFunctionEnd) {
                ++at;
            }
            out->last = at;
            return out->body < m.insts.size() && at < m.insts.size();
        }
    }
    *error = "the entry point has no body";
    return false;
}

// Emits instructions and numbers their results.
class Code {
public:
    explicit Code(Module* module) : m_(module) {}

    uint32_t def(uint32_t op, uint32_t type, std::initializer_list<uint32_t> operands) {
        const uint32_t id = m_->new_id();
        Inst inst{op, {type, id}};
        inst.w.insert(inst.w.end(), operands.begin(), operands.end());
        list.push_back(std::move(inst));
        return id;
    }
    void emit(uint32_t op, std::initializer_list<uint32_t> operands) {
        list.push_back({op, std::vector<uint32_t>(operands)});
    }

    std::vector<Inst> list;

private:
    Module* m_;
};

// The scratch buffer as a shader sees it: one runtime array of 32-bit words.
struct Scratch {
    uint32_t variable = 0;
    uint32_t word_pointer = 0; // pointer to one word
    uint32_t uint_type = 0;
    uint32_t zero = 0; // constant 0
};

Scratch declare_scratch(Module* m, uint32_t decoration_binding_set, bool writable) {
    Scratch s;
    s.uint_type = m->type_int(0);
    const uint32_t array = m->new_id();
    m->globals.push_back({SpvOpTypeRuntimeArray, {array, s.uint_type}});
    m->decorate(array, SpvDecorationArrayStride, {4});
    const uint32_t block = m->new_id();
    m->globals.push_back({SpvOpTypeStruct, {block, array}});
    m->decorate(block, SpvDecorationBlock);
    m->annotations.push_back({SpvOpMemberDecorate, {block, 0, SpvDecorationOffset, 0}});
    const uint32_t pointer = m->type_pointer(SpvStorageClassStorageBuffer, block);
    s.variable = m->add_variable(pointer, SpvStorageClassStorageBuffer);
    m->decorate(s.variable, SpvDecorationDescriptorSet, {decoration_binding_set});
    m->decorate(s.variable, SpvDecorationBinding, {0});
    if (!writable) {
        m->decorate(s.variable, SpvDecorationNonWritable);
    }
    s.word_pointer = m->type_pointer(SpvStorageClassStorageBuffer, s.uint_type);
    s.zero = m->constant_uint(0);
    return s;
}

uint32_t load_word(Code* c, const Scratch& s, uint32_t index) {
    const uint32_t pointer = c->def(SpvOpAccessChain, s.word_pointer, {s.variable, s.zero, index});
    return c->def(SpvOpLoad, s.uint_type, {pointer});
}

void store_word(Code* c, const Scratch& s, uint32_t index, uint32_t value) {
    const uint32_t pointer = c->def(SpvOpAccessChain, s.word_pointer, {s.variable, s.zero, index});
    c->emit(SpvOpStore, {pointer, value});
}

// Turns every Output variable of the shader into a private one, and reports what they were.
struct Outputs {
    std::vector<Interface> position; // the variables that hold the position, at most one
    std::vector<Interface> layer;    // SV_RenderTargetArrayIndex, which a geometry shader may write
    std::vector<Interface> viewport; // SV_ViewportArrayIndex
    std::vector<std::pair<Interface, Shape>> varyings;
};

// Locations are registers of the shader's signature; a damaged shader names far more.
constexpr uint32_t kMaxLocations = 256;

bool privatize_outputs(Module* m, const std::map<uint32_t, Decorations>& decorations,
                       Outputs* outputs, std::string* error) {
    const std::vector<Interface> vars = variables_of(*m, SpvStorageClassOutput, decorations);
    std::set<uint32_t> converted;
    for (const Interface& v : vars) {
        if (v.is_builtin) {
            if (v.builtin == SpvBuiltInPosition) {
                Shape shape;
                if (!shape_of(*m, v.pointee, &shape) || shape.components != 4 || shape.kind != 0) {
                    *error = "the position output is not a four-component float";
                    return false;
                }
                outputs->position.push_back(v);
            } else if (v.builtin == SpvBuiltInLayer || v.builtin == SpvBuiltInViewportIndex) {
                Shape shape;
                if (!shape_of(*m, v.pointee, &shape) || shape.components != 1 || shape.kind == 0) {
                    *error = "the layer or viewport output is not an integer";
                    return false;
                }
                (v.builtin == SpvBuiltInLayer ? outputs->layer : outputs->viewport).push_back(v);
            }
            // Other built-in outputs (a point size, clip distances, a layer) are dropped.
        } else {
            Shape shape;
            if (!shape_of(*m, v.pointee, &shape)) {
                *error = "an output of the shader is not a scalar or vector of 32-bit values";
                return false;
            }
            if (v.location >= kMaxLocations) {
                *error = "an output of the shader is at a location beyond the registers";
                return false;
            }
            outputs->varyings.emplace_back(v, shape);
        }
        converted.insert(v.id);
    }
    {
        std::map<uint32_t, int> positions_of_stream;
        for (const Interface& v : outputs->position) {
            const auto found = decorations.find(v.id);
            const uint32_t stream =
                found == decorations.end() ? 0 : found->second.arg(SpvDecorationStream);
            if (++positions_of_stream[stream] > 1) {
                *error = "the shader has more than one position output";
                return false;
            }
        }
    }
    for (const Interface& v : vars) {
        m->insts[v.index].w[2] = SpvStorageClassPrivate;
    }
    for (Inst& inst : m->insts) {
        if (inst.op == SpvOpTypePointer && inst.w[1] == SpvStorageClassOutput) {
            inst.w[1] = SpvStorageClassPrivate;
        }
    }
    // The decorations of a variable that is no longer an interface mean nothing and confuse the
    // cross compiler.
    m->insts.erase(std::remove_if(m->insts.begin(), m->insts.end(),
                                  [&](const Inst& inst) {
                                      return inst.op == SpvOpDecorate &&
                                             converted.count(inst.w[0]) != 0;
                                  }),
                   m->insts.end());
    return true;
}

// Writes the words of a value into the scratch buffer at index + first_word.
void store_value(Module* m, Code* c, const Scratch& s, uint32_t base, uint32_t first_word,
                 uint32_t variable, const Shape& shape) {
    const uint32_t value = c->def(SpvOpLoad, shape.type, {variable});
    for (uint32_t i = 0; i < shape.components; ++i) {
        uint32_t scalar = value;
        if (shape.components > 1) {
            scalar = c->def(SpvOpCompositeExtract, shape.component_type, {value, i});
        }
        const uint32_t word =
            shape.kind == 1 ? scalar : c->def(SpvOpBitcast, s.uint_type, {scalar});
        const uint32_t index =
            c->def(SpvOpIAdd, s.uint_type, {base, m->constant_uint(first_word + i)});
        store_word(c, s, index, word);
    }
}

uint32_t max_location_plus_one(const std::vector<std::pair<Interface, Shape>>& varyings) {
    uint32_t n = 0;
    for (const auto& [v, shape] : varyings) {
        n = std::max(n, v.location + 1);
    }
    return n;
}

std::vector<Varying> describe(const std::vector<std::pair<Interface, Shape>>& varyings) {
    std::vector<Varying> list;
    list.reserve(varyings.size());
    for (const auto& [v, shape] : varyings) {
        list.push_back({v.location, shape.components, shape.kind});
    }
    std::sort(list.begin(), list.end(),
              [](const Varying& a, const Varying& b) { return a.location < b.location; });
    return list;
}

// An input the shader reads as a built-in: the variable that has it, or a new one.
uint32_t builtin_input(Module* m, const std::map<uint32_t, Decorations>& decorations,
                       uint32_t builtin, uint32_t type, size_t entry) {
    for (const Interface& v : variables_of(*m, SpvStorageClassInput, decorations)) {
        if (v.is_builtin && v.builtin == builtin) {
            return v.id;
        }
    }
    const uint32_t id =
        m->add_variable(m->type_pointer(SpvStorageClassInput, type), SpvStorageClassInput);
    m->decorate(id, SpvDecorationBuiltIn, {builtin});
    m->insts[entry].w.push_back(id);
    return id;
}

void add_capability(Module* m, uint32_t capability) {
    for (const Inst& inst : m->insts) {
        if (inst.op == SpvOpCapability && inst.w[0] == capability) {
            return;
        }
    }
    m->insts.insert(m->insts.begin(), Inst{SpvOpCapability, {capability}});
}

} // namespace

bool capture_vertex_outputs(const uint32_t* words, size_t count, std::vector<uint32_t>* out,
                            CaptureInfo* info, std::string* error) {
    Module m;
    if (!m.parse(words, count)) {
        *error = "the vertex shader's SPIR-V is malformed";
        return false;
    }
    EntryFunction entry;
    if (!find_entry(m, SpvExecutionModelVertex, &entry, error)) {
        return false;
    }
    const std::map<uint32_t, Decorations> decorations = decorations_of(m);
    Outputs outputs;
    if (!privatize_outputs(&m, decorations, &outputs, error)) {
        return false;
    }
    // The privatizing erased decorations, so the entry has moved only if one came before it.
    if (!find_entry(m, SpvExecutionModelVertex, &entry, error)) {
        return false;
    }

    const uint32_t record_words = 4 + 4 * max_location_plus_one(outputs.varyings);
    const Scratch scratch = declare_scratch(&m, kGeometrySet, true);
    m.insts[entry.entry].w.push_back(scratch.variable);

    // The built-ins that name the vertex within the draw, which dxil-spirv also reads for
    // SV_VertexID and SV_InstanceID.
    const uint32_t uint_type = scratch.uint_type;
    const uint32_t vertex_index =
        builtin_input(&m, decorations, SpvBuiltInVertexIndex, uint_type, entry.entry);
    const uint32_t base_vertex =
        builtin_input(&m, decorations, SpvBuiltInBaseVertex, uint_type, entry.entry);
    const uint32_t instance_index =
        builtin_input(&m, decorations, SpvBuiltInInstanceIndex, uint_type, entry.entry);
    const uint32_t base_instance =
        builtin_input(&m, decorations, SpvBuiltInBaseInstance, uint_type, entry.entry);
    add_capability(&m, SpvCapabilityDrawParameters);
    if (!find_entry(m, SpvExecutionModelVertex, &entry, error)) {
        return false;
    }

    // The epilogue goes before every return.
    for (size_t i = entry.last; i-- > entry.body;) {
        if (m.insts[i].op != SpvOpReturn) {
            continue;
        }
        Code c(&m);
        const uint32_t vi = c.def(SpvOpLoad, uint_type, {vertex_index});
        const uint32_t bv = c.def(SpvOpLoad, uint_type, {base_vertex});
        const uint32_t ii = c.def(SpvOpLoad, uint_type, {instance_index});
        const uint32_t bi = c.def(SpvOpLoad, uint_type, {base_instance});
        const uint32_t vertex = c.def(SpvOpISub, uint_type, {vi, bv});
        const uint32_t instance = c.def(SpvOpISub, uint_type, {ii, bi});
        const uint32_t count_word = load_word(&c, scratch, m.constant_uint(kHeaderVertexCount));
        const uint32_t slot = c.def(SpvOpIAdd, uint_type,
                                    {c.def(SpvOpIMul, uint_type, {instance, count_word}), vertex});
        const uint32_t base =
            c.def(SpvOpIAdd, uint_type,
                  {c.def(SpvOpIMul, uint_type, {slot, m.constant_uint(record_words)}),
                   m.constant_uint(kGeometryHeaderWords)});
        for (const Interface& position : outputs.position) {
            Shape shape;
            shape_of(m, position.pointee, &shape);
            store_value(&m, &c, scratch, base, 0, position.id, shape);
        }
        for (const auto& [v, shape] : outputs.varyings) {
            store_value(&m, &c, scratch, base, 4 + 4 * v.location, v.id, shape);
        }
        m.insts.insert(m.insts.begin() + static_cast<std::ptrdiff_t>(i), c.list.begin(),
                       c.list.end());
    }
    info->record_words = record_words;
    info->position = !outputs.position.empty();
    info->varyings = describe(outputs.varyings);
    *out = m.serialize();
    return true;
}

bool geometry_to_compute(const uint32_t* words, size_t count, uint32_t input_record_words,
                         std::vector<uint32_t>* out, GeometryInfo* info, std::string* error) {
    Module m;
    if (!m.parse(words, count)) {
        *error = "the geometry shader's SPIR-V is malformed";
        return false;
    }
    EntryFunction entry;
    if (!find_entry(m, SpvExecutionModelGeometry, &entry, error)) {
        return false;
    }
    // What the shader declares about its primitives.
    uint32_t input_vertices = 0;
    uint32_t output_kind = 3;
    uint32_t max_vertices = 0;
    uint32_t invocations = 1;
    const uint32_t function = m.insts[entry.entry].w[1];
    for (const Inst& inst : m.insts) {
        if (inst.op != SpvOpExecutionMode || inst.w[0] != function) {
            continue;
        }
        switch (inst.w[1]) {
        case SpvExecutionModeInputPoints:
            input_vertices = 1;
            break;
        case SpvExecutionModeInputLines:
            input_vertices = 2;
            break;
        case SpvExecutionModeTriangles:
            input_vertices = 3;
            break;
        case SpvExecutionModeInputLinesAdjacency:
            input_vertices = 4;
            break;
        case SpvExecutionModeInputTrianglesAdjacency:
            input_vertices = 6;
            break;
        case SpvExecutionModeOutputPoints:
            output_kind = 0;
            break;
        case SpvExecutionModeOutputLineStrip:
            output_kind = 1;
            break;
        case SpvExecutionModeOutputTriangleStrip:
            output_kind = 2;
            break;
        case SpvExecutionModeOutputVertices:
            max_vertices = inst.w.size() > 2 ? inst.w[2] : 0;
            break;
        case SpvExecutionModeInvocations:
            invocations = inst.w.size() > 2 ? inst.w[2] : 0;
            break;
        default:
            break;
        }
    }
    if (input_vertices == 0 || output_kind == 3 || max_vertices == 0) {
        *error = "the geometry shader does not say what it takes and gives";
        return false;
    }
    if (invocations == 0 || invocations > 32) {
        *error = "a geometry shader has 1 to 32 instances";
        return false;
    }
    const uint32_t primitive_size = output_kind + 1;
    const uint32_t restart_after = primitive_size - 1; // vertices of a strip before it makes one
    if (max_vertices < primitive_size) {
        // Nothing the shader can emit makes a primitive: it draws nothing, but still has to run.
        max_vertices = std::max(max_vertices, 1u);
    }
    const uint32_t max_primitives =
        max_vertices >= restart_after ? max_vertices - restart_after : 0;

    const std::map<uint32_t, Decorations> decorations = decorations_of(m);
    Outputs outputs;
    if (!privatize_outputs(&m, decorations, &outputs, error)) {
        return false;
    }
    if (!find_entry(m, SpvExecutionModelGeometry, &entry, error)) {
        return false;
    }
    // The layer and the viewport go with stream 0, which is the one that is drawn.
    const std::vector<Interface> layer_outputs = outputs.layer;
    const std::vector<Interface> viewport_outputs = outputs.viewport;
    // The outputs of streams 1 to 3 are kept apart: they go to regions of their own.
    Outputs stream_outputs[4];
    {
        const auto stream_of = [&](uint32_t id) {
            const auto found = decorations.find(id);
            return found == decorations.end()
                       ? 0U
                       : std::min(found->second.arg(SpvDecorationStream), 3U);
        };
        for (const Interface& v : outputs.position) {
            stream_outputs[stream_of(v.id)].position.push_back(v);
        }
        for (const auto& pair : outputs.varyings) {
            stream_outputs[stream_of(pair.first.id)].varyings.push_back(pair);
        }
        outputs = std::move(stream_outputs[0]);
    }
    uint32_t stream_words[4] = {0, 0, 0, 0};
    uint32_t stream_first_location[4] = {0, 0, 0, 0};
    for (uint32_t k = 1; k < 4; ++k) {
        if (stream_outputs[k].position.empty() && stream_outputs[k].varyings.empty()) {
            continue;
        }
        if (output_kind != 0) {
            *error = "a geometry shader with several streams has to give point lists";
            return false;
        }
        // The converter numbers the locations of all streams together, and the signature of a
        // stream numbers its registers from 0, so a stream's records start at its first location.
        uint32_t first = UINT32_MAX;
        for (const auto& pair : stream_outputs[k].varyings) {
            first = std::min(first, pair.first.location);
        }
        stream_first_location[k] = first == UINT32_MAX ? 0 : first;
        stream_words[k] =
            4 + 4 * (max_location_plus_one(stream_outputs[k].varyings) - stream_first_location[k]);
    }
    uint32_t out_words = 4 + 4 * max_location_plus_one(outputs.varyings);
    // The words after the varyings that hold the layer and the viewport, when it writes them.
    const int32_t layer_word = layer_outputs.empty() ? -1 : static_cast<int32_t>(out_words++);
    const int32_t viewport_word = viewport_outputs.empty() ? -1 : static_cast<int32_t>(out_words++);

    // The inputs become private arrays the prologue fills.
    struct InputVariable {
        Interface v;
        uint32_t element = 0; // the type of one vertex's value
        Shape shape;
        uint32_t first_word = 0;
        bool primitive_id = false;
        bool invocation_id = false;
    };
    std::vector<InputVariable> inputs;
    for (const Interface& v : variables_of(m, SpvStorageClassInput, decorations)) {
        InputVariable input;
        input.v = v;
        if (v.is_builtin && v.builtin == SpvBuiltInPrimitiveId) {
            input.primitive_id = true;
        } else if (v.is_builtin && v.builtin == SpvBuiltInInvocationId) {
            input.invocation_id = true;
        } else {
            const Inst* array = m.definition(v.pointee);
            if (array == nullptr || array->op != SpvOpTypeArray) {
                *error = "an input of the geometry shader is not an array over the vertices";
                return false;
            }
            if (v.location >= kMaxLocations) {
                *error = "an input of the geometry shader is at a location beyond the registers";
                return false;
            }
            input.element = array->w[1];
            if (!shape_of(m, input.element, &input.shape)) {
                *error = "an input of the geometry shader is not made of 32-bit scalars";
                return false;
            }
            if (v.is_builtin) {
                if (v.builtin != SpvBuiltInPosition) {
                    *error = "the geometry shader reads a built-in input this version lacks";
                    return false;
                }
                input.first_word = 0;
            } else {
                input.first_word = 4 + 4 * v.location;
            }
            if (input.first_word + input.shape.components > input_record_words) {
                *error = "the geometry shader reads an input the vertex shader does not write";
                return false;
            }
        }
        inputs.push_back(input);
    }
    for (const InputVariable& input : inputs) {
        m.insts[input.v.index].w[2] = SpvStorageClassPrivate;
    }
    for (Inst& inst : m.insts) {
        if (inst.op == SpvOpTypePointer && inst.w[1] == SpvStorageClassInput) {
            inst.w[1] = SpvStorageClassPrivate;
        }
    }
    {
        std::set<uint32_t> ids;
        for (const InputVariable& input : inputs) {
            ids.insert(input.v.id);
        }
        m.insts.erase(std::remove_if(m.insts.begin(), m.insts.end(),
                                     [&](const Inst& inst) {
                                         return inst.op == SpvOpDecorate &&
                                                ids.count(inst.w[0]) != 0;
                                     }),
                      m.insts.end());
    }
    if (!find_entry(m, SpvExecutionModelGeometry, &entry, error)) {
        return false;
    }

    // The entry point becomes a compute kernel: one thread for each input primitive.
    m.insts[entry.entry].w[0] = SpvExecutionModelGLCompute;
    m.insts.erase(std::remove_if(m.insts.begin(), m.insts.end(),
                                 [&](const Inst& inst) {
                                     return (inst.op == SpvOpExecutionMode &&
                                             inst.w[0] == function) ||
                                            (inst.op == SpvOpCapability &&
                                             (inst.w[0] == SpvCapabilityGeometry ||
                                              inst.w[0] == SpvCapabilityGeometryStreams));
                                 }),
                  m.insts.end());
    if (!find_entry(m, SpvExecutionModelGLCompute, &entry, error)) {
        return false;
    }
    {
        // ExecutionMode follows the entry point.
        const Inst mode{SpvOpExecutionMode, {function, SpvExecutionModeLocalSize, 64, 1, 1}};
        m.insts.insert(m.insts.begin() + static_cast<std::ptrdiff_t>(entry.entry) + 1, mode);
        if (!find_entry(m, SpvExecutionModelGLCompute, &entry, error)) {
            return false;
        }
    }
    add_capability(&m, SpvCapabilityShader);

    const Scratch scratch = declare_scratch(&m, kGeometrySet, true);
    m.insts[entry.entry].w.push_back(scratch.variable);
    const uint32_t uint_type = scratch.uint_type;
    const uint32_t bool_type = m.type_bool();
    const uint32_t uvec3 = m.type_vector(uint_type, 3);
    const uint32_t global_id =
        builtin_input(&m, decorations, SpvBuiltInGlobalInvocationId, uvec3, entry.entry);
    const uint32_t private_uint = m.type_pointer(SpvStorageClassPrivate, uint_type);
    const uint32_t zero = m.constant_uint(0);
    const uint32_t emitted_counter = m.add_variable(private_uint, SpvStorageClassPrivate, zero);
    const uint32_t strip_counter = m.add_variable(private_uint, SpvStorageClassPrivate, zero);
    const uint32_t primitive_counter = m.add_variable(private_uint, SpvStorageClassPrivate, zero);
    uint32_t stream_counter[4] = {0, 0, 0, 0};
    for (uint32_t k = 1; k < 4; ++k) {
        if (stream_words[k] != 0) {
            stream_counter[k] = m.add_variable(private_uint, SpvStorageClassPrivate, zero);
            m.insts[entry.entry].w.push_back(stream_counter[k]);
        }
    }
    for (const uint32_t id : {emitted_counter, strip_counter, primitive_counter}) {
        m.insts[entry.entry].w.push_back(id);
    }
    if (!find_entry(m, SpvExecutionModelGLCompute, &entry, error)) {
        return false;
    }

    const auto word = [&](Code* c, uint32_t header_word) {
        return load_word(c, scratch, m.constant_uint(header_word));
    };
    const auto add = [&](Code* c, uint32_t a, uint32_t b) {
        return c->def(SpvOpIAdd, uint_type, {a, b});
    };
    const auto mul = [&](Code* c, uint32_t a, uint32_t b) {
        return c->def(SpvOpIMul, uint_type, {a, b});
    };
    const auto cst = [&](uint32_t v) { return m.constant_uint(v); };

    // The prologue: which primitive this thread has, and its vertices into the input arrays.
    Code prologue(&m);
    const uint32_t gid_vector = prologue.def(SpvOpLoad, uvec3, {global_id});
    const uint32_t gid = prologue.def(SpvOpCompositeExtract, uint_type, {gid_vector, 0});
    const uint32_t vertex_count = word(&prologue, kHeaderVertexCount);
    const uint32_t per_instance = word(&prologue, kHeaderPrimitives);
    const uint32_t strip = word(&prologue, kHeaderStrip);
    const uint32_t out_vertex_base = word(&prologue, kHeaderOutVertexBase);
    const uint32_t out_index_base = word(&prologue, kHeaderOutIndexBase);
    const uint32_t index_base = word(&prologue, kHeaderIndexBase);
    const uint32_t index_wide = word(&prologue, kHeaderIndexWide);
    // With [instance(n)] a thread is one of n for its input primitive: gid = primitive * n + k.
    const uint32_t draw_primitive =
        invocations > 1 ? prologue.def(SpvOpUDiv, uint_type, {gid, cst(invocations)}) : gid;
    const uint32_t invocation =
        invocations > 1 ? prologue.def(SpvOpUMod, uint_type, {gid, cst(invocations)}) : zero;
    const uint32_t instance = prologue.def(SpvOpUDiv, uint_type, {draw_primitive, per_instance});
    const uint32_t primitive = prologue.def(SpvOpUMod, uint_type, {draw_primitive, per_instance});
    const uint32_t first_slot = mul(&prologue, instance, vertex_count);
    const uint32_t is_strip = prologue.def(SpvOpINotEqual, bool_type, {strip, zero});
    const uint32_t list_start = mul(&prologue, primitive, cst(input_vertices));
    const uint32_t start = prologue.def(SpvOpSelect, uint_type, {is_strip, primitive, list_start});
    // A triangle strip with adjacency (strip == 2) takes its six vertices as Table 2.4 of the
    // OpenGL 3.2 specification gives them, except for where the odd triangles start: Direct3D 12
    // (checked on an Intel GPU) keeps the same corners in the same winding order and starts at the
    // lowest numbered one, where the table starts at the second. The six are a corner, the vertex
    // across the edge that leaves it, the next corner, and so on. The numbers here start at 0.
    uint32_t strip_adjacent[6] = {};
    if (input_vertices == 6) {
        const auto sub_u = [&](uint32_t a, uint32_t b) {
            return prologue.def(SpvOpISub, uint_type, {a, b});
        };
        const auto pick = [&](uint32_t condition, uint32_t a, uint32_t b) {
            return prologue.def(SpvOpSelect, uint_type, {condition, a, b});
        };
        const uint32_t two_i = mul(&prologue, primitive, cst(2));
        const uint32_t odd =
            prologue.def(SpvOpINotEqual, bool_type,
                         {prologue.def(SpvOpBitwiseAnd, uint_type, {primitive, cst(1)}), zero});
        const uint32_t is_first = prologue.def(SpvOpIEqual, bool_type, {primitive, zero});
        const uint32_t is_last =
            prologue.def(SpvOpIEqual, bool_type, {add(&prologue, primitive, cst(1)), per_instance});
        const uint32_t two_i_2 = add(&prologue, two_i, cst(2));
        const uint32_t plus3 = add(&prologue, two_i, cst(3));
        const uint32_t plus4 = add(&prologue, two_i, cst(4));
        const uint32_t plus5 = add(&prologue, two_i, cst(5));
        const uint32_t plus6 = add(&prologue, two_i, cst(6));
        const uint32_t far = pick(is_last, plus5, plus6);
        const uint32_t before = pick(is_first, cst(1), sub_u(two_i, cst(2)));
        strip_adjacent[0] = two_i;
        strip_adjacent[1] = pick(odd, plus3, before);
        strip_adjacent[2] = pick(odd, plus4, two_i_2);
        strip_adjacent[3] = far;
        strip_adjacent[4] = pick(odd, two_i_2, plus4);
        strip_adjacent[5] = pick(odd, before, plus3);
    }
    const uint32_t is_strip_adjacent = prologue.def(SpvOpIEqual, bool_type, {strip, cst(2)});
    for (const InputVariable& input : inputs) {
        if (input.primitive_id || input.invocation_id) {
            const uint32_t value = input.primitive_id ? primitive : invocation;
            prologue.emit(SpvOpStore, {input.v.id, value});
            continue;
        }
        for (uint32_t k = 0; k < input_vertices; ++k) {
            // The vertex's place in the draw, and for an indexed draw the index stored there.
            const uint32_t listed = add(&prologue, start, cst(k));
            const uint32_t position =
                input_vertices == 6 ? prologue.def(SpvOpSelect, uint_type,
                                                   {is_strip_adjacent, strip_adjacent[k], listed})
                                    : listed;
            const uint32_t is_indexed = prologue.def(SpvOpINotEqual, bool_type, {index_base, zero});
            const uint32_t is_wide = prologue.def(SpvOpINotEqual, bool_type, {index_wide, zero});
            const uint32_t half =
                prologue.def(SpvOpShiftRightLogical, uint_type, {position, cst(1)});
            const uint32_t index_word =
                add(&prologue, index_base,
                    prologue.def(SpvOpSelect, uint_type, {is_wide, position, half}));
            const uint32_t raw_index =
                load_word(&prologue, scratch,
                          prologue.def(SpvOpSelect, uint_type, {is_indexed, index_word, zero}));
            const uint32_t shift = mul(
                &prologue, prologue.def(SpvOpBitwiseAnd, uint_type, {position, cst(1)}), cst(16));
            const uint32_t narrow = prologue.def(
                SpvOpBitwiseAnd, uint_type,
                {prologue.def(SpvOpShiftRightLogical, uint_type, {raw_index, shift}), cst(0xffff)});
            const uint32_t stored =
                prologue.def(SpvOpSelect, uint_type, {is_wide, raw_index, narrow});
            const uint32_t vertex_slot =
                prologue.def(SpvOpSelect, uint_type, {is_indexed, stored, position});
            const uint32_t slot = add(&prologue, first_slot, vertex_slot);
            const uint32_t base = add(&prologue, mul(&prologue, slot, cst(input_record_words)),
                                      cst(kGeometryHeaderWords + input.first_word));
            std::vector<uint32_t> parts;
            for (uint32_t i = 0; i < input.shape.components; ++i) {
                const uint32_t raw = load_word(&prologue, scratch, add(&prologue, base, cst(i)));
                parts.push_back(
                    input.shape.kind == 1
                        ? raw
                        : prologue.def(SpvOpBitcast, input.shape.component_type, {raw}));
            }
            uint32_t value = parts[0];
            if (parts.size() > 1) {
                const uint32_t id = m.new_id();
                Inst inst{SpvOpCompositeConstruct, {input.shape.type, id}};
                inst.w.insert(inst.w.end(), parts.begin(), parts.end());
                prologue.list.push_back(std::move(inst));
                value = id;
            }
            const uint32_t element_pointer = m.type_pointer(SpvStorageClassPrivate, input.element);
            const uint32_t target =
                prologue.def(SpvOpAccessChain, element_pointer, {input.v.id, cst(k)});
            prologue.emit(SpvOpStore, {target, value});
        }
    }

    // Every vertex slot the kernel writes is one past the record 0 that stays unused, and every
    // index it cannot write goes to the spare words after the indices.
    const uint32_t instances = word(&prologue, kHeaderInstances);
    const uint32_t total_primitives =
        mul(&prologue, mul(&prologue, per_instance, instances), cst(invocations));
    const uint32_t spare_index =
        add(&prologue, out_index_base,
            mul(&prologue, total_primitives, cst(max_primitives * primitive_size)));
    const uint32_t first_vertex_slot =
        add(&prologue, mul(&prologue, gid, cst(max_vertices)), cst(1));
    const uint32_t first_index =
        add(&prologue, out_index_base, mul(&prologue, gid, cst(max_primitives * primitive_size)));

    // Where the vertices of streams 1 to 3 go: this thread's first slot in the region, the slot
    // that takes what does not fit, and the word its count is stored at.
    uint32_t stream_first[4] = {}, stream_spare[4] = {}, stream_count_at[4] = {};
    uint32_t stream_base[4] = {};
    for (uint32_t k = 1; k < 4; ++k) {
        if (stream_words[k] == 0) {
            continue;
        }
        stream_base[k] = word(&prologue, kHeaderStreamVertices + k - 1);
        stream_first[k] = mul(&prologue, gid, cst(max_vertices));
        stream_spare[k] = mul(&prologue, total_primitives, cst(max_vertices));
        stream_count_at[k] = add(&prologue, word(&prologue, kHeaderStreamCounts + k - 1), gid);
    }
    // Each stream's count of emitted vertices is stored before the shader returns.
    for (size_t i = entry.last; i-- > entry.body;) {
        if (m.insts[i].op != SpvOpReturn) {
            continue;
        }
        Code c(&m);
        for (uint32_t k = 1; k < 4; ++k) {
            if (stream_words[k] != 0) {
                store_word(&c, scratch, stream_count_at[k],
                           c.def(SpvOpLoad, uint_type, {stream_counter[k]}));
            }
        }
        m.insts.insert(m.insts.begin() + static_cast<std::ptrdiff_t>(i), c.list.begin(),
                       c.list.end());
    }
    if (!find_entry(m, SpvExecutionModelGLCompute, &entry, error)) {
        return false;
    }
    // OpEmitVertex and OpEndPrimitive become code in place, as do their stream forms.
    std::vector<size_t> sites;
    for (size_t i = entry.body; i < entry.last; ++i) {
        const uint32_t op = m.insts[i].op;
        if (op == SpvOpEmitVertex || op == SpvOpEndPrimitive || op == SpvOpEmitStreamVertex ||
            op == SpvOpEndStreamPrimitive) {
            sites.push_back(i);
        }
    }
    for (size_t n = sites.size(); n-- > 0;) {
        const size_t at = sites[n];
        Code c(&m);
        const uint32_t op = m.insts[at].op;
        uint32_t stream = 0;
        if (op == SpvOpEmitStreamVertex || op == SpvOpEndStreamPrimitive) {
            const Inst* constant = m.definition(m.insts[at].w[0]);
            stream =
                constant != nullptr && constant->w.size() > 2 ? std::min(constant->w[2], 3U) : 0;
        }
        if (stream != 0) {
            // A point list has no strips to cut. A vertex goes to the region of its stream.
            if (op == SpvOpEmitStreamVertex && stream_words[stream] != 0) {
                const Outputs& out = stream_outputs[stream];
                const uint32_t emitted = c.def(SpvOpLoad, uint_type, {stream_counter[stream]});
                const uint32_t fits =
                    c.def(SpvOpULessThan, bool_type, {emitted, cst(max_vertices)});
                const uint32_t slot =
                    c.def(SpvOpSelect, uint_type,
                          {fits, add(&c, stream_first[stream], emitted), stream_spare[stream]});
                const uint32_t base =
                    add(&c, stream_base[stream], mul(&c, slot, cst(stream_words[stream])));
                for (const Interface& position : out.position) {
                    Shape shape;
                    shape_of(m, position.pointee, &shape);
                    store_value(&m, &c, scratch, base, 0, position.id, shape);
                }
                for (const auto& [v, shape] : out.varyings) {
                    store_value(&m, &c, scratch, base,
                                4 + 4 * (v.location - stream_first_location[stream]), v.id, shape);
                }
                c.emit(SpvOpStore,
                       {stream_counter[stream],
                        c.def(SpvOpSelect, uint_type, {fits, add(&c, emitted, cst(1)), emitted})});
            }
        } else if (op == SpvOpEndPrimitive || op == SpvOpEndStreamPrimitive) {
            c.emit(SpvOpStore, {strip_counter, zero});
        } else {
            const uint32_t emitted = c.def(SpvOpLoad, uint_type, {emitted_counter});
            const uint32_t in_strip = c.def(SpvOpLoad, uint_type, {strip_counter});
            const uint32_t made = c.def(SpvOpLoad, uint_type, {primitive_counter});
            const uint32_t fits = c.def(SpvOpULessThan, bool_type, {emitted, cst(max_vertices)});
            const uint32_t slot =
                c.def(SpvOpSelect, uint_type, {fits, add(&c, first_vertex_slot, emitted), zero});
            const uint32_t base = add(&c, out_vertex_base, mul(&c, slot, cst(out_words)));
            for (const Interface& position : outputs.position) {
                Shape shape;
                shape_of(m, position.pointee, &shape);
                store_value(&m, &c, scratch, base, 0, position.id, shape);
            }
            for (const auto& [v, shape] : outputs.varyings) {
                store_value(&m, &c, scratch, base, 4 + 4 * v.location, v.id, shape);
            }
            for (const Interface& v : layer_outputs) {
                Shape shape;
                shape_of(m, v.pointee, &shape);
                store_value(&m, &c, scratch, base, static_cast<uint32_t>(layer_word), v.id, shape);
            }
            for (const Interface& v : viewport_outputs) {
                Shape shape;
                shape_of(m, v.pointee, &shape);
                store_value(&m, &c, scratch, base, static_cast<uint32_t>(viewport_word), v.id,
                            shape);
            }
            // The primitive this vertex completes, if it does.
            const uint32_t enough =
                c.def(SpvOpUGreaterThanEqual, bool_type, {in_strip, cst(restart_after)});
            const uint32_t make = c.def(SpvOpLogicalAnd, bool_type, {enough, fits});
            const uint32_t target = c.def(
                SpvOpSelect, uint_type,
                {make, add(&c, first_index, mul(&c, made, cst(primitive_size))), spare_index});
            if (output_kind == 0) {
                store_word(&c, scratch, target, slot);
            } else if (output_kind == 1) {
                store_word(&c, scratch, target, c.def(SpvOpISub, uint_type, {slot, cst(1)}));
                store_word(&c, scratch, add(&c, target, cst(1)), slot);
            } else {
                // Every other triangle of a strip is turned over, which keeps the winding.
                const uint32_t position_in_strip = c.def(SpvOpISub, uint_type, {in_strip, cst(2)});
                const uint32_t odd =
                    c.def(SpvOpINotEqual, bool_type,
                          {c.def(SpvOpBitwiseAnd, uint_type, {position_in_strip, cst(1)}), zero});
                const uint32_t two_back = c.def(SpvOpISub, uint_type, {slot, cst(2)});
                const uint32_t one_back = c.def(SpvOpISub, uint_type, {slot, cst(1)});
                store_word(&c, scratch, target,
                           c.def(SpvOpSelect, uint_type, {odd, one_back, two_back}));
                store_word(&c, scratch, add(&c, target, cst(1)),
                           c.def(SpvOpSelect, uint_type, {odd, two_back, one_back}));
                store_word(&c, scratch, add(&c, target, cst(2)), slot);
            }
            c.emit(SpvOpStore, {emitted_counter, add(&c, emitted, cst(1))});
            c.emit(SpvOpStore, {strip_counter, add(&c, in_strip, cst(1))});
            c.emit(SpvOpStore,
                   {primitive_counter,
                    add(&c, made, c.def(SpvOpSelect, uint_type, {make, cst(1), zero}))});
        }
        m.insts.erase(m.insts.begin() + static_cast<std::ptrdiff_t>(at));
        m.insts.insert(m.insts.begin() + static_cast<std::ptrdiff_t>(at), c.list.begin(),
                       c.list.end());
    }
    // The prologue goes in last: the shader's own first instructions come after it. The body
    // index is unchanged by the edits after it.
    m.insts.insert(m.insts.begin() + static_cast<std::ptrdiff_t>(entry.body), prologue.list.begin(),
                   prologue.list.end());

    info->input_vertices = input_vertices;
    info->output_kind = output_kind;
    info->max_vertices = max_vertices;
    info->max_primitives = max_primitives;
    info->invocations = invocations;
    info->record_words = out_words;
    info->layer_word = layer_word;
    info->viewport_word = viewport_word;
    info->position = !outputs.position.empty();
    info->varyings = describe(outputs.varyings);
    for (uint32_t k = 1; k < 4; ++k) {
        info->streams[k - 1].record_words = stream_words[k];
        info->streams[k - 1].first_location = stream_first_location[k];
        info->streams[k - 1].position = !stream_outputs[k].position.empty();
        info->streams[k - 1].varyings = describe(stream_outputs[k].varyings);
    }
    *out = m.serialize();
    return true;
}

bool domain_capture(const uint32_t* words, size_t count, std::vector<uint32_t>* out,
                    CaptureInfo* info, std::string* error) {
    Module m;
    if (!m.parse(words, count)) {
        *error = "the domain shader's SPIR-V is malformed";
        return false;
    }
    EntryFunction entry;
    if (!find_entry(m, SpvExecutionModelTessellationEvaluation, &entry, error)) {
        return false;
    }
    const uint32_t function = m.insts[entry.entry].w[1];
    const std::map<uint32_t, Decorations> decorations = decorations_of(m);
    Outputs outputs;
    if (!privatize_outputs(&m, decorations, &outputs, error)) {
        return false;
    }
    if (!find_entry(m, SpvExecutionModelTessellationEvaluation, &entry, error)) {
        return false;
    }
    const uint32_t record_words = 4 + 4 * max_location_plus_one(outputs.varyings);

    // What the shader reads becomes private variables that the prologue fills.
    struct InputVariable {
        Interface v;
        Shape shape;
        uint32_t element = 0;        // the type of one control point's value, for an array
        uint32_t control_points = 0; // the length of the array
        bool patch = false;
        bool tess_coord = false;
        bool primitive_id = false;
        bool unused = false;  // a built-in the shader declares and does not read
        uint32_t factors = 0; // 1 the outer tessellation factors, 2 the inner
    };
    std::vector<InputVariable> inputs;
    for (const Interface& v : variables_of(m, SpvStorageClassInput, decorations)) {
        InputVariable input;
        input.v = v;
        if (v.is_builtin) {
            if (v.builtin == SpvBuiltInTessCoord) {
                input.tess_coord = true;
            } else if (v.builtin == SpvBuiltInPrimitiveId) {
                input.primitive_id = true;
            } else if (v.builtin == SpvBuiltInTessLevelOuter ||
                       v.builtin == SpvBuiltInTessLevelInner) {
                const Inst* array = m.definition(v.pointee);
                const Inst* length = array != nullptr && array->op == SpvOpTypeArray
                                         ? m.definition(array->w[2])
                                         : nullptr;
                if (length == nullptr || length->op != SpvOpConstant || length->w.size() < 3 ||
                    length->w[2] == 0 || length->w[2] > 4) {
                    *error = "the tessellation factors are not an array of up to four floats";
                    return false;
                }
                input.element = array->w[1];
                input.control_points = length->w[2];
                input.factors = v.builtin == SpvBuiltInTessLevelOuter ? 1 : 2;
            } else {
                // The converter declares every input of the shader's signature, the tessellation
                // factors among them, whether the code reads them or not.
                bool used = false;
                bool in_function = false;
                for (const Inst& inst : m.insts) {
                    in_function = in_function || inst.op == SpvOpFunction;
                    if (in_function &&
                        std::find(inst.w.begin(), inst.w.end(), v.id) != inst.w.end()) {
                        used = true;
                        break;
                    }
                }
                if (used) {
                    *error = "the domain shader reads a built-in input that stream output does "
                             "not have: the tessellation factors, or a value of the control "
                             "points";
                    return false;
                }
                input.unused = true;
            }
        } else {
            if (v.location >= kDomainTableLocations) {
                *error = "the domain shader reads an input at a location above 31";
                return false;
            }
            const auto found = decorations.find(v.id);
            input.patch = found != decorations.end() && found->second.has(SpvDecorationPatch);
            uint32_t value_type = v.pointee;
            if (!input.patch) {
                const Inst* array = m.definition(v.pointee);
                const Inst* length = array != nullptr && array->op == SpvOpTypeArray
                                         ? m.definition(array->w[2])
                                         : nullptr;
                if (length == nullptr || length->op != SpvOpConstant || length->w.size() < 3 ||
                    length->w[2] == 0 || length->w[2] > 32) {
                    *error = "an input of the domain shader is not an array over the control "
                             "points";
                    return false;
                }
                input.element = array->w[1];
                input.control_points = length->w[2];
                value_type = input.element;
            }
            if (!shape_of(m, value_type, &input.shape)) {
                *error = "an input of the domain shader is not made of 32-bit scalars";
                return false;
            }
        }
        inputs.push_back(input);
    }
    for (const InputVariable& input : inputs) {
        m.insts[input.v.index].w[2] = SpvStorageClassPrivate;
    }
    for (Inst& inst : m.insts) {
        if (inst.op == SpvOpTypePointer && inst.w[1] == SpvStorageClassInput) {
            inst.w[1] = SpvStorageClassPrivate;
        }
    }
    {
        std::set<uint32_t> ids;
        for (const InputVariable& input : inputs) {
            ids.insert(input.v.id);
        }
        m.insts.erase(std::remove_if(m.insts.begin(), m.insts.end(),
                                     [&](const Inst& inst) {
                                         return inst.op == SpvOpDecorate &&
                                                ids.count(inst.w[0]) != 0;
                                     }),
                      m.insts.end());
    }
    if (!find_entry(m, SpvExecutionModelTessellationEvaluation, &entry, error)) {
        return false;
    }

    // The entry point becomes a compute kernel: one thread for every point.
    m.insts[entry.entry].w[0] = SpvExecutionModelGLCompute;
    m.insts.erase(std::remove_if(m.insts.begin(), m.insts.end(),
                                 [&](const Inst& inst) {
                                     return (inst.op == SpvOpExecutionMode &&
                                             inst.w[0] == function) ||
                                            (inst.op == SpvOpCapability &&
                                             inst.w[0] == SpvCapabilityTessellation);
                                 }),
                  m.insts.end());
    if (!find_entry(m, SpvExecutionModelGLCompute, &entry, error)) {
        return false;
    }
    {
        const Inst mode{SpvOpExecutionMode, {function, SpvExecutionModeLocalSize, 64, 1, 1}};
        m.insts.insert(m.insts.begin() + static_cast<std::ptrdiff_t>(entry.entry) + 1, mode);
        if (!find_entry(m, SpvExecutionModelGLCompute, &entry, error)) {
            return false;
        }
    }
    add_capability(&m, SpvCapabilityShader);

    const Scratch scratch = declare_scratch(&m, kGeometrySet, true);
    const Scratch hull_points = declare_scratch(&m, kDomainPointsSet, false);
    const Scratch hull_patches = declare_scratch(&m, kDomainPatchSet, false);
    for (const uint32_t id : {scratch.variable, hull_points.variable, hull_patches.variable}) {
        m.insts[entry.entry].w.push_back(id);
    }
    const uint32_t uint_type = scratch.uint_type;
    const uint32_t uvec3 = m.type_vector(uint_type, 3);
    const uint32_t global_id =
        builtin_input(&m, decorations, SpvBuiltInGlobalInvocationId, uvec3, entry.entry);
    if (!find_entry(m, SpvExecutionModelGLCompute, &entry, error)) {
        return false;
    }

    const auto add = [&](Code* c, uint32_t a, uint32_t b) {
        return c->def(SpvOpIAdd, uint_type, {a, b});
    };
    const auto mul = [&](Code* c, uint32_t a, uint32_t b) {
        return c->def(SpvOpIMul, uint_type, {a, b});
    };
    const auto cst = [&](uint32_t v) { return m.constant_uint(v); };
    const auto word = [&](Code* c, uint32_t header_word) {
        return load_word(c, scratch, cst(header_word));
    };

    Code prologue(&m);
    const uint32_t gid_vector = prologue.def(SpvOpLoad, uvec3, {global_id});
    const uint32_t gid = prologue.def(SpvOpCompositeExtract, uint_type, {gid_vector, 0});
    const uint32_t point_record =
        add(&prologue, word(&prologue, kHeaderDomainPoints), mul(&prologue, gid, cst(4)));
    const uint32_t patch = load_word(&prologue, scratch, point_record);
    const uint32_t table = word(&prologue, kHeaderDomainTable);
    const uint32_t point_words = word(&prologue, kHeaderDomainPointWords);
    const uint32_t patch_words = word(&prologue, kHeaderDomainPatchWords);
    const uint32_t hull_points_per_patch = word(&prologue, kHeaderDomainControlPoints);
    for (const InputVariable& input : inputs) {
        if (input.unused) {
            continue;
        }
        if (input.primitive_id) {
            prologue.emit(SpvOpStore, {input.v.id, patch});
            continue;
        }
        if (input.factors != 0) {
            const uint32_t element_pointer = m.type_pointer(SpvStorageClassPrivate, input.element);
            const uint32_t first =
                add(&prologue, word(&prologue, kHeaderDomainFactors),
                    add(&prologue, mul(&prologue, patch, cst(6)), cst(input.factors == 1 ? 0 : 4)));
            for (uint32_t k = 0; k < input.control_points; ++k) {
                const uint32_t raw = load_word(&prologue, scratch, add(&prologue, first, cst(k)));
                const uint32_t value = prologue.def(SpvOpBitcast, input.element, {raw});
                const uint32_t target =
                    prologue.def(SpvOpAccessChain, element_pointer, {input.v.id, cst(k)});
                prologue.emit(SpvOpStore, {target, value});
            }
            continue;
        }
        if (input.tess_coord) {
            Shape shape;
            if (!shape_of(m, input.v.pointee, &shape) || shape.components != 3 || shape.kind != 0) {
                *error = "the domain location is not a three-component float";
                return false;
            }
            uint32_t parts[3];
            for (uint32_t i = 0; i < 3; ++i) {
                parts[i] = prologue.def(
                    SpvOpBitcast, shape.component_type,
                    {load_word(&prologue, scratch, add(&prologue, point_record, cst(1 + i)))});
            }
            const uint32_t id = m.new_id();
            prologue.list.push_back(
                {SpvOpCompositeConstruct, {shape.type, id, parts[0], parts[1], parts[2]}});
            prologue.emit(SpvOpStore, {input.v.id, id});
            continue;
        }
        const auto read = [&](const Scratch& buffer, uint32_t base) {
            std::vector<uint32_t> parts;
            for (uint32_t i = 0; i < input.shape.components; ++i) {
                const uint32_t raw = load_word(&prologue, buffer, add(&prologue, base, cst(i)));
                parts.push_back(
                    input.shape.kind == 1
                        ? raw
                        : prologue.def(SpvOpBitcast, input.shape.component_type, {raw}));
            }
            uint32_t value = parts[0];
            if (parts.size() > 1) {
                value = m.new_id();
                Inst inst{SpvOpCompositeConstruct, {input.shape.type, value}};
                inst.w.insert(inst.w.end(), parts.begin(), parts.end());
                prologue.list.push_back(std::move(inst));
            }
            return value;
        };
        if (input.patch) {
            const uint32_t offset =
                load_word(&prologue, scratch,
                          add(&prologue, table, cst(kDomainTableLocations + input.v.location)));
            const uint32_t base = add(&prologue, mul(&prologue, patch, patch_words), offset);
            prologue.emit(SpvOpStore, {input.v.id, read(hull_patches, base)});
            continue;
        }
        const uint32_t offset =
            load_word(&prologue, scratch, add(&prologue, table, cst(input.v.location)));
        const uint32_t element_pointer = m.type_pointer(SpvStorageClassPrivate, input.element);
        for (uint32_t k = 0; k < input.control_points; ++k) {
            const uint32_t control_point =
                add(&prologue, mul(&prologue, patch, hull_points_per_patch), cst(k));
            const uint32_t base =
                add(&prologue, mul(&prologue, control_point, point_words), offset);
            const uint32_t target =
                prologue.def(SpvOpAccessChain, element_pointer, {input.v.id, cst(k)});
            prologue.emit(SpvOpStore, {target, read(hull_points, base)});
        }
    }

    // The epilogue, before every return, writes the outputs as a vertex shader's capture does.
    for (size_t i = entry.last; i-- > entry.body;) {
        if (m.insts[i].op != SpvOpReturn) {
            continue;
        }
        Code c(&m);
        const uint32_t base = add(&c, mul(&c, gid, cst(record_words)), cst(kGeometryHeaderWords));
        for (const Interface& position : outputs.position) {
            Shape shape;
            shape_of(m, position.pointee, &shape);
            store_value(&m, &c, scratch, base, 0, position.id, shape);
        }
        for (const auto& [v, shape] : outputs.varyings) {
            store_value(&m, &c, scratch, base, 4 + 4 * v.location, v.id, shape);
        }
        m.insts.insert(m.insts.begin() + static_cast<std::ptrdiff_t>(i), c.list.begin(),
                       c.list.end());
    }
    m.insts.insert(m.insts.begin() + static_cast<std::ptrdiff_t>(entry.body), prologue.list.begin(),
                   prologue.list.end());

    info->record_words = record_words;
    info->position = !outputs.position.empty();
    info->varyings = describe(outputs.varyings);
    *out = m.serialize();
    return true;
}

std::string passthrough_vertex_source(const GeometryInfo& info) {
    static constexpr const char* kTypes[3][4] = {
        {"float", "float2", "float3", "float4"},
        {"uint", "uint2", "uint3", "uint4"},
        {"int", "int2", "int3", "int4"},
    };
    std::string s = "#include <metal_stdlib>\nusing namespace metal;\n";
    s += "struct gs_out {\n    float4 position [[position]];\n";
    if (info.layer_word >= 0) {
        s += "    uint layer [[render_target_array_index]];\n";
    }
    if (info.viewport_word >= 0) {
        s += "    uint viewport [[viewport_array_index]];\n";
    }
    for (const Varying& v : info.varyings) {
        s += "    ";
        s += kTypes[v.kind][v.components - 1];
        s += " v" + std::to_string(v.location) + " [[user(locn" + std::to_string(v.location) +
             ")]];\n";
    }
    s += "};\n";
    s += "vertex gs_out gs_passthrough(uint vid [[vertex_id]], "
         "device const uint* d [[buffer(" +
         std::to_string(kGeometryBuffer) + ")]]) {\n";
    s += "    gs_out o;\n";
    s += "    uint r = d[" + std::to_string(kHeaderOutVertexBase) + "] + vid * " +
         std::to_string(info.record_words) + "u;\n";
    s += "    o.position = as_type<float4>(uint4(d[r], d[r + 1], d[r + 2], d[r + 3]));\n";
    s += "    if (vid == 0) { o.position = float4(2.0, 2.0, 2.0, 1.0); }\n";
    if (info.layer_word >= 0) {
        s += "    o.layer = d[r + " + std::to_string(info.layer_word) + "];\n";
    }
    if (info.viewport_word >= 0) {
        s += "    o.viewport = d[r + " + std::to_string(info.viewport_word) + "];\n";
    }
    for (const Varying& v : info.varyings) {
        const std::string at = "r + " + std::to_string(4 + 4 * v.location);
        s += "    o.v" + std::to_string(v.location) + " = ";
        const char* type = kTypes[v.kind][v.components - 1];
        if (v.components == 1) {
            s += std::string("as_type<") + type + ">(d[" + at + "]);\n";
        } else {
            s += std::string("as_type<") + type + ">(uint" + std::to_string(v.components) + "(";
            for (uint32_t i = 0; i < v.components; ++i) {
                s += (i != 0 ? ", d[" : "d[") + at + " + " + std::to_string(i) + "]";
            }
            s += "));\n";
        }
    }
    s += "    return o;\n}\n";
    return s;
}

std::string raster_stream_vertex_source(const GeometryInfo& info, uint32_t stream) {
    static constexpr const char* kTypes[3][4] = {
        {"float", "float2", "float3", "float4"},
        {"uint", "uint2", "uint3", "uint4"},
        {"int", "int2", "int3", "int4"},
    };
    const StreamInfo& part = info.streams[stream - 1];
    std::string s = "#include <metal_stdlib>\nusing namespace metal;\n";
    s += "struct gs_out {\n    float4 position [[position]];\n    float point_size "
         "[[point_size]];\n";
    // The pixel shader numbers its inputs by the stream's own signature, whose first register is
    // the position, while the converter numbered the registers of all the streams together.
    const uint32_t shift = part.first_location - (part.position ? 1U : 0U);
    for (const Varying& v : part.varyings) {
        s += "    ";
        s += kTypes[v.kind][v.components - 1];
        s += " v" + std::to_string(v.location - shift) + " [[user(locn" +
             std::to_string(v.location - shift) + ")]];\n";
    }
    s += "};\n";
    s += "vertex gs_out gs_passthrough(uint vid [[vertex_id]], "
         "device const uint* d [[buffer(" +
         std::to_string(kGeometryBuffer) + ")]]) {\n";
    s += "    gs_out o;\n";
    // The vertices of an input primitive's thread are max_vertices slots, of which as many as the
    // thread counted were written; the rest are put outside the clip volume.
    s += "    uint r = d[" + std::to_string(kHeaderStreamVertices + stream - 1) + "] + vid * " +
         std::to_string(part.record_words) + "u;\n";
    s += "    bool written = (vid % " + std::to_string(info.max_vertices) + "u) < d[d[" +
         std::to_string(kHeaderStreamCounts + stream - 1) + "] + vid / " +
         std::to_string(info.max_vertices) + "u];\n";
    s += "    o.position = as_type<float4>(uint4(d[r], d[r + 1], d[r + 2], d[r + 3]));\n";
    s += "    if (!written) { o.position = float4(2.0, 2.0, 2.0, 1.0); }\n";
    s += "    o.point_size = 1.0;\n";
    for (const Varying& v : part.varyings) {
        const uint32_t local = v.location - part.first_location;
        const std::string at = "r + " + std::to_string(4 + 4 * local);
        s += "    o.v" + std::to_string(v.location - shift) + " = ";
        const char* type = kTypes[v.kind][v.components - 1];
        if (v.components == 1) {
            s += std::string("as_type<") + type + ">(d[" + at + "]);\n";
        } else {
            s += std::string("as_type<") + type + ">(uint" + std::to_string(v.components) + "(";
            for (uint32_t i = 0; i < v.components; ++i) {
                s += (i != 0 ? ", d[" : "d[") + at + " + " + std::to_string(i) + "]";
            }
            s += "));\n";
        }
    }
    s += "    return o;\n}\n";
    return s;
}

std::string conservative_kernel_source(const CaptureInfo& capture) {
    uint32_t integer_locations = 0;
    for (const Varying& v : capture.varyings) {
        if (v.kind != 0 && v.location < 32) {
            integer_locations |= 1U << v.location;
        }
    }
    const std::string words = std::to_string(capture.record_words);
    std::string s = "#include <metal_stdlib>\nusing namespace metal;\n";
    s += "struct Params { float2 half_pixel; };\n";
    s += "kernel void conservative(device uint* d [[buffer(" + std::to_string(kGeometryBuffer) +
         ")]], constant Params& params [[buffer(" + std::to_string(kConservativeParamsBuffer) +
         ")]], uint gid [[thread_position_in_grid]]) {\n";
    s += "    const uint RW = " + words + "u;\n";
    s += "    const uint header = " + std::to_string(kGeometryHeaderWords) + "u;\n";
    s += "    const uint integer_locations = " + std::to_string(integer_locations) + "u;\n";
    s += R"(
    uint per_instance = d[1];
    if (per_instance == 0u || gid >= per_instance * d[6]) { return; }
    uint instance = gid / per_instance;
    uint prim = gid % per_instance;
    uint first_slot = instance * d[0];
    bool strip = d[2] != 0u;
    uint rec[3];
    for (uint k = 0; k < 3u; ++k) {
        uint kk = k;
        if (strip && (prim & 1u) != 0u && k < 2u) { kk = 1u - k; }
        uint position = strip ? prim + kk : prim * 3u + kk;
        uint slot = position;
        if (d[7] != 0u) {
            bool wide = d[8] != 0u;
            uint raw_index = d[d[7] + (wide ? position : (position >> 1))];
            slot = wide ? raw_index : ((raw_index >> ((position & 1u) * 16u)) & 0xffffu);
        }
        rec[k] = header + (first_slot + slot) * RW;
    }
    float4 p[3];
    for (uint k = 0; k < 3u; ++k) {
        p[k] = float4(as_type<float>(d[rec[k]]), as_type<float>(d[rec[k] + 1u]),
                      as_type<float>(d[rec[k] + 2u]), as_type<float>(d[rec[k] + 3u]));
    }
    float3 h0 = p[0].xyw, h1 = p[1].xyw, h2 = p[2].xyw;
    float det = dot(h0, cross(h1, h2));
    bool expand = p[0].w > 1e-5 && p[1].w > 1e-5 && p[2].w > 1e-5 && abs(det) > 1e-12;
    float3 lambda[3] = {float3(1, 0, 0), float3(0, 1, 0), float3(0, 0, 1)};
    if (expand) {
        float s = det < 0.0 ? -1.0 : 1.0;
        float3 n[3] = {cross(h0, h1) * s, cross(h1, h2) * s, cross(h2, h0) * s};
        for (uint k = 0; k < 3u; ++k) {
            n[k].z += abs(n[k].x) * params.half_pixel.x + abs(n[k].y) * params.half_pixel.y;
        }
        float3 v[3] = {cross(n[2], n[0]), cross(n[0], n[1]), cross(n[1], n[2])};
        for (uint k = 0; k < 3u; ++k) {
            if (v[k].z < 0.0) { v[k] = -v[k]; }
            expand = expand && v[k].z > 1e-6;
        }
        if (expand) {
            for (uint k = 0; k < 3u; ++k) {
                lambda[k] = float3(dot(v[k], cross(h1, h2)), dot(h0, cross(v[k], h2)),
                                   dot(h0, cross(h1, v[k]))) / det;
            }
        }
    }
    // The corners the planes make spike at sharp angles, so the polygon is cut to the original
    // triangle's box, widened by half a pixel: a triangle clipped by four planes has up to seven
    // corners, drawn as a fan.
    float3 poly[8] = {lambda[0], lambda[1], lambda[2], float3(0), float3(0), float3(0), float3(0),
                      float3(0)};
    uint count = 3u;
    if (expand) {
        float2 low = min(min(p[0].xy / p[0].w, p[1].xy / p[1].w), p[2].xy / p[2].w) - params.half_pixel;
        float2 high = max(max(p[0].xy / p[0].w, p[1].xy / p[1].w), p[2].xy / p[2].w) + params.half_pixel;
        for (uint plane = 0; plane < 4u; ++plane) {
            float3 f;
            for (uint k = 0; k < 3u; ++k) {
                f[k] = plane == 0u   ? p[k].x - low.x * p[k].w
                       : plane == 1u ? high.x * p[k].w - p[k].x
                       : plane == 2u ? p[k].y - low.y * p[k].w
                                     : high.y * p[k].w - p[k].y;
            }
            float3 next[8];
            uint kept = 0u;
            for (uint a = 0; a < count; ++a) {
                uint b = (a + 1u) % count;
                float fa = dot(poly[a], f);
                float fb = dot(poly[b], f);
                if (fa >= 0.0 && kept < 8u) { next[kept++] = poly[a]; }
                if ((fa >= 0.0) != (fb >= 0.0) && kept < 8u) {
                    next[kept++] = mix(poly[a], poly[b], fa / (fa - fb));
                }
            }
            count = kept;
            for (uint k = 0; k < count; ++k) { poly[k] = next[k]; }
            if (count < 3u) { break; }
        }
        if (count < 3u) { count = 3u; poly[0] = lambda[0]; poly[1] = lambda[1]; poly[2] = lambda[2]; }
    }
    count = min(count, 7u);
    uint out_vertices = d[4];
    uint out_indices = d[5];
    for (uint k = 0; k < count; ++k) {
        uint base = out_vertices + (1u + gid * 7u + k) * RW;
        float3 l = poly[k];
        float4 position = p[0] * l.x + p[1] * l.y + p[2] * l.z;
        d[base] = as_type<uint>(position.x);
        d[base + 1u] = as_type<uint>(position.y);
        d[base + 2u] = as_type<uint>(position.z);
        d[base + 3u] = as_type<uint>(position.w);
        for (uint w = 4u; w < RW; ++w) {
            uint location = (w - 4u) / 4u;
            if (location < 32u && ((integer_locations >> location) & 1u) != 0u) {
                d[base + w] = d[rec[0] + w];
            } else {
                float value = as_type<float>(d[rec[0] + w]) * l.x +
                              as_type<float>(d[rec[1] + w]) * l.y +
                              as_type<float>(d[rec[2] + w]) * l.z;
                d[base + w] = as_type<uint>(value);
            }
        }
    }
    for (uint k = 1u; k + 1u < count; ++k) {
        uint at = out_indices + gid * 15u + (k - 1u) * 3u;
        d[at] = 1u + gid * 7u;
        d[at + 1u] = 1u + gid * 7u + k;
        d[at + 2u] = 1u + gid * 7u + k + 1u;
    }
}
)";
    return s;
}

std::string stream_output_source() {
    return R"(#include <metal_stdlib>
using namespace metal;
struct Entry { uint slot; uint dest_offset; uint source_word; uint components; uint stream; };
struct Params {
    uint vertices; uint strip; uint per_instance; uint total; uint entry_count; uint capture_words;
    uint strides[4]; uint sizes[4]; uint has_filled[4]; uint has_stats; uint pad;
};
// How many whole primitives fit in the buffers, counting from what they hold now.
static uint room(constant Params& p, device ulong* f0, device ulong* f1, device ulong* f2,
                 device ulong* f3) {
    device ulong* filled[4] = {f0, f1, f2, f3};
    uint fit = p.total;
    for (uint s = 0; s < 4; ++s) {
        if (p.strides[s] == 0) { continue; }
        ulong used = p.has_filled[s] != 0 ? filled[s][0] : 0;
        ulong bytes = ulong(p.vertices) * p.strides[s];
        ulong available = p.sizes[s] > used ? ulong(p.sizes[s]) - used : 0;
        fit = min(fit, uint(min(available / bytes, ulong(p.total))));
    }
    return fit;
}
kernel void so_main(device uint* scratch [[buffer(30)]],
                    device uint* t0 [[buffer(0)]], device uint* t1 [[buffer(1)]],
                    device uint* t2 [[buffer(2)]], device uint* t3 [[buffer(3)]],
                    device ulong* f0 [[buffer(4)]], device ulong* f1 [[buffer(5)]],
                    device ulong* f2 [[buffer(6)]], device ulong* f3 [[buffer(7)]],
                    constant Params& p [[buffer(8)]], constant Entry* entries [[buffer(9)]],
                    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.total) { return; }
    if (gid >= room(p, f0, f1, f2, f3)) { return; }
    device uint* targets[4] = {t0, t1, t2, t3};
    device ulong* filled[4] = {f0, f1, f2, f3};
    uint instance = gid / p.per_instance;
    uint prim = gid % p.per_instance;
    uint slots = scratch[0];
    uint index_base = scratch[7];
    bool wide = scratch[8] != 0;
    uint positions[3];
    for (uint j = 0; j < p.vertices; ++j) {
        positions[j] = p.strip != 0 ? prim + j : prim * p.vertices + j;
    }
    // A strip's odd triangles are written with their last two vertices swapped, which keeps the
    // winding the rasterizer would see; Direct3D 12 does the same.
    if (p.strip != 0 && p.vertices == 3 && (prim & 1) != 0) {
        uint t = positions[1]; positions[1] = positions[2]; positions[2] = t;
    }
    for (uint j = 0; j < p.vertices; ++j) {
        uint slot = positions[j];
        if (index_base != 0) {
            slot = wide ? scratch[index_base + positions[j]]
                        : uint(((device ushort*)(scratch + index_base))[positions[j]]);
        }
        uint record = 16 + (instance * slots + slot) * p.capture_words;
        for (uint e = 0; e < p.entry_count; ++e) {
            Entry entry = entries[e];
            ulong base = p.has_filled[entry.slot] != 0 ? filled[entry.slot][0] : 0;
            ulong at = base + (ulong(gid) * p.vertices + j) * p.strides[entry.slot] + entry.dest_offset;
            device uchar* target = (device uchar*)targets[entry.slot];
            for (uint c = 0; c < entry.components; ++c) {
                *(device uint*)(target + at + 4 * c) = scratch[record + entry.source_word + c];
            }
        }
    }
}
// The primitives a geometry shader emitted, as the indices it wrote: a slot of all zeros was never
// made. One thread goes through them in order, so that they land in the buffers in the order they
// were emitted, and stops writing at the first that does not fit.
kernel void so_gs(device uint* scratch [[buffer(30)]],
                  device uint* t0 [[buffer(0)]], device uint* t1 [[buffer(1)]],
                  device uint* t2 [[buffer(2)]], device uint* t3 [[buffer(3)]],
                  device ulong* f0 [[buffer(4)]], device ulong* f1 [[buffer(5)]],
                  device ulong* f2 [[buffer(6)]], device ulong* f3 [[buffer(7)]],
                  constant Params& p [[buffer(8)]], constant Entry* entries [[buffer(9)]],
                  device ulong* stats [[buffer(10)]],
                  uint gid [[thread_position_in_grid]]) {
    if (gid != 0) { return; }
    device uint* targets[4] = {t0, t1, t2, t3};
    device ulong* filled[4] = {f0, f1, f2, f3};
    uint vertex_base = scratch[4];
    uint index_base = scratch[5];
    ulong used[4];
    for (uint s = 0; s < 4; ++s) {
        used[s] = (p.strides[s] != 0 && p.has_filled[s] != 0) ? filled[s][0] : 0;
    }
    bool full = false;
    ulong needed = 0;
    ulong written = 0;
    for (uint i = 0; i < p.total; ++i) {
        uint a = scratch[index_base + i * p.vertices];
        uint b = p.vertices > 1 ? scratch[index_base + i * p.vertices + 1] : 0;
        uint c = p.vertices > 2 ? scratch[index_base + i * p.vertices + 2] : 0;
        if (a == 0 && b == 0 && c == 0) { continue; }
        needed += 1;
        // A strip's odd triangles come out of the shader with their first two vertices turned
        // over; Direct3D 12 writes them with the last two swapped.
        uint order[3] = {a, b, c};
        if (p.vertices == 3 && a > b) { order[0] = b; order[1] = c; order[2] = a; }
        if (full) { continue; }
        for (uint s = 0; s < 4; ++s) {
            if (p.strides[s] != 0 && used[s] + ulong(p.vertices) * p.strides[s] > p.sizes[s]) {
                full = true;
            }
        }
        if (full) { continue; }
        for (uint j = 0; j < p.vertices; ++j) {
            uint record = vertex_base + order[j] * p.capture_words;
            for (uint e = 0; e < p.entry_count; ++e) {
                Entry entry = entries[e];
                ulong at = used[entry.slot] + ulong(j) * p.strides[entry.slot] + entry.dest_offset;
                device uchar* target = (device uchar*)targets[entry.slot];
                for (uint k = 0; k < entry.components; ++k) {
                    *(device uint*)(target + at + 4 * k) = scratch[record + entry.source_word + k];
                }
            }
        }
        for (uint s = 0; s < 4; ++s) {
            used[s] += ulong(p.vertices) * p.strides[s];
        }
        written += 1;
    }
    if (p.has_stats != 0) { stats[0] += written; stats[1] += needed; }
    for (uint s = 0; s < 4; ++s) {
        if (p.strides[s] != 0 && p.has_filled[s] != 0) { filled[s][0] = used[s]; }
    }
}
// The points a geometry shader emitted on stream params.pad (1 to 3): one thread goes through the
// input primitives in order, and each wrote as many records as its count says, in a region that
// has params.per_instance record slots for each primitive. Stops writing at the first that does
// not fit.
kernel void so_points(device uint* scratch [[buffer(30)]],
                      device uint* t0 [[buffer(0)]], device uint* t1 [[buffer(1)]],
                      device uint* t2 [[buffer(2)]], device uint* t3 [[buffer(3)]],
                      device ulong* f0 [[buffer(4)]], device ulong* f1 [[buffer(5)]],
                      device ulong* f2 [[buffer(6)]], device ulong* f3 [[buffer(7)]],
                      constant Params& p [[buffer(8)]], constant Entry* entries [[buffer(9)]],
                      device ulong* stats [[buffer(10)]],
                      uint gid [[thread_position_in_grid]]) {
    if (gid != 0) { return; }
    device uint* targets[4] = {t0, t1, t2, t3};
    device ulong* filled[4] = {f0, f1, f2, f3};
    uint vertex_base = scratch[9 + p.pad - 1];
    uint count_base = scratch[12 + p.pad - 1];
    ulong used[4];
    for (uint s = 0; s < 4; ++s) {
        used[s] = (p.strides[s] != 0 && p.has_filled[s] != 0) ? filled[s][0] : 0;
    }
    bool full = false;
    ulong written = 0;
    ulong needed = 0;
    for (uint i = 0; i < p.total; ++i) {
        needed += min(scratch[count_base + i], p.per_instance);
    }
    for (uint i = 0; i < p.total && !full; ++i) {
        uint count = min(scratch[count_base + i], p.per_instance);
        for (uint j = 0; j < count && !full; ++j) {
            for (uint s = 0; s < 4; ++s) {
                if (p.strides[s] != 0 && used[s] + ulong(p.strides[s]) > p.sizes[s]) {
                    full = true;
                }
            }
            if (full) { break; }
            uint record = vertex_base + (i * p.per_instance + j) * p.capture_words;
            for (uint e = 0; e < p.entry_count; ++e) {
                Entry entry = entries[e];
                ulong at = used[entry.slot] + entry.dest_offset;
                device uchar* target = (device uchar*)targets[entry.slot];
                for (uint k = 0; k < entry.components; ++k) {
                    *(device uint*)(target + at + 4 * k) = scratch[record + entry.source_word + k];
                }
            }
            for (uint s = 0; s < 4; ++s) { used[s] += p.strides[s]; }
            written += 1;
        }
    }
    if (p.has_stats != 0) { stats[0] += written; stats[1] += needed; }
    for (uint s = 0; s < 4; ++s) {
        if (p.strides[s] != 0 && p.has_filled[s] != 0) { filled[s][0] = used[s]; }
    }
}
kernel void so_finish(device ulong* f0 [[buffer(4)]], device ulong* f1 [[buffer(5)]],
                      device ulong* f2 [[buffer(6)]], device ulong* f3 [[buffer(7)]],
                      constant Params& p [[buffer(8)]], device ulong* stats [[buffer(10)]],
                      uint gid [[thread_position_in_grid]]) {
    if (gid != 0) { return; }
    device ulong* filled[4] = {f0, f1, f2, f3};
    uint written = room(p, f0, f1, f2, f3);
    if (p.has_stats != 0) { stats[0] += written; stats[1] += p.total; }
    for (uint s = 0; s < 4; ++s) {
        if (p.strides[s] != 0 && p.has_filled[s] != 0) {
            filled[s][0] += ulong(written) * p.vertices * p.strides[s];
        }
    }
}
)";
}

} // namespace me::shader
