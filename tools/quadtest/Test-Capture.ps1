# Capture and performance HUD check (Phase 9): runs quadtest on this repo's PhantomHMD build once per case with the
# HUD on, presses Right Ctrl+X (capture), then checks the capture folder: every file metadata.json names exists, each
# view image has its imageRect's size, frametiming.csv has rows. Also saves the viewer window to
# bin\capture-hud-<case>.png. Captures go to bin\captures\<case> (capture_folder in settings.json, restored afterwards).
# It presses keys, so leave the keyboard alone while it runs.
# The d3d11 case runs hello_xr (built as in PLAN.md, beside the repo) instead, if it is there.
# Usage: Test-Capture.ps1 [-Runtime <manifest>] [-Cases 'quad','stereo'] [-Seconds 9]
param([string]$Runtime = '', [string[]]$Cases = @(), [int]$Seconds = 9)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Resolve-Path (Join-Path $here '..\..')
if (-not $Runtime) { $Runtime = Join-Path $repo 'bin\x64\Release\phantomhmd-openxr.json' }
$exe = Join-Path $here 'bin\quadtest.exe'
$helloXr = Join-Path $repo '..\build\openxr-sdk\src\tests\hello_xr\Release\hello_xr.exe'
$out = Join-Path $here 'bin\capture.out'
$settingsFile = Join-Path $env:LOCALAPPDATA 'PhantomHMD\settings.json'
$N = [NullString]::Value

Add-Type -AssemblyName System.Drawing
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class CaptureWin {
  [DllImport("user32.dll")] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr c);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
}
'@
[CaptureWin]::SetProcessDpiAwarenessContext([IntPtr](-4)) | Out-Null

function Send-Key([byte]$vk, [byte]$scan, [bool]$extended, [bool]$up) {
    $flags = 0
    if ($extended) { $flags = $flags -bor 1 }
    if ($up) { $flags = $flags -bor 2 }
    [CaptureWin]::keybd_event($vk, $scan, $flags, [UIntPtr]::Zero)
}
# Right Ctrl + X.
function Send-CaptureKey {
    Send-Key 0xA3 0x1D $true $false; Start-Sleep -Milliseconds 50
    Send-Key 0x58 0x2D $false $false; Start-Sleep -Milliseconds 30
    Send-Key 0x58 0x2D $false $true; Start-Sleep -Milliseconds 50
    Send-Key 0xA3 0x1D $true $true
}

$all = @(
    @{ Name = 'quad';   Args = @() },
    @{ Name = 'stereo'; Args = @('--stereo') },
    @{ Name = 'atlas';  Args = @('--atlas', '--no-foveated') },
    @{ Name = 'float';  Args = @('--float') },
    @{ Name = 'd3d11';  Exe = $helloXr; Args = @('-g', 'D3D11') }
)
if ($Cases.Count) { $all = $all | Where-Object { $Cases -contains $_.Name } }

$original = if (Test-Path $settingsFile) { [IO.File]::ReadAllText($settingsFile) } else { $null }
function Set-Settings([string]$captureFolder) {
    $settings = if ($original) { $original | ConvertFrom-Json } else { [pscustomobject]@{} }
    $values = @{ perf_hud = 1; capture_folder = $captureFolder; frame_timing_seconds = 5; inset_view = 0; magnifier = 0 }
    foreach ($k in $values.Keys) { $settings | Add-Member -NotePropertyName $k -NotePropertyValue $values[$k] -Force }
    [IO.File]::WriteAllText($settingsFile, ($settings | ConvertTo-Json -Depth 4))
}

$env:XR_RUNTIME_JSON = $Runtime
$env:DISABLE_XR_APILAYER_MBUCCHIA_toolkit = '1'
$env:DISABLE_XR_APILAYER_MBUCCHIA_quad_views_foveated = '1'
$env:XR_APILAYER_JABBAH_PERFMON_DISABLE = '1'
$env:DISABLE_OpenXRObsMirror = '1'
$env:DISABLE_XR_APILAYER_VIRTUALDESKTOP_OCULUS_COMPATIBILITY = '1'

