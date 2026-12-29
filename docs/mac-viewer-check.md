# Watching the viewer on a Mac screen

Everything else in the project has been checked on a Mac without a screen, and the samples have run
on real Direct3D 12. This is the one check that needs a person at the Mac, logged in, with a display
connected: the MiniEngine viewer in a real window, presented with and without vsync.

## Build

The port needs a MiniEngine checkout, DirectXMath and the compiled shaders; see
[`ports/miniengine/README.md`](../ports/miniengine/README.md) for how to get them. Then:

```sh
cmake -S . -B build -G Ninja \
    -DME_MINIENGINE_DIR=<MiniEngine folder> \
    -DME_DIRECTXMATH_DIR=<DirectXMath>/Inc \
    -DME_MINIENGINE_SHADERS=<shader folder>
cmake --build build --target modelviewer
```

## Run

From the folder that has `Sponza/` and `Textures/`, in Terminal on the Mac itself (not over ssh):

```sh
MTL_DEBUG_LAYER=1 <build>/ports/miniengine/modelviewer -window 1 -vsync 1
MTL_DEBUG_LAYER=1 <build>/ports/miniengine/modelviewer -window 1 -vsync 0
```

`-vsync 1` (the default) presents every frame with the sync interval 1, `-vsync 0` with 0. The
title bar shows the frames a second and whether vsync is on. W A S D move, Q and E go down and up,
dragging with the mouse looks around, left Shift slows down, Escape quits.

## What to check

1. The Sponza scene appears (a columned atrium, lit from above) with no black or garbled areas, and
   moves smoothly when you fly around.
2. With `-vsync 1` the frame rate sits at the display's refresh rate (60 or 120) and does not tear.
   With `-vsync 0` it is higher, and tearing is expected.
3. Resizing the window keeps drawing, at the new size, without a crash. So does moving it to
   another display, if there is one.
4. No Metal validation messages in the Terminal output, and the program ends with exit code 0 when
   Escape is pressed.

## Afterwards

Report what you saw, including the frame rates and the display's refresh rate, to whoever asked for
the check. If it all holds, delete the sentence "nobody has watched it on a screen yet" from
`ports/miniengine/README.md` and `docs/getting-started.md` and commit that. If something is wrong,
say what and when; do not guess at a fix without a way to see it.
