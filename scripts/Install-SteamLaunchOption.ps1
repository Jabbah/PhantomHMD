<#
.SYNOPSIS
Sets a Steam game's launch options so that the game runs on PhantomHMD.

.DESCRIPTION
PhantomHMD is not installed system-wide: an app uses it when the XR_RUNTIME_JSON environment variable points at
phantomhmd-openxr.json. Steam games often restart themselves through Steam, which loses the variable, so the game is
launched through xr-launch.cmd (in the same folder as this script), which sets it and runs the game.

This script sets the game's launch options to
    "<this folder>\xr-launch.cmd" %command% [-Arguments]
keeping any launch options the game already has. -Remove takes the wrapper out again.

Steam keeps its own copy of the launch options while it runs and writes it back when it exits, so Steam must not be
running (exit it from its menu: Steam > Exit). With -Print, nothing is changed: the script prints the line to paste in
the game's Properties > General > Launch options instead, which works with Steam running.

A backup of Steam's localconfig.vdf is made next to it before each change.

.PARAMETER Game
The game's name as Steam shows it, or a part of it (eg: "My Game"). See -List.

.PARAMETER AppId
The game's Steam app ID, instead of -Game.

.PARAMETER Arguments
Arguments for the game, after %command% (eg: "-vr").

.PARAMETER Remove
Take the wrapper out of the game's launch options.

.PARAMETER Print
Print the launch options to paste into Steam instead of changing anything.

.PARAMETER List
List the installed games with their app IDs, and the launch options of those that have any.

.PARAMETER SteamPath
Steam's folder. By default from the registry.

