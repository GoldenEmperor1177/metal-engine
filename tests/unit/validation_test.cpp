// The layer's own checks and the info queue that holds what they find.
#include <dxgi1_4.h>

#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "core/backend.h"
#include "d3d12/api.h"
#include "fake_gpu.h"
#include "tests.h"

namespace {

ID3D12Resource* make_buffer(ID3D12Device* device) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = 256;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* buffer = nullptr;
    CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&buffer)) == S_OK);
    return buffer;
}

ID3D12Resource* make_texture(ID3D12Device* device, UINT mips, UINT layers) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = 64;
    desc.Height = 64;
    desc.DepthOrArraySize = static_cast<UINT16>(layers);
    desc.MipLevels = static_cast<UINT16>(mips);
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ID3D12Resource* texture = nullptr;
    CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                          D3D12_RESOURCE_STATE_COMMON, nullptr,
                                          IID_PPV_ARGS(&texture)) == S_OK);
    return texture;
}

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* resource, UINT before, UINT after,
                                  UINT sub = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = sub;
    barrier.Transition.StateBefore = static_cast<D3D12_RESOURCE_STATES>(before);
    barrier.Transition.StateAfter = static_cast<D3D12_RESOURCE_STATES>(after);
    return barrier;
}

// Every stored message, in order.
std::vector<D3D12_MESSAGE_ID> ids_of(ID3D12InfoQueue* queue) {
    std::vector<D3D12_MESSAGE_ID> ids;
    const UINT64 count = queue->GetNumStoredMessagesAllowedByRetrievalFilter();
    for (UINT64 i = 0; i < count; ++i) {
        SIZE_T size = 0;
        CHECK(queue->GetMessage(i, nullptr, &size) == S_FALSE);
        std::vector<char> bytes(size);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(bytes.data());
        CHECK(queue->GetMessage(i, message, &size) == S_OK);
        CHECK(message->DescriptionByteLength == std::strlen(message->pDescription) + 1);
        ids.push_back(message->ID);
    }
    return ids;
}

struct Rig {
    ID3D12Device* device = nullptr;
    ID3D12InfoQueue* queue = nullptr;
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;

    Rig() {
        fake_gpus().assign({std::make_shared<FakeGpu>("fake", 1)});
        fake_log() = {};
        CHECK(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)) == S_OK);
        if (device->QueryInterface(IID_PPV_ARGS(&queue)) != S_OK) {
            queue = nullptr;
        }
        CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                             IID_PPV_ARGS(&allocator)) == S_OK);
        CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                        IID_PPV_ARGS(&list)) == S_OK);
    }
    ~Rig() {
        list->Release();
        allocator->Release();
        if (queue != nullptr) {
            queue->Release();
        }
        CHECK(device->Release() == 0);
    }
};

} // namespace

