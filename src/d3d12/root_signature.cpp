#include "d3d12/root_signature.h"

#include <climits>

#include "core/binding.h"

#include <cstring>
#include <type_traits>

#include "core/com_util.h"
#include "core/raw.h"
#include "d3d12/blob.h"

namespace me::d3d12 {
namespace {

constexpr unsigned char kMagic[4] = {'M', 'E', 'R', 'S'};

class Writer {
public:
    template <typename T> void put(const T& value) {
        static_assert(std::is_trivially_copyable_v<T>);
        const auto* p = reinterpret_cast<const unsigned char*>(&value);
        bytes.insert(bytes.end(), p, p + sizeof(T));
    }
    std::vector<unsigned char> bytes;
};

class Reader {
public:
    Reader(const unsigned char* data, size_t size) : data_(data), size_(size) {}

    template <typename T> bool get(T* value) {
        if (size_ - pos_ < sizeof(T)) {
            return false;
        }
        std::memcpy(value, data_ + pos_, sizeof(T));
        pos_ += sizeof(T);
        return true;
    }

private:
    const unsigned char* data_;
    size_t size_;
    size_t pos_ = 0;
};

bool valid_parameter(uint32_t type, uint32_t visibility) {
    return type <= D3D12_ROOT_PARAMETER_TYPE_UAV && visibility <= D3D12_SHADER_VISIBILITY_MESH;
}

bool valid_range_type(uint32_t type) {
    return type <= D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
}

// D3D12 limits a root signature to 64 DWORDs: a table costs one, a root descriptor two, and
// constants cost their count. Without the limit a damaged blob could ask for gigabytes of root
// constants.
bool fits_in_64_dwords(const RootSignatureModel& model) {
    uint64_t cost = 0;
    for (const RootParameter& p : model.parameters) {
        switch (p.type) {
        case D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE:
            cost += 1;
            break;
        case D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
            cost += p.constants.Num32BitValues;
            break;
        default:
            cost += 2;
            break;
        }
    }
    return cost <= 64;
}

bool valid_sampler(const D3D12_STATIC_SAMPLER_DESC& s) {
    const auto address = [](uint32_t v) {
        return v >= D3D12_TEXTURE_ADDRESS_MODE_WRAP && v <= D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE;
    };
    return address(raw(s.AddressU)) && address(raw(s.AddressV)) && address(raw(s.AddressW)) &&
           raw(s.BorderColor) <= D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE &&
           raw(s.ComparisonFunc) <= D3D12_COMPARISON_FUNC_ALWAYS &&
           raw(s.Filter) <= D3D12_FILTER_MAXIMUM_ANISOTROPIC &&
           raw(s.ShaderVisibility) <= D3D12_SHADER_VISIBILITY_MESH;
}

D3D12_DESCRIPTOR_RANGE1 widen(const D3D12_DESCRIPTOR_RANGE& r) {
    return {r.RangeType,
            r.NumDescriptors,
            r.BaseShaderRegister,
            r.RegisterSpace,
            D3D12_DESCRIPTOR_RANGE_FLAG_NONE,
            r.OffsetInDescriptorsFromTableStart};
}

} // namespace

namespace {

// The registers of one class that are taken in space 0, and the renaming of the others.
class Registers {
public:
    Registers(char kind, uint32_t limit) : kind_(kind), taken_(limit) {}

    void take(uint32_t first, uint32_t count) {
        for (uint32_t i = first; i < taken_.size() && i - first < count; ++i) {
            taken_[i] = true;
        }
    }

    // The register after the last one taken: where a range with no upper bound can start, as it
    // takes every register from there on.
    uint32_t after_last() const {
        for (size_t i = taken_.size(); i > 0; --i) {
            if (taken_[i - 1]) {
                return static_cast<uint32_t>(i);
            }
        }
        return 0;
    }

