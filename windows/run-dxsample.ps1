# Runs a sample built by build-dxsample.ps1 on WARP and saves its picture. A swap chain needs a
# desktop, so start this in the logged-in user's session (a one-shot scheduled task, as for the
# other samples). It copies the sample's shaders and data files next to the program, where the
# samples look for them.
# Usage: powershell -File run-dxsample.ps1 -Name Multithreading -Sample mt -Frames 30
param(
    [string]$Root = "C:\me-work\dx",
    [string]$Name = "Multithreading",
    [string]$Sample = "mt",
    [int]$Frames = 30,
    [string]$Warp = "-warp"
)
$out = Join-Path $Root "out"
$dir = Join-Path $Root $Sample
Copy-Item (Join-Path $dir "*.cso"), (Join-Path $dir "*.bin") $out -Force -ErrorAction SilentlyContinue
$png = Join-Path $out "$Name.png"
$log = Join-Path $out "$Name.run.log"
$done = Join-Path $out "$Name.done"
Remove-Item $png, $done -ErrorAction SilentlyContinue
$cmd = "set ME_TRACE=1&& $out\$Name.exe $Warp -frames $Frames -capture $png > $log 2>&1"
$p = Start-Process -FilePath cmd.exe -ArgumentList "/c $cmd" -WorkingDirectory $out -WindowStyle Hidden -PassThru
$null = $p.Handle
if (-not $p.WaitForExit(600000)) { $p.Kill() }
Set-Content $done "exit $($p.ExitCode)"
