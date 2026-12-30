<#
.SYNOPSIS
  Runs the checks every release needs on its commit (docs/Plan.md §12.1), each in a build of its own. Called by
  build.ps1.
#>

# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

param(
    [Parameter(Mandatory)] [string] $MSBuild,
    [ValidateSet('Asan', 'Ubsan', 'All')] [string] $Run = 'All'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$logs = Join-Path $root 'build\logs'
$rust = Join-Path $root 'rust\Cargo.toml'
. (Join-Path $PSScriptRoot 'VisualStudio.ps1')
$vs = Get-VisualStudio

$fuzzSeconds = 600

$lockAnnotated = 'src\Engine\PlaybackEngine.cpp', 'src\Server\Playback\LocalServer.cpp',
                 'src\Server\Network\NetworkOutput.cpp', 'src\Server\Network\AirPlayOutput.cpp'

function Invoke-Build([string] $Tree, [string] $Target) {
    Invoke-CMake '--preset', $Tree
    Invoke-CMake '--build', "build/obj/$Tree", '--target', $Target, '--parallel', '1'
}

function Copy-AsanRuntime([string] $To) {
    $runtime = Get-ChildItem (Join-Path $vs 'VC\Tools\MSVC\*\bin\Hostx64\x64\clang_rt.asan_dynamic-x86_64.dll') |
        Select-Object -Last 1
    Copy-Item $runtime.FullName (Join-Path $root $To) -Force
}

function Invoke-Logged([string] $Name, [string] $Program, [string[]] $Arguments, [string] $Directory = $root) {
    $log = Join-Path $logs "$Name.log"
    $process = Start-Process $Program -ArgumentList $Arguments -WorkingDirectory $Directory -NoNewWindow -Wait -PassThru `
        -RedirectStandardError $log
    if ($process.ExitCode) { throw "$Name failed ($($process.ExitCode)), see $log" }
}

function Test-Asan {
    Invoke-Build 'Asan' 'tests'
    Copy-AsanRuntime 'build\Asan\tests'
    & (Join-Path $root 'build\Asan\tests\tests.exe') --gtest_brief=1
    if ($LASTEXITCODE) { throw "the suite under ASan failed ($LASTEXITCODE)" }
}

function Test-Ubsan {
    Invoke-Build 'Ubsan' 'tests'
    $env:UBSAN_OPTIONS = 'halt_on_error=1:print_stacktrace=1'
    & (Join-Path $root 'build\Ubsan\tests\tests.exe') --gtest_brief=1
    if ($LASTEXITCODE) { throw "the suite under UBSan failed ($LASTEXITCODE)" }
}

function Test-Locks {
    Invoke-CMake '--preset', 'Release'
    & (Join-Path $PSScriptRoot 'compile-commands.ps1') -MSBuild $MSBuild
    $commands = Get-Content (Join-Path $root 'build\compile_commands.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    $rules = Join-Path $vs 'Team Tools\Static Analysis Tools\Rule Sets\ConcurrencyCheckRules.ruleset'
    $work = Join-Path $root 'build\obj\Analyze'
    New-Item -ItemType Directory -Force $work | Out-Null
    $findings = foreach ($file in $lockAnnotated) {
        $path = Join-Path $root $file
        $entry = $commands | Where-Object { $_.file -eq $path } | Select-Object -First 1
        if (-not $entry) { throw "$file is not in the compile database" }
        $options = $entry.command -replace "`"?$([regex]::Escape($path))`"?", '' -replace '^clang-cl\.exe ', '' `
            -replace '(?i)\s/(Fo|Fd)("[^"]*"|\S*)', '' -replace '\s[/-](c|FS|MP\d*|ZI|Zi)(?=\s|$)', ''
        Set-Content (Join-Path $work 'options.rsp') $options -Encoding ASCII
        Set-Content (Join-Path $work 'analyze.cmd') @"
@call "$vs\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
@cd /d "$($entry.directory)"
@cl /nologo @"$work\options.rsp" /analyze /analyze:plugin EspXEngine.dll /analyze:ruleset "$rules" /c "$path" /Fo"$work\out.obj" 2>&1
"@ -Encoding ASCII
        $output = & cmd.exe /c (Join-Path $work 'analyze.cmd')
        if ($LASTEXITCODE) { "$file did not compile: $(($output | Select-String 'error') -join ' ')" }
        $output | Select-String 'warning C26\d+' | ForEach-Object { "$_" } | Sort-Object -Unique
    }
    if ($findings) { $findings | Write-Host; throw "/analyze reported $(@($findings).Count) findings" }
}