    // Gives the binding its space 0 register, or leaves it as it is when there is no room.
    void rename(UINT* reg, UINT* space, uint32_t count, std::vector<shader::RegisterMove>* moves) {
        if (*space == 0 || count == 0 || count > taken_.size()) {
            return;
        }
        for (const shader::RegisterMove& move : *moves) {
            if (move.kind == kind_ && move.space == *space && move.first == *reg &&
                move.count >= count) {
                *reg = move.to;
                *space = 0;
                return;
            }
        }
        uint32_t run = 0;
        for (uint32_t i = 0; i < taken_.size(); ++i) {
            run = taken_[i] ? 0 : run + 1;
            if (run == count) {
                const uint32_t to = i + 1 - count;
                take(to, count);
                moves->push_back({kind_, *space, *reg, count, to});
                *reg = to;
                *space = 0;
                return;
            }
        }
    }

private:
    char kind_;
    std::vector<bool> taken_;
};

} // namespace

void flatten(RootSignatureModel* model) {
    Registers b('b', kMaxConstantBuffers);
    Registers t('t', kBufferViewRegisters);
    Registers u('u', kMaxUnorderedAccessViews);
    Registers s('s', kMaxSamplers);
    const auto of_range = [&](D3D12_DESCRIPTOR_RANGE_TYPE type) -> Registers& {
        switch (type) {
        case D3D12_DESCRIPTOR_RANGE_TYPE_CBV:
            return b;
        case D3D12_DESCRIPTOR_RANGE_TYPE_SRV:
            return t;
        case D3D12_DESCRIPTOR_RANGE_TYPE_UAV:
            return u;
        default:
            return s;
        }
    };
    const auto of_parameter = [&](D3D12_ROOT_PARAMETER_TYPE type) -> Registers& {
        return type == D3D12_ROOT_PARAMETER_TYPE_SRV   ? t
               : type == D3D12_ROOT_PARAMETER_TYPE_UAV ? u
                                                       : b;
    };
    // First what space 0 holds, then the rest into what is left. Each pass visits every binding.
    const auto visit = [&](auto&& each) {
        for (RootParameter& p : model->parameters) {
            if (p.type == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
                for (D3D12_DESCRIPTOR_RANGE1& r : p.ranges) {
                    if (r.NumDescriptors != UINT_MAX) {
                        each(of_range(r.RangeType), r.BaseShaderRegister, r.RegisterSpace,
                             r.NumDescriptors);
                    }
                }
            } else if (p.type == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
                each(b, p.constants.ShaderRegister, p.constants.RegisterSpace, 1U);
            } else {
                each(of_parameter(p.type), p.descriptor.ShaderRegister, p.descriptor.RegisterSpace,
                     1U);
            }
        }
        for (D3D12_STATIC_SAMPLER_DESC& sampler : model->static_samplers) {
            each(s, sampler.ShaderRegister, sampler.RegisterSpace, 1U);
        }
    };
    visit([](Registers& registers, UINT& reg, UINT& space, uint32_t count) {
        if (space == 0) {
            registers.take(reg, count);
        }
    });
    visit([&](Registers& registers, UINT& reg, UINT& space, uint32_t count) {
        registers.rename(&reg, &space, count, &model->moves);
    });
    // A range of shader resources with no upper bound, in a space other than 0, goes after all the
    // rest, because it takes every texture slot from its first one on. Only one range can have the
    // slots; the others keep their space and are refused when a shader uses them.
    bool open = true;
    for (const RootParameter& p : model->parameters) {
        for (const D3D12_DESCRIPTOR_RANGE1& r : p.ranges) {
            if (r.RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SRV && r.NumDescriptors == UINT_MAX &&
                r.RegisterSpace == 0) {
                open = false;
            }
        }
    }
    for (RootParameter& p : model->parameters) {
        for (D3D12_DESCRIPTOR_RANGE1& r : p.ranges) {
            if (open && r.RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SRV &&
                r.NumDescriptors == UINT_MAX && r.RegisterSpace != 0) {
                const uint32_t to = t.after_last();
                model->moves.push_back({'t', r.RegisterSpace, r.BaseShaderRegister, UINT_MAX, to});
                r.BaseShaderRegister = to;
                r.RegisterSpace = 0;
                open = false;
            }
        }
    }
}

bool model_from_desc(const D3D12_ROOT_SIGNATURE_DESC& desc, RootSignatureModel* out) {
    RootSignatureModel model;
    model.flags = desc.Flags;
    if ((desc.NumParameters != 0 && desc.pParameters == nullptr) ||
        (desc.NumStaticSamplers != 0 && desc.pStaticSamplers == nullptr) ||
        (raw(desc.Flags) & ~0xFFFu) != 0) {
        return false;
    }
    for (UINT i = 0; i < desc.NumParameters; ++i) {
        const D3D12_ROOT_PARAMETER& src = desc.pParameters[i];
        if (!valid_parameter(raw(src.ParameterType), raw(src.ShaderVisibility))) {
            return false;
        }
        RootParameter p{};
        p.type = src.ParameterType;
        p.visibility = src.ShaderVisibility;
        switch (src.ParameterType) {
        case D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE:
            if (src.DescriptorTable.NumDescriptorRanges != 0 &&
                src.DescriptorTable.pDescriptorRanges == nullptr) {
                return false;
            }
            for (UINT r = 0; r < src.DescriptorTable.NumDescriptorRanges; ++r) {
                if (!valid_range_type(raw(src.DescriptorTable.pDescriptorRanges[r].RangeType))) {
                    return false;
                }
                p.ranges.push_back(widen(src.DescriptorTable.pDescriptorRanges[r]));
            }
            break;
        case D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
            p.constants = src.Constants;
            break;
        default:
            p.descriptor = {src.Descriptor.ShaderRegister, src.Descriptor.RegisterSpace,
                            D3D12_ROOT_DESCRIPTOR_FLAG_NONE};
            break;
        }
        model.parameters.push_back(std::move(p));
    }
    for (UINT i = 0; i < desc.NumStaticSamplers; ++i) {
        if (!valid_sampler(desc.pStaticSamplers[i])) {
            return false;
        }
        model.static_samplers.push_back(desc.pStaticSamplers[i]);
    }
    if (!fits_in_64_dwords(model)) {
        return false;
    }
    *out = std::move(model);
    return true;
}

bool model_from_desc(const D3D12_ROOT_SIGNATURE_DESC1& desc, RootSignatureModel* out) {
    RootSignatureModel model;
    model.flags = desc.Flags;
    if ((desc.NumParameters != 0 && desc.pParameters == nullptr) ||
        (desc.NumStaticSamplers != 0 && desc.pStaticSamplers == nullptr) ||
        (raw(desc.Flags) & ~0xFFFu) != 0) {
        return false;
    }
    for (UINT i = 0; i < desc.NumParameters; ++i) {
        const D3D12_ROOT_PARAMETER1& src = desc.pParameters[i];
        if (!valid_parameter(raw(src.ParameterType), raw(src.ShaderVisibility))) {
            return false;
        }
        RootParameter p{};
        p.type = src.ParameterType;
        p.visibility = src.ShaderVisibility;
        switch (src.ParameterType) {
        case D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE:
            if (src.DescriptorTable.NumDescriptorRanges != 0 &&
                src.DescriptorTable.pDescriptorRanges == nullptr) {
                return false;
            }
            for (UINT r = 0; r < src.DescriptorTable.NumDescriptorRanges; ++r) {
                if (!valid_range_type(raw(src.DescriptorTable.pDescriptorRanges[r].RangeType))) {
                    return false;
                }
            }
            p.ranges.assign(src.DescriptorTable.pDescriptorRanges,
                            src.DescriptorTable.pDescriptorRanges +
                                src.DescriptorTable.NumDescriptorRanges);
            break;
        case D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
            p.constants = src.Constants;
            break;
        default:
            p.descriptor = src.Descriptor;
            break;
        }
        model.parameters.push_back(std::move(p));
    }
    for (UINT i = 0; i < desc.NumStaticSamplers; ++i) {
        if (!valid_sampler(desc.pStaticSamplers[i])) {
            return false;
        }
        model.static_samplers.push_back(desc.pStaticSamplers[i]);
    }
    if (!fits_in_64_dwords(model)) {
        return false;
    }
    *out = std::move(model);
    return true;
}

std::vector<unsigned char> serialize(const RootSignatureModel& model) {
    Writer w;
    for (unsigned char c : kMagic) {
        w.put(c);
    }
    w.put(static_cast<UINT>(1));
    w.put(model.flags);
    w.put(static_cast<UINT>(model.parameters.size()));
    for (const auto& p : model.parameters) {
        w.put(p.type);
        w.put(p.visibility);
        w.put(p.constants);
        w.put(p.descriptor);
        w.put(static_cast<UINT>(p.ranges.size()));
        for (const auto& r : p.ranges) {
            w.put(r);
        }
    }
    w.put(static_cast<UINT>(model.static_samplers.size()));
    for (const auto& s : model.static_samplers) {
        w.put(s);
    }
    return std::move(w.bytes);
}

bool deserialize(const void* data, size_t size, RootSignatureModel* model) {
    Reader r(static_cast<const unsigned char*>(data), size);
    for (unsigned char expected : kMagic) {
        unsigned char c = 0;
        if (!r.get(&c) || c != expected) {
            return false;
        }
    }
    // Enumerations are read as plain numbers and checked before they become enumerators: a blob
    // is untrusted bytes, and an enum holding a value outside its range is undefined behavior.
    UINT version = 0;
    UINT flags = 0;
    UINT count = 0;
    // The defined flags are the bits up to 0x800.
    if (!r.get(&version) || version != 1 || !r.get(&flags) || (flags & ~0xFFFu) != 0 ||
        !r.get(&count)) {
        return false;
    }
    RootSignatureModel result;
    result.flags = static_cast<D3D12_ROOT_SIGNATURE_FLAGS>(flags);
    for (UINT i = 0; i < count; ++i) {
        RootParameter p{};
        UINT type = 0;
        UINT visibility = 0;
        UINT ranges = 0;
        if (!r.get(&type) || !r.get(&visibility) || !valid_parameter(type, visibility) ||
            !r.get(&p.constants) || !r.get(&p.descriptor) || !r.get(&ranges)) {
            return false;
        }
        p.type = static_cast<D3D12_ROOT_PARAMETER_TYPE>(type);
        p.visibility = static_cast<D3D12_SHADER_VISIBILITY>(visibility);
        for (UINT j = 0; j < ranges; ++j) {
            D3D12_DESCRIPTOR_RANGE1 range;
            if (!r.get(&range) || !valid_range_type(raw(range.RangeType))) {
                return false;
            }
            p.ranges.push_back(range);
        }
        result.parameters.push_back(std::move(p));
    }
    UINT samplers = 0;
    if (!r.get(&samplers)) {
        return false;
    }
    for (UINT i = 0; i < samplers; ++i) {
        D3D12_STATIC_SAMPLER_DESC s;
        if (!r.get(&s) || !valid_sampler(s)) {
            return false;
        }
        result.static_samplers.push_back(s);
    }
    if (!fits_in_64_dwords(result)) {
        return false;
    }
    *model = std::move(result);
    return true;
}

namespace {

// Reads fixed-size values at byte offsets of a block, every one checked to lie inside it.
class Block {
public:
    Block(const unsigned char* data, size_t size) : data_(data), size_(size) {}
    template <typename T> bool at(uint64_t offset, T* value) const {
        if (offset > size_ || size_ - offset < sizeof(T)) {
            return false;
        }
        std::memcpy(value, data_ + offset, sizeof(T));
        return true;
    }
    uint32_t word(uint64_t offset, bool* ok) const {
        uint32_t v = 0;
        *ok = *ok && at(offset, &v);
        return v;
    }

private:
    const unsigned char* data_;
    size_t size_;
};

} // namespace

bool deserialize_microsoft(const void* data, size_t size, RootSignatureModel* model) {
    const Block b(static_cast<const unsigned char*>(data), size);
    bool ok = true;
    const uint32_t version = b.word(0, &ok);
    const uint32_t count = b.word(4, &ok);
    const uint32_t parameters_at = b.word(8, &ok);
    const uint32_t sampler_count = b.word(12, &ok);
    const uint32_t samplers_at = b.word(16, &ok);
    const uint32_t flags = b.word(20, &ok);
    if (!ok || (version != 1 && version != 2) || (flags & ~0xFFFu) != 0 || count > 64 ||
        sampler_count > 2048) {
        return false;
    }
    const bool v11 = version == 2;
    RootSignatureModel result;
    result.flags = static_cast<D3D12_ROOT_SIGNATURE_FLAGS>(flags);
    for (uint32_t i = 0; i < count; ++i) {
        const uint64_t entry = uint64_t{parameters_at} + uint64_t{i} * 12;
        const uint32_t type = b.word(entry, &ok);
        const uint32_t visibility = b.word(entry + 4, &ok);
        const uint32_t body = b.word(entry + 8, &ok);
        if (!ok || !valid_parameter(type, visibility)) {
            return false;
        }
        RootParameter p{};
        p.type = static_cast<D3D12_ROOT_PARAMETER_TYPE>(type);
        p.visibility = static_cast<D3D12_SHADER_VISIBILITY>(visibility);
        switch (type) {
        case D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE: {
            const uint32_t ranges = b.word(body, &ok);
            const uint32_t ranges_at = b.word(body + 4, &ok);
            if (!ok || ranges > 4096) {
                return false;
            }
            const uint32_t step = v11 ? 24 : 20;
            for (uint32_t j = 0; j < ranges; ++j) {
                const uint64_t at = uint64_t{ranges_at} + uint64_t{j} * step;
                D3D12_DESCRIPTOR_RANGE1 range{};
                const uint32_t range_type = b.word(at, &ok);
                range.NumDescriptors = b.word(at + 4, &ok);
                range.BaseShaderRegister = b.word(at + 8, &ok);
                range.RegisterSpace = b.word(at + 12, &ok);
                if (v11) {
                    const uint32_t range_flags = b.word(at + 16, &ok);
                    range.Flags = static_cast<D3D12_DESCRIPTOR_RANGE_FLAGS>(range_flags);
                }
                range.OffsetInDescriptorsFromTableStart = b.word(at + step - 4, &ok);
                if (!ok || !valid_range_type(range_type)) {
                    return false;
                }
                range.RangeType = static_cast<D3D12_DESCRIPTOR_RANGE_TYPE>(range_type);
                p.ranges.push_back(range);
            }
            break;
        }
        case D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
            p.constants.ShaderRegister = b.word(body, &ok);
            p.constants.RegisterSpace = b.word(body + 4, &ok);
            p.constants.Num32BitValues = b.word(body + 8, &ok);
            break;
        default:
            p.descriptor.ShaderRegister = b.word(body, &ok);
            p.descriptor.RegisterSpace = b.word(body + 4, &ok);
            if (v11) {
                p.descriptor.Flags =
                    static_cast<D3D12_ROOT_DESCRIPTOR_FLAGS>(b.word(body + 8, &ok));
            }
            break;
        }
        if (!ok) {
            return false;
        }
        result.parameters.push_back(std::move(p));
    }
    for (uint32_t i = 0; i < sampler_count; ++i) {
        const uint64_t at = uint64_t{samplers_at} + uint64_t{i} * 52;
        D3D12_STATIC_SAMPLER_DESC s{};
        uint32_t words[13];
        for (uint32_t k = 0; k < 13; ++k) {
            words[k] = b.word(at + uint64_t{k} * 4, &ok);
        }
        if (!ok) {
            return false;
        }
        s.Filter = static_cast<D3D12_FILTER>(words[0]);
        s.AddressU = static_cast<D3D12_TEXTURE_ADDRESS_MODE>(words[1]);
        s.AddressV = static_cast<D3D12_TEXTURE_ADDRESS_MODE>(words[2]);
        s.AddressW = static_cast<D3D12_TEXTURE_ADDRESS_MODE>(words[3]);
        std::memcpy(&s.MipLODBias, &words[4], 4);
        s.MaxAnisotropy = words[5];
        s.ComparisonFunc = static_cast<D3D12_COMPARISON_FUNC>(words[6]);
        s.BorderColor = static_cast<D3D12_STATIC_BORDER_COLOR>(words[7]);
        std::memcpy(&s.MinLOD, &words[8], 4);
        std::memcpy(&s.MaxLOD, &words[9], 4);
        s.ShaderRegister = words[10];
        s.RegisterSpace = words[11];
        s.ShaderVisibility = static_cast<D3D12_SHADER_VISIBILITY>(words[12]);
        if (!valid_sampler(s)) {
            return false;
        }
        result.static_samplers.push_back(s);
    }
    if (!fits_in_64_dwords(result)) {
        return false;
    }
    *model = std::move(result);
    return true;
}

std::vector<unsigned char> serialize_microsoft(const RootSignatureModel& model, bool v11) {
    const size_t count = model.parameters.size();
    std::vector<uint32_t> w(6 + count * 3, 0);
    const auto here = [&w]() { return static_cast<uint32_t>(w.size() * 4); };
    w[0] = v11 ? 2U : 1U;
    w[1] = static_cast<uint32_t>(count);
    w[2] = 24;
    w[3] = static_cast<uint32_t>(model.static_samplers.size());
    w[5] = static_cast<uint32_t>(model.flags);
    for (size_t i = 0; i < count; ++i) {
        const RootParameter& p = model.parameters[i];
        w[6 + i * 3] = static_cast<uint32_t>(p.type);
        w[7 + i * 3] = static_cast<uint32_t>(p.visibility);
        w[8 + i * 3] = here();
        switch (p.type) {
        case D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE:
            w.push_back(static_cast<uint32_t>(p.ranges.size()));
            w.push_back(here() + 4);
            for (const D3D12_DESCRIPTOR_RANGE1& r : p.ranges) {
                w.push_back(static_cast<uint32_t>(r.RangeType));
                w.push_back(r.NumDescriptors);
                w.push_back(r.BaseShaderRegister);
                w.push_back(r.RegisterSpace);
                if (v11) {
                    w.push_back(static_cast<uint32_t>(r.Flags));
                }
                w.push_back(r.OffsetInDescriptorsFromTableStart);
            }
            break;
        case D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
            w.push_back(p.constants.ShaderRegister);
            w.push_back(p.constants.RegisterSpace);
            w.push_back(p.constants.Num32BitValues);
            break;
        default:
            w.push_back(p.descriptor.ShaderRegister);
            w.push_back(p.descriptor.RegisterSpace);
            if (v11) {
                w.push_back(static_cast<uint32_t>(p.descriptor.Flags));
            }
            break;
        }
    }
    w[4] = here();
    for (const D3D12_STATIC_SAMPLER_DESC& s : model.static_samplers) {
        uint32_t bias = 0;
        uint32_t min_lod = 0;
        uint32_t max_lod = 0;
        std::memcpy(&bias, &s.MipLODBias, 4);
        std::memcpy(&min_lod, &s.MinLOD, 4);
        std::memcpy(&max_lod, &s.MaxLOD, 4);
        w.push_back(static_cast<uint32_t>(s.Filter));
        w.push_back(static_cast<uint32_t>(s.AddressU));
        w.push_back(static_cast<uint32_t>(s.AddressV));
        w.push_back(static_cast<uint32_t>(s.AddressW));
        w.push_back(bias);
        w.push_back(s.MaxAnisotropy);
        w.push_back(static_cast<uint32_t>(s.ComparisonFunc));
        w.push_back(static_cast<uint32_t>(s.BorderColor));
        w.push_back(min_lod);
        w.push_back(max_lod);
        w.push_back(s.ShaderRegister);
        w.push_back(s.RegisterSpace);
        w.push_back(static_cast<uint32_t>(s.ShaderVisibility));
    }
    std::vector<unsigned char> bytes(w.size() * 4);
    std::memcpy(bytes.data(), w.data(), bytes.size());
    return bytes;
}

} // namespace me::d3d12

