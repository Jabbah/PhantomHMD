# Scripted check of PhantomHMD's settings panel docked in the viewer, and of the panel staying above a maximized viewer:
# runs quadtest --ui on this repo's PhantomHMD build three times (settings.json restored afterwards).
# Run 1 (docked): the panel is a borderless window over the right edge of the viewer's client area, its full height,
# and on top; it follows the viewer when the viewer is maximized (a double click on its title bar) and restored.
# Run 2 (docked, collapsed): the panel is a small tab in the viewer's top right corner; a click on it expands it.
# Run 3 (floating, placed over the viewer): the panel is still on top once the viewer is maximized.
# Screenshots of the viewer go to -OutDir. It moves the mouse and clicks, so leave both alone while it runs.
# Usage: Test-PanelDock.ps1 [-Runtime <manifest>] [-OutDir <folder>]
param([string]$Runtime = '', [string]$OutDir = '')
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Resolve-Path (Join-Path $here '..\..')
if (-not $Runtime) { $Runtime = Join-Path $repo 'bin\x64\Release\phantomhmd-openxr.json' }
if (-not $OutDir) { $OutDir = Join-Path $env:TEMP 'phantomhmd-paneldock' }
New-Item -ItemType Directory -Force $OutDir | Out-Null
$exe = Join-Path $here 'bin\quadtest.exe'
$N = [NullString]::Value