.PARAMETER SteamUser
The Steam account (the folder name in Steam's userdata folder). Only needed when several accounts have used Steam on
this PC and the most recent one is not the right one.

.EXAMPLE
.\Install-SteamLaunchOption.ps1 -Game "My Game" -Arguments -vr

.EXAMPLE
.\Install-SteamLaunchOption.ps1 -Game "My Game" -Remove

.EXAMPLE
.\Install-SteamLaunchOption.ps1 -List
#>
[CmdletBinding()]
param(
    [string]$Game = '',
    [int]$AppId = 0,
    [string]$Arguments = '',
    [switch]$Remove,
    [switch]$Print,
    [switch]$List,
    [string]$SteamPath = '',
    [string]$SteamUser = ''
)
$ErrorActionPreference = 'Stop'

# --- Steam's text KeyValues format (.vdf, .acf) ---------------------------------------------------------------------
# A node is a key with either a string value or children. Strings are kept escaped, as they are in the file, so that
# writing the parsed file back gives exactly the same text (checked before anything is written).

function Read-Vdf([string]$text) {
    $tokens = [regex]::Matches($text, '"((?:[^"\\]|\\.)*)"|\{|\}|//[^\n]*')
    $root = New-Object System.Collections.ArrayList
    $stack = New-Object System.Collections.Stack
    $current = $root
    $pendingKey = $null
    foreach ($token in $tokens) {
        $t = $token.Value
        if ($t.StartsWith('//')) { continue }
        if ($t -eq '{') {
            if ($null -eq $pendingKey) { throw 'unexpected {' }
            $node = [pscustomobject]@{ Key = $pendingKey; Value = $null; Children = (New-Object System.Collections.ArrayList) }
            [void]$current.Add($node)
            $stack.Push($current)
            $current = $node.Children
            $pendingKey = $null
        } elseif ($t -eq '}') {
            if ($stack.Count -eq 0 -or $null -ne $pendingKey) { throw 'unexpected }' }
            $current = $stack.Pop()
        } elseif ($null -eq $pendingKey) {
            $pendingKey = $token.Groups[1].Value
        } else {
            [void]$current.Add([pscustomobject]@{ Key = $pendingKey; Value = $token.Groups[1].Value; Children = $null })
            $pendingKey = $null
        }
    }
    if ($stack.Count -ne 0 -or $null -ne $pendingKey) { throw 'unexpected end of file' }
    , $root
}

function Write-VdfNodes($nodes, [int]$depth, [System.Text.StringBuilder]$sb) {
    $indent = "`t" * $depth
    foreach ($node in $nodes) {
        if ($null -ne $node.Children) {
            [void]$sb.Append("$indent`"$($node.Key)`"`n$indent{`n")
            Write-VdfNodes $node.Children ($depth + 1) $sb
            [void]$sb.Append("$indent}`n")
        } else {
            [void]$sb.Append("$indent`"$($node.Key)`"`t`t`"$($node.Value)`"`n")
        }
    }
}

function Write-Vdf($root) {
    $sb = New-Object System.Text.StringBuilder
    Write-VdfNodes $root 0 $sb
    $sb.ToString()
}

# The child with this key (Steam's keys are case-insensitive), optionally created.
function Get-VdfChild($nodes, [string]$key, [switch]$Create) {
    foreach ($node in $nodes) {
        if ($node.Key -ieq $key) { return $node }
    }
    if (-not $Create) { return $null }
    $node = [pscustomobject]@{ Key = $key; Value = $null; Children = (New-Object System.Collections.ArrayList) }
    [void]$nodes.Add($node)
    $node
}

function Get-VdfPath($nodes, [string[]]$keys) {
    $node = $null
    foreach ($key in $keys) {
        $node = Get-VdfChild $nodes $key
        if ($null -eq $node -or $null -eq $node.Children) { return $null }
        $nodes = $node.Children
    }
    $node
}

function ConvertFrom-VdfString([string]$value) { $value -replace '\\(.)', '$1' }
function ConvertTo-VdfString([string]$value) { $value.Replace('\', '\\').Replace('"', '\"') }

$utf8 = New-Object System.Text.UTF8Encoding $false
function Read-VdfFile([string]$path) { Read-Vdf ([IO.File]::ReadAllText($path, $utf8)) }

# --- Steam folders --------------------------------------------------------------------------------------------------

if (-not $SteamPath) {
    $key = Get-ItemProperty 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue
    if (-not $key -or -not $key.SteamPath) { throw 'Steam was not found (no HKCU\Software\Valve\Steam\SteamPath); use -SteamPath.' }
    $SteamPath = $key.SteamPath -replace '/', '\'
}
if (-not (Test-Path (Join-Path $SteamPath 'steamapps'))) { throw "No steamapps folder in $SteamPath." }

function Get-InstalledGames {
    $libraries = @($SteamPath)
    $libraryFile = Join-Path $SteamPath 'steamapps\libraryfolders.vdf'
    if (Test-Path $libraryFile) {
        $folders = Get-VdfPath (Read-VdfFile $libraryFile) @('libraryfolders')
        if ($folders) {
            foreach ($folder in $folders.Children) {
                $path = Get-VdfChild $folder.Children 'path'
                if ($path -and $null -ne $path.Value) { $libraries += ConvertFrom-VdfString $path.Value }
            }
        }
    }
    $seen = @{}
    foreach ($library in ($libraries | Select-Object -Unique)) {
        foreach ($manifest in @(Get-ChildItem (Join-Path $library 'steamapps\appmanifest_*.acf') -ErrorAction SilentlyContinue)) {
            try {
                $state = Get-VdfPath (Read-VdfFile $manifest.FullName) @('AppState')
                $id = [int](ConvertFrom-VdfString (Get-VdfChild $state.Children 'appid').Value)
                if ($seen.ContainsKey($id)) { continue }
                $seen[$id] = $true
                [pscustomobject]@{
                    AppId = $id
                    Name = ConvertFrom-VdfString (Get-VdfChild $state.Children 'name').Value
                    Folder = Join-Path $library ('steamapps\common\' + (ConvertFrom-VdfString (Get-VdfChild $state.Children 'installdir').Value))
                }
            } catch {
                Write-Verbose "Skipped $($manifest.FullName): $_"
            }
        }
    }
}

function Get-LocalConfigPath {
    $userdata = Join-Path $SteamPath 'userdata'
    $users = @(Get-ChildItem $userdata -Directory -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -match '^\d+$' -and $_.Name -ne '0' -and (Test-Path (Join-Path $_.FullName 'config\localconfig.vdf')) })
    if ($SteamUser) {
        $users = @($users | Where-Object { $_.Name -eq $SteamUser })
        if (-not $users) { throw "No Steam account $SteamUser in $userdata." }
    }
    if ($users.Count -gt 1) {
        # The account that logged in last.
        $loginFile = Join-Path $SteamPath 'config\loginusers.vdf'
        if (Test-Path $loginFile) {
            $logins = Get-VdfPath (Read-VdfFile $loginFile) @('users')
            foreach ($login in @($logins.Children)) {
                $recent = Get-VdfChild $login.Children 'MostRecent'
                if ($recent -and $recent.Value -eq '1') {
                    $account = ([uint64]$login.Key - 76561197960265728).ToString()
                    $users = @($users | Where-Object { $_.Name -eq $account })
                }
            }
        }
        if ($users.Count -ne 1) {
            throw "Several Steam accounts have used this PC; pick one with -SteamUser ($((Get-ChildItem $userdata -Directory).Name -join ', '))."
        }
    }
    if (-not $users) { throw "No Steam account with a localconfig.vdf in $userdata." }
    Join-Path $users[0].FullName 'config\localconfig.vdf'
}

$appsPath = @('UserLocalConfigStore', 'Software', 'Valve', 'Steam', 'apps')

if ($List) {
    $apps = $null
    try { $apps = Get-VdfPath (Read-VdfFile (Get-LocalConfigPath)) $appsPath } catch { Write-Warning $_ }
    foreach ($g in (Get-InstalledGames | Sort-Object Name)) {
        $options = ''
        if ($apps) {
            $app = Get-VdfChild $apps.Children ([string]$g.AppId)
            if ($app -and $app.Children) {
                $value = Get-VdfChild $app.Children 'LaunchOptions'
                if ($value -and $value.Value) { $options = ConvertFrom-VdfString $value.Value }
            }
        }
        [pscustomobject]@{ AppId = $g.AppId; Name = $g.Name; LaunchOptions = $options }
    }
    return
}

# --- The game -------------------------------------------------------------------------------------------------------

if (-not $AppId) {
    if (-not $Game) { throw 'Name the game with -Game (or -AppId); -List shows the installed games.' }
    $games = @(Get-InstalledGames)
    $matching = @($games | Where-Object { $_.Name -ieq $Game })
    if (-not $matching) { $matching = @($games | Where-Object { $_.Name -like "*$Game*" }) }
    if ($matching.Count -eq 0) { throw "No installed Steam game matches `"$Game`"; -List shows them." }
    if ($matching.Count -gt 1) {
        throw "Several games match `"$Game`": $(($matching | ForEach-Object { "$($_.Name) ($($_.AppId))" }) -join ', '). Use -AppId."
    }
    $AppId = $matching[0].AppId
    $gameName = $matching[0].Name
} else {
    $installed = @(Get-InstalledGames | Where-Object { $_.AppId -eq $AppId })
    $gameName = if ($installed) { $installed[0].Name } else { "app $AppId (not installed)" }
}

$wrapper = Join-Path $PSScriptRoot 'xr-launch.cmd'
if (-not (Test-Path $wrapper)) { throw "xr-launch.cmd is missing from $PSScriptRoot." }
if (-not (Test-Path (Join-Path $PSScriptRoot 'phantomhmd-openxr.json'))) {
    throw "phantomhmd-openxr.json is missing from ${PSScriptRoot}: run this script from the PhantomHMD folder (the release zip, or bin\x64\Release in a build)."
}

# The wrapper prefix in some launch options: returns what is left without it, or $null if it isn't there.
function Remove-Wrapper([string]$options) {
    $m = [regex]::Match($options, '"[^"]*\\xr-launch\.cmd"\s*')
    if (-not $m.Success) { return $null }
    $rest = ($options.Remove($m.Index, $m.Length)).Trim()
    if ($rest -eq '%command%') { return '' }
    $rest
}

function Get-NewOptions([string]$current) {
    $base = Remove-Wrapper $current
    if ($null -eq $base) { $base = $current.Trim() }
    if ($Remove) { return $base }
    $prefix = "`"$wrapper`" %command%"
    if ($base -match '%command%') {
        # Keep what comes before %command% (eg: another wrapper) and after it.
        $new = ([regex]'%command%').Replace($base, $prefix.Replace('$', '$$'), 1)
    } elseif ($base) {
        # Options without %command% are arguments for the game.
        $new = "$prefix $base"
    } else {
        $new = $prefix
    }
    if ($Arguments -and -not $new.Contains($Arguments)) { $new = "$new $Arguments" }
    $new
}

# --- Print only -----------------------------------------------------------------------------------------------------

if ($Print) {
    $current = ''
    try {
        $apps = Get-VdfPath (Read-VdfFile (Get-LocalConfigPath)) $appsPath
        $app = if ($apps) { Get-VdfChild $apps.Children ([string]$AppId) } else { $null }
        $value = if ($app -and $app.Children) { Get-VdfChild $app.Children 'LaunchOptions' } else { $null }
        if ($value) { $current = ConvertFrom-VdfString $value.Value }
    } catch {
        Write-Warning "Could not read the current launch options: $_"
    }
    "$gameName, current launch options: $(if ($current) { $current } else { '(none)' })"
    'Paste this into the game''s Properties > General > Launch options in Steam:'
    ''
    Get-NewOptions $current
    return
}

# --- Change localconfig.vdf -----------------------------------------------------------------------------------------

$steamRunning = @(Get-Process steam -ErrorAction SilentlyContinue | Where-Object {
    -not $_.Path -or (Split-Path $_.Path) -ieq (Resolve-Path $SteamPath).Path.TrimEnd('\') })
if ($steamRunning) {
    throw 'Steam is running. Exit it (Steam > Exit) and run this again: Steam writes its own copy of the launch options back when it exits. Or use -Print and paste the line into the game''s launch options.'
}

$configPath = Get-LocalConfigPath
$text = [IO.File]::ReadAllText($configPath, $utf8)
$root = Read-Vdf $text
if ((Write-Vdf $root) -cne $text) {
    throw "$configPath is not in the expected format, so it was not changed. Use -Print and paste the line into the game's launch options instead."
}

$apps = Get-VdfPath $root $appsPath
if (-not $apps) {
    $nodes = $root
    foreach ($key in $appsPath) { $nodes = (Get-VdfChild $nodes $key -Create).Children }
    $apps = Get-VdfPath $root $appsPath
}
$app = Get-VdfChild $apps.Children ([string]$AppId) -Create
$value = Get-VdfChild $app.Children 'LaunchOptions'
$current = if ($value) { ConvertFrom-VdfString $value.Value } else { '' }
$new = Get-NewOptions $current

"$gameName ($AppId)"
"  launch options were: $(if ($current) { $current } else { '(none)' })"
if ($new -ceq $current) {
    '  unchanged'
    return
}
if ($value) {
    $value.Value = ConvertTo-VdfString $new
} else {
    [void]$app.Children.Add([pscustomobject]@{ Key = 'LaunchOptions'; Value = (ConvertTo-VdfString $new); Children = $null })
}

$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$backup = "$configPath.$stamp.bak"
for ($n = 2; Test-Path $backup; $n++) { $backup = "$configPath.$stamp-$n.bak" }
Copy-Item $configPath $backup
$temp = "$configPath.tmp"
[IO.File]::WriteAllText($temp, (Write-Vdf $root), $utf8)
Move-Item -Force $temp $configPath
"  launch options now: $(if ($new) { $new } else { '(none)' })"
"  backup: $backup"