namespace {

bool valid_version(D3D_ROOT_SIGNATURE_VERSION v) {
    return v == D3D_ROOT_SIGNATURE_VERSION_1_0 || v == D3D_ROOT_SIGNATURE_VERSION_1_1;
}

// Writes Microsoft's serialized form, so tools that read blobs from Windows read these too.
HRESULT hand_out(const me::d3d12::RootSignatureModel& model, bool v11, ID3DBlob** blob) {
    *blob = new me::d3d12::Blob(me::d3d12::serialize_microsoft(model, v11));
    return S_OK;
}

} // namespace

HRESULT WINAPI D3D12SerializeRootSignature(const D3D12_ROOT_SIGNATURE_DESC* pRootSignature,
                                           D3D_ROOT_SIGNATURE_VERSION Version, ID3DBlob** ppBlob,
                                           ID3DBlob** ppErrorBlob) {
    if (ppErrorBlob != nullptr) {
        *ppErrorBlob = nullptr;
    }
    if (pRootSignature == nullptr || ppBlob == nullptr || !valid_version(Version)) {
        return E_INVALIDARG;
    }
    me::d3d12::RootSignatureModel model;
    if (!me::d3d12::model_from_desc(*pRootSignature, &model)) {
        return E_INVALIDARG;
    }
    return hand_out(model, Version == D3D_ROOT_SIGNATURE_VERSION_1_1, ppBlob);
}