void test_info_queue() {
    // Devices made after the layer is asked for have a queue; the layer stays on for the process.
    ID3D12Debug* debug = nullptr;
    CHECK(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)) == S_OK);
    debug->EnableDebugLayer();
    debug->Release();
    Rig rig;
    ID3D12InfoQueue* queue = rig.queue;
    CHECK(queue != nullptr);
    CHECK(queue->GetNumStoredMessages() == 0);
    CHECK(queue->GetMessageCountLimit() == D3D12_INFO_QUEUE_DEFAULT_MESSAGE_COUNT_LIMIT);
    queue->SetMuteDebugOutput(TRUE);
    CHECK(queue->GetMuteDebugOutput() == TRUE);

    // The program's own messages are stored like the layer's.
    CHECK(queue->AddApplicationMessage(D3D12_MESSAGE_SEVERITY_INFO, "hello") == S_OK);
    CHECK(queue->AddApplicationMessage(D3D12_MESSAGE_SEVERITY_INFO, nullptr) == E_INVALIDARG);
    CHECK(queue->AddMessage(D3D12_MESSAGE_CATEGORY_EXECUTION, D3D12_MESSAGE_SEVERITY_ERROR,
                            D3D12_MESSAGE_ID_COMMAND_LIST_CLOSED, "second") == S_OK);
    CHECK(queue->GetNumStoredMessages() == 2);
    {
        SIZE_T size = 0;
        CHECK(queue->GetMessage(0, nullptr, &size) == S_FALSE);
        CHECK(size == sizeof(D3D12_MESSAGE) + 6);
        std::vector<char> bytes(size);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(bytes.data());
        size -= 1; // too small a buffer is refused, not written
        CHECK(queue->GetMessage(0, message, &size) == S_FALSE);
        size += 1;
        CHECK(queue->GetMessage(0, message, &size) == S_OK);
        CHECK(std::string(message->pDescription) == "hello");
        CHECK(message->Category == D3D12_MESSAGE_CATEGORY_APPLICATION_DEFINED);
        CHECK(message->Severity == D3D12_MESSAGE_SEVERITY_INFO);
        CHECK(queue->GetMessage(5, message, &size) == E_INVALIDARG);
    }

    // A storage filter keeps messages out; a retrieval filter only hides them.
    D3D12_MESSAGE_SEVERITY info_only[] = {D3D12_MESSAGE_SEVERITY_INFO};
    D3D12_INFO_QUEUE_FILTER deny_info{};
    deny_info.DenyList.NumSeverities = 1;
    deny_info.DenyList.pSeverityList = info_only;
    CHECK(queue->PushStorageFilter(&deny_info) == S_OK);
    CHECK(queue->GetStorageFilterStackSize() == 2);
    CHECK(queue->AddApplicationMessage(D3D12_MESSAGE_SEVERITY_INFO, "denied") == S_OK);
    CHECK(queue->GetNumStoredMessages() == 2);
    CHECK(queue->GetNumMessagesDeniedByStorageFilter() == 1);
    {
        SIZE_T size = 0;
        CHECK(queue->GetStorageFilter(nullptr, &size) == S_FALSE);
        std::vector<char> bytes(size);
        auto* filter = reinterpret_cast<D3D12_INFO_QUEUE_FILTER*>(bytes.data());
        CHECK(queue->GetStorageFilter(filter, &size) == S_OK);
        CHECK(filter->DenyList.NumSeverities == 1);
        CHECK(filter->DenyList.pSeverityList[0] == D3D12_MESSAGE_SEVERITY_INFO);
        CHECK(filter->AllowList.NumSeverities == 0);
    }
    queue->PopStorageFilter();
    CHECK(queue->GetStorageFilterStackSize() == 1);
    queue->PopStorageFilter(); // the bottom filter stays
    CHECK(queue->GetStorageFilterStackSize() == 1);

    CHECK(queue->PushRetrievalFilter(&deny_info) == S_OK);
    CHECK(queue->GetNumStoredMessages() == 2);
    CHECK(queue->GetNumStoredMessagesAllowedByRetrievalFilter() == 1);
    CHECK(ids_of(queue).size() == 1);
    queue->PopRetrievalFilter();
    CHECK(queue->GetNumStoredMessagesAllowedByRetrievalFilter() == 2);

    // An allow list lets only what it names through.
    D3D12_MESSAGE_ID wanted[] = {D3D12_MESSAGE_ID_COMMAND_LIST_OPEN};
    D3D12_INFO_QUEUE_FILTER allow_open{};
    allow_open.AllowList.NumIDs = 1;
    allow_open.AllowList.pIDList = wanted;
    CHECK(queue->PushStorageFilter(&allow_open) == S_OK);
    CHECK(queue->AddApplicationMessage(D3D12_MESSAGE_SEVERITY_ERROR, "not wanted") == S_OK);
    CHECK(queue->GetNumStoredMessages() == 2);
    queue->PopStorageFilter();

    // The limit drops what does not fit and says how many.
    queue->ClearStoredMessages();
    CHECK(queue->GetNumStoredMessages() == 0);
    CHECK(queue->SetMessageCountLimit(0) == E_INVALIDARG);
    CHECK(queue->SetMessageCountLimit(3) == S_OK);
    for (int i = 0; i < 5; ++i) {
        CHECK(queue->AddApplicationMessage(D3D12_MESSAGE_SEVERITY_MESSAGE, "x") == S_OK);
    }
    CHECK(queue->GetNumStoredMessages() == 3);
    CHECK(queue->GetNumMessagesDiscardedByMessageCountLimit() == 2);

    // Break settings are kept and read back.
    CHECK(queue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, TRUE) == S_OK);
    CHECK(queue->GetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR) == TRUE);
    CHECK(queue->GetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_WARNING) == FALSE);
    CHECK(queue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, FALSE) == S_OK);
    CHECK(queue->GetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR) == FALSE);

    // The queue shares the device's lifetime: releasing it last is safe.
    queue->AddRef();
    CHECK(queue->Release() >= 1);
}

