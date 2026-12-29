// Names and private data on D3D12 objects.
#include <dxgi1_4.h>

#include <cstring>
#include <memory>

#include "check.h"
#include "core/backend.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

namespace {

// A COM object that counts its references, to see what the object does with an interface.
class Counted final : public IUnknown {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return ++count;
    }
    ULONG STDMETHODCALLTYPE Release() override {
        return --count;
    }
    ULONG count = 1;
};

} // namespace

void test_private_data() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};
    ID3D12Device* device = nullptr;
    CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);

    D3D12_HEAP_PROPERTIES upload{};
    upload.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = 256;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* buffer = nullptr;
    CHECK(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &desc,
                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                          IID_PPV_ARGS(&buffer)) == S_OK);

    // Data comes back as it went in, under its own GUID.
    const GUID key = {0x12345678, 0x1234, 0x1234, {1, 2, 3, 4, 5, 6, 7, 8}};
    const GUID other = {0x87654321, 0x1234, 0x1234, {1, 2, 3, 4, 5, 6, 7, 8}};
    const unsigned char payload[5] = {9, 8, 7, 6, 5};
    CHECK(buffer->SetPrivateData(key, sizeof(payload), payload) == S_OK);
    UINT size = 0;
    CHECK(buffer->GetPrivateData(key, &size, nullptr) == S_OK && size == 5);
    unsigned char back[8] = {};
    size = 3;
    CHECK(buffer->GetPrivateData(key, &size, back) == DXGI_ERROR_MORE_DATA && size == 5);
    size = sizeof(back);
    CHECK(buffer->GetPrivateData(key, &size, back) == S_OK && size == 5);
    CHECK(std::memcmp(back, payload, 5) == 0);
    size = 8;
    CHECK(buffer->GetPrivateData(other, &size, back) == DXGI_ERROR_NOT_FOUND && size == 0);
    CHECK(buffer->SetPrivateData(other, 4, nullptr) == E_INVALIDARG);
    // Setting it again replaces it; no size and no data removes it.
    const unsigned char second[2] = {1, 2};
    CHECK(buffer->SetPrivateData(key, sizeof(second), second) == S_OK);
    size = sizeof(back);
    CHECK(buffer->GetPrivateData(key, &size, back) == S_OK && size == 2 && back[0] == 1);
    CHECK(buffer->SetPrivateData(key, 0, nullptr) == S_OK);
    size = sizeof(back);
    CHECK(buffer->GetPrivateData(key, &size, back) == DXGI_ERROR_NOT_FOUND);

    // An interface is held with a reference, and handed back with another.
    Counted object;
    CHECK(buffer->SetPrivateDataInterface(key, &object) == S_OK);
    CHECK(object.count == 2);
    IUnknown* got = nullptr;
    size = static_cast<UINT>(sizeof(IUnknown*));
    CHECK(buffer->GetPrivateData(key, &size, static_cast<void*>(&got)) == S_OK && got == &object);
    CHECK(object.count == 3);
    got->Release();
    CHECK(buffer->SetPrivateDataInterface(key, nullptr) == S_OK);
    CHECK(object.count == 1);
    CHECK(buffer->SetPrivateDataInterface(key, &object) == S_OK);
    CHECK(object.count == 2);

    // The same on the device.
    CHECK(device->SetPrivateData(key, sizeof(payload), payload) == S_OK);
    size = sizeof(back);
    CHECK(device->GetPrivateData(key, &size, back) == S_OK && size == 5);

    // Names reach the GPU object however they are given.
    CHECK(fake_log().labels.empty());
    CHECK(buffer->SetName(L"shadow map") == S_OK);
    CHECK(fake_log().labels.size() == 1 && fake_log().labels[0] == "shadow map");
    const char narrow[] = "from private data";
    CHECK(buffer->SetPrivateData(WKPDID_D3DDebugObjectName, sizeof(narrow) - 1, narrow) == S_OK);
    CHECK(fake_log().labels.size() == 2 && fake_log().labels[1] == "from private data");
    const wchar_t wide[] = L"café 中";
    CHECK(buffer->SetPrivateData(WKPDID_D3DDebugObjectNameW, sizeof(wide) - sizeof(wchar_t),
                                 wide) == S_OK);
    CHECK(fake_log().labels.size() == 3 && fake_log().labels[2] == "caf\xc3\xa9 \xe4\xb8\xad");
    CHECK(buffer->SetName(nullptr) == S_OK);
    CHECK(fake_log().labels.size() == 4 && fake_log().labels[3].empty());

    // What the object still holds is released with it.
    CHECK(buffer->Release() == 0);
    CHECK(object.count == 1);
    CHECK(device->Release() == 0);
}

void test_markers() {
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

    const char narrow[] = "gbuffer";
    const wchar_t wide[] = L"lighting";
    const char encoded[] = "whatever PIX packs";
    list->BeginEvent(1, narrow, sizeof(narrow));
    list->SetMarker(0, wide, sizeof(wide));
    list->BeginEvent(2, encoded, sizeof(encoded)); // an encoded event gets a plain name
    list->EndEvent();
    list->BeginEvent(1, nullptr, 0); // nothing to name it with
    list->EndEvent();
    list->EndEvent();
    CHECK(list->Close() == S_OK);
    list->BeginEvent(1, narrow, sizeof(narrow)); // a closed list ignores it
    ID3D12CommandList* lists[] = {list};
    queue->ExecuteCommandLists(1, lists);

    const auto& commands = fake_log().executed.back()->commands;
    CHECK(commands.size() == 7);
    CHECK(std::get<me::backend::PushMarker>(commands[0]).text == "gbuffer");
    CHECK(std::get<me::backend::InsertMarker>(commands[1]).text == "lighting");
    CHECK(std::get<me::backend::PushMarker>(commands[2]).text == "event");
    CHECK(std::holds_alternative<me::backend::PopMarker>(commands[3]));
    CHECK(std::get<me::backend::PushMarker>(commands[4]).text == "event");
    CHECK(std::holds_alternative<me::backend::PopMarker>(commands[5]));
    CHECK(std::holds_alternative<me::backend::PopMarker>(commands[6]));

    CHECK(list->Release() == 0);
    CHECK(allocator->Release() == 0);
    CHECK(queue->Release() == 0);
    CHECK(device->Release() == 0);
}

void test_debug_layer() {
    fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
    fake_log() = {};
    // The interface programs ask for in debug builds is there, and enabling it asks the platform
    // for its own validation.
    ID3D12Debug* debug = nullptr;
    CHECK(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)) == S_OK && debug != nullptr);
    CHECK(fake_log().validations == 0);
    debug->EnableDebugLayer();
    CHECK(fake_log().validations == 1);
    IUnknown* unknown = nullptr;
    CHECK(debug->QueryInterface(IID_PPV_ARGS(&unknown)) == S_OK);
    CHECK(unknown->Release() == 1);
    CHECK(debug->Release() == 0);
    // Interfaces that are not offered fail the usual way.
    ID3D12Device* not_debug = nullptr;
    CHECK(D3D12GetDebugInterface(IID_PPV_ARGS(&not_debug)) == E_NOINTERFACE &&
          not_debug == nullptr);
    CHECK(D3D12GetDebugInterface(__uuidof(ID3D12Debug), nullptr) == S_FALSE);
}
