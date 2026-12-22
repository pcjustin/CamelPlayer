<#
.SYNOPSIS
  Builds CamelPlayer, optionally runs the tests and, for Release, packages dist\CamelPlayer-<VERSION>-win-x64.zip
  (docs/Plan.md §4, M0-08).
.EXAMPLE
  .\build.ps1 -Configuration Release -Test
.EXAMPLE
  .\build.ps1 -Sanitizers
#>

# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

param(
    [ValidateSet('Debug', 'Release')] [string] $Configuration = 'Release',
    [switch] $Test,
    [switch] $NoPackage,
    [switch] $Asan,
    [switch] $Ubsan,
    [switch] $Sanitizers
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot

# Storage Sense can wipe %TEMP% during long builds (docs/Plan.md §15), so keep an eye on free space.
$buildDrive = [System.IO.Path]::GetPathRoot($root)
$driveInfo = [System.IO.DriveInfo]::new($buildDrive)
$freeBytes = $driveInfo.AvailableFreeSpace
if ($freeBytes -lt 10GB) {
    $freeGB = ($freeBytes / 1GB).ToString('0.0', [System.Globalization.CultureInfo]::InvariantCulture)
    Write-Warning "Only $freeGB GB free on $buildDrive"
}

# cargo is installed per user by rustup
$cargoBin = Join-Path $env:USERPROFILE '.cargo\bin'
if ((Test-Path $cargoBin) -and -not ($env:Path -split ';' -contains $cargoBin)) { $env:Path = "$cargoBin;$env:Path" }

. (Join-Path $PSScriptRoot 'msbuild\VisualStudio.ps1')
$msbuild = Get-MSBuild
if (-not $msbuild) { throw 'MSBuild not found (Visual Studio 2026 with C++ desktop workload required)' }

if ($Asan -or $Ubsan -or $Sanitizers) {
    $run = if ($Sanitizers) { 'All' } elseif ($Asan) { 'Asan' } else { 'Ubsan' }
    & (Join-Path $root 'msbuild\sanitizers.ps1') -MSBuild $msbuild -Run $run
    if ($LASTEXITCODE) { throw "sanitizer checks failed ($LASTEXITCODE)" }
    return
}

New-Item -ItemType Directory -Force (Join-Path $root 'build\logs') | Out-Null
Invoke-CMake '--preset', $Configuration
Invoke-CMake '--build', "build/obj/$Configuration"
$log = Join-Path $root "build\logs\build-$Configuration.log"
& $msbuild (Join-Path $root 'CamelPlayer.slnx') -restore '-p:RestorePackagesConfig=true' -m -nologo -v:m `
    "-p:Configuration=$Configuration" '-p:Platform=x64' "-flp:logfile=$log;verbosity=normal"
if ($LASTEXITCODE) { throw "the app did not build ($LASTEXITCODE), see $log" }
& (Join-Path $root 'msbuild\check-licenses.ps1')
& (Join-Path $root 'msbuild\check-platform.ps1')
& (Join-Path $root 'msbuild\compile-commands.ps1') -MSBuild $msbuild -Configuration $Configuration

if ($Test) {
    cargo clippy --locked --manifest-path (Join-Path $root 'rust\Cargo.toml') --workspace --all-targets '--' -D warnings
    if ($LASTEXITCODE) { throw "Clippy failed ($LASTEXITCODE)" }
    cargo test --locked --manifest-path (Join-Path $root 'rust\Cargo.toml') --workspace
    if ($LASTEXITCODE) { throw "Rust tests failed ($LASTEXITCODE)" }
    & (Join-Path $root "build\$Configuration\tests\tests.exe") --gtest_brief=1
    if ($LASTEXITCODE) { throw "tests failed ($LASTEXITCODE)" }
}

if ($Configuration -eq 'Release' -and -not $NoPackage) {
    & (Join-Path $root 'msbuild\package.ps1') -Configuration $Configuration
    if ($LASTEXITCODE) { throw "packaging failed ($LASTEXITCODE)" }
}
