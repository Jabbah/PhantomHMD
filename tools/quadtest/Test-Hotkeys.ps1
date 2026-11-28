# Scripted check of the configurable hotkeys and the settings panel's open state (Phase 11): runs quadtest on this
# repo's PhantomHMD build three times with settings.json changes, and restores settings.json afterwards.
# 1. Rebinding: key_gaze_source = F, key_look = RightShift, and key_gaze_restart = F too (a clash: the first in
#    table order keeps the key, so the log says key_gaze_restart gets none). While Right Shift is held, F should
#    cycle the gaze source and G should do nothing; Right Ctrl no longer looks.
# 2. panel_open missing: the settings panel should be open when the session starts.
# 3. panel_open = 0: the panel should stay closed.
# Usage: Test-Hotkeys.ps1 [-Runtime <manifest>]
# Keys are sent by this script: don't touch the keyboard while it runs.
param([string]$Runtime = '')
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Resolve-Path (Join-Path $here '..\..')
if (-not $Runtime) { $Runtime = Join-Path $repo 'bin\x64\Release\phantomhmd-openxr.json' }
$exe = Join-Path $here 'bin\quadtest.exe'
$runtimeLog = Join-Path $env:LOCALAPPDATA 'PhantomHMD\OpenXR.log'
$settingsFile = Join-Path $env:LOCALAPPDATA 'PhantomHMD\settings.json'
$originalSettings = if (Test-Path $settingsFile) { [IO.File]::ReadAllText($settingsFile) } else { $null }

Add-Type -Namespace PhantomHMDTest -Name HotkeyInput -MemberDefinition @'
[DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindowW(string cls, string title);
[DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hwnd);
'@
function Send-Key([byte]$vk, [byte]$scan, [uint32]$flags) { [PhantomHMDTest.HotkeyInput]::keybd_event($vk, $scan, $flags, [UIntPtr]::Zero) }
# Press and release a key while holding another one (the look key).
function Send-Chord([byte]$holdVk, [byte]$holdScan, [uint32]$holdFlags, [byte]$vk, [byte]$scan) {
    Send-Key $holdVk $holdScan $holdFlags; Start-Sleep -Milliseconds 60
    Send-Key $vk $scan 0; Start-Sleep -Milliseconds 40
    Send-Key $vk $scan 2; Start-Sleep -Milliseconds 60
    Send-Key $holdVk $holdScan ($holdFlags -bor 2); Start-Sleep -Milliseconds 300
}

$env:XR_RUNTIME_JSON = $Runtime
$env:DISABLE_XR_APILAYER_MBUCCHIA_toolkit = '1'
$env:DISABLE_XR_APILAYER_MBUCCHIA_quad_views_foveated = '1'
$env:XR_APILAYER_JABBAH_PERFMON_DISABLE = '1'
$env:DISABLE_OpenXRObsMirror = '1'
$env:DISABLE_XR_APILAYER_VIRTUALDESKTOP_OCULUS_COMPATIBILITY = '1'

function Set-Settings([hashtable]$values, [string[]]$remove = @()) {
    $settings = if ($originalSettings) { $originalSettings | ConvertFrom-Json } else { [pscustomobject]@{} }
    foreach ($k in $values.Keys) { $settings | Add-Member -NotePropertyName $k -NotePropertyValue $values[$k] -Force }
    foreach ($k in $remove) { $settings.PSObject.Properties.Remove($k) }
    # Start from the default bindings, except what the run sets.
    foreach ($p in @($settings.PSObject.Properties | Where-Object { $_.Name -like 'key_*' -and -not $values.ContainsKey($_.Name) })) {
        $settings.PSObject.Properties.Remove($p.Name)
    }
    New-Item -ItemType Directory -Force (Split-Path $settingsFile) | Out-Null
    [IO.File]::WriteAllText($settingsFile, ($settings | ConvertTo-Json -Depth 4))
}

function Start-QuadTest([int]$seconds) {
    Start-Process $exe -ArgumentList @('--seconds', $seconds, '--no-layers') -PassThru -WindowStyle Minimized
}

$results = @()
try {
    # 1. Rebinding.
    Set-Settings @{ gaze_source = 0; panel_open = 0; key_gaze_source = 'F'; key_look = 'RightShift'; key_gaze_restart = 'f' }
    $p = Start-QuadTest 9
    Start-Sleep -Seconds 4
    Send-Chord 0xA1 0x36 0 0x46 0x21   # Right Shift + F: gaze source -> random saccades
    Send-Chord 0xA1 0x36 0 0x47 0x22   # Right Shift + G: nothing (G has no binding now)
    Send-Chord 0xA3 0x1D 1 0x46 0x21   # Right Ctrl + F: nothing (Right Ctrl no longer looks)
    Send-Chord 0xA1 0x36 0 0x46 0x21   # Right Shift + F: -> saccade pattern
    if (-not $p.WaitForExit(30000)) { throw 'quadtest did not exit' }
    $log = Get-Content $runtimeLog
    '--- rebinding'
    $log | Select-String 'Hotkeys|Emulated gaze \((start|source)\)' | ForEach-Object { '  ' + $_.Line.Substring(0, [Math]::Min(260, $_.Line.Length)) }
    $sources = @($log | Select-String 'Emulated gaze \(source\)')
    $clash = @($log | Select-String 'key_gaze_source and key_gaze_restart are both F; key_gaze_restart gets no key')
    $results += if ($sources.Count -eq 2 -and $sources[0].Line -match 'random saccades' -and $sources[1].Line -match 'saccade pattern') {
        'PASS: F cycled the gaze source twice with Right Shift as the look key; G and Right Ctrl did nothing'
    } else { "FAIL: expected 2 source changes (random saccades, saccade pattern), got $($sources.Count)" }
    $results += if ($clash.Count -eq 1) { 'PASS: the clash with key_gaze_restart is logged' } else { 'FAIL: no clash logged' }

    # 2. and 3. The panel's open state.
    foreach ($case in @(@{ name = 'panel_open missing'; values = @{}; remove = @('panel_open'); expect = $true },
                        @{ name = 'panel_open = 0'; values = @{ panel_open = 0 }; remove = @(); expect = $false })) {
        Set-Settings $case.values $case.remove
        $p = Start-QuadTest 6
        Start-Sleep -Seconds 4
        $hwnd = [PhantomHMDTest.HotkeyInput]::FindWindowW('PhantomHMDSettingsPanel', [NullString]::Value)
        $visible = $hwnd -ne [IntPtr]::Zero -and [PhantomHMDTest.HotkeyInput]::IsWindowVisible($hwnd)
        if (-not $p.WaitForExit(30000)) { throw 'quadtest did not exit' }
        $saved = (Get-Content $settingsFile -Raw | ConvertFrom-Json).panel_open
        $results += if ($visible -eq $case.expect) {
            "PASS: $($case.name): panel visible = $visible (panel_open saved as $saved)"
        } else { "FAIL: $($case.name): panel visible = $visible, expected $($case.expect)" }
    }
} finally {
    if ($null -ne $originalSettings) { [IO.File]::WriteAllText($settingsFile, $originalSettings) }
    else { Remove-Item $settingsFile -ErrorAction SilentlyContinue }
}
''
$results
