# Scripted timing check of the emulated gaze (Phase 6): runs quadtest --trace-inset (quad views, foveated) on this
# repo's PhantomHMD build and measures how long the foveated inset takes to follow a cursor move, with no added
# latency and with 200 ms (T pressed 4 times while looking). Random dropouts are set to 60/min (gaze_dropout_rate in
# settings.json, which is restored afterwards), kept off with B for the latency part, then turned on with B; the
# dropouts seen in the trace are reported.
# Usage: Test-GazeLatency.ps1 [-Runtime <manifest>]
# The cursor is moved and Right Ctrl is pressed by this script: don't touch the mouse or keyboard while it runs.
param([string]$Runtime = '')
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Resolve-Path (Join-Path $here '..\..')
if (-not $Runtime) { $Runtime = Join-Path $repo 'bin\x64\Release\phantomhmd-openxr.json' }
$exe = Join-Path $here 'bin\quadtest.exe'
$log = Join-Path $here 'bin\gazelatency.out'
$N = [NullString]::Value

Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class GazeLatWin {
  [DllImport("user32.dll")] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr c);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
  [DllImport("kernel32.dll")] public static extern bool QueryPerformanceCounter(out long c);
  [DllImport("kernel32.dll")] public static extern bool QueryPerformanceFrequency(out long f);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
}
'@
[GazeLatWin]::SetProcessDpiAwarenessContext([IntPtr](-4)) | Out-Null
$freq = 0L; [GazeLatWin]::QueryPerformanceFrequency([ref]$freq) | Out-Null
function Qpc { $c = 0L; [GazeLatWin]::QueryPerformanceCounter([ref]$c) | Out-Null; $c }

function Send-GazeKey([string]$letter) {
    $scans = @{ T = 0x14; B = 0x30 }
    $vk = [byte][char]$letter
    [GazeLatWin]::keybd_event(0xA3, 0x1D, 1, [UIntPtr]::Zero)
    Start-Sleep -Milliseconds 40
    [GazeLatWin]::keybd_event($vk, $scans[$letter], 0, [UIntPtr]::Zero)
    Start-Sleep -Milliseconds 20
    [GazeLatWin]::keybd_event($vk, $scans[$letter], 2, [UIntPtr]::Zero)
    Start-Sleep -Milliseconds 40
    [GazeLatWin]::keybd_event(0xA3, 0x1D, 3, [UIntPtr]::Zero)
    Start-Sleep -Milliseconds 40
}

