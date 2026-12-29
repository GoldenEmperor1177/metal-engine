// CheckFeatureSupport answers for the device options and for single formats.
#include <cstring>
#include <memory>

#include "check.h"
#include "d3d12/device.h"
#include "fake_gpu.h"
#include "shader/translate.h"
#include "tests.h"
#include "typedload_shaders.h"

namespace {

uint32_t support1_of(ID3D12Device* device, DXGI_FORMAT format, uint32_t* support2) {
    D3D12_FEATURE_DATA_FORMAT_SUPPORT data{};
    data.Format = format;
    device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &data, sizeof(data));
    *support2 = static_cast<uint32_t>(data.Support2);
    return static_cast<uint32_t>(data.Support1);
}

} // namespace

void test_feature_support() {
    // A shader that loads says so, and converts again to take the view as packed words.
    me::shader::Translation plain;
    std::string error;
    CHECK(me::shader::dxil_to_msl(kLoadColorCS, kLoadColorCSSize, me::shader::Stage::Compute, {},
                                  {}, &plain, &error));
    CHECK(plain.uav_loads == 1);
    CHECK(plain.msl.find("spvLoadR11G11B10") == std::string::npos);
    me::shader::Translation packed;
    CHECK(me::shader::dxil_to_msl(kLoadColorCS, kLoadColorCSSize, me::shader::Stage::Compute, {},
                                  {}, &packed, &error, 1));
    CHECK(packed.msl.find("texture2d<uint, access::read_write>") != std::string::npos);
    CHECK(packed.msl.find("spvLoadR11G11B10(") != std::string::npos);
    CHECK(packed.msl.find(".write(spvPackR11G11B10(") != std::string::npos);
    CHECK(packed.msl.find("inline uint4 spvPackR11G11B10") != std::string::npos);

    auto gpu = std::make_shared<FakeGpu>("fake", 1);
    fake_gpus().assign({gpu});
    fake_log() = {};
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);

    // Options: what the struct held before the query does not survive it.
    D3D12_FEATURE_DATA_D3D12_OPTIONS options;
    std::memset(&options, 0xAB, sizeof(options));
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)) ==
          S_OK);
    CHECK(options.TypedUAVLoadAdditionalFormats == TRUE);
    CHECK(options.ResourceBindingTier == D3D12_RESOURCE_BINDING_TIER_1);
    CHECK(options.ResourceHeapTier == D3D12_RESOURCE_HEAP_TIER_1);
    CHECK(options.DoublePrecisionFloatShaderOps == FALSE && options.ROVsSupported == FALSE);
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options) - 1) ==
          E_INVALIDARG);
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, nullptr, sizeof(options)) ==
          E_INVALIDARG);

    // A format with typed loads: everything a plain color format can do.
    uint32_t second = 0;
    uint32_t first = support1_of(device, DXGI_FORMAT_R16G16B16A16_FLOAT, &second);
    CHECK((first & D3D12_FORMAT_SUPPORT1_RENDER_TARGET) != 0);
    CHECK((first & D3D12_FORMAT_SUPPORT1_BLENDABLE) != 0);
    CHECK((first & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE) != 0);
    CHECK((first & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) != 0);
    CHECK((first & D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL) == 0);
    CHECK((second & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0);
    CHECK((second & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) != 0);

    // R11G11B10 loads are built from R32 ones; other formats Metal leaves out have none.
    support1_of(device, DXGI_FORMAT_R11G11B10_FLOAT, &second);
    CHECK((second & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0);
    support1_of(device, DXGI_FORMAT_R16G16_FLOAT, &second);
    CHECK((second & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) != 0);
    CHECK((second & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) == 0);

    // Integer, sRGB, compressed, depth and typeless formats each leave things out.
    first = support1_of(device, DXGI_FORMAT_R32_UINT, &second);
    CHECK((first & D3D12_FORMAT_SUPPORT1_IA_INDEX_BUFFER) != 0);
    CHECK(
        (first & (uint32_t{D3D12_FORMAT_SUPPORT1_BLENDABLE} | D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE |
                  D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RESOLVE)) == 0);
    first = support1_of(device, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, &second);
    CHECK((first & D3D12_FORMAT_SUPPORT1_RENDER_TARGET) != 0 && second == 0);
    first = support1_of(device, DXGI_FORMAT_BC7_UNORM, &second);
    CHECK((first & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE) != 0 && second == 0);
    CHECK((first &
           (uint32_t{D3D12_FORMAT_SUPPORT1_RENDER_TARGET} | D3D12_FORMAT_SUPPORT1_BUFFER)) == 0);
    first = support1_of(device, DXGI_FORMAT_D32_FLOAT, &second);
    CHECK((first & D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL) != 0 && second == 0);
    CHECK((first & D3D12_FORMAT_SUPPORT1_RENDER_TARGET) == 0);
    first = support1_of(device, DXGI_FORMAT_R8G8B8A8_TYPELESS, &second);
    CHECK((first & D3D12_FORMAT_SUPPORT1_TEXTURE2D) != 0 && second == 0);
    CHECK((first & D3D12_FORMAT_SUPPORT1_RENDER_TARGET) == 0);

    // A format nobody knows.
    D3D12_FEATURE_DATA_FORMAT_SUPPORT unknown{};
    unknown.Format = DXGI_FORMAT_UNKNOWN;
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &unknown, sizeof(unknown)) ==
          E_FAIL);
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &unknown,
                                      sizeof(unknown) - 1) == E_INVALIDARG);

    // A GPU with only the first read-write tier loads the R32 formats alone.
    gpu->tier = 1;
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)) ==
          S_OK);
    CHECK(options.TypedUAVLoadAdditionalFormats == FALSE);
    support1_of(device, DXGI_FORMAT_R16G16B16A16_FLOAT, &second);
    CHECK((second & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) == 0);
    support1_of(device, DXGI_FORMAT_R32_FLOAT, &second);
    CHECK((second & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0);

    device->Release();
    fake_gpus().clear();
}
