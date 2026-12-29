#include <cstring>
#include <memory>

#include "check.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

namespace {

template <typename T> HRESULT ask(ID3D12Device* device, D3D12_FEATURE feature, T* data) {
    return device->CheckFeatureSupport(feature, data, sizeof(T));
}

// The test plays a program that asks about things that do not exist, so the sanitizer is told not
// to object to the values it builds.
template <typename T> __attribute__((no_sanitize("enum"))) T made(uint32_t bits) {
    T out;
    std::memcpy(&out, &bits, sizeof out);
    return out;
}

} // namespace

void test_feature_queries() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);

    D3D12_FEATURE_DATA_D3D12_OPTIONS1 one{};
    CHECK(ask(device, D3D12_FEATURE_D3D12_OPTIONS1, &one) == S_OK);
    CHECK(one.WaveOps == TRUE && one.WaveLaneCountMin == 32 && one.WaveLaneCountMax == 32 &&
          one.Int64ShaderOps == FALSE && one.ExpandedComputeResourceStates == TRUE);
    D3D12_FEATURE_DATA_D3D12_OPTIONS2 two{};
    two.DepthBoundsTestSupported = TRUE;
    CHECK(ask(device, D3D12_FEATURE_D3D12_OPTIONS2, &two) == S_OK);
    CHECK(two.DepthBoundsTestSupported == FALSE);
    // The shading rate of a draw is taken and ignored: tier 1, and nothing of the tier 2 kind.
    D3D12_FEATURE_DATA_D3D12_OPTIONS6 six{};
    CHECK(ask(device, D3D12_FEATURE_D3D12_OPTIONS6, &six) == S_OK);
    CHECK(six.VariableShadingRateTier == D3D12_VARIABLE_SHADING_RATE_TIER_1 &&
          six.AdditionalShadingRatesSupported == FALSE && six.ShadingRateImageTileSize == 0);
    D3D12_FEATURE_DATA_D3D12_OPTIONS3 three{};
    CHECK(ask(device, D3D12_FEATURE_D3D12_OPTIONS3, &three) == S_OK);
    CHECK(three.CastingFullyTypedFormatSupported == TRUE &&
          three.ViewInstancingTier == D3D12_VIEW_INSTANCING_TIER_1 &&
          (static_cast<uint32_t>(three.WriteBufferImmediateSupportFlags) &
           D3D12_COMMAND_LIST_SUPPORT_FLAG_DIRECT) != 0);

    // The shader model: asking from the top finds the highest, and what is not a model is refused.
    D3D12_FEATURE_DATA_SHADER_MODEL model{};
    model.HighestShaderModel = D3D_SHADER_MODEL_6_9;
    CHECK(ask(device, D3D12_FEATURE_SHADER_MODEL, &model) == S_OK);
    CHECK(model.HighestShaderModel == D3D_SHADER_MODEL_6_6);
    model.HighestShaderModel = D3D_SHADER_MODEL_6_0;
    CHECK(ask(device, D3D12_FEATURE_SHADER_MODEL, &model) == S_OK);
    CHECK(model.HighestShaderModel == D3D_SHADER_MODEL_6_0);
    model.HighestShaderModel = D3D_SHADER_MODEL_5_1;
    CHECK(ask(device, D3D12_FEATURE_SHADER_MODEL, &model) == S_OK);
    model.HighestShaderModel = made<D3D_SHADER_MODEL>(0x70);
    CHECK(ask(device, D3D12_FEATURE_SHADER_MODEL, &model) == E_INVALIDARG);
    model.HighestShaderModel = made<D3D_SHADER_MODEL>(0x10);
    CHECK(ask(device, D3D12_FEATURE_SHADER_MODEL, &model) == E_INVALIDARG);

    // Feature levels: the highest asked about that this device gives.
    const D3D_FEATURE_LEVEL wanted[] = {D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0,
                                        D3D_FEATURE_LEVEL_11_0};
    D3D12_FEATURE_DATA_FEATURE_LEVELS levels{3, wanted, D3D_FEATURE_LEVEL_1_0_CORE};
    CHECK(ask(device, D3D12_FEATURE_FEATURE_LEVELS, &levels) == S_OK);
    CHECK(levels.MaxSupportedFeatureLevel == D3D_FEATURE_LEVEL_12_0);
    const D3D_FEATURE_LEVEL above[] = {D3D_FEATURE_LEVEL_12_1};
    levels = {1, above, D3D_FEATURE_LEVEL_1_0_CORE};
    CHECK(ask(device, D3D12_FEATURE_FEATURE_LEVELS, &levels) == E_INVALIDARG);
    levels = {0, wanted, D3D_FEATURE_LEVEL_1_0_CORE};
    CHECK(ask(device, D3D12_FEATURE_FEATURE_LEVELS, &levels) == E_INVALIDARG);
    levels = {1, nullptr, D3D_FEATURE_LEVEL_1_0_CORE};
    CHECK(ask(device, D3D12_FEATURE_FEATURE_LEVELS, &levels) == E_INVALIDARG);

    D3D12_FEATURE_DATA_ARCHITECTURE1 architecture{};
    CHECK(ask(device, D3D12_FEATURE_ARCHITECTURE1, &architecture) == S_OK);
    CHECK(architecture.UMA == TRUE && architecture.CacheCoherentUMA == TRUE &&
          architecture.TileBasedRenderer == TRUE);
    architecture.NodeIndex = 1;
    CHECK(ask(device, D3D12_FEATURE_ARCHITECTURE1, &architecture) == E_INVALIDARG);
    D3D12_FEATURE_DATA_ARCHITECTURE architecture0{};
    CHECK(ask(device, D3D12_FEATURE_ARCHITECTURE, &architecture0) == S_OK && architecture0.UMA);

    D3D12_FEATURE_DATA_GPU_VIRTUAL_ADDRESS_SUPPORT address{};
    CHECK(ask(device, D3D12_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT, &address) == S_OK);
    CHECK(address.MaxGPUVirtualAddressBitsPerResource == 40);
    D3D12_FEATURE_DATA_ROOT_SIGNATURE root{};
    root.HighestVersion = D3D_ROOT_SIGNATURE_VERSION_1_1;
    CHECK(ask(device, D3D12_FEATURE_ROOT_SIGNATURE, &root) == S_OK);
    CHECK(root.HighestVersion == D3D_ROOT_SIGNATURE_VERSION_1_1);
    root.HighestVersion = D3D_ROOT_SIGNATURE_VERSION_1_0;
    CHECK(ask(device, D3D12_FEATURE_ROOT_SIGNATURE, &root) == S_OK);
    CHECK(root.HighestVersion == D3D_ROOT_SIGNATURE_VERSION_1_0);
    root.HighestVersion = made<D3D_ROOT_SIGNATURE_VERSION>(7);
    CHECK(ask(device, D3D12_FEATURE_ROOT_SIGNATURE, &root) == E_INVALIDARG);
    D3D12_FEATURE_DATA_EXISTING_HEAPS heaps{TRUE};
    CHECK(ask(device, D3D12_FEATURE_EXISTING_HEAPS, &heaps) == S_OK && heaps.Supported == FALSE);

    D3D12_FEATURE_DATA_FORMAT_INFO info{DXGI_FORMAT_R8G8B8A8_UNORM, 0};
    CHECK(ask(device, D3D12_FEATURE_FORMAT_INFO, &info) == S_OK && info.PlaneCount == 1);
    D3D12_FEATURE_DATA_CROSS_NODE cross{};
    CHECK(ask(device, D3D12_FEATURE_CROSS_NODE, &cross) == S_OK &&
          cross.SharingTier == D3D12_CROSS_NODE_SHARING_TIER_NOT_SUPPORTED);

    // A wrong size, no buffer, or a query that does not exist.
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &one, sizeof(one) - 1) ==
          E_INVALIDARG);
    CHECK(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, nullptr, sizeof(model)) ==
          E_INVALIDARG);
    int unused = 0;
    CHECK(device->CheckFeatureSupport(made<D3D12_FEATURE>(999), &unused, sizeof(unused)) ==
          E_INVALIDARG);
    D3D12_FEATURE_DATA_SERIALIZATION serial{};
    CHECK(ask(device, D3D12_FEATURE_SERIALIZATION, &serial) == S_OK &&
          serial.HeapSerializationTier == D3D12_HEAP_SERIALIZATION_TIER_0);
    serial.NodeIndex = 1;
    CHECK(ask(device, D3D12_FEATURE_SERIALIZATION, &serial) == E_INVALIDARG);
    D3D12_FEATURE_DATA_DISPLAYABLE displayable{TRUE, {}};
    CHECK(ask(device, D3D12_FEATURE_DISPLAYABLE, &displayable) == S_OK &&
          displayable.DisplayableTexture == FALSE);
    D3D12_FEATURE_DATA_PROTECTED_RESOURCE_SESSION_TYPE_COUNT types{0, 5};
    CHECK(ask(device, D3D12_FEATURE_PROTECTED_RESOURCE_SESSION_TYPE_COUNT, &types) == S_OK &&
          types.Count == 0);
    device->Release();
}
