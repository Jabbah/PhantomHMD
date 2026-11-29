# Scripted check that PhantomHMD gives the app the keyboard focus: runs quadtest --ui on this repo's PhantomHMD build
# with another window (a form this script shows) in the foreground, as a game started from a launcher can be.
# Run 1: when the viewer opens, quadtest gets the foreground. Then the form takes it back and a click on the viewer
# gives it to quadtest again. Run 2 (viewer_focus_app 0): the form keeps it. Screenshots of the viewer while the form
# has the focus (with the "No keyboard focus" warning) and after the click go to -OutDir. settings.json is restored
# afterwards. It moves the mouse and clicks, so leave both alone while it runs.
# Usage: Test-Focus.ps1 [-Runtime <manifest>] [-OutDir <folder>]
param([string]$Runtime = '', [string]$OutDir = '')
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Resolve-Path (Join-Path $here '..\..')
if (-not $Runtime) { $Runtime = Join-Path $repo 'bin\x64\Release\phantomhmd-openxr.json' }
$exe = Join-Path $here 'bin\quadtest.exe'
if (-not $OutDir) { $OutDir = Join-Path $env:TEMP 'phantomhmd-focus' }
New-Item -ItemType Directory -Force $OutDir | Out-Null
$N = [NullString]::Value

Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class FocusTestWin {
  [DllImport("user32.dll")] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] public static extern int GetSystemMetrics(int i);
  [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr c);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
  [DllImport("user32.dll")] public static extern void mouse_event(uint flags, int dx, int dy, int data, UIntPtr extra);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
}
'@
[FocusTestWin]::SetProcessDpiAwarenessContext([IntPtr](-4)) | Out-Null
$vx = [FocusTestWin]::GetSystemMetrics(76); $vy = [FocusTestWin]::GetSystemMetrics(77)
$vw = [FocusTestWin]::GetSystemMetrics(78); $vh = [FocusTestWin]::GetSystemMetrics(79)
function Move-To([int]$x, [int]$y) {
    $nx = [int][Math]::Round(($x - $vx + 0.5) * 65536 / $vw)
    $ny = [int][Math]::Round(($y - $vy + 0.5) * 65536 / $vh)
    [FocusTestWin]::mouse_event(0x8001 -bor 0x4000, $nx, $ny, 0, [UIntPtr]::Zero)
}
function Click { [FocusTestWin]::mouse_event(2, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 30; [FocusTestWin]::mouse_event(4, 0, 0, 0, [UIntPtr]::Zero) }
function Pump([int]$ms) {
    $end = [DateTime]::Now.AddMilliseconds($ms)
    while ([DateTime]::Now -lt $end) { [System.Windows.Forms.Application]::DoEvents(); Start-Sleep -Milliseconds 15 }
}
# The form takes the foreground (a script may only do that just after sending input).
function Focus-Form {
    # (Alt on a form that has the foreground already would open its window menu.)
    if ([FocusTestWin]::GetForegroundWindow() -eq $form.Handle) { return }
    [FocusTestWin]::keybd_event(0x12, 0x38, 0, [UIntPtr]::Zero); [FocusTestWin]::keybd_event(0x12, 0x38, 2, [UIntPtr]::Zero)
    [FocusTestWin]::SetForegroundWindow($form.Handle) | Out-Null
    Pump 300
}
function Get-ForegroundName {
    $pid0 = 0; [FocusTestWin]::GetWindowThreadProcessId([FocusTestWin]::GetForegroundWindow(), [ref]$pid0) | Out-Null
    if ($pid0 -eq $PID) { 'the form' } else { (Get-Process -Id $pid0 -ErrorAction SilentlyContinue).ProcessName }
}
function Save-Shot([IntPtr]$h, [string]$name) {
    $r = New-Object FocusTestWin+RECT; [FocusTestWin]::GetWindowRect($h, [ref]$r) | Out-Null
    $bmp = New-Object System.Drawing.Bitmap ($r.R - $r.L), ($r.B - $r.T)
    $g = [System.Drawing.Graphics]::FromImage($bmp); $g.CopyFromScreen($r.L, $r.T, 0, 0, $bmp.Size); $g.Dispose()
    $file = Join-Path $OutDir "$name.png"; $bmp.Save($file); $bmp.Dispose(); $file
}
function Wait-Viewer {
    for ($i = 0; $i -lt 300; $i++) {
        $h = [FocusTestWin]::FindWindow('PhantomHMDViewerWindow', $N)
        if ($h -ne [IntPtr]::Zero) { return $h }
        Pump 20
    }
    throw 'viewer window not found'
}
function Run-Once([string]$label, [string]$shot, [bool]$clickToo) {
    $p = Start-Process $exe -ArgumentList @('--seconds', 14, '--ui', '--session-delay', 3) -PassThru
    # quadtest's window opens (and takes the foreground), then it waits 3 s before its first frame, which opens the viewer.
    for ($i = 0; $i -lt 300 -and [FocusTestWin]::FindWindow('QuadTestUiWindow', $N) -eq [IntPtr]::Zero; $i++) { Pump 10 }
    Focus-Form
    "{0}: before the viewer opens, the foreground is {1}" -f $label, (Get-ForegroundName)
    $h = Wait-Viewer
    Pump 1500
    "{0}: 1.5 s after the viewer opened, the foreground is {1}" -f $label, (Get-ForegroundName)
    if ($clickToo) {
        Focus-Form
        "{0}: the form took it back: {1}" -f $label, (Get-ForegroundName)
        Pump 1000
        "{0}: screenshot without the focus: {1}" -f $label, (Save-Shot $h "$shot-nofocus")
        # A click near the top left of the client area (clear of a docked settings panel on the right).
        $c = New-Object FocusTestWin+RECT; [FocusTestWin]::GetClientRect($h, [ref]$c) | Out-Null
        $pt = New-Object FocusTestWin+POINT; $pt.X = [int]($c.R * 0.25); $pt.Y = [int]($c.B * 0.25)
        [FocusTestWin]::ClientToScreen($h, [ref]$pt) | Out-Null
        Move-To $pt.X $pt.Y; Pump 100; Click; Pump 500
        "{0}: after a click on the viewer, the foreground is {1}" -f $label, (Get-ForegroundName)
        Pump 1000
        "{0}: screenshot after the click: {1}" -f $label, (Save-Shot $h "$shot-clicked")
    }
    $p.WaitForExit(30000) | Out-Null
    Get-Content $runtimeLog | Where-Object { $_ -match 'keyboard focus' }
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

$form = New-Object System.Windows.Forms.Form
$form.Text = 'Focus test'; $form.Width = 300; $form.Height = 150; $form.StartPosition = 'Manual'; $form.Left = 40; $form.Top = 40
$form.Show(); Pump 200
try {
    $settings = if ($originalSettings) { $originalSettings | ConvertFrom-Json } else { [pscustomobject]@{} }
    $settings.PSObject.Properties.Remove('viewer_focus_app')
    New-Item -ItemType Directory -Force (Split-Path $settingsFile) | Out-Null
    [IO.File]::WriteAllText($settingsFile, ($settings | ConvertTo-Json -Depth 4))
    Run-Once 'run 1 (default)' 'run1' $true

    $settings | Add-Member -NotePropertyName viewer_focus_app -NotePropertyValue 0 -Force
    [IO.File]::WriteAllText($settingsFile, ($settings | ConvertTo-Json -Depth 4))
    Run-Once 'run 2 (viewer_focus_app 0)' 'run2' $true
} finally {
    $form.Close()
    if ($null -ne $originalSettings) { [IO.File]::WriteAllText($settingsFile, $originalSettings) }
    else { Remove-Item $settingsFile -ErrorAction SilentlyContinue }
}
