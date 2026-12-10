# Builds AimVal with the dev shell loaded and prints only the result and the first errors; the
# full output goes to build/logs. Optionally runs a doctest filter afterwards.
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\build.ps1 [-Preset dev|release]
#       [-Target <target>] [-Configure] [-Tests "<doctest -tc filter>"]
param(
    [ValidateSet('dev', 'release')] [string]$Preset = 'dev',
    [string]$Target,
    [switch]$Configure,
    [string]$Tests
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $root
. "$PSScriptRoot/devshell.ps1"
# Native tools write progress to stderr; Windows PowerShell would turn that into errors.
$ErrorActionPreference = 'Continue'

$logs = Join-Path $root 'build/logs'
New-Item -ItemType Directory -Force -Path $logs | Out-Null
$log = Join-Path $logs "build-$Preset.log"
$errorPattern = ': (fatal )?error[ :]|^FAILED:|error LNK|CMake Error|ninja: build stopped'

function Show-Errors([string]$Path) {
    Select-String -LiteralPath $Path -Pattern $errorPattern | Select-Object -First 20 |
        ForEach-Object { $_.Line.Trim() }
}

$started = Get-Date
if ($Configure -or -not (Test-Path -LiteralPath (Join-Path $root "build/$Preset/build.ninja"))) {
    cmd /d /c "cmake --preset $Preset > `"$log`" 2>&1"
    if ($LASTEXITCODE -ne 0) {
        Write-Output "configure $Preset FAILED (exit $LASTEXITCODE), log $log"
        Show-Errors $log
        exit 1
    }
} else {
    Set-Content -LiteralPath $log -Value '' -Encoding ASCII
}

$targetArg = if ($Target) { " --target $Target" } else { '' }
cmd /d /c "cmake --build --preset $Preset$targetArg >> `"$log`" 2>&1"
$code = $LASTEXITCODE
$seconds = [int]((Get-Date) - $started).TotalSeconds
if ($code -ne 0) {
    Write-Output "build $Preset FAILED (exit $code, ${seconds}s), log $log"
    Show-Errors $log
    exit $code
}
Write-Output "build $Preset ok (${seconds}s)"

if ($Tests) {
    $exe = Join-Path $root "build/$Preset/apps/tests/aimval_tests.exe"
    $testLog = Join-Path $logs "tests-$Preset.log"
    cmd /d /c "`"$exe`" `"-tc=$Tests`" > `"$testLog`" 2>&1"
    $testCode = $LASTEXITCODE
    $summary = Select-String -LiteralPath $testLog -Pattern '^\[doctest\] (test cases|assertions|Status)' |
        ForEach-Object { $_.Line.Trim() }
    $failures = Select-String -LiteralPath $testLog -Pattern '^TEST CASE:|ERROR:|FATAL ERROR' |
        Select-Object -First 30 | ForEach-Object { $_.Line.Trim() }
    Write-Output "tests $Preset exit $testCode, log $testLog"
    $summary
    $failures
    exit $testCode
}
exit 0