HRESULT WINAPI
D3D12SerializeVersionedRootSignature(const D3D12_VERSIONED_ROOT_SIGNATURE_DESC* pRootSignature,
                                     ID3DBlob** ppBlob, ID3DBlob** ppErrorBlob) {
    if (ppErrorBlob != nullptr) {
        *ppErrorBlob = nullptr;
    }
    if (pRootSignature == nullptr || ppBlob == nullptr) {
        return E_INVALIDARG;
    }
    me::d3d12::RootSignatureModel model;
    switch (me::raw(pRootSignature->Version)) {
    case D3D_ROOT_SIGNATURE_VERSION_1_0:
        if (!me::d3d12::model_from_desc(pRootSignature->Desc_1_0, &model)) {
            return E_INVALIDARG;
        }
        return hand_out(model, false, ppBlob);
    case D3D_ROOT_SIGNATURE_VERSION_1_1:
        if (!me::d3d12::model_from_desc(pRootSignature->Desc_1_1, &model)) {
            return E_INVALIDARG;
        }
        return hand_out(model, true, ppBlob);
    default:
        return E_INVALIDARG;
    }
}

namespace {

// The descriptions a deserializer hands out. They point into this object, which keeps the arrays.
class RootDescs {
public:
    RootDescs(const me::d3d12::RootSignatureModel& model, bool from_v10)
        : model_(model), from_v10_(from_v10) {
        build_v10();
        build_v11();
    }
    RootDescs(const RootDescs&) = delete;
    RootDescs& operator=(const RootDescs&) = delete;

