#pragma once

#include <vector>

#include "core/refcount.h"
#include "d3d12/api.h"

namespace me::d3d12 {

// ID3DBlob over an owned byte buffer.
class Blob final : public ID3DBlob {
public:
    explicit Blob(std::vector<unsigned char> bytes) : bytes_(std::move(bytes)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override {
        return refs_.add();
    }
    ULONG STDMETHODCALLTYPE Release() override;
    LPVOID STDMETHODCALLTYPE GetBufferPointer() override {
        return bytes_.data();
    }
    SIZE_T STDMETHODCALLTYPE GetBufferSize() override {
        return bytes_.size();
    }

private:
    ~Blob() = default;

    RefCount refs_;
    std::vector<unsigned char> bytes_;
};

} // namespace me::d3d12
