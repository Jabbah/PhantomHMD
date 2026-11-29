# Scripted check of maximizing PhantomHMD's viewer: runs quadtest --ui on this repo's PhantomHMD build twice (settings.json
# restored afterwards). First run: the viewer has a maximize button and an owner (so no taskbar button), a double click
# on its title bar (the same system command as the maximize button) maximizes it and a second one restores it, the
# app keeps the foreground throughout, and viewer_maximized is saved. Second run: it starts maximized, the app still
# in the foreground. It moves the mouse and clicks, so leave both alone while it runs.
# Usage: Test-Maximize.ps1 [-Runtime <manifest>]
param([string]$Runtime = '')
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Resolve-Path (Join-Path $here '..\..')
if (-not $Runtime) { $Runtime = Join-Path $repo 'bin\x64\Release\phantomhmd-openxr.json' }
$exe = Join-Path $here 'bin\quadtest.exe'
$N = [NullString]::Value

Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class MaxTestWin {
  [DllImport("user32.dll")] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] public static extern bool IsZoomed(IntPtr h);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern IntPtr GetWindow(IntPtr h, uint cmd);
  [DllImport("user32.dll", EntryPoint = "GetWindowLongPtrW")] public static extern IntPtr GetWindowLongPtr(IntPtr h, int i);
  [DllImport("user32.dll")] public static extern int GetSystemMetrics(int i);
  [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr c);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
  [DllImport("user32.dll")] public static extern void mouse_event(uint flags, int dx, int dy, int data, UIntPtr extra);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
}
'@
[MaxTestWin]::SetProcessDpiAwarenessContext([IntPtr](-4)) | Out-Null
$vx = [MaxTestWin]::GetSystemMetrics(76); $vy = [MaxTestWin]::GetSystemMetrics(77)
$vw = [MaxTestWin]::GetSystemMetrics(78); $vh = [MaxTestWin]::GetSystemMetrics(79)
function Move-To([int]$x, [int]$y) {
    $nx = [int][Math]::Round(($x - $vx + 0.5) * 65536 / $vw)
    $ny = [int][Math]::Round(($y - $vy + 0.5) * 65536 / $vh)
    [MaxTestWin]::mouse_event(0x8001 -bor 0x4000, $nx, $ny, 0, [UIntPtr]::Zero)
}
function Click { [MaxTestWin]::mouse_event(2, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 30; [MaxTestWin]::mouse_event(4, 0, 0, 0, [UIntPtr]::Zero) }
# A double click on the title bar, left of the middle (clear of the buttons and the title text's end).
function DoubleClick-Title($h) {
    $r = New-Object MaxTestWin+RECT; [MaxTestWin]::GetWindowRect($h, [ref]$r) | Out-Null
    Move-To ([int](($r.L + $r.R) / 2)) ($r.T + 12); Start-Sleep -Milliseconds 100
    Click; Start-Sleep -Milliseconds 60; Click; Start-Sleep -Milliseconds 1000
}
# Bring quadtest's window to the front, as a game would be (a script may only do that just after sending input).
function Focus-App($proc) {
    $proc.Refresh()
    [MaxTestWin]::keybd_event(0x12, 0x38, 0, [UIntPtr]::Zero); [MaxTestWin]::keybd_event(0x12, 0x38, 2, [UIntPtr]::Zero)
    [MaxTestWin]::SetForegroundWindow([MaxTestWin]::FindWindow('QuadTestUiWindow', $N)) | Out-Null
    Start-Sleep -Milliseconds 300
}
function Get-Foreground {
    $pid0 = 0; [MaxTestWin]::GetWindowThreadProcessId([MaxTestWin]::GetForegroundWindow(), [ref]$pid0) | Out-Null
    $pid0
}
function Describe($h, [string]$label) {
    $r = New-Object MaxTestWin+RECT; [MaxTestWin]::GetWindowRect($h, [ref]$r) | Out-Null
    $c = New-Object MaxTestWin+RECT; [MaxTestWin]::GetClientRect($h, [ref]$c) | Out-Null
    $fg = Get-Foreground
    $fgName = (Get-Process -Id $fg -ErrorAction SilentlyContinue).ProcessName
    $saved = (Get-Content $settingsFile -Raw | ConvertFrom-Json).viewer_maximized
    "{0}: maximized {1}, window {2},{3} {4}x{5} (client {6}x{7}), foreground is quadtest: {8} ({10}), viewer_maximized saved {9}" -f $label,
        [MaxTestWin]::IsZoomed($h), $r.L, $r.T, ($r.R - $r.L), ($r.B - $r.T), $c.R, $c.B, ($fg -eq $script:qpid), $saved, $fgName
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
    $settings = if ($originalSettings) { $originalSettings | ConvertFrom-Json } else { [pscustomobject]@{} }
    $settings.PSObject.Properties.Remove('viewer_maximized')
    New-Item -ItemType Directory -Force (Split-Path $settingsFile) | Out-Null
    [IO.File]::WriteAllText($settingsFile, ($settings | ConvertTo-Json -Depth 4))

    # Run 1.
    $p = Start-Process $exe -ArgumentList @('--seconds', 16, '--ui') -PassThru
    $script:qpid = $p.Id
    Start-Sleep -Seconds 4
    Focus-App $p
    $h = [MaxTestWin]::FindWindow('PhantomHMDViewerWindow', $N)
    if ($h -eq [IntPtr]::Zero) { throw 'viewer window not found' }
    $style = [int64][MaxTestWin]::GetWindowLongPtr($h, -16); $exStyle = [int64][MaxTestWin]::GetWindowLongPtr($h, -20)
    "maximize box: {0}, tool window: {1}, app window: {2}, owned: {3}" -f (($style -band 0x10000) -ne 0), (($exStyle -band 0x80) -ne 0),
        (($exStyle -band 0x40000) -ne 0), ([MaxTestWin]::GetWindow($h, 4) -ne [IntPtr]::Zero)
    Describe $h 'start'
    $before = New-Object MaxTestWin+RECT; [MaxTestWin]::GetWindowRect($h, [ref]$before) | Out-Null
    DoubleClick-Title $h
    Describe $h 'after a double click on the title (expect maximized)'
    DoubleClick-Title $h
    Describe $h 'after another (expect restored)'
    $after = New-Object MaxTestWin+RECT; [MaxTestWin]::GetWindowRect($h, [ref]$after) | Out-Null
    "restored to the same rect: {0}" -f ($before.L -eq $after.L -and $before.T -eq $after.T -and $before.R -eq $after.R -and $before.B -eq $after.B)
    DoubleClick-Title $h
    Describe $h 'maximized again, before the app exits'
    $p.WaitForExit(30000) | Out-Null
    Get-Content $runtimeLog | Where-Object { $_ -match 'Viewer (window|maximized|restored|placement)' }

    # Run 2: starts maximized (focus quadtest's console as soon as it starts, before the viewer opens).
    $p = Start-Process $exe -ArgumentList @('--seconds', 10, '--ui') -PassThru
    $script:qpid = $p.Id
    # quadtest's window opens before its VR session, which opens the viewer.
    for ($i = 0; $i -lt 200 -and [MaxTestWin]::FindWindow('QuadTestUiWindow', $N) -eq [IntPtr]::Zero; $i++) { Start-Sleep -Milliseconds 10 }
    Focus-App $p
    Start-Sleep -Seconds 4
    $h = [MaxTestWin]::FindWindow('PhantomHMDViewerWindow', $N)
    Describe $h 'run 2 start (expect maximized)'
    DoubleClick-Title $h
    Describe $h 'run 2 after a double click (expect restored)'
    $p.WaitForExit(30000) | Out-Null
    Get-Content $runtimeLog | Where-Object { $_ -match 'Viewer (window|maximized|restored)' }
} finally {
    if ($null -ne $originalSettings) { [IO.File]::WriteAllText($settingsFile, $originalSettings) }
    else { Remove-Item $settingsFile -ErrorAction SilentlyContinue }
}
