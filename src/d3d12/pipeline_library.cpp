#include "d3d12/pipeline_library.h"

#include <cstring>
#include <vector>

#include "core/raw.h"
#include "d3d12/blob.h"
#include "d3d12/objects.h"

namespace me::d3d12 {

namespace {

constexpr char kBlobMark[4] = {'M', 'E', 'P', 'S'};
constexpr char kLibraryMark[4] = {'M', 'E', 'P', 'L'};
constexpr HRESULT kDriverVersionMismatch = static_cast<HRESULT>(0x887E0002);

struct Hash {
    uint64_t value = 0xcbf29ce484222325ULL; // FNV-1a
    void bytes(const void* data, size_t size) {
        const auto* p = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < size; ++i) {
            value = (value ^ p[i]) * 0x100000001b3ULL;
        }
    }
    void number(uint64_t n) {
        bytes(&n, sizeof n);
    }
    void shader(const D3D12_SHADER_BYTECODE& code) {
        number(code.BytecodeLength);
        if (code.pShaderBytecode != nullptr) {
            bytes(code.pShaderBytecode, code.BytecodeLength);
        }
    }
};

// The names a program gives are wide strings, two or four bytes a letter.
std::u16string name_of(LPCWSTR name) {
    std::u16string out;
    for (; *name != 0; ++name) {
        out.push_back(static_cast<char16_t>(*name));
    }
    return out;
}

template <typename T> void put(std::string* out, T value) {
    out->append(reinterpret_cast<const char*>(&value), sizeof value);
}

template <typename T> bool take(const unsigned char*& at, const unsigned char* end, T* value) {
    if (static_cast<size_t>(end - at) < sizeof *value) {
        return false;
    }
    std::memcpy(value, at, sizeof *value);
    at += sizeof *value;
    return true;
}

} // namespace

uint64_t pipeline_key(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc) {
    Hash hash;
    hash.shader(desc.VS);
    hash.shader(desc.PS);
    hash.shader(desc.DS);
    hash.shader(desc.HS);
    hash.shader(desc.GS);
    hash.number(raw(desc.PrimitiveTopologyType));
    hash.number(desc.NumRenderTargets);
    for (UINT i = 0; i < desc.NumRenderTargets && i < 8; ++i) {
        hash.number(raw(desc.RTVFormats[i]));
    }
    hash.number(raw(desc.DSVFormat));
    hash.number(desc.SampleDesc.Count);
    const D3D12_INPUT_LAYOUT_DESC& layout = desc.InputLayout;
    for (UINT i = 0; i < layout.NumElements && layout.pInputElementDescs != nullptr; ++i) {
        const D3D12_INPUT_ELEMENT_DESC& element = layout.pInputElementDescs[i];
        if (element.SemanticName != nullptr) {
            hash.bytes(element.SemanticName, std::strlen(element.SemanticName) + 1);
        }
        hash.number(element.SemanticIndex);
        hash.number(raw(element.Format));
        hash.number(element.InputSlot);
        hash.number(element.AlignedByteOffset);
        hash.number(raw(element.InputSlotClass));
        hash.number(element.InstanceDataStepRate);
    }
    return hash.value;
}

uint64_t pipeline_key(const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc) {
    Hash hash;
    hash.shader(desc.CS);
    return hash.value;
}

HRESULT check_cached_pso(const D3D12_CACHED_PIPELINE_STATE& cached, uint64_t key) {
    if (cached.CachedBlobSizeInBytes == 0) {
        return S_OK;
    }
    uint64_t stored = 0;
    if (cached.pCachedBlob == nullptr ||
        cached.CachedBlobSizeInBytes != sizeof kBlobMark + sizeof stored ||
        std::memcmp(cached.pCachedBlob, kBlobMark, sizeof kBlobMark) != 0) {
        return kDriverVersionMismatch;
    }
    std::memcpy(&stored, static_cast<const char*>(cached.pCachedBlob) + sizeof kBlobMark,
                sizeof stored);
    return stored == key ? S_OK : E_INVALIDARG;
}

HRESULT make_cached_blob(uint64_t key, ID3DBlob** out) {
    if (out == nullptr) {
        return E_INVALIDARG;
    }
    std::vector<unsigned char> bytes(sizeof kBlobMark + sizeof key);
    std::memcpy(bytes.data(), kBlobMark, sizeof kBlobMark);
    std::memcpy(bytes.data() + sizeof kBlobMark, &key, sizeof key);
    *out = new Blob(std::move(bytes));
    return S_OK;
}

HRESULT PipelineState::GetCachedBlob(ID3DBlob** ppBlob) {
    return make_cached_blob(traits_.key, ppBlob);
}

