# Getting started

How to build a D3D12 program for macOS against Metal Engine. Read the
[status](../README.md#status) first: much of D3D12 is not implemented yet.

## Add it to your project

Put the repository inside your project (or point at it) and link one target:

```cmake
cmake_minimum_required(VERSION 3.25)
project(hello_d3d12 LANGUAGES CXX)

add_subdirectory(metal-engine)

add_executable(hello main.cpp)
target_link_libraries(hello PRIVATE MetalEngine::MetalEngine)
```

Included this way, only the libraries are built, not the samples or tests. Your code can be C++17
or newer.

The headers have their Windows names: `<d3d12.h>`, `<d3dx12.h>`, `<dxgi1_4.h>` (nothing newer than
DXGI 1.4) and `<wrl/client.h>` for `ComPtr`. `<metal_engine.h>` adds the few functions that stand
in for Windows ones.

Or install it once and find it from anywhere:

```sh
cmake -S metal-engine -B build && cmake --build build
cmake --install build --prefix ~/metal-engine-sdk
```

```cmake
find_package(MetalEngine REQUIRED)   # with -DCMAKE_PREFIX_PATH=~/metal-engine-sdk
target_link_libraries(hello PRIVATE MetalEngine::MetalEngine)
```

The install holds static libraries, the headers, the licence and the third-party notices.

`samples/triangle/main.cpp` is a complete program to start from.

## What your program has to change

### The window

There is no `HWND` from `CreateWindow`. Ask the library for one, then use it with
`CreateSwapChainForHwnd` as usual.

```cpp
ME_SetLogCallback([](const char* message) { fprintf(stderr, "%s\n", message); });

// No window at all: render, then save frames with ME_SaveBackBufferPNG.
HWND window = ME_CreateOffscreenWindow(1280, 720);
```

To draw into a window of your own, create it with AppKit and hand over its view:

```cpp
HWND window = ME_RegisterNativeView(view); // an NSView*, passed as void*
```

`metal_engine.h` and Apple's Objective-C headers both define `BOOL`, so they cannot be included in
one file. Create the view in a `.mm` file and call `ME_RegisterNativeView` from a `.cpp` file, as
`tests/gpu/view_test.cpp` does. After the view changes size, call `ResizeBuffers` with a width and
height of 0, on the main thread.

`ports/miniengine/src/PortWindow.mm` opens a window and reads the keyboard and mouse for the
MiniEngine viewer.

### Events and fences

| Windows | Here |
|---------|------|
| `CreateEvent` | `ME_CreateEvent` |
| `SetEvent`, `ResetEvent` | `ME_SetEvent`, `ME_ResetEvent` |
| `WaitForSingleObject` | `ME_WaitForSingleObject` |
| `CloseHandle` (for an event) | `ME_CloseHandle` |

### Shaders

Shaders may be DXIL, which DXC produces for shader model 6, or DXBC from the older FXC compiler
(shader model 5.0 and 5.1). Compile them when you build your program, for example:

```
dxc -T vs_6_0 -E VSMain shader.hlsl -Fo shader_vs.dxil
```

Root signatures must be serialized by your program with `D3D12SerializeRootSignature`. Blobs made
by Windows tools, including root signatures embedded in shaders, are not read.

### Binding limits

Metal has fewer argument slots than D3D12 has registers. In one shader:

| Resource | Limit |
|----------|-------|
| Constant buffers | `b0` to `b8` |
| Structured and raw buffers read | six, at any registers below `t64` |
| Textures and typed buffers read | `t0` to `t63` |
| Samplers | `s0` to `s15` |
| Buffer UAVs (compute only) | `u0` to `u15` |
| Texture and typed UAVs (compute only) | `u0` to `u7` |
| Register spaces | 0 only |

A shader that goes past them fails pipeline creation, and the log says which register.

### C++ differences between the compilers

- `unsigned long` is 8 bytes on macOS and 4 on Windows. Use `DWORD` or `uint32_t` where the size
  matters, including with bit-scan functions.
- `wchar_t` is 4 bytes, not 2.
- `HWND` is an `int`.

## When something does not work

1. Set a log callback (above). Refused shaders and textures are explained there. A view that
   cannot be made is often left empty without a message, so check view descriptions if a shader
   reads zeros or its writes vanish.
2. Check the `HRESULT`. Calls that are not implemented return `E_NOTIMPL`.
3. Run with `MTL_DEBUG_LAYER=1` to have Metal check the calls made on your behalf. There is no
   D3D12 debug layer: `D3D12GetDebugInterface` returns `E_NOINTERFACE`.
4. Look in [`deviations.md`](deviations.md).
