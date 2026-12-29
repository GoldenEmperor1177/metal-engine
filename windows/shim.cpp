// The ME_* calls the samples use, for a real Windows machine. With this, the same sample programs
// that run through Metal Engine on a Mac run on Direct3D 12 itself, and the pictures they save can
// be compared with the Mac's.
#include <d3d12.h>
#include <dxgi1_4.h>
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

#include "metal_engine.h"

namespace {

void (*g_log)(const char*) = nullptr;

uint32_t crc32_of(const uint8_t* data, size_t size, uint32_t crc = 0xFFFFFFFFu) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t n = 0; n < 256; ++n) {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1) != 0 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            }
            table[n] = c;
        }
        ready = true;
    }
    for (size_t i = 0; i < size; ++i) {
        crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    }
    return crc;
}

void put32(std::vector<uint8_t>* out, uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) {
        out->push_back(static_cast<uint8_t>(value >> shift));
    }
}

void chunk(std::vector<uint8_t>* png, const char* type, const std::vector<uint8_t>& body) {
    put32(png, static_cast<uint32_t>(body.size()));
    std::vector<uint8_t> typed(type, type + 4);
    typed.insert(typed.end(), body.begin(), body.end());
    png->insert(png->end(), typed.begin(), typed.end());
    put32(png, ~crc32_of(typed.data(), typed.size()));
}

// An RGBA picture as a PNG whose pixel data is stored, not compressed.
bool write_png(const char* path, const uint8_t* rgba, uint32_t width, uint32_t height) {
    std::vector<uint8_t> raw;
    raw.reserve((size_t{width} * 4 + 1) * height);
    for (uint32_t y = 0; y < height; ++y) {
        raw.push_back(0);
        raw.insert(raw.end(), rgba + size_t{y} * width * 4, rgba + size_t{y + 1} * width * 4);
    }
    std::vector<uint8_t> z = {0x78, 0x01};
    uint32_t a = 1;
    uint32_t b = 0;
    for (const uint8_t byte : raw) {
        a = (a + byte) % 65521;
        b = (b + a) % 65521;
    }
    for (size_t pos = 0; pos < raw.size() || pos == 0;) {
        const size_t n = std::min<size_t>(65535, raw.size() - pos);
        const bool last = pos + n >= raw.size();
        z.push_back(last ? 1 : 0);
        z.push_back(static_cast<uint8_t>(n));
        z.push_back(static_cast<uint8_t>(n >> 8));
        z.push_back(static_cast<uint8_t>(~n));
        z.push_back(static_cast<uint8_t>(~n >> 8));
        z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(pos),
                 raw.begin() + static_cast<std::ptrdiff_t>(pos + n));
        pos += n;
        if (last) {
            break;
        }
    }
    put32(&z, (b << 16) | a);

    std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<uint8_t> header;
    put32(&header, width);
    put32(&header, height);
    header.insert(header.end(), {8, 6, 0, 0, 0});
    chunk(&png, "IHDR", header);
    chunk(&png, "IDAT", z);
    chunk(&png, "IEND", {});
    FILE* file = std::fopen(path, "wb");
    if (file == nullptr) {
        return false;
    }
    const bool ok = std::fwrite(png.data(), 1, png.size(), file) == png.size();
    return std::fclose(file) == 0 && ok;
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM w, LPARAM l) {
    return DefWindowProcW(window, message, w, l);
}

template <typename T> void release(T** pointer) {
    if (*pointer != nullptr) {
        (*pointer)->Release();
        *pointer = nullptr;
    }
}

} // namespace

extern "C" {

HANDLE ME_CreateEvent(BOOL manual_reset, BOOL initially_set) {
    return CreateEventW(nullptr, manual_reset, initially_set, nullptr);
}
BOOL ME_SetEvent(HANDLE event) {
    return SetEvent(event);
}
BOOL ME_ResetEvent(HANDLE event) {
    return ResetEvent(event);
}
DWORD ME_WaitForSingleObject(HANDLE event, DWORD milliseconds) {
    return WaitForSingleObject(event, milliseconds);
}
BOOL ME_CloseHandle(HANDLE event) {
    return CloseHandle(event);
}

// A window that is never shown: the swap chain needs a window handle, nothing more.
HWND ME_CreateOffscreenWindow(UINT width, UINT height) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSW cls{};
        cls.lpfnWndProc = window_proc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"MetalEngineOffscreen";
        if (RegisterClassW(&cls) == 0) {
            return nullptr;
        }
        registered = true;
    }
    return CreateWindowExW(0, L"MetalEngineOffscreen", L"offscreen", WS_OVERLAPPED, 0, 0,
                           static_cast<int>(width), static_cast<int>(height), nullptr, nullptr,
                           GetModuleHandleW(nullptr), nullptr);
}

HWND ME_RegisterNativeView(void*) {
    return nullptr;
}
void ME_ReleaseWindow(HWND window) {
    if (window != nullptr) {
        DestroyWindow(window);
    }
}

void ME_SetLogCallback(void (*callback)(const char* message)) {
    g_log = callback;
}

BOOL ME_GpuIsAppleSilicon(void) {
    return TRUE; // real Direct3D 12 has everything the samples ask for
}

HRESULT ME_BeginGpuCapture(const char*) {
    return E_NOTIMPL; // Xcode's tools only
}
void ME_EndGpuCapture(void) {}