    const D3D12_VERSIONED_ROOT_SIGNATURE_DESC* at(D3D_ROOT_SIGNATURE_VERSION version) const {
        return version == D3D_ROOT_SIGNATURE_VERSION_1_0 ? &v10_ : &v11_;
    }
    const D3D12_VERSIONED_ROOT_SIGNATURE_DESC* original() const {
        return from_v10_ ? &v10_ : &v11_;
    }

private:
    void build_v10() {
        ranges10_.resize(model_.parameters.size());
        for (size_t i = 0; i < model_.parameters.size(); ++i) {
            const me::d3d12::RootParameter& p = model_.parameters[i];
            D3D12_ROOT_PARAMETER q{};
            q.ParameterType = p.type;
            q.ShaderVisibility = p.visibility;
            if (p.type == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
                for (const D3D12_DESCRIPTOR_RANGE1& r : p.ranges) {
                    ranges10_[i].push_back({r.RangeType, r.NumDescriptors, r.BaseShaderRegister,
                                            r.RegisterSpace, r.OffsetInDescriptorsFromTableStart});
                }
                q.DescriptorTable.NumDescriptorRanges = static_cast<UINT>(ranges10_[i].size());
                q.DescriptorTable.pDescriptorRanges = ranges10_[i].data();
            } else if (p.type == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
                q.Constants = p.constants;
            } else {
                q.Descriptor = {p.descriptor.ShaderRegister, p.descriptor.RegisterSpace};
            }
            params10_.push_back(q);
        }
        v10_.Version = D3D_ROOT_SIGNATURE_VERSION_1_0;
        v10_.Desc_1_0.NumParameters = static_cast<UINT>(params10_.size());
        v10_.Desc_1_0.pParameters = params10_.data();
        v10_.Desc_1_0.NumStaticSamplers = static_cast<UINT>(model_.static_samplers.size());
        v10_.Desc_1_0.pStaticSamplers = model_.static_samplers.data();
        v10_.Desc_1_0.Flags = model_.flags;
    }

