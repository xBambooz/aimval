# Records the final mixer bus of a local Solo Duel while the player walks, with no real input and
# no audible output (the bus hook silences the device).
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\audio\record-bus.ps1 -Out build\e3\before.wav
# Prints peak, clipped sample count and duration of the recording. Stops every process it starts.
param(
    [Parameter(Mandatory)] [string] $Out,
    [int] $WalkSeconds = 15,
    [ValidateSet('forward', 'back', 'left', 'right')] [string] $Direction = 'forward',
    [ValidateSet('dev', 'release')] [string] $Preset = 'dev',
    [int] $TimeoutSeconds = 240
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
node (Join-Path $root 'tools\game-guard.mjs')
if ($LASTEXITCODE -ne 0) { throw 'Game running, nothing launched.' }
$bin = Join-Path $root "build\$Preset\apps\client"
$exe = Join-Path $bin 'aimval.exe'
$work = Join-Path $root 'build\tmp\record-bus'
$appdata = Join-Path $work 'appdata'
New-Item -ItemType Directory -Force (Join-Path $appdata 'AimVal') | Out-Null
$utf8 = New-Object Text.UTF8Encoding($false)
[IO.File]::WriteAllText((Join-Path $appdata 'AimVal\settings.json'), '{"volume":1}', $utf8)
function Resolve-Folder([string] $name) {
    $item = Get-Item -LiteralPath (Join-Path $root $name)
    if ($item.Target) { return @($item.Target)[0] }
    return $item.FullName
}
if (-not $env:AIMVAL_ASSETS) { $env:AIMVAL_ASSETS = Resolve-Folder 'assets-local' }
if (-not $env:AIMVAL_PACK_ROOT) { $env:AIMVAL_PACK_ROOT = Join-Path (Resolve-Folder 'assets-local') 'content' }
if (-not $env:AIMVAL_CONTENT) { $env:AIMVAL_CONTENT = Resolve-Folder 'content' }
if (-not $env:AIMVAL_UPSTREAM) { $env:AIMVAL_UPSTREAM = Join-Path (Resolve-Folder '.upstream') 'open-aim' }
$env:APPDATA = $appdata
# Scripted runs start from silent defaults unless a settings file is named here.
$env:AIMVAL_PLAYER_SETTINGS = Join-Path $appdata 'AimVal\settings.json'
$out = [IO.Path]::GetFullPath((Join-Path $root $Out))
$report = [IO.Path]::ChangeExtension($out, '.report.png')
foreach ($file in $out, $report) { if (Test-Path $file) { Remove-Item $file } }
$env:AIMVAL_AUDIO_BUS = $out
$env:AIMVAL_AUDIO_TRACE = '1'
$stack = $null
$process = $null
try {
    $stack = & (Join-Path $root 'tools\server\local-duel.ps1') -Preset $Preset | Select-Object -Last 1
    $clientLog = Join-Path $bin 'aimval.log'
    $mark = if (Test-Path $clientLog) { (Get-Item $clientLog).Length } else { 0 }
    $process = Start-Process -FilePath $exe -WorkingDirectory $bin -PassThru -ArgumentList @(
        '--lobby', $stack.LobbyUrl, '--solo-duel', 'ascent', '--weapon', 'vandal',
        '--auto-walk', $Direction, $WalkSeconds, '--out', "`"$report`"", '--monitor', 'secondary')
    $null = $process.WaitForExit($TimeoutSeconds * 1000)
    if (-not $process.HasExited) { Write-Host 'Timed out, stopping the client.' }
    else { Write-Host "aimval exit code $($process.ExitCode)" }
} finally {
    if ($process -and -not $process.HasExited) { Stop-Process -Id $process.Id -Force }
    if ($stack) { Stop-Process -Id $stack.LobbyPid, $stack.ServerPid -Force -ErrorAction SilentlyContinue }
}
if (-not (Test-Path $out)) { throw "No bus recording at $out. See $clientLog and $bin\client-error.txt." }
node (Join-Path $PSScriptRoot 'wav-stats.mjs') $out
