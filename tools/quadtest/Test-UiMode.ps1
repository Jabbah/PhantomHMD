# Scripted check of UI mode (Phase 12): runs quadtest --ui (a 960x540 window mirrored as a 1.0 x 0.5625 m quad 1 m
# ahead) on this repo's PhantomHMD build with ui_mode unset (UI mode on by default), points at the UI through the
# viewer's eye panes, toggles UI mode (Right Ctrl + U), clicks and scrolls, then prints what the window got next to
# what was expected, and the ui_mode saved. settings.json is restored afterwards.
# Usage: Test-UiMode.ps1 [-Runtime <manifest>]
# The cursor is moved and keys are pressed by this script: don't touch the mouse or keyboard while it runs.
param([string]$Runtime = '')
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Resolve-Path (Join-Path $here '..\..')
if (-not $Runtime) { $Runtime = Join-Path $repo 'bin\x64\Release\phantomhmd-openxr.json' }
$exe = Join-Path $here 'bin\quadtest.exe'
$log = Join-Path $here 'bin\uimode.out'
$N = [NullString]::Value

Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class UiTestWin {
  [DllImport("user32.dll")] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern int GetSystemMetrics(int i);
  [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr c);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
  [DllImport("user32.dll")] public static extern void mouse_event(uint flags, int dx, int dy, int data, UIntPtr extra);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
}
'@
[UiTestWin]::SetProcessDpiAwarenessContext([IntPtr](-4)) | Out-Null

function Send-Key([byte]$vk, [byte]$scan, [bool]$extended, [bool]$up) {
    $flags = 0
    if ($extended) { $flags = $flags -bor 1 }
    if ($up) { $flags = $flags -bor 2 }
    [UiTestWin]::keybd_event($vk, $scan, $flags, [UIntPtr]::Zero)
}
# Right Ctrl (look) + U: toggles UI mode.
function Send-UiModeKey {
    Send-Key 0xA3 0x1D $true $false
    Start-Sleep -Milliseconds 50
    Send-Key 0x55 0x16 $false $false
    Start-Sleep -Milliseconds 30
    Send-Key 0x55 0x16 $false $true
    Start-Sleep -Milliseconds 50
    Send-Key 0xA3 0x1D $true $true
}

