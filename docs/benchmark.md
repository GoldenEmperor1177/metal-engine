# Benchmark

MiniEngine's `ModelViewer` drawing the Sponza scene through Metal Engine.

## Results (13 December 2026)

Apple M4 Mac mini (10 GPU cores, 16 GB), macOS 26.1, on mains power. 1920 by 1080, the viewer's
default effects. 1080 frames after 120 of warm-up, three runs each.

| Camera | Average | Frames a second | Median | 99th percentile | Slowest |
|--------|---------|-----------------|--------|-----------------|---------|
| Still, starting view | 6.19 to 6.27 ms | 159 to 162 | 6.19 to 6.20 ms | 7.01 to 9.09 ms | 7.41 to 10.05 ms |
| Flying through the atrium | 5.86 to 5.93 ms | 168 to 171 | 5.78 to 5.90 ms | 7.16 to 7.32 ms | 8.00 to 9.52 ms |

## What the numbers do and do not say

- Frames are rendered offscreen. Nothing is copied to a screen or waits for its refresh, so a
  windowed program would be slower.
- The Metal validation layer is off.
- There is no speed comparison. The same program has run on Windows only to compare pictures, on a
  different and slower GPU, and it has not been run through another translation layer on this Mac.
  The numbers show how fast this layer runs the program, not how much it costs over native code.
- Frame times are measured on the CPU with at most three frames queued, so they follow whichever of
  the CPU and the GPU is slower. On 9 December the GPU was the slower one: MiniEngine's own GPU
  timer, which reads the timestamps this layer provides, showed about 6.5 ms a frame, the same as
  the frame time then. A reading of 8.3 ms at 161 frames a second on 13 December, longer than a
  frame, came from a fault in this layer: passes that ran side by side could give timestamps that
  went backwards. With that fixed, the timer read 6.2 ms at 161 frames a second on 14 December.

## Where the CPU time goes (9 December 2026)

A CPU profile of the viewer (macOS `sample`, 8 seconds, still camera) shows the program's frame
code on the main thread taking about 2.6 ms a frame. About 0.9 ms of that is this layer's
`ExecuteCommandLists`, which turns descriptor tables into bindings and replays the recorded commands
as Metal calls. The rest is the program itself. Because the GPU is the limit, saving CPU time here
does not raise the frame rate; it leaves room for programs that do more on the CPU.

The profile found that finishing a command list copied every recorded command and reallocated its
list several times while descriptor tables were turned into bindings. A list with tables is now the
recorded list, shared and never copied, plus the commands the tables produce, each reserved at its
expected size (capped, so a huge table cannot reserve huge memory). That step takes about 45 percent
less CPU time. Frame time did not change, as expected.
