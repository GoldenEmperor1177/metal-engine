// Feeds damaged copies of a real shader to the converter, each in a child process. Applications' shaders
// are untrusted input: the converter may reject one, or stop deliberately on one it cannot
// represent, but it must never touch memory it does not own. A segmentation fault, a bus error or
// a sanitizer report fails the test.
// ME_CORRUPT_REPLAY=<file> converts that one file in this process, to debug a failure.
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "check.h"
#include "compute_shaders.h"
#include "constbuffer_shaders.h"
#include "raytracing_shaders.h"
#include "shader/raytracing.h"
#include "shader/translate.h"
#include "tessellation_shaders.h"
#include "tests.h"
#include "texture_shaders.h"
#include "triangle_shaders.h"

// The DXBC versions have the same names as the DXIL ones, so they live in a namespace of their own.
namespace dxbc_data {
#include "compute_dxbc_shaders.h"
#include "geometry_dxbc_shaders.h"
#include "groupshared_dxbc_shaders.h"
#include "tessellation_dxbc_shaders.h"
#include "texture_dxbc_shaders.h"
#include "triangle_dxbc_shaders.h"
} // namespace dxbc_data

#if defined(__SANITIZE_ADDRESS__)
// A damaged shader can ask for an enormous allocation. Under the sanitizer, refuse anything above
// 1 GiB with a null result, which the converter turns into a deliberate stop.
extern "C" const char* __asan_default_options() {
    return "max_allocation_size_mb=1024:allocator_may_return_null=1";
}
#endif

namespace {

class Random {
public:
    Random() = default;
    explicit Random(uint32_t seed) : state_(seed == 0 ? 1 : seed) {}

    uint32_t next() {
        state_ ^= state_ << 13;
        state_ ^= state_ >> 17;
        state_ ^= state_ << 5;
        return state_;
    }

private:
    uint32_t state_ = 0x2545F491u;
};

// A damaged ray tracing library, as a state object would make a kernel of it: every shader it
// still lists, with the hit groups and local arguments of the sample the library comes from.
void convert_library(const std::vector<unsigned char>& blob) {
    using me::shader::RtKind;
    std::vector<me::shader::RtEntry> entries;
    std::string error;
    if (!me::shader::rt_library_entries(blob.data(), blob.size(), &entries, &error)) {
        return;
    }
    me::shader::RtProgram program;
    program.max_depth = 2;
    int closest = -1, any = -1, intersection = -1;
    for (const me::shader::RtEntry& entry : entries) {
        me::shader::RtStage stage;
        stage.dxil = blob.data();
        stage.size = blob.size();
        stage.entry = entry.name;
        stage.kind = entry.kind;
        if (entry.display == "HitA" || entry.display == "Miss1") {
            using Kind = me::shader::RtLocalParameter::Kind;
            using Range = me::shader::RtTableRange;
            stage.record = {{Kind::Constants, 1, 0, 2, {}},
                            {Kind::ShaderResource, 1, 0, 0, {}},
                            {Kind::UnorderedAccess, 1, 0, 0, {}},
                            {Kind::Table,
                             0,
                             0,
                             0,
                             {{Range::Type::ShaderResource, 2, 0, 2, 0},
                              {Range::Type::UnorderedAccess, 2, 0, 1, 2}}}};
        }
        const int index = static_cast<int>(program.stages.size());
        closest = entry.kind == RtKind::ClosestHit ? index : closest;
        any = entry.kind == RtKind::AnyHit ? index : any;
        intersection = entry.kind == RtKind::Intersection ? index : intersection;
        program.stages.push_back(std::move(stage));
    }
    program.groups.push_back({closest, any, intersection});
    me::shader::Translation out;
    me::shader::rt_to_msl(program, &out, &error);
}

void convert(const std::vector<unsigned char>& blob, me::shader::Stage stage) {
    me::shader::Translation out;
    std::string error;
    // A pixel shader also goes through the logic operation rewrite, on its first target.
    std::vector<me::shader::LogicOpTarget> logic;
    if (stage == me::shader::Stage::Pixel) {
        me::shader::LogicOpTarget target;
        target.op = 6;
        logic.push_back(target);
    }
    me::shader::dxil_to_msl(blob.data(), blob.size(), stage, {{"POSITION", 0, 0}, {"COLOR", 0, 1}},
                            {}, &out, &error, 0, 0xffffffff, 0, {}, 0, false, logic);
}

// A damaged shader must not be able to take the machine with it: the child gets a memory ceiling
// and a time limit. Sanitizer builds reserve address space for their shadow memory, so the ceiling
// only applies to plain builds.
void limit_child() {
#if !defined(__SANITIZE_ADDRESS__)
    const rlimit memory = {1ull << 30, 1ull << 30};
    setrlimit(RLIMIT_AS, &memory);
#endif
    alarm(20);
}

struct Tally {
    int clean = 0;
    int stopped = 0;
    int unsafe = 0;
};

// The sanitizer ends a program that asks for more memory than its ceiling with an exit status and
// a message, where a plain build throws std::bad_alloc, which the converter turns into a stop.
bool ran_out_of_memory(int status) {
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 1) {
        return false;
    }
    std::ifstream log("corrupt-shader.log");
    std::string line;
    while (std::getline(log, line)) {
        if (line.find("AddressSanitizer: out of memory") != std::string::npos) {
            return true;
        }
    }
    return false;
}

