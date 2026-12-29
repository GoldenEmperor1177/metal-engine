#include <dxgi1_4.h>

#include "check.h"
#include "core/backend.h"
#include "core/binding.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "shader/translate.h"
#include "tests.h"
#include "texture_shaders.h"

namespace {

D3D12_SAMPLER_DESC sampler_desc() {
    D3D12_SAMPLER_DESC d{};
    d.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    d.AddressU = d.AddressV = d.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    d.MaxAnisotropy = 1;
    d.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    d.MaxLOD = D3D12_FLOAT32_MAX;
    return d;
}

} // namespace

void test_samplers() {
    // A shader that reads a sampler no static sampler describes now converts, and the sampler is
    // an argument of the Metal function instead of a constant inside it.
    me::shader::Translation out;
    std::string error;
    CHECK(me::shader::dxil_to_msl(kTexturePS, kTexturePSSize, me::shader::Stage::Pixel,
                                  {{"POSITION", 0, 0}, {"COLOR", 0, 1}}, {}, &out, &error));
    CHECK(out.samplers.size() == 1 && out.msl.find("[[sampler(0)]]") != std::string::npos);

    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);
    D3D12_COMMAND_QUEUE_DESC queue_desc{};
    ID3D12CommandQueue* queue = nullptr;
    CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)) == S_OK);
    ID3D12CommandAllocator* allocator = nullptr;
    CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         IID_PPV_ARGS(&allocator)) == S_OK);
    ID3D12GraphicsCommandList* list = nullptr;
    CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                    IID_PPV_ARGS(&list)) == S_OK);

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    heap_desc.NumDescriptors = 4;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    ID3D12DescriptorHeap* heap = nullptr;
    CHECK(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)) == S_OK);
    const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();

    // Slot 0: a plain linear sampler. Slot 1: every field set.
    D3D12_SAMPLER_DESC plain = sampler_desc();
    device->CreateSampler(&plain, cpu);
    D3D12_SAMPLER_DESC full = sampler_desc();
    full.Filter = D3D12_FILTER_COMPARISON_ANISOTROPIC;
    full.AddressU = D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
    full.AddressV = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
    full.AddressW = D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE;
    full.MaxAnisotropy = 8;
    full.ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
    full.BorderColor[0] = full.BorderColor[1] = full.BorderColor[2] = full.BorderColor[3] = 1.0f;
    full.MinLOD = 1.0f;
    full.MaxLOD = 5.0f;
    cpu.ptr += step;
    device->CreateSampler(&full, cpu);
    CHECK(fake_log().samplers.size() == 2);
    const auto& a = fake_log().samplers[0];
    CHECK(a.min_linear && a.mag_linear && a.mip_linear && !a.anisotropic && !a.compare &&
          a.address[0] == 1 && a.border == 0);
    const auto& b = fake_log().samplers[1];
    CHECK(b.anisotropic && b.max_anisotropy == 8 && b.compare && b.compare_function == 4 &&
          b.address[0] == 2 && b.address[1] == 4 && b.address[2] == 5 && b.min_lod == 1.0f &&
          b.max_lod == 5.0f && b.border == 2);

    // Point filtering, and an opaque dark border.
    D3D12_SAMPLER_DESC point = sampler_desc();
    point.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    point.BorderColor[3] = 1.0f;
    cpu.ptr += step;
    device->CreateSampler(&point, cpu);
    CHECK(!fake_log().samplers[2].min_linear && !fake_log().samplers[2].mip_linear &&
          fake_log().samplers[2].border == 1);

    // A description that is not one of the enumerations, or none at all, makes a null descriptor
    // and creates nothing.
    D3D12_SAMPLER_DESC bad = sampler_desc();
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange): invalid on purpose
    bad.AddressU = static_cast<D3D12_TEXTURE_ADDRESS_MODE>(9);
    cpu.ptr += step;
    device->CreateSampler(&bad, cpu);
    device->CreateSampler(nullptr, cpu);
    D3D12_SAMPLER_DESC backwards = sampler_desc();
    backwards.MinLOD = 4.0f;
    backwards.MaxLOD = 2.0f;
    device->CreateSampler(&backwards, cpu);
    D3D12_SAMPLER_DESC too_sharp = sampler_desc();
    too_sharp.Filter = D3D12_FILTER_ANISOTROPIC;
    too_sharp.MaxAnisotropy = 17;
    device->CreateSampler(&too_sharp, cpu);
    too_sharp.MaxAnisotropy = 0;
    device->CreateSampler(&too_sharp, cpu);
    CHECK(fake_log().samplers.size() == 3);
    too_sharp.MaxAnisotropy = 16;
    device->CreateSampler(&too_sharp, cpu); // at the limit: fine
    CHECK(fake_log().samplers.size() == 4);
    device->CreateSampler(nullptr, cpu); // empty the slot again for the table below

    // A table over the heap binds each sampler to the slot of its register, and a null descriptor
    // in the table is skipped.
    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
    range.NumDescriptors = 4;
    range.BaseShaderRegister = 1;
    range.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
    D3D12_ROOT_PARAMETER param{};
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    param.DescriptorTable = {1, &range};
    param.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC root_desc{};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &param;
    ID3DBlob* blob = nullptr;
    ID3D12RootSignature* root = nullptr;
    CHECK(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr) ==
          S_OK);
    CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root)) == S_OK);
    CHECK(blob->Release() == 0);

    auto execute = [&] {
        CHECK(list->Close() == S_OK);
        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        auto stream = fake_log().executed.back();
        CHECK(list->Reset(allocator, nullptr) == S_OK);
        return stream;
    };
    list->SetGraphicsRootSignature(root);
    ID3D12DescriptorHeap* heaps[] = {heap};
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    auto stream = execute();
    CHECK(stream->commands.size() == 3);
    for (size_t i = 0; i < 3; ++i) {
        const auto& set = std::get<me::backend::SetSampler>(stream->commands[i]);
        CHECK(set.stages == 2 && set.slot == 1 + i && set.sampler != nullptr);
    }

    // A table whose handle is not in a heap set on the list binds nothing.
    list->SetGraphicsRootSignature(root);
    list->SetGraphicsRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    CHECK(execute()->commands.empty());

    CHECK(root->Release() == 0);
    CHECK(heap->Release() == 0);
    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(device->Release() == 0);
}
