# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

param([Parameter(Mandatory)] [string] $Configuration)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$tests = Join-Path $root "build\$Configuration\tests\tests.exe"
$logs = Join-Path $root 'build\logs'
New-Item -ItemType Directory -Force $logs | Out-Null

$env:GTEST_TOTAL_SHARDS = 3
try {
    $parts = foreach ($part in 0..2) {
        $env:GTEST_SHARD_INDEX = $part
        $log = Join-Path $logs "$Configuration-tests-$part.log"
        $process = Start-Process cmd.exe -ArgumentList "/d /s /c `"`"$tests`" --gtest_brief=1 >`"$log`" 2>&1`"" `
            -NoNewWindow -PassThru
        [pscustomobject]@{ Part = $part; Log = $log; Process = $process; Handle = $process.Handle }
    }
} finally {
    Remove-Item Env:GTEST_TOTAL_SHARDS, Env:GTEST_SHARD_INDEX -ErrorAction SilentlyContinue
}

$failures = foreach ($part in $parts) {
    $part.Process.WaitForExit()
    Select-String -LiteralPath $part.Log -Pattern '^\[  (PASSED|FAILED|SKIPPED)' | ForEach-Object { Write-Host $_.Line }
    if ($part.Process.ExitCode) { "part $($part.Part) of 0 to 2 ($($part.Process.ExitCode)), see $($part.Log)" }
}
if ($failures) { throw "C++ tests failed: $($failures -join '; ')" }
