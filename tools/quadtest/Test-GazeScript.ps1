# Scripted check of the gaze scripts (Phase 10): runs quadtest --trace-inset (quad views, foveated) twice on this
# repo's PhantomHMD build with the "script" gaze source, a test script and a fixed seed, and compares when the
# foveated inset arrives at each scripted point in the two runs (they should match to within about a frame). Then it
# runs once with example.json (written to %LOCALAPPDATA%\PhantomHMD\gaze_scripts when that folder is created) and
# once with a missing script, and prints what the log says. settings.json is restored afterwards.
# Usage: Test-GazeScript.ps1 [-Runtime <manifest>]
# No mouse or keyboard input is sent.
param([string]$Runtime = '')
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Resolve-Path (Join-Path $here '..\..')
if (-not $Runtime) { $Runtime = Join-Path $repo 'bin\x64\Release\phantomhmd-openxr.json' }
$exe = Join-Path $here 'bin\quadtest.exe'
$runtimeLog = Join-Path $env:LOCALAPPDATA 'PhantomHMD\OpenXR.log'
$settingsFile = Join-Path $env:LOCALAPPDATA 'PhantomHMD\settings.json'
$originalSettings = if (Test-Path $settingsFile) { [IO.File]::ReadAllText($settingsFile) } else { $null }

Add-Type -MemberDefinition '[DllImport("kernel32.dll")] public static extern bool QueryPerformanceFrequency(out long f);' `
    -Name GazeScriptQpc -Namespace PhantomHMDTest
$freq = 0L; [PhantomHMDTest.GazeScriptQpc]::QueryPerformanceFrequency([ref]$freq) | Out-Null

# 1.856 s per pass: 21 ms (the zero-length saccade back to the first point) + 500, 65 (main sequence, 20 deg) + 500,
# 0 (jump) + 400, 70 (22.4 deg) + 300 (lost).
$testScript = Join-Path $here 'bin\gazescript-test.json'
[IO.File]::WriteAllText($testScript, @'
{"loop": true, "points": [
  {"x": 0, "y": 0, "fixation_ms": 500},
  {"x": 20, "y": 0, "fixation_ms": 500},
  {"x": -20, "y": 10, "fixation_ms": 400, "saccade_ms": 0},
  {"x": 0, "y": 0, "fixation_ms": 300, "lost": true}
]}
'@)

$env:XR_RUNTIME_JSON = $Runtime
$env:DISABLE_XR_APILAYER_MBUCCHIA_toolkit = '1'
$env:DISABLE_XR_APILAYER_MBUCCHIA_quad_views_foveated = '1'
$env:XR_APILAYER_JABBAH_PERFMON_DISABLE = '1'
$env:DISABLE_OpenXRObsMirror = '1'
$env:DISABLE_XR_APILAYER_VIRTUALDESKTOP_OCULUS_COMPATIBILITY = '1'

function Invoke-Run([string]$script, [int]$seed, [string]$name) {
    $settings = if ($originalSettings) { $originalSettings | ConvertFrom-Json } else { [pscustomobject]@{} }
    $values = @{ gaze_source = 3; gaze_script = $script; gaze_seed = $seed; gaze_noise = 0; gaze_latency = 0;
                 gaze_dropout_rate = 0 }
    foreach ($k in $values.Keys) { $settings | Add-Member -NotePropertyName $k -NotePropertyValue $values[$k] -Force }
    New-Item -ItemType Directory -Force (Split-Path $settingsFile) | Out-Null
    [IO.File]::WriteAllText($settingsFile, ($settings | ConvertTo-Json -Depth 4))
    $out = Join-Path $here "bin\gazescript-$name.out"
    $p = Start-Process $exe -ArgumentList @('--seconds', 7, '--no-layers', '--trace-inset') -PassThru `
        -WindowStyle Minimized -RedirectStandardOutput $out
    if (-not $p.WaitForExit(30000)) { throw "quadtest ($name) did not exit" }
    "--- $name"
    Get-Content $runtimeLog | Select-String 'Gaze script|Emulated gaze \(start\)' | ForEach-Object { '  ' + $_.Line.Trim() }
    $out
}

