# Scripted check of the viewer layout and zoom (Phase 13): runs quadtest --ui once per layout/zoom case on this repo's
# PhantomHMD build, with the case set in settings.json (restored afterwards). A case is <layout>-<zoom>[-wide|-tall]:
# wide and tall also set the viewer window to a 1600x500 or 600x1000 placement, so the panes are letterboxed. In each
# case it points at the UI through each eye pane (the panes fill the largest box of the layout's aspect ratio in the
# client area, centred) and prints what quadtest saw (the UI window's GetCursorPos and the emulated gaze) next to what
# that pane point should give, and saves a capture of the viewer to bin\layout-<case>.png. The live case also changes
# the layout (Right Ctrl + Y) and the zoom (Right Ctrl + the wheel, Right Ctrl + 0) while running, checks the window
# keeps its size, then resizes it and saves bin\layout-live-resized.png.
# Usage: Test-ViewerLayout.ps1 [-Cases 'both-1','stacked-2-wide'] [-Runtime <manifest>]
# The cursor is moved and keys are pressed by this script: don't touch the mouse or keyboard while it runs.
param([string[]]$Cases = @('both-1', 'stacked-1', 'left-1', 'right-1', 'both-2', 'stacked-2', 'left-4',
                          'both-1-tall', 'left-2-wide', 'stacked-1-wide', 'stacked-2-wide', 'both-2-tall', 'live'),
      [string]$Runtime = '')
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Resolve-Path (Join-Path $here '..\..')
if (-not $Runtime) { $Runtime = Join-Path $repo 'bin\x64\Release\phantomhmd-openxr.json' }
$exe = Join-Path $here 'bin\quadtest.exe'
$N = [NullString]::Value

Add-Type -AssemblyName System.Drawing
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class LayoutTestWin {
  [DllImport("user32.dll")] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr a, int x, int y, int w, int c, uint f);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] public static extern int GetSystemMetrics(int i);
  [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr c);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
  [DllImport("user32.dll")] public static extern void mouse_event(uint flags, int dx, int dy, int data, UIntPtr extra);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
}
'@
[LayoutTestWin]::SetProcessDpiAwarenessContext([IntPtr](-4)) | Out-Null

function Send-Key([byte]$vk, [byte]$scan, [bool]$extended, [bool]$up) {
    $flags = 0
    if ($extended) { $flags = $flags -bor 1 }
    if ($up) { $flags = $flags -bor 2 }
    [LayoutTestWin]::keybd_event($vk, $scan, $flags, [UIntPtr]::Zero)
}
function Send-LookKey([byte]$vk, [byte]$scan) {
    Send-Key 0xA3 0x1D $true $false; Start-Sleep -Milliseconds 50
    Send-Key $vk $scan $false $false; Start-Sleep -Milliseconds 30
    Send-Key $vk $scan $false $true; Start-Sleep -Milliseconds 50
    Send-Key 0xA3 0x1D $true $true
}
function Send-LookWheel([int]$notches) {
    Send-Key 0xA3 0x1D $true $false; Start-Sleep -Milliseconds 50
    [LayoutTestWin]::mouse_event(0x800, 0, 0, 120 * $notches, [UIntPtr]::Zero); Start-Sleep -Milliseconds 50
    Send-Key 0xA3 0x1D $true $true
}
$vx = [LayoutTestWin]::GetSystemMetrics(76); $vy = [LayoutTestWin]::GetSystemMetrics(77)
$vw = [LayoutTestWin]::GetSystemMetrics(78); $vh = [LayoutTestWin]::GetSystemMetrics(79)
# SetCursorPos() from another process doesn't reach the low-level mouse hook: inject absolute moves.
function Move-To([int]$x, [int]$y) {
    $nx = [int][Math]::Round(($x - $vx + 0.5) * 65536 / $vw)
    $ny = [int][Math]::Round(($y - $vy + 0.5) * 65536 / $vh)
    [LayoutTestWin]::mouse_event(0x8001 -bor 0x4000, $nx, $ny, 0, [UIntPtr]::Zero)
}

