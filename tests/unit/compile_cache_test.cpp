#include <dxgi1_4.h>

#include <atomic>
#include <memory>
#include <thread>
#include <vector>

#include "check.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "shader/translate.h"
#include "tests.h"
#include "triangle_shaders.h"

namespace {

D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline_of(ID3D12RootSignature* root,
                                               const D3D12_INPUT_ELEMENT_DESC* layout, bool alpha) {
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = root;
    desc.VS = {kTriangleVS, kTriangleVSSize};
    desc.PS = {kTrianglePS, kTrianglePSSize};
    desc.InputLayout = {layout, 2};
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    desc.BlendState.RenderTarget[0].BlendEnable = alpha ? TRUE : FALSE;
    desc.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_SRC_ALPHA;
    desc.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    desc.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
    desc.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
    desc.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ZERO;
    desc.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
    desc.SampleMask = UINT_MAX;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    return desc;
}

} // namespace

void test_compile_cache() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);

    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ID3DBlob* blob = nullptr;
    ID3DBlob* errors = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &errors) ==
          S_OK);
    ID3D12RootSignature* root = nullptr;
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)) == S_OK);
    blob->Release();

    const D3D12_INPUT_ELEMENT_DESC layout[2] = {{"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0,
                                                 D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                                                {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 8,
                                                 D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};

    // A second pipeline from the same shaders converts nothing: both come from the cache.
    me::shader::clear_translation_cache();
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC plain = pipeline_of(root, layout, false);
    ID3D12PipelineState* first = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&plain, IID_PPV_ARGS(&first)) == S_OK);
    const me::shader::CacheStats after_first = me::shader::translation_cache_stats();
    CHECK(after_first.hits == 0 && after_first.misses == 2 && after_first.entries == 2);
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC blended = pipeline_of(root, layout, true);
    ID3D12PipelineState* second = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&blended, IID_PPV_ARGS(&second)) == S_OK);
    const me::shader::CacheStats after_second = me::shader::translation_cache_stats();
    CHECK(after_second.hits == 2 && after_second.misses == 2 && after_second.entries == 2);

    // A different input layout changes the vertex shader's result, so it is a different entry.
    const D3D12_INPUT_ELEMENT_DESC shifted[2] = {{"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0,
                                                  D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
                                                 {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 16,
                                                  D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC other = pipeline_of(root, shifted, false);
    ID3D12PipelineState* third = nullptr;
    CHECK(device->CreateGraphicsPipelineState(&other, IID_PPV_ARGS(&third)) == S_OK);
    const me::shader::CacheStats after_third = me::shader::translation_cache_stats();
    CHECK(after_third.entries == 3 && after_third.hits == 3);

    // A damaged shader still fails the same way, every time, and leaves nothing in the cache.
    // Cut short, it cannot be a whole shader.
    const std::vector<unsigned char> broken(kTriangleVS, kTriangleVS + kTriangleVSSize / 3);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC bad = pipeline_of(root, layout, false);
    bad.VS = {broken.data(), broken.size()};
    const size_t before = me::shader::translation_cache_stats().entries;
    for (int i = 0; i < 3; ++i) {
        ID3D12PipelineState* none = nullptr;
        CHECK(device->CreateGraphicsPipelineState(&bad, IID_PPV_ARGS(&none)) != S_OK);
        CHECK(none == nullptr);
    }
    CHECK(me::shader::translation_cache_stats().entries == before);

    // Many threads build pipelines from the same shaders at once.
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    threads.reserve(8);
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < 20; ++i) {
                const D3D12_GRAPHICS_PIPELINE_STATE_DESC d = pipeline_of(root, layout, (i + t) % 2);
                ID3D12PipelineState* state = nullptr;
                if (device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&state)) != S_OK ||
                    state == nullptr) {
                    ++failures;
                } else {
                    state->Release();
                }
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    CHECK(failures == 0);

    first->Release();
    second->Release();
    third->Release();
    root->Release();
    device->Release();
}
