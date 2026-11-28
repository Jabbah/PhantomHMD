# Runs quadtest.exe on the PhantomHMD build in this repo and saves a capture of the viewer window.
# Usage: Test-QuadTest.ps1 [-Seconds 8] [-Out quadtest.png] [-Runtime <manifest>] [-QuadArgs '--no-layers']
param(
    [int]$Seconds = 8,
    [string]$Out = 'quadtest.png',
    [string]$Runtime = '',
    [string]$QuadArgs = ''
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Resolve-Path (Join-Path $here '..\..')
if (-not $Runtime) { $Runtime = Join-Path $repo 'bin\x64\Release\phantomhmd-openxr.json' }
$exe = Join-Path $here 'bin\quadtest.exe'
$log = Join-Path $here 'bin\quadtest.out'
$N = [NullString]::Value

Add-Type -AssemblyName System.Drawing
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class QuadTestWin {
  [DllImport("user32.dll")] public static extern IntPtr FindWindow(string c, string t);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr c);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
}
'@
[QuadTestWin]::SetProcessDpiAwarenessContext([IntPtr](-4)) | Out-Null

$env:XR_RUNTIME_JSON = $Runtime
# OpenXR Toolkit drops the inner views; a quad-views layer would sit between quadtest and the runtime.
$env:DISABLE_XR_APILAYER_MBUCCHIA_toolkit = '1'
$env:DISABLE_XR_APILAYER_MBUCCHIA_quad_views_foveated = '1'
$argList = @('--seconds', $Seconds) + ($QuadArgs -split ' ' | Where-Object { $_ })
$p = Start-Process $exe -ArgumentList $argList -PassThru -WindowStyle Minimized -RedirectStandardOutput $log
Start-Sleep -Seconds ([Math]::Min(5, [Math]::Max(1, $Seconds - 2)))

$h = [QuadTestWin]::FindWindow('PhantomHMDViewerWindow', $N)
if ($h -eq [IntPtr]::Zero) { 'Viewer window not found' } else {
    $r = New-Object QuadTestWin+RECT
    [QuadTestWin]::GetWindowRect($h, [ref]$r) | Out-Null
    $bmp = New-Object System.Drawing.Bitmap ($r.R - $r.L), ($r.B - $r.T)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($r.L, $r.T, 0, 0, $bmp.Size)
    $path = Join-Path $here "bin\$Out"
    $bmp.Save($path); $g.Dispose(); $bmp.Dispose()
    "Viewer captured to $path"
}
$p.WaitForExit(($Seconds + 20) * 1000) | Out-Null
Get-Content $log
