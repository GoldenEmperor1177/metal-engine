# Builds every sample against the real Direct3D 12 and runs it, one at a time, at low priority.
# Needs llvm-mingw (clang++ on the path or in -Clang). Writes the pictures to out\pictures.
# Usage: powershell -File build-and-run.ps1 -Root C:\me-work\src -Clang C:\...\clang++.exe
param(
    [string]$Root = "C:\me-work\src",
    [string]$Clang = "clang++.exe",
    [string]$Only = "",
    [int]$TimeoutSeconds = 180
)
$ErrorActionPreference = "Continue"
$out = Join-Path $Root "out"
$pictures = Join-Path $out "pictures"
$staging = Join-Path $out "inc"
New-Item -ItemType Directory -Force $pictures, $staging | Out-Null
# Only the program-side header: the engine's own d3d12.h must not shadow the system one.
Copy-Item (Join-Path $Root "include\metal_engine.h") $staging -Force

$flags = @("-std=c++20", "-O1", "-DME_NATIVE_D3D12", "-I", $staging)
# Some samples use the shader headers of others.
foreach ($d in Get-ChildItem (Join-Path $Root "samples") -Directory) { $flags += @("-I", $d.FullName) }
$shim = Join-Path $out "shim.o"
& $Clang @flags -c (Join-Path $Root "windows\shim.cpp") -o $shim
if ($LASTEXITCODE -ne 0) { Write-Output "FAIL shim did not build"; exit 1 }

$built = 0; $ran = 0; $failed = 0
foreach ($dir in Get-ChildItem (Join-Path $Root "samples") -Directory) {
    if (-not (Test-Path (Join-Path $dir.FullName "main.cpp"))) { continue }
    # A sample with <name>_dxbc_shaders.h is also built with -DME_DXBC, to run its shader model 5 shaders.
    $variants = @(@{ Name = $dir.Name; Extra = @() })
    if (Test-Path (Join-Path $dir.FullName ($dir.Name + "_dxbc_shaders.h"))) {
        $variants += @{ Name = $dir.Name + "_dxbc"; Extra = @("-DME_DXBC=1") }
    }
    foreach ($variant in $variants) {
        $name = $variant.Name
        if ($Only -ne "" -and $name -ne $Only) { continue }
        $exe = Join-Path $out "$name.exe"
        $log = Join-Path $out "$name.build.log"
        & $Clang @flags @($variant.Extra) (Join-Path $dir.FullName "main.cpp") $shim -static -ld3d12 -ldxgi -luuid -o $exe *> $log
        if ($LASTEXITCODE -ne 0) {
            Write-Output "FAIL $name : did not build"
            Get-Content $log -TotalCount 8 | ForEach-Object { Write-Output "    $_" }
            $failed++
            continue
        }
        $built++
        $run = Join-Path $out "$name.run.log"
        $p = Start-Process -FilePath $exe -ArgumentList (Join-Path $pictures "$name.png") -NoNewWindow -PassThru -RedirectStandardOutput $run -RedirectStandardError ($run + ".err")
        try { $p.PriorityClass = "BelowNormal" } catch {}
        $null = $p.Handle # without it ExitCode can come back empty
        if (-not $p.WaitForExit($TimeoutSeconds * 1000)) {
            $p.Kill()
            Write-Output "FAIL $name : timed out"
            $failed++
            continue
        }
        $ran++
        if ($p.ExitCode -ne 0) {
            Write-Output "FAIL $name : exit $($p.ExitCode)"
            Get-Content ($run + ".err") -TotalCount 5 | ForEach-Object { Write-Output "    $_" }
            $failed++
        } else {
            Write-Output "ok   $name"
        }
    }
}
Write-Output "$built built, $ran run, $failed failed"
