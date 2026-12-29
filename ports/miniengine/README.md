# MiniEngine port

Builds MiniEngine's `ModelViewer` (from Microsoft's
[DirectX-Graphics-Samples](https://github.com/microsoft/DirectX-Graphics-Samples), MIT licence) on
macOS against Metal Engine. Tested against commit `f07dd94`.

**State:** it renders the Sponza scene, 300 frames with Metal validation on and no errors. Its
300th frame matches the one the same program draws on real Direct3D 12 (an Intel GPU, 13 December
2026): the channels differ by 0.53 of 255 on average, and 0.06% of pixels by more than 16, along
edges. The frame time line at the top is left out of those figures.
MiniEngine finds typed unordered access loads supported, so it composites its tiled particles; the
scene's emitters are outside the starting view.

MiniEngine's source is not in this repository. `prepare.sh` makes a patched copy in the build
folder; its replacement rules quote short pieces of MiniEngine, Copyright (c) Microsoft
Corporation, used under the MIT licence.

## What you need

- A checkout of DirectX-Graphics-Samples, with the `MiniEngine/ModelViewer` assets to run it.
- [DirectXMath](https://github.com/microsoft/DirectXMath) (MIT), tag `oct2024`. Headers only.
- The compiled shaders. DXC has no macOS build, so make them on Linux and copy the folder over:
  `compile-shaders.py <dxc> <MiniEngine folder> <shader folder>`

## Build and run

```sh
cmake -S . -B build -G Ninja \
    -DME_MINIENGINE_DIR=<MiniEngine folder> \
    -DME_DIRECTXMATH_DIR=<DirectXMath>/Inc \
    -DME_MINIENGINE_SHADERS=<shader folder>
cmake --build build
build/ports/miniengine/shadercheck <shader folder>
cd <MiniEngine folder>/ModelViewer
<build>/ports/miniengine/modelviewer -frames 300 -capture frame.png
```

`shadercheck` converts and compiles every shader and lists the ones that fail. Given a shader name
as a second argument it prints that shader's Metal source.

To watch it and fly around, run this in Terminal on the Mac, logged in at its screen:

```
cd <MiniEngine folder>/ModelViewer
<build>/ports/miniengine/modelviewer -window 1 -vsync 1
```

W, A, S and D move, E and Q go up and down, dragging the mouse looks around, left Shift slows
down, and Escape quits.

`-vsync 0` presents without waiting for the display. The steps for checking it on a screen are in
[`docs/mac-viewer-check.md`](../../docs/mac-viewer-check.md).

`modelviewer` also takes `-benchmark 1` to report frame times (results are in
[`docs/benchmark.md`](../../docs/benchmark.md)), `-flythrough 1` to move the camera through the
scene over the run, and `-sequence <folder>` to save every frame as a PNG, without the text on screen, for a
video.

## What differs from the Windows build

- The window is offscreen unless `-window 1` is given. There is keyboard and mouse input in a
  window, and no gamepad support.
- Models and textures are not converted: only `.h3d`, `.mini` and `.dds` files that already exist
  load. The converters need DirectXMesh and DirectXTex.
- Loading saved engine settings and HDR output are off. PIX markers are passed on to Metal Engine and show as debug groups in Xcode's Metal tools.
- The lights sit where Microsoft's `rand()` puts them, on both systems, so that the two pictures
  show the same scene.
- `compat/` holds just enough of the Windows headers for this program. It is not a general
  replacement for them.