Add-Type -AssemblyName System.Drawing
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class DockTestWin {
  [DllImport("user32.dll")] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool IsZoomed(IntPtr h);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] public static extern IntPtr WindowFromPoint(POINT p);
  [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr h);
  [DllImport("user32.dll", EntryPoint = "GetWindowLongPtrW")] public static extern IntPtr GetWindowLongPtr(IntPtr h, int i);
  [DllImport("user32.dll")] public static extern int GetSystemMetrics(int i);
  [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr c);
  [DllImport("user32.dll")] public static extern void mouse_event(uint flags, int dx, int dy, int data, UIntPtr extra);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
}
'@
[DockTestWin]::SetProcessDpiAwarenessContext([IntPtr](-4)) | Out-Null
$vx = [DockTestWin]::GetSystemMetrics(76); $vy = [DockTestWin]::GetSystemMetrics(77)
$vw = [DockTestWin]::GetSystemMetrics(78); $vh = [DockTestWin]::GetSystemMetrics(79)
function Move-To([int]$x, [int]$y) {
    $nx = [int][Math]::Round(($x - $vx + 0.5) * 65536 / $vw)
    $ny = [int][Math]::Round(($y - $vy + 0.5) * 65536 / $vh)
    [DockTestWin]::mouse_event(0x8001 -bor 0x4000, $nx, $ny, 0, [UIntPtr]::Zero)
}
function Click { [DockTestWin]::mouse_event(2, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 30; [DockTestWin]::mouse_event(4, 0, 0, 0, [UIntPtr]::Zero) }
function DoubleClick-Title($h) {
    $r = New-Object DockTestWin+RECT; [DockTestWin]::GetWindowRect($h, [ref]$r) | Out-Null
    Move-To ([int]($r.L + ($r.R - $r.L) * 0.3)) ($r.T + 12); Start-Sleep -Milliseconds 100
    Click; Start-Sleep -Milliseconds 60; Click; Start-Sleep -Milliseconds 1200
}
function Get-ClientScreen($h) {
    $c = New-Object DockTestWin+RECT; [DockTestWin]::GetClientRect($h, [ref]$c) | Out-Null
    $o = New-Object DockTestWin+POINT; [DockTestWin]::ClientToScreen($h, [ref]$o) | Out-Null
    @{L = $o.X; T = $o.Y; R = $o.X + $c.R; B = $o.Y + $c.B}
}
function Get-Rect($h) { $r = New-Object DockTestWin+RECT; [DockTestWin]::GetWindowRect($h, [ref]$r) | Out-Null; @{L = $r.L; T = $r.T; R = $r.R; B = $r.B} }
function On-Top($h, $r) {
    $pt = New-Object DockTestWin+POINT; $pt.X = [int](($r.L + $r.R) / 2); $pt.Y = [int](($r.T + $r.B) / 2)
    [DockTestWin]::WindowFromPoint($pt) -eq $h
}
function Save-Shot($r, [string]$name) {
    $w = $r.R - $r.L; $hgt = $r.B - $r.T
    $bmp = New-Object System.Drawing.Bitmap $w, $hgt
    $g = [System.Drawing.Graphics]::FromImage($bmp); $g.CopyFromScreen($r.L, $r.T, 0, 0, $bmp.Size); $g.Dispose()
    $file = Join-Path $OutDir "$name.png"; $bmp.Save($file); $bmp.Dispose(); $file
}
function Describe-Docked($viewer, $panel, [string]$label, [int]$logicalWidth, [int]$logicalHeight) {
    $c = Get-ClientScreen $viewer; $p = Get-Rect $panel
    $scale = [DockTestWin]::GetDpiForWindow($viewer) / 96.0
    $ew = [Math]::Min($c.R - $c.L, [int][Math]::Truncate($logicalWidth * $scale))
    $eh = if ($logicalHeight) { [Math]::Min($c.B - $c.T, [int][Math]::Truncate($logicalHeight * $scale)) } else { $c.B - $c.T }
    $style = [int64][DockTestWin]::GetWindowLongPtr($panel, -16)
    $ok = $p.R -eq $c.R -and $p.T -eq $c.T -and ($p.R - $p.L) -eq $ew -and ($p.B - $p.T) -eq $eh
    "{0}: viewer maximized {1}, client {2},{3}-{4},{5}; panel {6},{7} {8}x{9} (expected {10}x{11} at the client's top right: {12}), caption {13}, on top {14}" -f $label,
        [DockTestWin]::IsZoomed($viewer), $c.L, $c.T, $c.R, $c.B, $p.L, $p.T, ($p.R - $p.L), ($p.B - $p.T), $ew, $eh, $ok,
        (($style -band 0xC00000) -ne 0), (On-Top $panel $p)
}
function Start-App([int]$seconds) {
    $proc = Start-Process $exe -ArgumentList @('--seconds', $seconds, '--ui') -PassThru
    for ($i = 0; $i -lt 400; $i++) {
        $v = [DockTestWin]::FindWindow('PhantomHMDViewerWindow', $N); $pn = [DockTestWin]::FindWindow('PhantomHMDSettingsPanel', $N)
        if ($v -ne [IntPtr]::Zero -and $pn -ne [IntPtr]::Zero -and [DockTestWin]::IsWindowVisible($pn)) { break }
        Start-Sleep -Milliseconds 25
    }
    Start-Sleep -Seconds 2
    @{proc = $proc; viewer = [DockTestWin]::FindWindow('PhantomHMDViewerWindow', $N); panel = [DockTestWin]::FindWindow('PhantomHMDSettingsPanel', $N)}
}
function Write-Settings($values) {
    $s = if ($originalSettings) { $originalSettings | ConvertFrom-Json } else { [pscustomobject]@{} }
    $s.PSObject.Properties.Remove('viewer_maximized')
    foreach ($k in $values.Keys) { $s | Add-Member -NotePropertyName $k -NotePropertyValue $values[$k] -Force }
    [IO.File]::WriteAllText($settingsFile, ($s | ConvertTo-Json -Depth 4))
}

$env:XR_RUNTIME_JSON = $Runtime
$env:DISABLE_XR_APILAYER_MBUCCHIA_toolkit = '1'
$env:DISABLE_XR_APILAYER_MBUCCHIA_quad_views_foveated = '1'
$env:XR_APILAYER_JABBAH_PERFMON_DISABLE = '1'
$env:DISABLE_OpenXRObsMirror = '1'
$env:DISABLE_XR_APILAYER_VIRTUALDESKTOP_OCULUS_COMPATIBILITY = '1'
$settingsFile = Join-Path $env:LOCALAPPDATA 'PhantomHMD\settings.json'
$runtimeLog = Join-Path $env:LOCALAPPDATA 'PhantomHMD\OpenXR.log'
$originalSettings = if (Test-Path $settingsFile) { [IO.File]::ReadAllText($settingsFile) } else { $null }
New-Item -ItemType Directory -Force (Split-Path $settingsFile) | Out-Null
# The viewer in a known place, so it can be maximized and restored.
$viewerPlace = @{viewer_left = 200; viewer_top = 200; viewer_right = 1900; viewer_bottom = 1200; panel_open = 1}

try {
    # Run 1: docked.
    Write-Settings ($viewerPlace + @{panel_docked = 1; panel_collapsed = 0})
    $a = Start-App 18
    Describe-Docked $a.viewer $a.panel 'run 1 docked' 440 0
    Save-Shot (Get-Rect $a.viewer) 'dock-normal'
    DoubleClick-Title $a.viewer
    Describe-Docked $a.viewer $a.panel 'run 1 after maximizing' 440 0
    Save-Shot (Get-ClientScreen $a.viewer) 'dock-maximized'
    DoubleClick-Title $a.viewer
    Describe-Docked $a.viewer $a.panel 'run 1 after restoring' 440 0
    $a.proc.WaitForExit(30000) | Out-Null

    # Run 2: docked and collapsed; a click on the tab expands it.
    Write-Settings ($viewerPlace + @{panel_docked = 1; panel_collapsed = 1})
    $a = Start-App 12
    Describe-Docked $a.viewer $a.panel 'run 2 collapsed' 30 90
    Save-Shot (Get-Rect $a.viewer) 'dock-collapsed'
    $p = Get-Rect $a.panel
    Move-To ([int](($p.L + $p.R) / 2)) ([int](($p.T + $p.B) / 2)); Start-Sleep -Milliseconds 200; Click; Start-Sleep -Milliseconds 800
    Describe-Docked $a.viewer $a.panel 'run 2 after a click on the tab' 440 0
    "run 2: panel_collapsed saved {0}" -f (Get-Content $settingsFile -Raw | ConvertFrom-Json).panel_collapsed
    $a.proc.WaitForExit(30000) | Out-Null

    # Run 3: floating, over the viewer; still on top once the viewer is maximized.
    Write-Settings ($viewerPlace + @{panel_docked = 0; panel_left = 400; panel_top = 300; panel_right = 900; panel_bottom = 1000})
    $a = Start-App 12
    $p = Get-Rect $a.panel
    "run 3 floating: panel {0},{1} {2}x{3}, on top {4}" -f $p.L, $p.T, ($p.R - $p.L), ($p.B - $p.T), (On-Top $a.panel $p)
    DoubleClick-Title $a.viewer
    $p = Get-Rect $a.panel
    "run 3 after maximizing the viewer (maximized {0}): panel on top {1}" -f [DockTestWin]::IsZoomed($a.viewer), (On-Top $a.panel $p)
    Save-Shot (Get-ClientScreen $a.viewer) 'floating-maximized'
    $a.proc.WaitForExit(30000) | Out-Null
    Get-Content $runtimeLog | Where-Object { $_ -match 'Settings panel|keyboard focus' }
} finally {
    if ($null -ne $originalSettings) { [IO.File]::WriteAllText($settingsFile, $originalSettings) }
    else { Remove-Item $settingsFile -ErrorAction SilentlyContinue }
}
