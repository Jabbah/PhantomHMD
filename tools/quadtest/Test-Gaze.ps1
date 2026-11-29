# Scripted check of the emulated gaze (Phase 6): runs quadtest (quad views, foveated) on this repo's PhantomHMD
# build, moves the cursor over the viewer's eye panes and sends the gaze hotkeys (and the magnifier key, which holds
# the gaze), then prints quadtest's output (inner FOVs and the COMBINED_EYE_VARJO gaze, once a second) next to what was done when.
# Usage: Test-Gaze.ps1 [-Runtime <manifest>]
# The cursor is moved and Right Ctrl is pressed by this script: don't touch the mouse or keyboard while it runs.
param([string]$Runtime = '')
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Resolve-Path (Join-Path $here '..\..')
if (-not $Runtime) { $Runtime = Join-Path $repo 'bin\x64\Release\phantomhmd-openxr.json' }
$exe = Join-Path $here 'bin\quadtest.exe'
$log = Join-Path $here 'bin\gazetest.out'
$N = [NullString]::Value

Add-Type -AssemblyName System.Drawing
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class GazeTestWin {
  [DllImport("user32.dll")] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr c);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
}
'@
[GazeTestWin]::SetProcessDpiAwarenessContext([IntPtr](-4)) | Out-Null

function Send-Key([byte]$vk, [byte]$scan, [bool]$extended, [bool]$up) {
    $flags = 0
    if ($extended) { $flags = $flags -bor 1 }
    if ($up) { $flags = $flags -bor 2 }
    [GazeTestWin]::keybd_event($vk, $scan, $flags, [UIntPtr]::Zero)
}
# Hold Right Ctrl (look), tap a letter key (by scan code), release.
function Send-GazeKey([string]$letter) {
    $scans = @{ G = 0x22; L = 0x26; C = 0x2E; T = 0x14; N = 0x31; B = 0x30; O = 0x18; M = 0x32 }
    $vk = [byte][char]$letter
    Send-Key 0xA3 0x1D $true $false
    Start-Sleep -Milliseconds 50
    Send-Key $vk $scans[$letter] $false $false
    Start-Sleep -Milliseconds 30
    Send-Key $vk $scans[$letter] $false $true
    Start-Sleep -Milliseconds 50
    Send-Key 0xA3 0x1D $true $true
}