template <typename Convert>
void run_rounds_with(const unsigned char* blob, size_t size, Convert&& convert_one, int rounds,
                     Random& random, Tally& tally) {
    for (int round = 0; round < rounds; ++round) {
        std::vector<unsigned char> copy(blob, blob + size);
        const uint32_t edits = 1 + random.next() % 4;
        for (uint32_t i = 0; i < edits; ++i) {
            copy[random.next() % copy.size()] = static_cast<unsigned char>(random.next());
        }
        if (random.next() % 5 == 0) {
            copy.resize(random.next() % copy.size() + 1);
        }

        const pid_t child = fork();
        if (child == 0) {
            // Kept only until the next child starts, to show what the first unsafe one said.
            std::freopen("corrupt-shader.log", "w", stderr);
            limit_child();
            convert_one(copy);
            _exit(0);
        }
        int status = 0;
        waitpid(child, &status, 0);
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
            ++tally.clean;
        } else if ((WIFSIGNALED(status) &&
                    (WTERMSIG(status) == SIGABRT || WTERMSIG(status) == SIGALRM)) ||
                   ran_out_of_memory(status)) {
            ++tally.stopped;
        } else {
            if (tally.unsafe++ == 0) {
                if (FILE* f = std::fopen("corrupt-shader.bin", "wb")) {
                    std::fwrite(copy.data(), 1, copy.size(), f);
                    std::fclose(f);
                }
                std::fprintf(stderr, "unsafe on round %d (status 0x%x), input saved\n", round,
                             status);
                std::ifstream log("corrupt-shader.log");
                std::string line;
                for (int i = 0; i < 20 && std::getline(log, line); ++i) {
                    std::fprintf(stderr, "  %s\n", line.c_str());
                }
            }
        }
    }
}

void run_rounds(const unsigned char* blob, size_t size, me::shader::Stage stage, int rounds,
                Random& random, Tally& tally) {
    run_rounds_with(
        blob, size, [stage](const std::vector<unsigned char>& copy) { convert(copy, stage); },
        rounds, random, tally);
}

} // namespace

