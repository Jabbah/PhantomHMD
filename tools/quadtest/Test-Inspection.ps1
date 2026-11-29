# Inspection overlay check (Phase 8): runs quadtest on this repo's PhantomHMD build with deliberate inner/outer view
# mismatches (--mismatch) and each inspection overlay in turn, and saves a capture of the viewer window per case to
# bin\inspect-<case>.png. The overlays are selected through settings.json, which is restored afterwards.
# It moves the cursor over the viewer, so leave the mouse alone while it runs.
# Usage: Test-Inspection.ps1 [-Runtime <manifest>] [-Cases 'tint','diff-all'] [-Seconds 5]
param([string]$Runtime = '', [string[]]$Cases = @(), [int]$Seconds = 5)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Resolve-Path (Join-Path $here '..\..')
if (-not $Runtime) { $Runtime = Join-Path $repo 'bin\x64\Release\phantomhmd-openxr.json' }
$exe = Join-Path $here 'bin\quadtest.exe'
$out = Join-Path $here 'bin\inspection.out'
$folder = Join-Path $env:LOCALAPPDATA 'PhantomHMD'
$settingsFile = Join-Path $folder 'settings.json'
$N = [NullString]::Value

Add-Type -AssemblyName System.Drawing
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class InspectWin {
  [DllImport("user32.dll")] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr c);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
}
'@
[InspectWin]::SetProcessDpiAwarenessContext([IntPtr](-4)) | Out-Null

# Each case: settings for the run, quadtest arguments, where to put the cursor (fraction of the left eye pane, or
# none), and how many captures to take (flicker: two, a half cycle apart).
$all = @(
    @{ Name = 'normal-all';   Settings = @{};                                   Args = '--mismatch all' },
    @{ Name = 'tint';         Settings = @{ inset_view = 1 };                   Args = '--mismatch all' },
    @{ Name = 'diff-none';    Settings = @{ inset_view = 3 };                   Args = '' },
    @{ Name = 'diff-all';     Settings = @{ inset_view = 3 };                   Args = '--mismatch all' },
    @{ Name = 'diff-exposure'; Settings = @{ inset_view = 3 }; Args = '--mismatch exposure' },
    @{ Name = 'flicker';      Settings = @{ inset_view = 2; inset_flicker_hz = 1 }; Args = '--mismatch all'; Captures = 2 },
    @{ Name = 'loupe-edge';   Settings = @{ magnifier = 8; magnifier_at_edge = 1 }; Args = '--mismatch shift'; Cursor = @(0.3, 0.45) },
    @{ Name = 'loupe-cursor'; Settings = @{ magnifier = 4 };                    Args = '--mismatch lod'; Cursor = @(0.5, 0.5) },
    @{ Name = 'reticle';      Settings = @{ gaze_reticle = 1 };                 Args = '--mismatch all'; Cursor = @(0.62, 0.4); Foveated = $true },
    @{ Name = 'loupe-stereo'; Settings = @{ magnifier = 4 };                    Args = '--stereo'; Cursor = @(0.5, 0.55) },
    # Both inner views side by side in one swapchain: the left inner view's right edge must not pick up the right one.
    @{ Name = 'atlas-edge';   Settings = @{ magnifier = 8; magnifier_at_edge = 1; inset_outline = 0 }; Args = '--atlas'; Cursor = @(0.8, 0.5) }
)
if ($Cases.Count) { $all = $all | Where-Object { $Cases -contains $_.Name } }