    // A version 1.0 blob has no flags; its descriptors and data are volatile, as Direct3D 12
    // reports them when it converts.
    void build_v11() {
        ranges11_.resize(model_.parameters.size());
        for (size_t i = 0; i < model_.parameters.size(); ++i) {
            const me::d3d12::RootParameter& p = model_.parameters[i];
            D3D12_ROOT_PARAMETER1 q{};
            q.ParameterType = p.type;
            q.ShaderVisibility = p.visibility;
            if (p.type == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
                ranges11_[i] = p.ranges;
                if (from_v10_) {
                    for (D3D12_DESCRIPTOR_RANGE1& r : ranges11_[i]) {
                        uint32_t flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;
                        if (r.RangeType != D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER) {
                            flags |= D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
                        }
                        std::memcpy(&r.Flags, &flags, sizeof flags);
                    }
                }
                q.DescriptorTable.NumDescriptorRanges = static_cast<UINT>(ranges11_[i].size());
                q.DescriptorTable.pDescriptorRanges = ranges11_[i].data();
            } else if (p.type == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
                q.Constants = p.constants;
            } else {
                q.Descriptor = p.descriptor;
                if (from_v10_) {
                    q.Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
                }
            }
            params11_.push_back(q);
        }
        v11_.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
        v11_.Desc_1_1.NumParameters = static_cast<UINT>(params11_.size());
        v11_.Desc_1_1.pParameters = params11_.data();
        v11_.Desc_1_1.NumStaticSamplers = static_cast<UINT>(model_.static_samplers.size());
        v11_.Desc_1_1.pStaticSamplers = model_.static_samplers.data();
        v11_.Desc_1_1.Flags = model_.flags;
    }