void test_corrupt_shaders() {
#if !defined(__linux__)
    // macOS does not enforce an address-space ceiling, so a damaged shader that asks for a huge
    // allocation could eat the machine. The converter is portable code and is tested on Linux.
    return;
#endif
    if (const char* replay = std::getenv("ME_CORRUPT_REPLAY")) {
        std::ifstream in(replay, std::ios::binary);
        const std::vector<unsigned char> blob((std::istreambuf_iterator<char>(in)),
                                              std::istreambuf_iterator<char>());
        CHECK(!blob.empty());
        convert(blob, me::shader::Stage::Vertex);
        convert(blob, me::shader::Stage::Pixel);
        convert(blob, me::shader::Stage::Compute);
        convert(blob, me::shader::Stage::TessVertex);
        convert(blob, me::shader::Stage::Hull);
        convert(blob, me::shader::Stage::Domain);
        convert(blob, me::shader::Stage::DomainCapture);
        convert(blob, me::shader::Stage::VertexCapture);
        convert(blob, me::shader::Stage::Geometry);
        convert_library(blob);
        return;
    }

    // ME_CORRUPT_ROUNDS and ME_CORRUPT_SEED run a longer or different campaign.
    // Sanitized children are slow and large, so the default campaign is shorter under them.
#if defined(__SANITIZE_ADDRESS__)
    constexpr int kDefaultRounds = 150;
#else
    constexpr int kDefaultRounds = 1500;
#endif
    const char* rounds_env = std::getenv("ME_CORRUPT_ROUNDS");
    const int rounds = rounds_env != nullptr
                           ? static_cast<int>(std::strtol(rounds_env, nullptr, 10))
                           : kDefaultRounds;
    Random random;
    if (const char* seed = std::getenv("ME_CORRUPT_SEED")) {
        random = Random(static_cast<uint32_t>(std::strtoul(seed, nullptr, 10)));
    }
    Tally tally;
    run_rounds(kTriangleVS, kTriangleVSSize, me::shader::Stage::Vertex, rounds, random, tally);
    run_rounds(kTrianglePS, kTrianglePSSize, me::shader::Stage::Pixel, rounds, random, tally);
    run_rounds(kConstBufferVS, kConstBufferVSSize, me::shader::Stage::Vertex, rounds, random,
               tally);
    run_rounds(kConstBufferPS, kConstBufferPSSize, me::shader::Stage::Pixel, rounds, random, tally);
    run_rounds(kTexturePS, kTexturePSSize, me::shader::Stage::Pixel, rounds, random, tally);
    run_rounds(kComputeCS, kComputeCSSize, me::shader::Stage::Compute, rounds, random, tally);
    // The three stages of a tessellated draw, in shorter campaigns of their own.
    run_rounds(kTessVS, kTessVSSize, me::shader::Stage::TessVertex, rounds / 3, random, tally);
    run_rounds(kTessHS, kTessHSSize, me::shader::Stage::Hull, rounds / 3, random, tally);
    run_rounds(kTessDS, kTessDSSize, me::shader::Stage::Domain, rounds / 3, random, tally);
    run_rounds(kTessDS, kTessDSSize, me::shader::Stage::DomainCapture, rounds / 3, random, tally);
    // Shader model 5 shaders, through the other front end.
    namespace dx = dxbc_data;
    using me::shader::Stage;
    run_rounds(dx::kTriangleVS, dx::kTriangleVSSize, Stage::Vertex, rounds, random, tally);
    run_rounds(dx::kTrianglePS, dx::kTrianglePSSize, Stage::Pixel, rounds, random, tally);
    run_rounds(dx::kTexturePS, dx::kTexturePSSize, Stage::Pixel, rounds, random, tally);
    run_rounds(dx::kComputeCS, dx::kComputeCSSize, Stage::Compute, rounds, random, tally);
    run_rounds(dx::kGroupSharedCS, dx::kGroupSharedCSSize, Stage::Compute, rounds / 3, random,
               tally);
    run_rounds(dx::kGeometryVS, dx::kGeometryVSSize, Stage::VertexCapture, rounds / 3, random,
               tally);
    run_rounds(dx::kGeometryGS, dx::kGeometryGSSize, Stage::Geometry, rounds / 3, random, tally);
    run_rounds(dx::kTessVS, dx::kTessVSSize, Stage::TessVertex, rounds / 3, random, tally);
    run_rounds(dx::kTessHS, dx::kTessHSSize, Stage::Hull, rounds / 3, random, tally);
    run_rounds(dx::kTessDS, dx::kTessDSSize, Stage::Domain, rounds / 3, random, tally);
    run_rounds(dx::kTessDS, dx::kTessDSSize, Stage::DomainCapture, rounds / 3, random, tally);
    // Ray tracing libraries: every shader of one becomes a function of a kernel.
    run_rounds_with(kRayTracingLib, kRayTracingLibSize, convert_library, rounds / 3, random, tally);
    std::remove("corrupt-shader.log");
    std::printf("damaged shaders: %d rejected cleanly, %d stopped deliberately, %d unsafe\n",
                tally.clean, tally.stopped, tally.unsafe);
    CHECK(tally.unsafe == 0);
}