$original = if (Test-Path $settingsFile) { [IO.File]::ReadAllText($settingsFile) } else { $null }
function Set-Settings([hashtable]$values) {
    $settings = if ($original) { $original | ConvertFrom-Json } else { [pscustomobject]@{} }
    # Start from a known state for the overlays and the gaze.
    $base = @{ inset_view = 0; magnifier = 0; magnifier_at_edge = 0; gaze_reticle = 0; inset_outline = 1;
               gaze_source = 0; gaze_latency = 0; gaze_noise = 0; gaze_dropout_rate = 0; gaze_outside = 0 }
    foreach ($k in $values.Keys) { $base[$k] = $values[$k] }
    foreach ($k in $base.Keys) { $settings | Add-Member -NotePropertyName $k -NotePropertyValue $base[$k] -Force }
    [IO.File]::WriteAllText($settingsFile, ($settings | ConvertTo-Json -Depth 4))
}
function Save-Viewer([IntPtr]$h, [string]$path) {
    $r = New-Object InspectWin+RECT; [InspectWin]::GetWindowRect($h, [ref]$r) | Out-Null
    $bmp = New-Object System.Drawing.Bitmap ($r.R - $r.L), ($r.B - $r.T)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($r.L, $r.T, 0, 0, $bmp.Size); $bmp.Save($path); $g.Dispose(); $bmp.Dispose()
}

try {
    $env:XR_RUNTIME_JSON = $Runtime
    $env:DISABLE_XR_APILAYER_MBUCCHIA_toolkit = '1'
    $env:DISABLE_XR_APILAYER_MBUCCHIA_quad_views_foveated = '1'
    $env:XR_APILAYER_JABBAH_PERFMON_DISABLE = '1'
    $env:DISABLE_OpenXRObsMirror = '1'
    $env:DISABLE_XR_APILAYER_VIRTUALDESKTOP_OCULUS_COMPATIBILITY = '1'
    foreach ($case in $all) {
        Set-Settings $case.Settings
        # Park the cursor away from the viewer unless the case puts it somewhere.
        [InspectWin]::SetCursorPos(0, 0) | Out-Null
        $argList = @('--seconds', $Seconds, '--no-layers', '--no-tint') + ($case.Args -split ' ' | Where-Object { $_ })
        if (-not $case.Foveated) { $argList += '--no-foveated' }
        $p = Start-Process $exe -ArgumentList $argList -PassThru -WindowStyle Minimized -RedirectStandardOutput $out
        Start-Sleep -Seconds 2
        $h = [InspectWin]::FindWindow('PhantomHMDViewerWindow', $N)
        if ($h -eq [IntPtr]::Zero) { "=== $($case.Name): viewer window not found"; $p.WaitForExit(); continue }
        if ($case.Cursor) {
            $c = New-Object InspectWin+RECT; [InspectWin]::GetClientRect($h, [ref]$c) | Out-Null
            $pt = New-Object InspectWin+POINT
            # Side by side, letterboxed in the client area: square panes here (the default preset's FOV is square).
            $pane = [Math]::Floor([Math]::Min($c.R / 2, $c.B))
            $pt.X = [int]([Math]::Floor(($c.R - 2 * $pane) / 2) + $pane * $case.Cursor[0])
            $pt.Y = [int]([Math]::Floor(($c.B - $pane) / 2) + $pane * $case.Cursor[1])
            [InspectWin]::ClientToScreen($h, [ref]$pt) | Out-Null
            [InspectWin]::SetCursorPos($pt.X, $pt.Y) | Out-Null
        }
        Start-Sleep -Milliseconds 1200
        $count = if ($case.Captures) { $case.Captures } else { 1 }
        for ($i = 0; $i -lt $count; $i++) {
            $suffix = if ($count -gt 1) { "-$i" } else { '' }
            $path = Join-Path $here "bin\inspect-$($case.Name)$suffix.png"
            Save-Viewer $h $path
            if ($count -gt 1) { Start-Sleep -Milliseconds 500 }
        }
        $p.WaitForExit(($Seconds + 20) * 1000) | Out-Null
        $mode = (Get-Content $out | Select-String -Pattern '^Mode:|^Mismatches' | ForEach-Object { $_.Line }) -join '; '
        "=== $($case.Name) (exit $($p.ExitCode)): $mode -> bin\inspect-$($case.Name)*.png"
    }
} finally {
    [InspectWin]::SetCursorPos(200, 200) | Out-Null
    if ($null -ne $original) { [IO.File]::WriteAllText($settingsFile, $original) }
    elseif (Test-Path $settingsFile) { Remove-Item $settingsFile }
}
