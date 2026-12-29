// Converts every MiniEngine shader to Metal and compiles it, so that failures are all seen at
// once instead of one pipeline at a time. Vertex shaders are given a location for every semantic
// MiniEngine declares.
//
// Usage: shadercheck <folder written by compile-shaders.py> [name]
// With a name, only that shader is checked and its Metal source is printed.

#import <Metal/Metal.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "shader/translate.h"

namespace {

std::vector<unsigned char> read_header(const std::string& path) {
    std::ifstream file(path);
    std::stringstream text;
    text << file.rdbuf();
    const std::string all = text.str();
    std::vector<unsigned char> bytes;
    for (size_t at = all.find("0x"); at != std::string::npos; at = all.find("0x", at + 2)) {
        bytes.push_back(
            static_cast<unsigned char>(std::strtoul(all.c_str() + at + 2, nullptr, 16)));
    }
    return bytes;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2 && argc != 3) {
        std::fputs("usage: shadercheck <shader folder> [name]\n", stderr);
        return 2;
    }
    const std::string folder = argv[1];
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    std::vector<me::shader::VertexInput> inputs;
    const char* semantics[] = {"POSITION",  "NORMAL",       "TANGENT",
                               "BITANGENT", "BLENDINDICES", "BLENDWEIGHT"};
    for (const char* semantic : semantics) {
        inputs.push_back({semantic, 0, static_cast<uint32_t>(inputs.size())});
    }
    for (uint32_t i = 0; i < 4; ++i) {
        inputs.push_back({"TEXCOORD", i, static_cast<uint32_t>(inputs.size())});
    }

    std::ifstream list(folder + "/shaders.txt");
    std::string name;
    std::string kind;
    int total = 0;
    int failed = 0;
    const std::string only = argc == 3 ? argv[2] : "";
    while (list >> name >> kind) {
        if (!only.empty() && name != only) {
            continue;
        }
        ++total;
        const auto bytes = read_header(folder + "/CompiledShaders/" + name + ".h");
        const auto stage = kind == "Vertex"  ? me::shader::Stage::Vertex
                           : kind == "Pixel" ? me::shader::Stage::Pixel
                                             : me::shader::Stage::Compute;
        me::shader::Translation translation;
        std::string error;
        if (!me::shader::dxil_to_msl(bytes.data(), bytes.size(), stage, inputs, {}, &translation,
                                     &error)) {
            std::printf("%s: convert: %s\n", name.c_str(), error.c_str());
            ++failed;
            continue;
        }
        if (!only.empty()) {
            std::puts(translation.msl.c_str());
        }
        @autoreleasepool {
            NSError* problem = nil;
            id<MTLLibrary> library = [device newLibraryWithSource:@(translation.msl.c_str())
                                                          options:nil
                                                            error:&problem];
            if (library == nil) {
                // The first error line is enough to group by.
                const std::string text = problem.localizedDescription.UTF8String;
                const size_t at = text.find("error:");
                std::printf("%s: compile: %s\n", name.c_str(),
                            at == std::string::npos
                                ? text.c_str()
                                : text.substr(at, text.find('\n', at) - at).c_str());
                ++failed;
            }
        }
    }
    std::printf("%d of %d shaders convert and compile\n", total - failed, total);
    return failed == 0 && total > 0 ? 0 : 1;
}