// The frame the program presented last: with flip-model swap chains, the buffer before the current
// one. It is copied out through a queue of this function's own.
HRESULT ME_SaveBackBufferPNG(IDXGISwapChain* swap_chain, const char* path) {
    IDXGISwapChain3* chain = nullptr;
    HRESULT hr = swap_chain->QueryInterface(IID_PPV_ARGS(&chain));
    if (FAILED(hr)) {
        return hr;
    }
    DXGI_SWAP_CHAIN_DESC chain_desc{};
    chain->GetDesc(&chain_desc);
    const UINT count = chain_desc.BufferCount;
    const UINT index = (chain->GetCurrentBackBufferIndex() + count - 1) % count;

    ID3D12Resource* buffer = nullptr;
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    ID3D12Resource* readback = nullptr;
    ID3D12Fence* fence = nullptr;
    HANDLE event = nullptr;
    std::vector<uint8_t> rgba;
    UINT width = 0;
    UINT height = 0;

    hr = chain->GetBuffer(index, IID_PPV_ARGS(&buffer));
    if (SUCCEEDED(hr)) {
        hr = buffer->GetDevice(IID_PPV_ARGS(&device));
    }
    D3D12_RESOURCE_DESC desc{};
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 total = 0;
    if (SUCCEEDED(hr)) {
        desc = buffer->GetDesc();
        width = static_cast<UINT>(desc.Width);
        height = desc.Height;
        device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &total);
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC buffer_desc{};
        buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        buffer_desc.Width = total;
        buffer_desc.Height = 1;
        buffer_desc.DepthOrArraySize = 1;
        buffer_desc.MipLevels = 1;
        buffer_desc.SampleDesc.Count = 1;
        buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer_desc,
                                             D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                             IID_PPV_ARGS(&readback));
    }
    if (SUCCEEDED(hr)) {
        D3D12_COMMAND_QUEUE_DESC queue_desc{};
        queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        hr = device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue));
    }
    if (SUCCEEDED(hr)) {
        hr = device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                            IID_PPV_ARGS(&allocator));
    }
    if (SUCCEEDED(hr)) {
        hr = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr,
                                       IID_PPV_ARGS(&list));
    }
    if (SUCCEEDED(hr)) {
        hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    }
    if (SUCCEEDED(hr)) {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = buffer;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        list->ResourceBarrier(1, &barrier);
        D3D12_TEXTURE_COPY_LOCATION destination{};
        destination.pResource = readback;
        destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        destination.PlacedFootprint = footprint;
        D3D12_TEXTURE_COPY_LOCATION source{};
        source.pResource = buffer;
        source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        source.SubresourceIndex = 0;
        list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
        std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
        list->ResourceBarrier(1, &barrier);
        hr = list->Close();
    }
    if (SUCCEEDED(hr)) {
        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
        event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        hr = queue->Signal(fence, 1);
        if (SUCCEEDED(hr) && fence->GetCompletedValue() < 1) {
            hr = fence->SetEventOnCompletion(1, event);
            if (SUCCEEDED(hr)) {
                WaitForSingleObject(event, 60000);
            }
        }
        if (SUCCEEDED(hr) && fence->GetCompletedValue() < 1) {
            hr = E_FAIL;
        }
    }
    if (SUCCEEDED(hr)) {
        void* mapped = nullptr;
        hr = readback->Map(0, nullptr, &mapped);
        if (SUCCEEDED(hr)) {
            const bool blue_first = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                                    desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
            const bool plain = blue_first || desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
                               desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
            if (desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM) {
                // Rounded to eight bits as the Mac's save does, so the two files compare.
                rgba.resize(size_t{width} * height * 4);
                const auto* base = static_cast<const uint8_t*>(mapped) + footprint.Offset;
                for (UINT y = 0; y < height; ++y) {
                    const uint8_t* row = base + size_t{y} * footprint.Footprint.RowPitch;
                    uint8_t* out = rgba.data() + size_t{y} * width * 4;
                    for (UINT x = 0; x < width; ++x) {
                        uint32_t texel = 0;
                        std::memcpy(&texel, row + x * 4, 4);
                        for (UINT channel = 0; channel < 3; ++channel) {
                            const uint32_t value = (texel >> (10 * channel)) & 1023;
                            out[x * 4 + channel] = static_cast<uint8_t>((value * 255 + 511) / 1023);
                        }
                        out[x * 4 + 3] = 255;
                    }
                }
            } else if (!plain) {
                hr = E_NOTIMPL;
            } else {
                rgba.resize(size_t{width} * height * 4);
                const auto* base = static_cast<const uint8_t*>(mapped) + footprint.Offset;
                for (UINT y = 0; y < height; ++y) {
                    const uint8_t* row = base + size_t{y} * footprint.Footprint.RowPitch;
                    uint8_t* out = rgba.data() + size_t{y} * width * 4;
                    for (UINT x = 0; x < width; ++x) {
                        out[x * 4 + 0] = row[x * 4 + (blue_first ? 2 : 0)];
                        out[x * 4 + 1] = row[x * 4 + 1];
                        out[x * 4 + 2] = row[x * 4 + (blue_first ? 0 : 2)];
                        out[x * 4 + 3] = row[x * 4 + 3];
                    }
                }
            }
            D3D12_RANGE none{0, 0};
            readback->Unmap(0, &none);
        }
    }
    if (SUCCEEDED(hr) && !write_png(path, rgba.data(), width, height)) {
        hr = E_FAIL;
    }
    if (event != nullptr) {
        CloseHandle(event);
    }
    release(&fence);
    release(&list);
    release(&allocator);
    release(&queue);
    release(&readback);
    release(&device);
    release(&buffer);
    release(&chain);
    if (FAILED(hr) && g_log != nullptr) {
        g_log("could not save the back buffer");
    }
    return hr;
}
}
