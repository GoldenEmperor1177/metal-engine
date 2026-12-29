# Builds the MiniEngine ModelViewer port against the real Direct3D 12, to compare its picture with
# the Mac's. Needs llvm-mingw. Lay out -Root as:
#   source\       the patched MiniEngine from a Mac build (build/miniengine-source)
#   shaders\      the compiled shaders (ports/miniengine/compile-shaders.py)
#   directxmath\  DirectXMath's Inc folder
#   repo\         include, windows and ports\miniengine from here
# Usage: powershell -File build-modelviewer.ps1 -Root C:\me-work\mv -Clang C:\...\clang++.exe
param(
    [string]$Root = "C:\me-work\mv",
    [string]$Clang = "clang++.exe"
)
$ErrorActionPreference = "Continue"
$repo = Join-Path $Root "repo"
$port = Join-Path $repo "ports\miniengine"
$build = Join-Path $Root "build"
$inc = Join-Path $build "inc"
New-Item -ItemType Directory -Force $build, $inc | Out-Null
# Only these: the rest of the port's compat folder stands in for headers Windows has.
foreach ($h in "pix3.h", "ppl.h", "ppltasks.h") { Copy-Item (Join-Path $port "compat\$h") $inc -Force }
Copy-Item (Join-Path $repo "include\metal_engine.h") $inc -Force
# MiniEngine's precompiled header asks for this one, which llvm-mingw lacks. Only its own Win32 loop,
# which is not built, uses anything from it.
New-Item -ItemType Directory -Force (Join-Path $inc "wrl") | Out-Null
Set-Content (Join-Path $inc "wrl\event.h") "#pragma once`r`n#include <wrl/client.h>"

$flags = @("-std=c++14", "-O2", "-w", "-msse4.2", "-fms-extensions", "-Wno-address-of-temporary",
    "-DUNICODE", "-D_UNICODE", "-D_GAMING_DESKTOP",
    # Newer than llvm-mingw's d3d12.h.
    "-DD3D12_COMPARISON_FUNC_NONE=((D3D12_COMPARISON_FUNC)0)", "-include", (Join-Path $repo "windows\modelviewer\me_port.h"),
    "-I", $inc,
    "-I", (Join-Path $Root "source\Core"), "-I", (Join-Path $Root "source\Model"),
    "-I", (Join-Path $Root "shaders"), "-I", (Join-Path $Root "directxmath"),
    "-I", (Join-Path $port "src"))

$sources = @()
foreach ($d in "Core", "Core\Math", "Core\Util", "Model", "ModelViewer") {
    $sources += Get-ChildItem (Join-Path $Root "source\$d") -Filter *.cpp -ErrorAction SilentlyContinue |
        Where-Object { $_.BaseName -notmatch "^(GameCore|Input|GameInput|TextureConvert|MeshConvert|ModelConvert|BuildH3D)$" }
}
$sources += Get-Item (Join-Path $port "src\GameCore.cpp"), (Join-Path $port "src\Input.cpp"),
    (Join-Path $port "src\Converters.cpp"), (Join-Path $repo "windows\modelviewer\PortWindow.cpp")

$objects = @()
$failed = 0
foreach ($s in $sources) {
    $o = Join-Path $build ($s.BaseName + ".o")
    if (-not (Test-Path $o)) {
        & $Clang @flags -c $s.FullName -o $o *> ($o + ".log")
        if ($LASTEXITCODE -ne 0) {
            Write-Output "FAIL $($s.Name)"
            Select-String -Path ($o + ".log") -Pattern "error:" | Select-Object -First 4 | ForEach-Object { Write-Output "    $($_.Line)" }
            $failed++
            continue
        }
    }
    $objects += $o
}
# The shim has its own flags: it is this project's code and uses the program-side header alone.
$shim = Join-Path $build "shim.o"
& $Clang -std=c++20 -O2 -DME_NATIVE_D3D12 -I $inc -c (Join-Path $repo "windows\shim.cpp") -o $shim
if ($LASTEXITCODE -ne 0) { $failed++ }
Write-Output "$($objects.Count) of $($sources.Count) compiled"
if ($failed -ne 0) { exit 1 }
& $Clang @objects $shim -static -ld3d12 -ldxgi -ldxguid -lole32 -lshell32 -o (Join-Path $build "modelviewer.exe")
if ($LASTEXITCODE -ne 0) { Write-Output "FAIL link"; exit 1 }
Write-Output "linked"