# The default preset: FOV +-57.5 deg both ways, IPD 63 mm, head at the origin. quadtest --ui: a 960x540 window
# mirrored as a 1.0 x 0.5625 m quad 1 m ahead.
$T = [Math]::Tan(57.5 * [Math]::PI / 180)
# The panes as viewer_layout.cpp lays them out: one eye's aspect ratio is its FOV's (1 here). Zoomed in, each pane
# grows about its 1x centre into its cell (its share of the client area), up to the eye image's edges; l/r/t/b are the
# tangents it shows.
function Get-Panes([string]$layout, [double]$w, [double]$h, [double]$zoom) {
    $sx = if ($layout -eq 'both') { 2 } else { 1 }
    $sy = if ($layout -eq 'stacked') { 2 } else { 1 }
    $aspect = $sx / $sy
    $bw = $w; $bh = $w / $aspect
    if ($bh -gt $h) { $bh = $h; $bw = $h * $aspect }
    $pw = [Math]::Floor($bw / $sx + 0.001); $ph = [Math]::Floor($bh / $sy + 0.001)
    $x0 = [Math]::Floor(($w - $pw * $sx) / 2); $y0 = [Math]::Floor(($h - $ph * $sy) / 2)
    $panes = switch ($layout) {
        'both'    { @(@{eye = 0; x = $x0; y = $y0; cx0 = 0; cy0 = 0; cx1 = $x0 + $pw; cy1 = $h},
                      @{eye = 1; x = $x0 + $pw; y = $y0; cx0 = $x0 + $pw; cy0 = 0; cx1 = $w; cy1 = $h}) }
        'stacked' { @(@{eye = 0; x = $x0; y = $y0; cx0 = 0; cy0 = 0; cx1 = $w; cy1 = $y0 + $ph},
                      @{eye = 1; x = $x0; y = $y0 + $ph; cx0 = 0; cy0 = $y0 + $ph; cx1 = $w; cy1 = $h}) }
        'left'    { @(@{eye = 0; x = $x0; y = $y0; cx0 = 0; cy0 = 0; cx1 = $w; cy1 = $h}) }
        'right'   { @(@{eye = 1; x = $x0; y = $y0; cx0 = 0; cy0 = 0; cx1 = $w; cy1 = $h}) }
    }
    foreach ($p in $panes) {
        $cx = $p.x + $pw / 2; $cy = $p.y + $ph / 2; $iw = $pw * $zoom; $ih = $ph * $zoom
        $ix0 = $cx - $iw / 2; $iy0 = $cy - $ih / 2
        $px0 = [Math]::Max($p.cx0, [Math]::Ceiling($ix0 - 0.001)); $py0 = [Math]::Max($p.cy0, [Math]::Ceiling($iy0 - 0.001))
        $px1 = [Math]::Min($p.cx1, [Math]::Floor($cx + $iw / 2 + 0.001)); $py1 = [Math]::Min($p.cy1, [Math]::Floor($cy + $ih / 2 + 0.001))
        $p.x = $px0; $p.y = $py0; $p.w = $px1 - $px0; $p.h = $py1 - $py0
        $p.l = -$T + ($px0 - $ix0) / $iw * 2 * $T; $p.r = -$T + ($px1 - $ix0) / $iw * 2 * $T
        $p.t = $T - ($py0 - $iy0) / $ih * 2 * $T; $p.b = $T - ($py1 - $iy0) / $ih * 2 * $T
    }
    $panes
}
# What pointing at (u, v) of a pane should give: the UI window pixel and the gaze (degrees).
function Get-Expected($pane, [double]$u, [double]$v) {
    $tx = $pane.l + $u * ($pane.r - $pane.l)
    $ty = $pane.t + $v * ($pane.b - $pane.t)
    $eyeX = if ($pane.eye -eq 0) { -0.0315 } else { 0.0315 }
    $ux = ($eyeX + $tx + 0.5) * 960
    $uy = (0.28125 - $ty) / 0.5625 * 540
    $yaw = [Math]::Atan($tx) * 180 / [Math]::PI
    $pitch = [Math]::Atan($ty) * 180 / [Math]::PI
    '{0:F0},{1:F0}  gaze yaw {2:F1} pitch {3:F1}' -f $ux, $uy, $yaw, $pitch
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

try {
foreach ($case in $Cases) {
    $layout, $zoomText, $shape = $case -split '-'
    if ($case -eq 'live') { $layout = 'both'; $zoomText = '1' }
    $zoom = [double]$zoomText
    $settings = if ($originalSettings) { $originalSettings | ConvertFrom-Json } else { [pscustomobject]@{} }
    foreach ($k in 'viewer_layout', 'viewer_zoom', 'ui_mode', 'gaze_source') { $settings.PSObject.Properties.Remove($k) }
    if ($shape) {
        $size = if ($shape -eq 'wide') { @(1600, 500) } else { @(600, 1000) }
        foreach ($k in 'viewer_left', 'viewer_top', 'viewer_right', 'viewer_bottom') { $settings.PSObject.Properties.Remove($k) }
        $settings | Add-Member viewer_left 100
        $settings | Add-Member viewer_top 100
        $settings | Add-Member viewer_right (100 + $size[0])
        $settings | Add-Member viewer_bottom (100 + $size[1])
    }
    $settings | Add-Member viewer_layout $layout
    $settings | Add-Member viewer_zoom $zoom
    $settings | Add-Member ui_mode 1
    New-Item -ItemType Directory -Force (Split-Path $settingsFile) | Out-Null
    [IO.File]::WriteAllText($settingsFile, ($settings | ConvertTo-Json -Depth 4))

    $log = Join-Path $here "bin\layout-$case.out"
    $p = Start-Process $exe -ArgumentList @('--seconds', $(if ($case -eq 'live') { 24 } else { 14 }), '--ui') -PassThru -WindowStyle Minimized -RedirectStandardOutput $log
    Start-Sleep -Seconds 4
    $h = [LayoutTestWin]::FindWindow('PhantomHMDViewerWindow', $N)
    if ($h -eq [IntPtr]::Zero) { "${case}: viewer window not found"; $p.WaitForExit(30000) | Out-Null; continue }
    $c = New-Object LayoutTestWin+RECT
    [LayoutTestWin]::GetClientRect($h, [ref]$c) | Out-Null
    $o = New-Object LayoutTestWin+POINT
    [LayoutTestWin]::ClientToScreen($h, [ref]$o) | Out-Null
    $panes = Get-Panes $layout $c.R $c.B $zoom
    "=== $case : client $($c.R)x$($c.B), panes " + (($panes | ForEach-Object { "$($_.w)x$($_.h) at $($_.x),$($_.y)" }) -join ', ')

    $expected = @()
    foreach ($pane in $panes) {
        foreach ($uv in @(@(0.6, 0.55), @(0.4, 0.45))) {
            $x = $o.X + [int]($pane.x + $uv[0] * $pane.w); $y = $o.Y + [int]($pane.y + $uv[1] * $pane.h)
            Move-To $x ($y + 2); Start-Sleep -Milliseconds 50; Move-To $x $y
            $expected += "eye $($pane.eye) pane u=$($uv[0]) v=$($uv[1]): expect " + (Get-Expected $pane $uv[0] $uv[1])
            Start-Sleep -Milliseconds 1300
        }
    }
    $r = New-Object LayoutTestWin+RECT
    [LayoutTestWin]::GetWindowRect($h, [ref]$r) | Out-Null
    $bmp = New-Object System.Drawing.Bitmap ($r.R - $r.L), ($r.B - $r.T)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($r.L, $r.T, 0, 0, $bmp.Size)
    $bmp.Save((Join-Path $here "bin\layout-$case.png")); $g.Dispose(); $bmp.Dispose()

    if ($case -eq 'live') {
        # Right Ctrl + Y: next layout (stacked), letterboxed in the same window. Then 4 wheel notches while looking: 2x.
        $before = "$($c.R)x$($c.B)"
        Move-To ($o.X + 20) ($o.Y - 60)
        Send-LookKey 0x59 0x15; Start-Sleep -Milliseconds 800
        [LayoutTestWin]::GetClientRect($h, [ref]$c) | Out-Null
        "after Right Ctrl + Y (stacked): client $($c.R)x$($c.B) (was $before)"
        Send-LookWheel 4; Start-Sleep -Milliseconds 800
        [LayoutTestWin]::GetWindowRect($h, [ref]$r) | Out-Null
        $bmp = New-Object System.Drawing.Bitmap ($r.R - $r.L), ($r.B - $r.T)
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $g.CopyFromScreen($r.L, $r.T, 0, 0, $bmp.Size)
        $bmp.Save((Join-Path $here "bin\layout-live-stacked-wheel.png")); $g.Dispose(); $bmp.Dispose()
        Send-LookKey 0x30 0x0B; Start-Sleep -Milliseconds 500
        Send-LookKey 0x59 0x15; Start-Sleep -Milliseconds 300
        Send-LookKey 0x59 0x15; Start-Sleep -Milliseconds 300
        Send-LookKey 0x59 0x15; Start-Sleep -Milliseconds 800
        [LayoutTestWin]::GetClientRect($h, [ref]$c) | Out-Null
        "after 3 more Right Ctrl + Y (back to both): client $($c.R)x$($c.B) (was $before)"
        # Zoomed in, resize the window (any shape) while running, then capture: the image must fill the new size,
        # letterboxed, with nothing stale at the edges.
        Send-LookWheel 3; Start-Sleep -Milliseconds 300
        [LayoutTestWin]::GetWindowRect($h, [ref]$r) | Out-Null
        foreach ($step in 0..10) {
            [LayoutTestWin]::SetWindowPos($h, [IntPtr]::Zero, $r.L, $r.T, 600 + 20 * $step, 900 - 30 * $step, 0x14) | Out-Null
            Start-Sleep -Milliseconds 30
        }
        Start-Sleep -Milliseconds 800
        [LayoutTestWin]::GetWindowRect($h, [ref]$r) | Out-Null
        $bmp = New-Object System.Drawing.Bitmap ($r.R - $r.L), ($r.B - $r.T)
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $g.CopyFromScreen($r.L, $r.T, 0, 0, $bmp.Size)
        $bmp.Save((Join-Path $here "bin\layout-live-resized.png")); $g.Dispose(); $bmp.Dispose()
        Send-LookKey 0x30 0x0B; Start-Sleep -Milliseconds 300
    }
    Move-To ($o.X + 20) ($o.Y - 60)
    $p.WaitForExit(30000) | Out-Null
    $expected
    # The UI window's cursor and the gaze, each time they change.
    $last = ''
    Get-Content $log | Where-Object { $_ -match '^ui: GetCursorPos|gaze valid' } | ForEach-Object {
        $line = $_.Trim()
        if ($line -ne $last) { "  $line" }
        $last = $line
    }
    if ($case -eq 'live') {
        Get-Content $runtimeLog | Where-Object { $_ -match 'Viewer (layout|zoom)' }
    }
    Get-Content $log | Where-Object { $_ -match 'FAILED' }
}
} finally {
    if ($null -ne $originalSettings) { [IO.File]::WriteAllText($settingsFile, $originalSettings) }
    else { Remove-Item $settingsFile -ErrorAction SilentlyContinue }
}
