#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <string>

#include "d3d12/child.h"

namespace me::d3d12 {

// A number for what a pipeline was made from: its shaders, target formats, topology, sample
// count and input layout. It names a pipeline across runs of a program.
uint64_t pipeline_key(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc);
uint64_t pipeline_key(const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc);

// What GetCachedBlob hands out and CachedPSO gives back: a mark and the key.
HRESULT check_cached_pso(const D3D12_CACHED_PIPELINE_STATE& cached, uint64_t key);
HRESULT make_cached_blob(uint64_t key, ID3DBlob** out);

// A pipeline library keeps the names of pipelines and the keys of what they were made from. The
// compiled code is not in it: loading a pipeline makes it again from the description, which Metal's
// own shader cache makes quick.
class PipelineLibrary final : public Child<ID3D12PipelineLibrary1> {
public:
    explicit PipelineLibrary(Device* device) : Child(device, IID_ID3D12PipelineLibrary1) {}

    // False for bytes Serialize did not write.
    bool read(const void* blob, SIZE_T length);

    HRESULT STDMETHODCALLTYPE StorePipeline(LPCWSTR pName, ID3D12PipelineState* pPipeline) override;
    HRESULT STDMETHODCALLTYPE LoadGraphicsPipeline(LPCWSTR pName,
                                                   const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc,
                                                   REFIID riid, void** ppPipelineState) override;
    HRESULT STDMETHODCALLTYPE LoadComputePipeline(LPCWSTR pName,
                                                  const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc,
                                                  REFIID riid, void** ppPipelineState) override;
    HRESULT STDMETHODCALLTYPE LoadPipeline(LPCWSTR pName,
                                           const D3D12_PIPELINE_STATE_STREAM_DESC* pDesc,
                                           REFIID riid, void** ppPipelineState) override;
    SIZE_T STDMETHODCALLTYPE GetSerializedSize() override;
    HRESULT STDMETHODCALLTYPE Serialize(void* pData, SIZE_T DataSizeInBytes) override;

private:
    bool matches_extra(REFIID riid) const override {
        return same_iid(riid, IID_ID3D12PipelineLibrary);
    }
    // Whether a name is stored, and with which key.
    bool find(LPCWSTR name, uint64_t* key);
    // Hands the pipeline out if it was made from what was stored under the name.
    HRESULT finish(HRESULT made, ID3D12PipelineState* pipeline, uint64_t key, REFIID riid,
                   void** out);
    std::string serialized(); // with mutex_ held

    std::mutex mutex_;
    std::map<std::u16string, uint64_t> names_;
};

} // namespace me::d3d12
