#include "shader/signature.h"

#include <cstring>

namespace me::shader {
namespace {

uint32_t read32(const unsigned char* bytes) {
    uint32_t value;
    std::memcpy(&value, bytes, sizeof value);
    return value;
}

uint32_t tag_of(const char* text) {
    return read32(reinterpret_cast<const unsigned char*>(text));
}

} // namespace

bool output_signature(const void* container, size_t size, std::vector<SignatureElement>* out) {
    const auto* bytes = static_cast<const unsigned char*>(container);
    if (size < 32 || std::memcmp(bytes, "DXBC", 4) != 0) {
        return false;
    }
    const uint32_t parts = read32(bytes + 28);
    if (parts > (size - 32) / 4) {
        return false;
    }
    for (uint32_t i = 0; i < parts; ++i) {
        const uint32_t offset = read32(bytes + 32 + size_t{i} * 4);
        if (offset > size || size - offset < 8) {
            return false;
        }
        const uint32_t tag = read32(bytes + offset);
        const bool plain = tag == tag_of("OSGN");
        const bool streams = tag == tag_of("OSG5");
        const bool precise = tag == tag_of("OSG1");
        if (!plain && !streams && !precise) {
            continue;
        }
        const uint32_t length = read32(bytes + offset + 4);
        if (length > size - offset - 8 || length < 8) {
            return false;
        }
        // The part's contents: a count, a key, then the elements. A name is a string at an offset
        // from the start of the contents.
        const unsigned char* body = bytes + offset + 8;
        const uint32_t count = read32(body);
        const size_t element_bytes = plain ? 24 : streams ? 28 : 32;
        if (count > (length - 8) / element_bytes) {
            return false;
        }
        for (uint32_t e = 0; e < count; ++e) {
            const unsigned char* at = body + 8 + e * element_bytes;
            SignatureElement element;
            if (!plain) {
                element.stream = read32(at);
                at += 4;
            }
            const uint32_t name_offset = read32(at);
            element.semantic_index = read32(at + 4);
            element.system_value = read32(at + 8);
            element.reg = read32(at + 16);
            element.mask = at[20];
            if (name_offset >= length) {
                return false;
            }
            for (uint32_t c = name_offset; c < length && body[c] != 0; ++c) {
                element.semantic.push_back(static_cast<char>(body[c]));
            }
            out->push_back(std::move(element));
        }
        return true;
    }
    return false;
}

} // namespace me::shader