void test_validation_messages() {
    Rig rig; // the layer was turned on by test_info_queue
    ID3D12InfoQueue* queue = rig.queue;
    CHECK(queue != nullptr);
    queue->SetMuteDebugOutput(TRUE);
    ID3D12GraphicsCommandList* list = rig.list;

    // Recording into a closed list, closing twice and resetting an open list are reported, and the
    // call still returns what it always did.
    CHECK(list->Close() == S_OK);
    list->DrawInstanced(3, 1, 0, 0);
    CHECK(list->Close() == E_FAIL);
    CHECK(list->Reset(rig.allocator, nullptr) == S_OK);
    CHECK(list->Reset(rig.allocator, nullptr) == E_FAIL);
    {
        const auto ids = ids_of(queue);
        CHECK(ids.size() == 3);
        CHECK(ids[0] == D3D12_MESSAGE_ID_COMMAND_LIST_CLOSED);
        CHECK(ids[1] == D3D12_MESSAGE_ID_COMMAND_LIST_CLOSED);
        CHECK(ids[2] == D3D12_MESSAGE_ID_COMMAND_LIST_OPEN);
        SIZE_T size = 0;
        queue->GetMessage(0, nullptr, &size);
        std::vector<char> bytes(size);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(bytes.data());
        queue->GetMessage(0, message, &size);
        CHECK(std::string(message->pDescription).find("DrawInstanced") == 0);
    }
    queue->ClearStoredMessages();

    // A correct sequence of barriers says nothing.
    ID3D12Resource* buffer = make_buffer(rig.device);
    constexpr UINT kCopyDest = D3D12_RESOURCE_STATE_COPY_DEST;
    constexpr UINT kVertex = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
    constexpr UINT kGenericRead = D3D12_RESOURCE_STATE_GENERIC_READ;
    D3D12_RESOURCE_BARRIER ok[] = {transition(buffer, D3D12_RESOURCE_STATE_COMMON, kCopyDest),
                                   transition(buffer, kCopyDest, kGenericRead),
                                   transition(buffer, kGenericRead, kVertex)};
    list->ResourceBarrier(3, ok);
    D3D12_RESOURCE_BARRIER uav{};
    uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    list->ResourceBarrier(1, &uav); // a UAV barrier with no resource is allowed
    CHECK(queue->GetNumStoredMessages() == 0);

    // Each mistake gets its own message.
    D3D12_RESOURCE_BARRIER wrong_before = transition(buffer, kCopyDest, kGenericRead);
    list->ResourceBarrier(1, &wrong_before); // the list moved it to vertex-and-constant
    D3D12_RESOURCE_BARRIER same = transition(buffer, kVertex, kVertex);
    list->ResourceBarrier(1, &same);
    D3D12_RESOURCE_BARRIER none = transition(nullptr, kVertex, kCopyDest);
    list->ResourceBarrier(1, &none);
    D3D12_RESOURCE_BARRIER combined =
        transition(buffer, kVertex, kCopyDest | D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->ResourceBarrier(1, &combined);
    D3D12_RESOURCE_BARRIER bad_sub = transition(buffer, kVertex, kCopyDest, 7);
    list->ResourceBarrier(1, &bad_sub);
    D3D12_RESOURCE_BARRIER bad_type = transition(buffer, kVertex, kCopyDest);
    const UINT nine = 9;
    std::memcpy(&bad_type.Type, &nine, sizeof nine);
    list->ResourceBarrier(1, &bad_type);
    {
        const auto ids = ids_of(queue);
        CHECK(ids.size() == 6);
        CHECK(ids[0] == D3D12_MESSAGE_ID_RESOURCE_BARRIER_BEFORE_AFTER_MISMATCH);
        CHECK(ids[1] == D3D12_MESSAGE_ID_RESOURCE_BARRIER_MATCHING_STATES);
        CHECK(ids[2] == D3D12_MESSAGE_ID_RESOURCE_BARRIER_NULL_POINTER);
        CHECK(ids[3] == D3D12_MESSAGE_ID_RESOURCE_BARRIER_INVALID_COMBINATION);
        CHECK(ids[4] == D3D12_MESSAGE_ID_RESOURCE_BARRIER_INVALID_SUBRESOURCE);
        CHECK(ids[5] == D3D12_MESSAGE_ID_RESOURCE_BARRIER_INVALID_TYPE);
    }
    queue->ClearStoredMessages();

    // A list starts knowing nothing, so Reset forgets what a barrier said; a resource in COMMON
    // may have been promoted by use, so any before state is accepted for it.
    CHECK(list->Close() == S_OK);
    CHECK(list->Reset(rig.allocator, nullptr) == S_OK);
    D3D12_RESOURCE_BARRIER first = transition(buffer, kGenericRead, kCopyDest);
    list->ResourceBarrier(1, &first);
    D3D12_RESOURCE_BARRIER to_common = transition(buffer, kCopyDest, D3D12_RESOURCE_STATE_COMMON);
    D3D12_RESOURCE_BARRIER from_common = transition(buffer, kVertex, kCopyDest);
    list->ResourceBarrier(1, &to_common);
    list->ResourceBarrier(1, &from_common);
    CHECK(queue->GetNumStoredMessages() == 0);

    // Subresources are tracked on their own, and a split barrier moves at its end.
    ID3D12Resource* texture = make_texture(rig.device, 3, 2); // six subresources
    constexpr UINT kTarget = D3D12_RESOURCE_STATE_RENDER_TARGET;
    constexpr UINT kPixel = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_BARRIER one = transition(texture, D3D12_RESOURCE_STATE_COMMON, kTarget, 4);
    list->ResourceBarrier(1, &one);
    D3D12_RESOURCE_BARRIER other = transition(texture, kPixel, kTarget, 2); // never seen: fine
    list->ResourceBarrier(1, &other);
    D3D12_RESOURCE_BARRIER back = transition(texture, kTarget, kPixel, 4);
    list->ResourceBarrier(1, &back);
    D3D12_RESOURCE_BARRIER missing = transition(texture, kPixel, kTarget, 6);
    list->ResourceBarrier(1, &missing); // there are only six: 0 to 5
    CHECK(ids_of(queue).size() == 1);
    queue->ClearStoredMessages();
    D3D12_RESOURCE_BARRIER begin = transition(texture, kPixel, kTarget, 4);
    begin.Flags = D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY;
    D3D12_RESOURCE_BARRIER end = begin;
    end.Flags = D3D12_RESOURCE_BARRIER_FLAG_END_ONLY;
    list->ResourceBarrier(1, &begin);
    list->ResourceBarrier(1, &end);
    CHECK(queue->GetNumStoredMessages() == 0);
    D3D12_RESOURCE_BARRIER after_split = transition(texture, kTarget, kPixel, 4);
    list->ResourceBarrier(1, &after_split);
    CHECK(queue->GetNumStoredMessages() == 0);
    D3D12_RESOURCE_BARRIER whole = transition(texture, kPixel, kTarget);
    list->ResourceBarrier(1, &whole); // subresources differ: nothing to compare against
    CHECK(queue->GetNumStoredMessages() == 0);

    texture->Release();
    buffer->Release();
}
