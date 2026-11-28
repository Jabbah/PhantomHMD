# Headset preset check (Phase 7): runs quadtest (quad views, foveated) on this repo's PhantomHMD build once per headset
# preset, and prints what the app saw (system name, recommended view sizes, the views' FOVs and positions, frame rate)
# next to the runtime's log line for the preset. The preset is selected through settings.json ("preset"), which is
# restored afterwards.
# Usage: Test-Presets.ps1 [-Runtime <manifest>] [-Presets 'name1','name2'] [-Seconds 3]
param([string]$Runtime = '', [string[]]$Presets = @(), [int]$Seconds = 3)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Resolve-Path (Join-Path $here '..\..')
if (-not $Runtime) { $Runtime = Join-Path $repo 'bin\x64\Release\phantomhmd-openxr.json' }
$exe = Join-Path $here 'bin\quadtest.exe'
$out = Join-Path $here 'bin\presets.out'
$folder = Join-Path $env:LOCALAPPDATA 'PhantomHMD'
$settingsFile = Join-Path $folder 'settings.json'
$runtimeLog = Join-Path $folder 'OpenXR.log'

if ($Presets.Count -eq 0) {
    $Presets = @('PhantomHMD default', 'Varjo Aero-like', 'Varjo XR-4-like', 'Quest Pro-like', 'Generic 100 deg',
                 'Generic canted 10 deg', 'Custom (example)', 'No such preset')
}

$original = if (Test-Path $settingsFile) { [IO.File]::ReadAllText($settingsFile) } else { $null }
function Set-Preset([string]$name) {
    $settings = if ($original) { $original | ConvertFrom-Json } else { [pscustomobject]@{} }
    $settings | Add-Member -NotePropertyName preset -NotePropertyValue $name -Force
    [IO.File]::WriteAllText($settingsFile, ($settings | ConvertTo-Json -Depth 4))
}

try {
    $env:XR_RUNTIME_JSON = $Runtime
    $env:DISABLE_XR_APILAYER_MBUCCHIA_toolkit = '1'
    $env:DISABLE_XR_APILAYER_MBUCCHIA_quad_views_foveated = '1'
    $env:XR_APILAYER_JABBAH_PERFMON_DISABLE = '1'
    $env:DISABLE_OpenXRObsMirror = '1'
    $env:DISABLE_XR_APILAYER_VIRTUALDESKTOP_OCULUS_COMPATIBILITY = '1'
    foreach ($name in $Presets) {
        Set-Preset $name
        $p = Start-Process $exe -ArgumentList @('--seconds', $Seconds, '--no-layers') -PassThru -Wait `
            -WindowStyle Minimized -RedirectStandardOutput $out
        Write-Output "=== $name (exit $($p.ExitCode))"
        Get-Content $runtimeLog | Select-String -Pattern 'Headset preset|preset .* not found' |
            ForEach-Object { '  log: ' + ($_.Line -replace '^.*?: ', '') }
        $lines = Get-Content $out
        $lines | Select-String -Pattern '^System:|^View \d|^Mode:' | ForEach-Object { '  ' + $_.Line }
        # The last per-second report.
        $last = ($lines | Select-String -Pattern '^t=').LineNumber | Select-Object -Last 1
        if ($last) { $lines[($last - 1)..($last + 4)] | ForEach-Object { '  ' + $_ } }
    }
} finally {
    if ($null -ne $original) { [IO.File]::WriteAllText($settingsFile, $original) }
    elseif (Test-Path $settingsFile) { Remove-Item $settingsFile }
}