# Each arrival of the inset within 0.5 deg of one of the script's points: (QPC, x, y), from the first time it reaches
# x = 20. (Arriving within 0.5 deg rather than stopping: the end of a minimum-jerk saccade creeps for several frames.)
$targets = @(@(0, 0), @(20, 0), @(-20, 10))
function Get-Plateaus([string]$trace) {
    $rows = @(Get-Content $trace | Where-Object { $_ -match '^inset ' } | ForEach-Object {
        $f = $_ -split ' '; [pscustomobject]@{ Qpc = [long]$f[1]; X = [double]$f[2]; Y = [double]$f[3] } })
    $last = -1
    $arrivals = foreach ($row in $rows) {
        $near = -1
        for ($t = 0; $t -lt $targets.Count; $t++) {
            if ([Math]::Abs($row.X - $targets[$t][0]) -lt 0.5 -and [Math]::Abs($row.Y - $targets[$t][1]) -lt 0.5) { $near = $t }
        }
        if ($near -ge 0 -and $near -ne $last) {
            [pscustomobject]@{ Qpc = $row.Qpc; X = $targets[$near][0]; Y = $targets[$near][1] }
        }
        if ($near -ge 0) { $last = $near }
    }
    $first = 0
    while ($first -lt $arrivals.Count -and $arrivals[$first].X -ne 20) { $first++ }
    @($arrivals | Select-Object -Skip $first)
}

try {
    $r = @(Invoke-Run $testScript 42 'a'); $r | Select-Object -SkipLast 1; $a = Get-Plateaus $r[-1]
    $r = @(Invoke-Run $testScript 42 'b'); $r | Select-Object -SkipLast 1; $b = Get-Plateaus $r[-1]
    Invoke-Run 'example.json' 0 'example' | Select-Object -SkipLast 1
    Invoke-Run 'missing.json' 0 'missing' | Select-Object -SkipLast 1
} finally {
    if ($null -ne $originalSettings) { [IO.File]::WriteAllText($settingsFile, $originalSettings) }
    else { Remove-Item $settingsFile -ErrorAction SilentlyContinue }
}

''
'Inset arrives at (ms from the first arrival at x = 20; run a | run b | difference):'
$worst = 0.0
$n = [Math]::Min($a.Count, $b.Count)
for ($i = 0; $i -lt $n; $i++) {
    $ta = ($a[$i].Qpc - $a[0].Qpc) * 1000.0 / $freq
    $tb = ($b[$i].Qpc - $b[0].Qpc) * 1000.0 / $freq
    $same = [Math]::Abs($a[$i].X - $b[$i].X) -lt 0.1 -and [Math]::Abs($a[$i].Y - $b[$i].Y) -lt 0.1
    if ($same) { $worst = [Math]::Max($worst, [Math]::Abs($ta - $tb)) }
    '  {0,7:F1} ms ({1,6:F2}, {2,6:F2}) | {3,7:F1} ms ({4,6:F2}, {5,6:F2}) | {6}' -f $ta, $a[$i].X, $a[$i].Y, $tb,
        $b[$i].X, $b[$i].Y, $(if ($same) { '{0:F1} ms' -f ($ta - $tb) } else { 'DIFFERENT POINT' })
}
if ($n -lt 6) { "FAIL: only $n plateaus" }
elseif ($worst -gt 20) {  # one frame (14 ms at 72 Hz) plus one tracker sample (5 ms at 200 Hz)
    'FAIL: the runs differ by up to {0:F1} ms' -f $worst }
else { 'PASS: {0} arrivals, the runs differ by at most {1:F1} ms (pass length 1856 ms)' -f $n, $worst }
