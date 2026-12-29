#pragma once

// SPIR-V modules as lists of instructions, and what is needed to join several of them into one:
// the roles of the words of an instruction (which are ids), moving ids, and a builder that merges
// modules and removes the types, constants and bindings they share. Ray tracing shaders are
// converted one stage at a time and run as one compute kernel; this is how they are put together.

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace me::spirv {

struct Instruction {
    uint16_t op = 0;
    std::vector<uint32_t>
        w; // the operands: the first word, with the opcode and length, is left out
};

struct Module {
    uint32_t version = 0;
    uint32_t generator = 0;
    uint32_t bound = 1;
    std::vector<Instruction> insts;
};

// What a word of an instruction is.
enum class Role : uint8_t { Literal, ResultType, Result, Use };

bool parse(const uint32_t* words, size_t count, Module* out, std::string* error);
std::vector<uint32_t> serialize(const Module& module);

// The role of each operand word of an instruction. False when the instruction is not one this
// knows, or is cut short.
bool roles_of(const Instruction& inst, std::vector<Role>* roles);

// Adds `base` to every id in the module and to its bound.
bool offset_ids(Module* module, uint32_t base, std::string* error);
// Replaces ids; an id not in the map stays.
bool replace_ids(Module* module, const std::unordered_map<uint32_t, uint32_t>& map,
                 std::string* error);

// Where an instruction goes in a module.
enum class Section : uint8_t {
    Capability,
    Extension,
    Import,
    MemoryModel,
    EntryPoint,
    ExecutionMode,
    Debug,
    Annotation,
    Global, // types, constants and variables outside functions
    Function
};
Section section_of(uint16_t op);
bool is_type(uint16_t op);
bool is_constant(uint16_t op);

// Words of a string operand, NUL-terminated and padded.
std::vector<uint32_t> string_words(const std::string& text);

// A module put together from others. Types and constants that two modules both declare are
// declared once; so are the resources they bind to the same place.
class Builder {
public:
    Builder();

    // Adds a module whose ids do not overlap those already added or made here (offset_ids it
    // first). Its entry points, execution modes and memory model are left out. `moved` receives
    // the ids that became others, for the caller to follow.
    bool add(const Module& module, std::unordered_map<uint32_t, uint32_t>* moved,
             std::string* error);

    uint32_t new_id() {
        return bound_++;
    }
    uint32_t bound() const {
        return bound_;
    }
    // Makes sure ids up to this bound are not given out again.
    void reserve_bound(uint32_t bound) {
        if (bound > bound_) {
            bound_ = bound;
        }
    }

    // Types and constants, found or made. The operands are the words after the result id.
    uint32_t type(uint16_t op, const std::vector<uint32_t>& operands);
    uint32_t type_void();
    uint32_t type_bool();
    uint32_t type_uint();
    uint32_t type_int();
    uint32_t type_float();
    uint32_t type_uint64();
    uint32_t type_vector(uint32_t component, uint32_t count);
    uint32_t type_pointer(uint32_t storage_class, uint32_t pointee);
    uint32_t type_function(uint32_t result, const std::vector<uint32_t>& parameters);
    uint32_t constant_uint(uint32_t value);
    uint32_t constant_uint64(uint64_t value);
    uint32_t constant_int(int32_t value);
    uint32_t constant_float(float value);
    uint32_t constant_bool(bool value);
    uint32_t constant_null(uint32_t type);
    uint32_t constant_composite(uint32_t type, const std::vector<uint32_t>& parts);

    // A type of its own that nothing else is merged with, to decorate as one pleases.
    uint32_t new_type(uint16_t op, const std::vector<uint32_t>& operands);
    uint32_t variable(uint32_t pointer_type, uint32_t storage_class, uint32_t initializer = 0);
    void decorate(uint32_t target, uint32_t decoration, const std::vector<uint32_t>& args = {});
    void decorate_member(uint32_t type, uint32_t member, uint32_t decoration,
                         const std::vector<uint32_t>& args = {});
    void set_addressing_model(uint32_t addressing, uint32_t memory) {
        memory_model_.w = {addressing, memory};
    }
    void name(uint32_t target, const std::string& text);

    // A function: its instructions from OpFunction to OpFunctionEnd.
    void add_function(std::vector<Instruction> body);

    void add_capability(uint32_t capability);
    void add_extension(const std::string& text);
    void set_entry(uint32_t model, uint32_t function, const std::string& name,
                   const std::vector<uint32_t>& interface_ids);
    void add_mode(uint32_t function, uint32_t mode, const std::vector<uint32_t>& args = {});
    void set_version(uint32_t version) {
        version_ = version;
    }
    uint32_t ext_inst_import(const std::string& name);

    // Rewrites ids across everything so far.
    bool replace(const std::unordered_map<uint32_t, uint32_t>& map, std::string* error);

    Module finish() const;

    // What the global section holds, to look things up in.
    const std::vector<Instruction>& globals() const {
        return globals_;
    }
    const std::vector<Instruction>& annotations() const {
        return annotations_;
    }
    const std::vector<Instruction>& functions() const {
        return functions_;
    }
    std::vector<Instruction>& functions() {
        return functions_;
    }

private:
    uint32_t find_or_add(uint16_t op, const std::vector<uint32_t>& operands, bool has_result_type,
                         const std::string& decoration_key);

    uint32_t bound_ = 1;
    uint32_t version_ = 0x10300;
    std::vector<Instruction> capabilities_, extensions_, imports_, entries_, modes_, debug_,
        annotations_, globals_, functions_;
    Instruction memory_model_;
    std::map<std::string, uint32_t> canonical_; // the key of a type, a constant or a binding
    std::map<std::string, uint32_t> imported_;
};

} // namespace me::spirv