# The hotkeys save their changes to settings.json: it is restored afterwards.
$settingsFile = Join-Path $env:LOCALAPPDATA 'PhantomHMD\settings.json'
$originalSettings = if (Test-Path $settingsFile) { [IO.File]::ReadAllText($settingsFile) } else { $null }
function Restore-Settings {
    if ($null -ne $originalSettings) { [IO.File]::WriteAllText($settingsFile, $originalSettings) }
    else { Remove-Item $settingsFile -ErrorAction SilentlyContinue }
}
try {
    # The cursor source, no latency or noise, and 60 dropouts a minute.
    $settings = if ($originalSettings) { $originalSettings | ConvertFrom-Json } else { [pscustomobject]@{} }
    $values = @{ gaze_source = 0; gaze_latency = 0; gaze_noise = 0; gaze_dropout_rate = 60 }
    foreach ($k in $values.Keys) { $settings | Add-Member -NotePropertyName $k -NotePropertyValue $values[$k] -Force }
    New-Item -ItemType Directory -Force (Split-Path $settingsFile) | Out-Null
    [IO.File]::WriteAllText($settingsFile, ($settings | ConvertTo-Json -Depth 4))
    $env:XR_RUNTIME_JSON = $Runtime
    $env:DISABLE_XR_APILAYER_MBUCCHIA_toolkit = '1'
    $env:DISABLE_XR_APILAYER_MBUCCHIA_quad_views_foveated = '1'
    $env:XR_APILAYER_JABBAH_PERFMON_DISABLE = '1'
    $env:DISABLE_OpenXRObsMirror = '1'
    $env:DISABLE_XR_APILAYER_VIRTUALDESKTOP_OCULUS_COMPATIBILITY = '1'
    $p = Start-Process $exe -ArgumentList @('--seconds', 22, '--no-layers', '--trace-inset') -PassThru `
        -WindowStyle Minimized -RedirectStandardOutput $log
    Start-Sleep -Seconds 4
    $h = [GazeLatWin]::FindWindow('PhantomHMDViewerWindow', $N)
    if ($h -eq [IntPtr]::Zero) { throw 'Viewer window not found' }
    $c = New-Object GazeLatWin+RECT
    [GazeLatWin]::GetClientRect($h, [ref]$c) | Out-Null
    $o = New-Object GazeLatWin+POINT
    [GazeLatWin]::ClientToScreen($h, [ref]$o) | Out-Null
    $pane = [int]($c.R / 2)
    # u = 0.3 and 0.7 of the left pane: inset centre -32.1 / +32.1 deg (tan -0.628 / +0.628 over +/-57.5 deg).
    $targets = @(@{ U = 0.3; X = -32.1 }, @{ U = 0.7; X = 32.1 })
    $moves = @()
    function Move-Step([int]$i, [string]$phase) {
        $t = $targets[$i % 2]
        [GazeLatWin]::SetCursorPos($o.X + [int]($t.U * $pane), $o.Y + [int]($c.B / 2)) | Out-Null
        $script:moves += [pscustomobject]@{ Phase = $phase; Qpc = (Qpc); X = $t.X }
    }

    # The dropout setting turns dropouts on from the start: off (B) for the latency part.
    Send-GazeKey 'B'
    for ($i = 0; $i -lt 6; $i++) { Move-Step $i '0 ms'; Start-Sleep -Milliseconds 500 }
    1..4 | ForEach-Object { Send-GazeKey 'T' }
    Start-Sleep -Milliseconds 400
    for ($i = 0; $i -lt 6; $i++) { Move-Step $i '200 ms'; Start-Sleep -Milliseconds 700 }
    Send-GazeKey 'T'
    $dropStart = Qpc
    Send-GazeKey 'B'
    Start-Sleep -Seconds 6
    Send-GazeKey 'B'
    $dropEnd = Qpc
    $p.WaitForExit(30000) | Out-Null
} finally {
    Restore-Settings
}

$trace = Get-Content $log | Where-Object { $_ -match '^inset ' } | ForEach-Object {
    $f = $_ -split ' '; [pscustomobject]@{ Qpc = [long]$f[1]; X = [double]$f[2]; Y = [double]$f[3] }
}
'Cursor move -> inset follows (includes up to one frame of app latency):'
foreach ($m in $moves) {
    $hit = $trace | Where-Object { $_.Qpc -gt $m.Qpc -and [Math]::Abs($_.X - $m.X) -lt 0.5 } | Select-Object -First 1
    if ($hit) { '  {0,-7} to {1,6:F1} deg: {2,6:F1} ms' -f $m.Phase, $m.X, (($hit.Qpc - $m.Qpc) * 1000.0 / $freq) }
    else { '  {0,-7} to {1,6:F1} deg: not seen' -f $m.Phase, $m.X }
}
'Dropouts (inset back at the centre while the cursor is still):'
$inDrop = $false; $count = 0
foreach ($s in ($trace | Where-Object { $_.Qpc -gt $dropStart -and $_.Qpc -lt $dropEnd })) {
    $centred = [Math]::Abs($s.X) -lt 0.01 -and [Math]::Abs($s.Y) -lt 0.01
    if ($centred -and -not $inDrop) { $inDrop = $true; $from = $s.Qpc }
    elseif (-not $centred -and $inDrop) {
        $inDrop = $false; $count++
        '  dropout {0}: {1:F0} ms' -f $count, (($s.Qpc - $from) * 1000.0 / $freq)
    }
}
'  {0} dropouts in {1:F1} s' -f $count, (($dropEnd - $dropStart) / $freq)