$env:XR_RUNTIME_JSON = $Runtime
$env:DISABLE_XR_APILAYER_MBUCCHIA_toolkit = '1'
$env:DISABLE_XR_APILAYER_MBUCCHIA_quad_views_foveated = '1'
$env:XR_APILAYER_JABBAH_PERFMON_DISABLE = '1'
$env:DISABLE_OpenXRObsMirror = '1'
$env:DISABLE_XR_APILAYER_VIRTUALDESKTOP_OCULUS_COMPATIBILITY = '1'
$settingsFile = Join-Path $env:LOCALAPPDATA 'PhantomHMD\settings.json'
$originalSettings = if (Test-Path $settingsFile) { [IO.File]::ReadAllText($settingsFile) } else { $null }
function Restore-Settings {
    if ($null -ne $originalSettings) { [IO.File]::WriteAllText($settingsFile, $originalSettings) }
    else { Remove-Item $settingsFile -ErrorAction SilentlyContinue }
}
$p = $null
try {
# Start from the default: no ui_mode in settings.json.
$settings = if ($originalSettings) { $originalSettings | ConvertFrom-Json } else { [pscustomobject]@{} }
$settings.PSObject.Properties.Remove('ui_mode')
New-Item -ItemType Directory -Force (Split-Path $settingsFile) | Out-Null
[IO.File]::WriteAllText($settingsFile, ($settings | ConvertTo-Json -Depth 4))
$p = Start-Process $exe -ArgumentList @('--seconds', 22, '--ui') -PassThru -WindowStyle Minimized -RedirectStandardOutput $log
$start = Get-Date
$marks = @()
function Stamp([string]$what) { $script:marks += ('{0,5:F1}s  {1}' -f ((Get-Date) - $start).TotalSeconds, $what) }

Start-Sleep -Seconds 4
$h = [UiTestWin]::FindWindow('PhantomHMDViewerWindow', $N)
if ($h -eq [IntPtr]::Zero) { throw 'Viewer window not found' }
$c = New-Object UiTestWin+RECT
[UiTestWin]::GetClientRect($h, [ref]$c) | Out-Null
$o = New-Object UiTestWin+POINT
[UiTestWin]::ClientToScreen($h, [ref]$o) | Out-Null
# Side by side, letterboxed in the client area: square panes here (the default preset's FOV is square).
$pane = [Math]::Floor([Math]::Min($c.R / 2, $c.B)); $x0 = [Math]::Floor(($c.R - 2 * $pane) / 2); $y0 = [Math]::Floor(($c.B - $pane) / 2)
# SetCursorPos() from another process doesn't reach the low-level mouse hook, so moves are injected: absolute, over
# the virtual desktop (0..65535).
$vx = [UiTestWin]::GetSystemMetrics(76); $vy = [UiTestWin]::GetSystemMetrics(77)
$vw = [UiTestWin]::GetSystemMetrics(78); $vh = [UiTestWin]::GetSystemMetrics(79)
function Move-To([int]$x, [int]$y) {
    $nx = [int][Math]::Round(($x - $vx + 0.5) * 65536 / $vw)
    $ny = [int][Math]::Round(($y - $vy + 0.5) * 65536 / $vh)
    [UiTestWin]::mouse_event(0x8001 -bor 0x4000, $nx, $ny, 0, [UIntPtr]::Zero)
}
function Move-ToPane([int]$eye, [double]$u, [double]$v) {
    Move-To ($o.X + [int]($x0 + $eye * $pane + $u * $pane)) ($o.Y + [int]($y0 + $v * $pane))
}
function Click { [UiTestWin]::mouse_event(2, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 60; [UiTestWin]::mouse_event(4, 0, 0, 0, [UIntPtr]::Zero) }
function Wheel { [UiTestWin]::mouse_event(0x800, 0, 0, 120, [UIntPtr]::Zero) }

# The default preset: FOV +-57.5 deg, IPD 63 mm, head at the origin. Left pane centre: the left eye's straight-ahead
# ray hits the UI at x = -0.0315 m, so u = 0.4685 -> 449,270 in the 960x540 window.
Move-ToPane 0 0.5 0.51;  Start-Sleep -Milliseconds 50
Move-ToPane 0 0.5 0.5;   Stamp 'ui_mode missing (default on): left pane centre (expect 449,270)'; Start-Sleep -Milliseconds 800
Send-UiModeKey;          Stamp 'Right Ctrl + U: UI mode off'; Start-Sleep -Milliseconds 400
Move-ToPane 0 0.6 0.55;  Stamp 'left pane u=0.6 v=0.55 (expect nothing sent)'; Start-Sleep -Milliseconds 800
Click;                   Stamp 'click (expect nothing sent)'; Start-Sleep -Milliseconds 500
Send-UiModeKey;          Stamp 'Right Ctrl + U: UI mode on'; Start-Sleep -Milliseconds 400
Move-ToPane 1 0.5 0.5;   Stamp 'right pane centre (expect 510,270)'; Start-Sleep -Milliseconds 800
Move-ToPane 0 0.6 0.55;  Stamp 'left pane u=0.6 v=0.55 (expect 751,420)'; Start-Sleep -Milliseconds 800
Click;                   Stamp 'click (expect left down/up at 751,420)'; Start-Sleep -Milliseconds 500
Wheel;                   Stamp 'wheel (expect wheel 120 at 751,420)'; Start-Sleep -Milliseconds 500
Move-ToPane 0 0.5 0.9;   Stamp 'left pane v=0.9, below the UI (expect no move, GetCursorPos stays 751,420)'; Start-Sleep -Milliseconds 800
Click;                   Stamp 'click off the UI (expect nothing sent)'; Start-Sleep -Milliseconds 500
Move-To ($o.X + 20) ($o.Y - 60); Stamp 'outside the viewer (expect GetCursorPos real)'; Start-Sleep -Milliseconds 800
Move-ToPane 0 0.5 0.5;   Stamp 'left pane centre again (expect 449,270)'; Start-Sleep -Milliseconds 800
Send-UiModeKey;          Stamp 'Right Ctrl + U: UI mode off (saved as ui_mode 0)'; Start-Sleep -Milliseconds 400
Move-ToPane 0 0.6 0.55;  Stamp 'left pane u=0.6 v=0.55 (expect nothing sent)'; Start-Sleep -Milliseconds 800
$p.WaitForExit(30000) | Out-Null
} finally {
    if ($p -and -not $p.HasExited) { $p.WaitForExit(30000) | Out-Null }
    $savedUiMode = (Get-Content $settingsFile -Raw | ConvertFrom-Json).ui_mode
    Restore-Settings
}
$marks
''
Get-Content $log | Where-Object { $_ -match '^ui:|FAILED' }
''
Get-Content (Join-Path $env:LOCALAPPDATA 'PhantomHMD\OpenXR.log') | Where-Object { $_ -match 'UI mode' }
"ui_mode saved at the end: $savedUiMode (expect 0)"