bool PipelineLibrary::read(const void* blob, SIZE_T length) {
    const auto* at = static_cast<const unsigned char*>(blob);
    const unsigned char* end = at + length;
    char mark[4] = {};
    uint32_t count = 0;
    if (!take(at, end, &mark) || std::memcmp(mark, kLibraryMark, sizeof mark) != 0 ||
        !take(at, end, &count)) {
        return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t letters = 0;
        if (!take(at, end, &letters) || letters > static_cast<size_t>(end - at) / 2) {
            return false;
        }
        std::u16string name(letters, u'\0');
        std::memcpy(name.data(), at, size_t{letters} * 2);
        at += size_t{letters} * 2;
        uint64_t key = 0;
        if (!take(at, end, &key)) {
            return false;
        }
        names_[std::move(name)] = key;
    }
    return true;
}

std::string PipelineLibrary::serialized() {
    std::string out(kLibraryMark, sizeof kLibraryMark);
    put(&out, static_cast<uint32_t>(names_.size()));
    for (const auto& [name, key] : names_) {
        put(&out, static_cast<uint32_t>(name.size()));
        out.append(reinterpret_cast<const char*>(name.data()), name.size() * 2);
        put(&out, key);
    }
    return out;
}

SIZE_T PipelineLibrary::GetSerializedSize() {
    const std::lock_guard lock(mutex_);
    return serialized().size();
}

HRESULT PipelineLibrary::Serialize(void* pData, SIZE_T DataSizeInBytes) {
    const std::lock_guard lock(mutex_);
    const std::string bytes = serialized();
    if (pData == nullptr || DataSizeInBytes < bytes.size()) {
        return E_INVALIDARG;
    }
    std::memcpy(pData, bytes.data(), bytes.size());
    return S_OK;
}

HRESULT PipelineLibrary::StorePipeline(LPCWSTR pName, ID3D12PipelineState* pPipeline) {
    auto* pipeline = dynamic_cast<PipelineState*>(pPipeline);
    if (pName == nullptr || pipeline == nullptr) {
        return E_INVALIDARG;
    }
    const std::lock_guard lock(mutex_);
    return names_.emplace(name_of(pName), pipeline->traits().key).second ? S_OK : E_INVALIDARG;
}

bool PipelineLibrary::find(LPCWSTR name, uint64_t* key) {
    if (name == nullptr) {
        return false;
    }
    const std::lock_guard lock(mutex_);
    const auto found = names_.find(name_of(name));
    if (found == names_.end()) {
        return false;
    }
    *key = found->second;
    return true;
}

HRESULT PipelineLibrary::finish(HRESULT made, ID3D12PipelineState* pipeline, uint64_t key,
                                REFIID riid, void** out) {
    if (FAILED(made) || pipeline == nullptr) {
        return made;
    }
    auto* state = dynamic_cast<PipelineState*>(pipeline);
    const HRESULT result = state != nullptr && state->traits().key == key
                               ? pipeline->QueryInterface(riid, out)
                               : E_INVALIDARG;
    pipeline->Release();
    return result;
}

HRESULT PipelineLibrary::LoadGraphicsPipeline(LPCWSTR pName,
                                              const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc,
                                              REFIID riid, void** ppPipelineState) {
    uint64_t key = 0;
    if (ppPipelineState == nullptr || !find(pName, &key)) {
        return E_INVALIDARG;
    }
    ID3D12PipelineState* made = nullptr;
    const HRESULT hr = device().CreateGraphicsPipelineState(pDesc, IID_PPV_ARGS(&made));
    return finish(hr, made, key, riid, ppPipelineState);
}

HRESULT PipelineLibrary::LoadComputePipeline(LPCWSTR pName,
                                             const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc,
                                             REFIID riid, void** ppPipelineState) {
    uint64_t key = 0;
    if (ppPipelineState == nullptr || !find(pName, &key)) {
        return E_INVALIDARG;
    }
    ID3D12PipelineState* made = nullptr;
    const HRESULT hr = device().CreateComputePipelineState(pDesc, IID_PPV_ARGS(&made));
    return finish(hr, made, key, riid, ppPipelineState);
}

HRESULT PipelineLibrary::LoadPipeline(LPCWSTR pName, const D3D12_PIPELINE_STATE_STREAM_DESC* pDesc,
                                      REFIID riid, void** ppPipelineState) {
    uint64_t key = 0;
    if (ppPipelineState == nullptr || !find(pName, &key)) {
        return E_INVALIDARG;
    }
    ID3D12PipelineState* made = nullptr;
    const HRESULT hr = device().CreatePipelineState(pDesc, IID_PPV_ARGS(&made));
    return finish(hr, made, key, riid, ppPipelineState);
}

} // namespace me::d3d12