function Test-Loom {
    Invoke-Logged 'loom' 'cargo' @('test', '--release', '--locked', '--manifest-path',
        "`"$(Join-Path $root 'rust\ring_loom\Cargo.toml')`"")
}

function Test-Miri {
    Invoke-Logged 'miri-simd' 'cargo' @('+nightly', 'miri', 'test', '--locked', '--manifest-path', "`"$rust`"",
        '-p', 'camel_simd')
    foreach ($module in 'ring', 'dts_abi', 'dsd_pcm_abi', 'codecs_abi') {
        Invoke-Logged "miri-$module" 'cargo' @('+nightly', 'miri', 'test', '--locked', '--manifest-path', "`"$rust`"",
            '-p', 'camel_audio_engine', "${module}::")
    }
}

function Test-CargoFuzz([string] $Crate, [string] $Target, [int] $MaxLength, [string] $Seeds = '../../tests/fixtures') {
    New-Item -ItemType Directory -Force (Join-Path $root "rust\$Crate\fuzz\corpus\$Target") | Out-Null
    Invoke-Logged "fuzz-$Target" 'cargo' @('+nightly', 'fuzz', 'run', $Target, '--sanitizer', 'none', '--target-dir',
        '../../build/cargo-fuzz', "fuzz/corpus/$Target", $Seeds, '--', "-max_total_time=$fuzzSeconds",
        '-timeout=10', '-rss_limit_mb=1500', "-max_len=$MaxLength") (Join-Path $root "rust\$Crate")
}

function Test-CppFuzz([string] $Target, [string] $Seeds) {
    Invoke-Build 'Fuzz' $Target
    Copy-AsanRuntime 'build\Fuzz\fuzz'
    $corpus = Join-Path $root "build\Fuzz\corpus\$Target"
    New-Item -ItemType Directory -Force $corpus | Out-Null
    Invoke-Logged "fuzz-$Target" (Join-Path $root "build\Fuzz\fuzz\$Target.exe") @("`"$corpus`"", "`"$Seeds`"",
        "-max_total_time=$fuzzSeconds", '-timeout=10', '-rss_limit_mb=2048', '-max_len=131072',
        "`"-artifact_prefix=$root\build\Fuzz\$Target-`"")
}

$checks = [ordered]@{}
if ($Run -eq 'All') {
    $checks['/analyze on the annotated locks'] = { Test-Locks }
    $checks['Loom on the ring'] = { Test-Loom }
    $checks['Miri on unsafe code'] = { Test-Miri }
}
if ($Run -ne 'Ubsan') { $checks['Suite under ASan'] = { Test-Asan } }
if ($Run -ne 'Asan') { $checks['Suite under UBSan'] = { Test-Ubsan } }
if ($Run -eq 'All') {
    $checks['Fuzz the format probe'] = { Test-CargoFuzz 'camel_codecs' 'probe' 131072 }
    $checks['Fuzz the FLAC decoder'] = { Test-CargoFuzz 'camel_codecs' 'flac' 65536 'fuzz/seeds/flac' }
    $checks['Fuzz the WAVE and AIFF decoder'] = { Test-CargoFuzz 'camel_codecs' 'pcm' 4096 'fuzz/seeds/pcm' }
    $checks['Fuzz the DSF and DSDIFF reader'] = { Test-CargoFuzz 'camel_codecs' 'dsd' 16384 'fuzz/seeds/dsd' }
    $checks['Fuzz the MP4 reader and the ALAC decoder'] = { Test-CargoFuzz 'camel_codecs' 'alac' 16384 'fuzz/seeds/alac' }
    $checks['Fuzz the AAC packet reader'] = { Test-CargoFuzz 'camel_codecs' 'aac' 16384 'fuzz/seeds/aac' }
    $checks['Fuzz the ADPCM decoder'] = { Test-CargoFuzz 'camel_codecs' 'adpcm' 4096 'fuzz/seeds/adpcm' }
    $checks['Fuzz the APE decoder'] = { Test-CargoFuzz 'camel_codecs' 'ape' 16384 'fuzz/seeds/ape' }
    $checks['Fuzz the DTS decoder'] = { Test-CargoFuzz 'camel_codecs' 'dts' 16384 'fuzz/seeds/dts' }
    $checks['Fuzz the MP3 decoder'] = { Test-CargoFuzz 'camel_codecs' 'mp3' 16384 'fuzz/seeds/mp3' }
    $checks['Fuzz the network messages'] = { Test-CppFuzz 'network' (Join-Path $root 'src\Tools\fuzz\seeds\network') }
    $checks['Fuzz the zip reader'] = { Test-CppFuzz 'zip' (Join-Path $root 'src\Tools\fuzz\seeds\zip') }
}

New-Item -ItemType Directory -Force $logs | Out-Null
$failures = @()
foreach ($check in $checks.GetEnumerator()) {
    Write-Host "== $($check.Key)"
    $started = Get-Date
    try {
        & $check.Value | Out-Host
        Write-Host "== passed in $([int]((Get-Date) - $started).TotalSeconds) s"
    } catch {
        Write-Host "== FAILED: $_"
        $failures += "$($check.Key): $_"
    }
}
if ($failures) {
    Write-Host "`nFailed:"
    $failures | Write-Host
    exit 1
}
Write-Host "`nAll $($checks.Count) checks passed."
