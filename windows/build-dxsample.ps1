# Builds one DirectX-Graphics-Samples D3D12 sample (ports/dxsamples) against the real Direct3D 12,
# to compare its picture with the Mac's. Needs llvm-mingw. Lay out -Root as:
#   sample\       the patched sample from ports/dxsamples/prepare.sh, with its .cso files beside it
#   repo\         include, windows and ports\dxsamples from here
#   d3dx12\       the d3dx12.h that ships with the Raytracing sample (it includes the system d3d12.h)
#   directxmath\  DirectXMath's Inc folder
# Usage: powershell -File build-dxsample.ps1 -Root C:\me-work\dx -Clang C:\...\clang++.exe
param(
    [string]$Root = "C:\me-work\dx",
    [string]$Clang = "clang++.exe",
    [string]$Name = "sample",
    [string]$Sample = "sample",
    # More compiler flags (space separated), for samples that need newer Direct3D 12 headers than
    # llvm-mingw has. Put them in the environment variable ME_EXTRA.
    [string]$Extra = $env:ME_EXTRA
)
$ErrorActionPreference = "Continue"
$repo = Join-Path $Root "repo"
$port = Join-Path $repo "ports\dxsamples"
$out = Join-Path $Root "out"
$inc = Join-Path $out "inc"
New-Item -ItemType Directory -Force $out, $inc | Out-Null
# Only the program-side header: the engine's own d3d12.h must not shadow the system one.
Copy-Item (Join-Path $repo "include\metal_engine.h") $inc -Force
foreach ($h in "pix3.h") { Copy-Item (Join-Path $repo "ports\miniengine\compat\$h") $inc -Force }
New-Item -ItemType Directory -Force (Join-Path $inc "wrl") | Out-Null
Set-Content (Join-Path $inc "wrl.h") "#pragma once`r`n#include <wrl/client.h>"
Set-Content (Join-Path $inc "D3DCompiler.h") "#pragma once"
New-Item -ItemType Directory -Force (Join-Path $inc "include\d3dx12") | Out-Null
Copy-Item (Join-Path $Root "d3dx12\d3dx12.h") (Join-Path $inc "include\d3dx12") -Force
$flags = @("-std=c++17", "-O1", "-w", "-fms-extensions", "-Wno-address-of-temporary",
    "-DUNICODE", "-D_UNICODE", "-DME_NATIVE_D3D12",
    "-include", (Join-Path $port "src\me_glue.h"),
    "-I", $inc, "-I", (Join-Path $Root $Sample), "-I", (Join-Path $port "src"),
    "-I", (Join-Path $Root "d3dx12"),
    "-I", (Join-Path $Root "directxmath"))
# Before the other include folders, so that its headers are the ones found.
if ($Extra -ne "") { $flags = $Extra.Split(" ") + $flags }
$sources = @(Get-ChildItem (Join-Path $Root $Sample) -Filter *.cpp | ForEach-Object { $_.FullName })
$sources += Join-Path $port "src\harness.cpp"
$sources += Join-Path $repo "windows\shim.cpp"
$exe = Join-Path $out "$Name.exe"
$log = Join-Path $out "$Name.build.log"
& $Clang @flags @sources -static -ld3d12 -ldxgi -ldxguid -luuid -o $exe *> $log
if ($LASTEXITCODE -ne 0) {
    Write-Output "FAIL $Name did not build"
    Get-Content $log -TotalCount 25 | ForEach-Object { Write-Output "    $_" }
    exit 1
}
Write-Output "built $exe"
