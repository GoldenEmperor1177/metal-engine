// The SPIR-V module toolkit that joins ray tracing stages into one kernel: what each word of an
// instruction is, moving ids, and merging modules so that what they share is declared once.
#include <dxil_spirv_c.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "check.h"
#include "rt_library_shaders.h"
#include "shader/raytracing.h"
#include "shader/spirv.h"
#include "tests.h"

namespace {

// The SPIR-V of every entry point of the library.
std::vector<std::vector<uint32_t>> stage_modules() {
    std::vector<std::vector<uint32_t>> out;
    dxil_spv_parsed_blob blob = nullptr;
    CHECK(dxil_spv_parse_dxil_blob(kRtLibrary, kRtLibrarySize, &blob) == DXIL_SPV_SUCCESS);
    unsigned count = 0;
    CHECK(dxil_spv_parsed_blob_get_num_entry_points(blob, &count) == DXIL_SPV_SUCCESS);
    for (unsigned i = 0; i < count; ++i) {
        const char* name = nullptr;
        CHECK(dxil_spv_parsed_blob_get_entry_point_name(blob, i, &name) == DXIL_SPV_SUCCESS);
        dxil_spv_converter converter = nullptr;
        CHECK(dxil_spv_create_converter(blob, &converter) == DXIL_SPV_SUCCESS);
        dxil_spv_converter_set_entry_point(converter, name);
        CHECK(dxil_spv_converter_run(converter) == DXIL_SPV_SUCCESS);
        dxil_spv_compiled_spirv spirv{};
        CHECK(dxil_spv_converter_get_compiled_spirv(converter, &spirv) == DXIL_SPV_SUCCESS);
        const auto* words = static_cast<const uint32_t*>(spirv.data);
        const size_t count = spirv.size / sizeof(uint32_t);
        out.emplace_back(words, words + count);
        dxil_spv_converter_free(converter);
    }
    dxil_spv_parsed_blob_free(blob);
    return out;
}

// Every id a module uses is defined, and defined once, before the functions that use it.
void check_ids(const me::spirv::Module& m) {
    using me::spirv::Role;
    std::set<uint32_t> defined;
    std::set<uint32_t> used;
    std::vector<Role> roles;
    for (const me::spirv::Instruction& inst : m.insts) {
        CHECK(me::spirv::roles_of(inst, &roles));
        for (size_t i = 0; i < inst.w.size(); ++i) {
            if (roles[i] == Role::Result) {
                CHECK(defined.insert(inst.w[i]).second);
                CHECK(inst.w[i] < m.bound);
            } else if (roles[i] != Role::Literal) {
                used.insert(inst.w[i]);
                CHECK(inst.w[i] < m.bound);
            }
        }
    }
    for (uint32_t id : used) {
        CHECK(defined.count(id) != 0);
    }
}

size_t count_of(const me::spirv::Module& m, uint16_t op) {
    size_t n = 0;
    for (const me::spirv::Instruction& inst : m.insts) {
        n += inst.op == op ? 1 : 0;
    }
    return n;
}

} // namespace

void test_spirv_link() {
    const std::vector<std::vector<uint32_t>> stages = stage_modules();
    CHECK(stages.size() == 3);
    std::string error;

    // Reading and writing a module changes nothing, and every word is understood.
    std::vector<me::spirv::Module> modules(stages.size());
    for (size_t i = 0; i < stages.size(); ++i) {
        CHECK(me::spirv::parse(stages[i].data(), stages[i].size(), &modules[i], &error));
        CHECK(me::spirv::serialize(modules[i]) == stages[i]);
        check_ids(modules[i]);
    }

    // Moving the ids keeps the module whole.
    me::spirv::Module moved = modules[0];
    CHECK(me::spirv::offset_ids(&moved, 1000, &error));
    CHECK(moved.bound == modules[0].bound + 1000);
    check_ids(moved);

    // Three modules, each moved clear of the others, merge into one with each type once.
    me::spirv::Builder builder;
    uint32_t base = 0;
    for (me::spirv::Module m : modules) {
        CHECK(me::spirv::offset_ids(&m, base, &error));
        base = m.bound - 1;
        std::unordered_map<uint32_t, uint32_t> shared;
        CHECK(builder.add(m, &shared, &error));
    }
    const me::spirv::Module merged = builder.finish();
    check_ids(merged);
    CHECK(count_of(merged, 3 /* OpSource */) <= 3);
    CHECK(count_of(merged, 17 /* OpCapability */) <= count_of(modules[0], 17) + 3);
    // The payload struct of the three stages is the same type, and the float vector too.
    size_t floats = 0;
    for (const me::spirv::Instruction& inst : merged.insts) {
        if (inst.op == 22 /* OpTypeFloat */ && inst.w[1] == 32) {
            ++floats;
        }
    }
    CHECK(floats == 1);
    size_t structs = 0;
    for (const me::spirv::Instruction& inst : merged.insts) {
        structs += inst.op == 30 /* OpTypeStruct */ ? 1 : 0;
    }
    CHECK(structs < count_of(modules[0], 30) + count_of(modules[1], 30) + count_of(modules[2], 30));
    // The merged module can be read back.
    me::spirv::Module again;
    const std::vector<uint32_t> words = me::spirv::serialize(merged);
    CHECK(me::spirv::parse(words.data(), words.size(), &again, &error));
    CHECK(again.insts.size() == merged.insts.size());
}

// The three shaders of the library become one kernel.
void test_rt_kernel() {
    std::vector<me::shader::RtEntry> entries;
    std::string error;
    CHECK(me::shader::rt_library_entries(kRtLibrary, kRtLibrarySize, &entries, &error));
    CHECK(entries.size() == 3);
    me::shader::RtProgram program;
    int closest = -1;
    for (const me::shader::RtEntry& entry : entries) {
        me::shader::RtStage stage;
        stage.dxil = kRtLibrary;
        stage.size = kRtLibrarySize;
        stage.entry = entry.name;
        stage.kind = entry.kind;
        if (entry.kind == me::shader::RtKind::ClosestHit) {
            closest = static_cast<int>(program.stages.size());
        }
        program.stages.push_back(stage);
    }
    CHECK(closest >= 0);
    me::shader::RtGroup group;
    group.closest = closest;
    program.groups.push_back(group);
    program.max_depth = 2;
    me::shader::Translation out;
    if (!me::shader::rt_to_msl(program, &out, &error)) {
        std::fprintf(stderr, "rt_to_msl: %s\n", error.c_str());
        CHECK(false);
    }
    CHECK(out.msl.find("kernel void") != std::string::npos);
    if (const char* path = std::getenv("ME_RT_DUMP")) {
        if (std::FILE* file = std::fopen(path, "w")) {
            std::fwrite(out.msl.data(), 1, out.msl.size(), file);
            std::fclose(file);
        }
    }
}