    me::d3d12::RootSignatureModel model_;
    bool from_v10_;
    std::vector<D3D12_ROOT_PARAMETER> params10_;
    std::vector<D3D12_ROOT_PARAMETER1> params11_;
    std::vector<std::vector<D3D12_DESCRIPTOR_RANGE>> ranges10_;
    std::vector<std::vector<D3D12_DESCRIPTOR_RANGE1>> ranges11_;
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC v10_{};
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC v11_{};
};

class RootDeserializer final : public ID3D12RootSignatureDeserializer {
public:
    explicit RootDeserializer(const me::d3d12::RootSignatureModel& model) : descs_(model, true) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr) {
            return E_POINTER;
        }
        if (me::same_iid(riid, IID_IUnknown) ||
            me::same_iid(riid, IID_ID3D12RootSignatureDeserializer)) {
            AddRef();
            *ppvObject = static_cast<ID3D12RootSignatureDeserializer*>(this);
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return refs_.add();
    }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG remaining = refs_.release();
        if (remaining == 0) {
            delete this;
        }
        return remaining;
    }
    const D3D12_ROOT_SIGNATURE_DESC* STDMETHODCALLTYPE GetRootSignatureDesc() override {
        return &descs_.at(D3D_ROOT_SIGNATURE_VERSION_1_0)->Desc_1_0;
    }

