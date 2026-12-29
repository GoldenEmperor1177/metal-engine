# Running the samples on Direct3D 12 itself

The samples are ordinary D3D12 programs. On a Mac they run through Metal Engine; on Windows they run
on the real thing. Running both and comparing the pictures shows that the Metal path draws what
Direct3D 12 draws, and that the samples are valid D3D12 (a sample that skips a resource barrier
passes on Metal and reads garbage on Windows).

- `shim.cpp` supplies the `ME_*` calls with plain Windows and D3D12: events, a window that is never
  shown, and saving the last presented frame as a PNG.
- `build-and-run.ps1` builds each sample with llvm-mingw (clang++, static runtime) against the
  system `d3d12` and `dxgi`, and runs them one at a time at low priority.
- The build defines `ME_NATIVE_D3D12`. Two checks that are about Metal Engine alone (the timestamp
  clock is in nanoseconds; every typed-load format is reported) are skipped under it.
- A swap chain needs a desktop, so over SSH the script has to run in the logged-in user's session,
  for example through a one-shot scheduled task.
- No GPU is needed: Windows falls back to its software rasterizer (WARP).
- A GPU that lacks what a sample needs skips it or that part of it. `bindless` moves to WARP by itself
  when the GPU has no shader model 6.6.

Copy the pictures back and compare them with the saved ones:

    python3 tools/compare-images.py tests/golden <folder with the Windows pictures>

## The ModelViewer

`build-modelviewer.ps1` builds the MiniEngine port of `ports/miniengine` against the system's
Direct3D 12, from a source folder a Mac build has prepared; the script's header says how to lay the
folder out. Run it from the folder with `Sponza/` and `Textures/`, in the logged-in user's session:

    modelviewer.exe -frames 300 -capture frame.png

The Mac's command is the same. The program ends with exit code 0 on both. (MiniEngine freed its
textures in `TextureManager::Shutdown` while the particle effects still held references to them, and
released those at exit: a write to freed memory that Windows' heap checks turn into an access
violation. `ports/miniengine/prepare.sh` patches it.)

## The DirectX-Graphics-Samples port

`build-dxsample.ps1` builds one sample of `ports/dxsamples` against the system's Direct3D 12 in the
same way; the script's header says how to lay out the folder. Run it with `-warp`, in the logged-in
user's session, from the sample's folder:

    ExecuteIndirect.exe -warp -frames 60 -capture frame.png

The Mac's command is the same without `-warp`. The two draw identical pictures.
