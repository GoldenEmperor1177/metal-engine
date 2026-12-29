#include <dxgi1_4.h>

#include <memory>
#include <vector>

#include "check.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

// A display is an output of its adapter, with the modes the system lists.
void test_outputs() {
    auto gpu = std::make_shared<FakeGpu>("fake", 1);
    gpu->screens = {
        {"D1", 0, 0, 1920, 1080, {{1280, 720, 60000}, {1920, 1080, 60000}, {1920, 1080, 120000}}}};
    fake_gpus().assign({gpu});
    IDXGIFactory4* factory = nullptr;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)) == S_OK);
    IDXGIAdapter1* adapter = nullptr;
    CHECK(factory->EnumAdapters1(0, &adapter) == S_OK);
    IDXGIOutput* output = nullptr;
    CHECK(adapter->EnumOutputs(1, &output) == DXGI_ERROR_NOT_FOUND);
    CHECK(adapter->EnumOutputs(0, &output) == S_OK);
    DXGI_OUTPUT_DESC desc{};
    CHECK(output->GetDesc(&desc) == S_OK);
    CHECK(desc.DesktopCoordinates.right == 1920 && desc.AttachedToDesktop == TRUE);

    UINT count = 0;
    CHECK(output->GetDisplayModeList(DXGI_FORMAT_R8G8B8A8_UNORM, 0, &count, nullptr) == S_OK);
    CHECK(count == 3);
    std::vector<DXGI_MODE_DESC> modes(count);
    count = 2;
    CHECK(output->GetDisplayModeList(DXGI_FORMAT_R8G8B8A8_UNORM, 0, &count, modes.data()) ==
          DXGI_ERROR_MORE_DATA);
    CHECK(count == 2 && modes[0].Width == 1280);

    // The nearest size; then the rate asked for, or the highest when none is.
    DXGI_MODE_DESC wanted{};
    wanted.Width = 1900;
    wanted.Height = 1000;
    DXGI_MODE_DESC found{};
    CHECK(output->FindClosestMatchingMode(&wanted, &found, nullptr) == S_OK);
    CHECK(found.Width == 1920 && found.RefreshRate.Numerator == 120000);
    wanted.RefreshRate = {60, 1};
    CHECK(output->FindClosestMatchingMode(&wanted, &found, nullptr) == S_OK);
    CHECK(found.RefreshRate.Numerator == 60000);

    CHECK(output->Release() == 0);
    adapter->Release();
    factory->Release();
}