private:
    ~RootDeserializer() = default;

    me::RefCount refs_;
    RootDescs descs_;
};

class VersionedRootDeserializer final : public ID3D12VersionedRootSignatureDeserializer {
public:
    VersionedRootDeserializer(const me::d3d12::RootSignatureModel& model, bool from_v10)
        : descs_(model, from_v10) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr) {
            return E_POINTER;
        }
        if (me::same_iid(riid, IID_IUnknown) ||
            me::same_iid(riid, IID_ID3D12VersionedRootSignatureDeserializer)) {
            AddRef();
            *ppvObject = static_cast<ID3D12VersionedRootSignatureDeserializer*>(this);
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return refs_.add();
    }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG remaining = refs_.release();
        if (remaining == 0) {
            delete this;
        }
        return remaining;
    }
    HRESULT STDMETHODCALLTYPE
    GetRootSignatureDescAtVersion(D3D_ROOT_SIGNATURE_VERSION convertToVersion,
                                  const D3D12_VERSIONED_ROOT_SIGNATURE_DESC** ppDesc) override {
        if (ppDesc == nullptr || !valid_version(convertToVersion)) {
            return E_INVALIDARG;
        }
        *ppDesc = descs_.at(convertToVersion);
        return S_OK;
    }
    const D3D12_VERSIONED_ROOT_SIGNATURE_DESC* STDMETHODCALLTYPE
    GetUnconvertedRootSignatureDesc() override {
        return descs_.original();
    }

private:
    ~VersionedRootDeserializer() = default;

    me::RefCount refs_;
    RootDescs descs_;
};

// Reads the blob, which is Microsoft's form (what D3D12SerializeRootSignature writes and what
// the shader compiler stores) or this library's own older one.
bool read_blob(LPCVOID data, SIZE_T size, me::d3d12::RootSignatureModel* model, bool* from_v10) {
    if (data == nullptr || size < 4) {
        return false;
    }
    if (me::d3d12::deserialize_microsoft(data, size, model)) {
        uint32_t version = 0;
        std::memcpy(&version, data, 4);
        *from_v10 = version == 1;
        return true;
    }
    *from_v10 = true;
    return me::d3d12::deserialize(data, size, model);
}

} // namespace

HRESULT WINAPI D3D12CreateRootSignatureDeserializer(LPCVOID pSrcData, SIZE_T SrcDataSizeInBytes,
                                                    REFIID pRootSignatureDeserializerInterface,
                                                    void** ppRootSignatureDeserializer) {
    if (ppRootSignatureDeserializer == nullptr) {
        return E_INVALIDARG;
    }
    *ppRootSignatureDeserializer = nullptr;
    me::d3d12::RootSignatureModel model;
    bool from_v10 = false;
    if (!read_blob(pSrcData, SrcDataSizeInBytes, &model, &from_v10)) {
        return E_INVALIDARG;
    }
    auto* object = new RootDeserializer(model);
    const HRESULT hr =
        object->QueryInterface(pRootSignatureDeserializerInterface, ppRootSignatureDeserializer);
    object->Release();
    return hr;
}

HRESULT WINAPI D3D12CreateVersionedRootSignatureDeserializer(
    LPCVOID pSrcData, SIZE_T SrcDataSizeInBytes, REFIID pRootSignatureDeserializerInterface,
    void** ppRootSignatureDeserializer) {
    if (ppRootSignatureDeserializer == nullptr) {
        return E_INVALIDARG;
    }
    *ppRootSignatureDeserializer = nullptr;
    me::d3d12::RootSignatureModel model;
    bool from_v10 = false;
    if (!read_blob(pSrcData, SrcDataSizeInBytes, &model, &from_v10)) {
        return E_INVALIDARG;
    }
    auto* object = new VersionedRootDeserializer(model, from_v10);
    const HRESULT hr =
        object->QueryInterface(pRootSignatureDeserializerInterface, ppRootSignatureDeserializer);
    object->Release();
    return hr;
}