$failures = 0
try {
    foreach ($case in $all) {
        $captures = Join-Path $here "bin\captures\$($case.Name)"
        if (Test-Path $captures) { Remove-Item -Recurse -Force $captures }
        Set-Settings $captures
        if ($case.Exe) {
            if (-not (Test-Path $case.Exe)) { "== $($case.Name): skipped ($($case.Exe) not found)"; continue }
            # hello_xr quits when its stdin closes: feed it a pipe that stays open (and silent) for the run.
            $command = "(ping -n $($Seconds + 1) 127.0.0.1 >nul) | `"$($case.Exe)`" $($case.Args -join ' ') >nul 2>&1"
            $p = Start-Process cmd -ArgumentList '/c', $command -PassThru -WindowStyle Hidden
        } else {
            $p = Start-Process $exe -ArgumentList (@('--seconds', $Seconds, '--no-layers') + $case.Args) -PassThru `
                -WindowStyle Minimized -RedirectStandardOutput $out
        }
        Start-Sleep -Seconds 4
        $h = [CaptureWin]::FindWindow('PhantomHMDViewerWindow', $N)
        if ($h -eq [IntPtr]::Zero) { throw 'Viewer window not found' }
        Send-CaptureKey
        Start-Sleep -Seconds 2
        $r = New-Object CaptureWin+RECT
        [CaptureWin]::GetWindowRect($h, [ref]$r) | Out-Null
        $bmp = New-Object System.Drawing.Bitmap ($r.R - $r.L), ($r.B - $r.T)
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $g.CopyFromScreen($r.L, $r.T, 0, 0, $bmp.Size)
        $bmp.Save((Join-Path $here "bin\capture-hud-$($case.Name).png")); $g.Dispose(); $bmp.Dispose()
        $p.WaitForExit(($Seconds + 10) * 1000) | Out-Null

        "== $($case.Name)"
        $folder = Get-ChildItem $captures -Directory -ErrorAction SilentlyContinue | Select-Object -First 1
        if (-not $folder) { "  FAIL: no capture folder"; $failures++; continue }
        Get-ChildItem $folder.FullName | ForEach-Object { '  {0,-28} {1,10:N0} bytes' -f $_.Name, $_.Length }
        $meta = Get-Content (Join-Path $folder.FullName 'metadata.json') -Raw | ConvertFrom-Json
        "  views: $($meta.session.views), $($meta.views.Count) captured; preset '$($meta.preset.name)'; " +
            "fps $([math]::Round($meta.performance.fps, 1)); gaze raw $(if ($meta.gaze) { '{0:F1}, {1:F1}' -f $meta.gaze.raw.xDegrees, $meta.gaze.raw.yDegrees } else { 'n/a' })"
        $files = @($meta.views | ForEach-Object { $_.file }) + @($meta.composite | ForEach-Object { $_.file }) + @($meta.viewer)
        foreach ($f in $files) {
            if (-not $f -or -not (Test-Path (Join-Path $folder.FullName $f))) { "  FAIL: missing '$f'"; $failures++ }
        }
        foreach ($v in $meta.views) {
            $png = Join-Path $folder.FullName ($v.file -replace '\.dds$', '-preview.png')
            if (Test-Path $png) {
                $img = [System.Drawing.Image]::FromFile($png)
                $ok = $img.Width -eq $v.imageRect.width -and $img.Height -eq $v.imageRect.height
                '  view {0}: {1}x{2} rect {3}x{4} at {5},{6} {7} {8}' -f $v.index, $img.Width, $img.Height, $v.imageRect.width,
                    $v.imageRect.height, $v.imageRect.x, $v.imageRect.y, $v.swapchain.dxgiFormat, $(if ($ok) { 'ok' } else { 'FAIL' })
                if (-not $ok) { $failures++ }
                $img.Dispose()
            }
        }
        $rows = (Get-Content (Join-Path $folder.FullName 'frametiming.csv')).Count - 1
        "  frametiming.csv: $rows frames"
        if ($rows -lt 10) { "  FAIL: too few frames"; $failures++ }
    }
} finally {
    if ($null -ne $original) { [IO.File]::WriteAllText($settingsFile, $original) } else { Remove-Item $settingsFile -ErrorAction SilentlyContinue }
}
if ($failures) { "$failures failure(s)" } else { 'All captures complete' }