$env:XR_RUNTIME_JSON = $Runtime
$env:DISABLE_XR_APILAYER_MBUCCHIA_toolkit = '1'
$env:DISABLE_XR_APILAYER_MBUCCHIA_quad_views_foveated = '1'
$env:XR_APILAYER_JABBAH_PERFMON_DISABLE = '1'
$env:DISABLE_OpenXRObsMirror = '1'
$env:DISABLE_XR_APILAYER_VIRTUALDESKTOP_OCULUS_COMPATIBILITY = '1'
# The hotkeys save their changes to settings.json: it is restored afterwards.
$settingsFile = Join-Path $env:LOCALAPPDATA 'PhantomHMD\settings.json'
$originalSettings = if (Test-Path $settingsFile) { [IO.File]::ReadAllText($settingsFile) } else { $null }
function Restore-Settings {
    if ($null -ne $originalSettings) { [IO.File]::WriteAllText($settingsFile, $originalSettings) }
    else { Remove-Item $settingsFile -ErrorAction SilentlyContinue }
}
try {
$p = Start-Process $exe -ArgumentList @('--seconds', 36, '--no-layers') -PassThru -WindowStyle Minimized -RedirectStandardOutput $log
$start = Get-Date
function Stamp([string]$what) { '{0,5:F1}s  {1}' -f ((Get-Date) - $start).TotalSeconds, $what }

Start-Sleep -Seconds 4
$h = [GazeTestWin]::FindWindow('PhantomHMDViewerWindow', $N)
if ($h -eq [IntPtr]::Zero) { throw 'Viewer window not found' }
$c = New-Object GazeTestWin+RECT
[GazeTestWin]::GetClientRect($h, [ref]$c) | Out-Null
$o = New-Object GazeTestWin+POINT
[GazeTestWin]::ClientToScreen($h, [ref]$o) | Out-Null
# Side by side, letterboxed in the client area: square panes here (the default preset's FOV is square).
$pane = [Math]::Floor([Math]::Min($c.R / 2, $c.B)); $x0 = [Math]::Floor(($c.R - 2 * $pane) / 2); $y0 = [Math]::Floor(($c.B - $pane) / 2)
function Move-ToPane([int]$eye, [double]$u, [double]$v) {
    $x = $o.X + [int]($x0 + $eye * $pane + $u * $pane)
    $y = $o.Y + [int]($y0 + $v * $pane)
    [GazeTestWin]::SetCursorPos($x, $y) | Out-Null
}
function Capture([string]$name) {
    $r = New-Object GazeTestWin+RECT
    [GazeTestWin]::GetWindowRect($h, [ref]$r) | Out-Null
    $bmp = New-Object System.Drawing.Bitmap ($r.R - $r.L), ($r.B - $r.T)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($r.L, $r.T, 0, 0, $bmp.Size)
    $bmp.Save((Join-Path $here "bin\$name")); $g.Dispose(); $bmp.Dispose()
}

Move-ToPane 0 0.5 0.5;    Stamp 'cursor: left pane centre (expect gaze 0, 0)'; Start-Sleep -Seconds 2
Move-ToPane 0 0.65 0.4;   Stamp 'cursor: left pane u=0.65 v=0.40 (expect inset centre 25.2, 17.4 deg)'; Start-Sleep -Seconds 1
Capture 'gaze-left.png'; Start-Sleep -Seconds 1
Move-ToPane 1 0.25 0.75;  Stamp 'cursor: right pane u=0.25 v=0.75 (expect -38.1, -38.1 -> clamped -37.4)'; Start-Sleep -Seconds 1
Capture 'gaze-right.png'; Start-Sleep -Seconds 1
[GazeTestWin]::SetCursorPos($o.X - 50, $o.Y + 50) | Out-Null; Stamp 'cursor: outside the viewer (expect hold)'; Start-Sleep -Seconds 2
Move-ToPane 0 0.65 0.4;   Stamp 'cursor: back to u=0.65 v=0.40'; Start-Sleep -Seconds 1
Send-GazeKey 'L';         Stamp 'L: gaze lost (expect invalid, inset centred)'; Start-Sleep -Seconds 2
Send-GazeKey 'L';         Stamp 'L: gaze back'; Start-Sleep -Seconds 1
Send-GazeKey 'C';         Stamp 'C: hold (expect 25.2, 17.4)'; Start-Sleep -Milliseconds 500
Move-ToPane 1 0.25 0.75;  Stamp 'cursor: right pane (expect still 25.2, 17.4)'; Start-Sleep -Seconds 1
Send-GazeKey 'N'; Send-GazeKey 'N'; Send-GazeKey 'N'; Stamp 'N x3: noise 2 deg while held (expect no jitter)'; Start-Sleep -Seconds 2
Send-GazeKey 'C';         Stamp 'C: released (expect -37.4, -37.4 with jitter)'; Start-Sleep -Seconds 2
Send-GazeKey 'N'; Send-GazeKey 'N'; Stamp 'N x2: noise off'
Move-ToPane 0 0.65 0.4;   Stamp 'cursor: back to u=0.65 v=0.40'; Start-Sleep -Seconds 1
Send-GazeKey 'M';         Stamp 'M: magnifier 2x (expect the gaze held at 25.2, 17.4)'; Start-Sleep -Milliseconds 500
Move-ToPane 0 0.5 0.5;    Stamp 'cursor: left pane centre (expect still 25.2, 17.4)'; Start-Sleep -Seconds 2
Send-GazeKey 'M'; Send-GazeKey 'M'; Send-GazeKey 'M'; Stamp 'M x3: magnifier off (expect 0, 0)'; Start-Sleep -Seconds 1
Send-GazeKey 'G';         Stamp 'G: random saccades (expect a new gaze every second or so)'; Start-Sleep -Seconds 3
Send-GazeKey 'G'; Send-GazeKey 'G'; Send-GazeKey 'G'; Stamp 'G x3: back to the cursor (via pattern and script)'
$p.WaitForExit(40000) | Out-Null
} finally {
    Restore-Settings
}
''
Get-Content $log | Where-Object { $_ -match '^t=|view [23]|gaze' }
