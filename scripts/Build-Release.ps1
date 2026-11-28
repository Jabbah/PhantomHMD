<#
.SYNOPSIS
Builds PhantomHMD (Release x64) and packages the release zip.

.DESCRIPTION
Builds OVRNull, the runtime and the quadtest app, then puts them with the launch wrapper, the Steam helper and the
docs in dist\PhantomHMD-<version>\ and zips it to dist\PhantomHMD-<version>.zip. Used by the GitHub Actions workflow
too. Needs Visual Studio 2022 (or its Build Tools) with the C++ workload and the Windows SDK, and the submodules.

Note: the build stamps the version into virtualdesktop-openxr\version.h and resource.rc (and
CustomSetup\Properties\AssemblyInfo.cs); don't commit those changes.

.PARAMETER Version
The version in the zip's name. By default from version.info (major.minor.patch).

.PARAMETER SkipBuild
Only package what is already built.
#>
param(
    [string]$Version = '',
    [switch]$SkipBuild
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$out = Join-Path $repo 'bin\x64\Release'

if (-not $Version) {
    $info = @{}
    foreach ($line in Get-Content (Join-Path $repo 'version.info')) {
        if ($line -match '^\s*(\w+)\s*=\s*(\S+)') { $info[$Matches[1]] = $Matches[2] }
    }
    $Version = "$($info.major).$($info.minor).$($info.patch)"
}

function Invoke-Checked([string]$what, [scriptblock]$command) {
    Write-Host "== $what"
    # Native tools' stderr is not an error here (Windows PowerShell would stop on it); the exit code is.
    $ErrorActionPreference = 'Continue'
    & $command 2>&1 | ForEach-Object { "$_" }
    if ($LASTEXITCODE -ne 0) { throw "$what failed (exit code $LASTEXITCODE)" }
}

if (-not $SkipBuild) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) { throw 'vswhere.exe not found: install Visual Studio 2022 or its Build Tools.' }
    $msbuild = & $vswhere -latest -products * -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\MSBuild.exe' |
        Select-Object -First 1
    if (-not $msbuild) { throw 'MSBuild not found.' }

    # SolutionDir must end with a backslash.
    $solutionDir = "$repo\"
    $common = @('-p:Configuration=Release', '-p:Platform=x64', "-p:SolutionDir=$solutionDir", '-nologo', '-v:m', '-m')
    Invoke-Checked 'NuGet restore' { & $msbuild (Join-Path $repo 'VirtualDesktop-OpenXR.sln') -t:restore -p:RestorePackagesConfig=true -nologo -v:m }
    Invoke-Checked 'OVRNull' { & $msbuild (Join-Path $repo 'OVRNull\OVRNull.vcxproj') @common }
    Invoke-Checked 'Runtime' { & $msbuild (Join-Path $repo 'virtualdesktop-openxr\virtualdesktop-openxr.vcxproj') @common }
    Invoke-Checked 'quadtest' { & cmd /c "`"$(Join-Path $repo 'tools\quadtest\build.cmd')`"" }
}

$dist = Join-Path $repo 'dist'
$name = "PhantomHMD-$Version"
$stage = Join-Path $dist $name
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force (Join-Path $stage 'quadtest') | Out-Null

$files = @(
    @("$out\phantomhmd-openxr.dll", ''),
    @("$out\phantomhmd-openxr.json", ''),
    @("$out\LibOVRRT64_1.dll", ''),
    @("$repo\scripts\xr-launch.cmd", ''),
    @("$repo\scripts\Install-SteamLaunchOption.ps1", ''),
    @("$repo\README.md", ''),
    @("$repo\LICENSE", ''),
    @("$repo\THIRD_PARTY", ''),
    @("$repo\tools\quadtest\bin\quadtest.exe", 'quadtest'),
    @("$repo\tools\quadtest\bin\openxr_loader.dll", 'quadtest'),
    @("$repo\tools\quadtest\README.md", 'quadtest')
)
foreach ($file in $files) {
    if (-not (Test-Path $file[0])) { throw "Missing $($file[0]) (build first, or drop -SkipBuild)." }
    Copy-Item $file[0] (Join-Path $stage $file[1])
}

$zip = Join-Path $dist "$name.zip"
if (Test-Path $zip) { Remove-Item -Force $zip }
# The zip holds the PhantomHMD-<version> folder.
Compress-Archive -Path $stage -DestinationPath $zip
Write-Host "== $zip"
Get-ChildItem -Recurse $stage | Where-Object { -not $_.PSIsContainer } |
    ForEach-Object { '  {0,-40} {1,10:N0}' -f $_.FullName.Substring($stage.Length + 1), $_.Length }
