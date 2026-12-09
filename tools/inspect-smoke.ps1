# Presses the inspect key in a Drill or a local Duel without real input and reports what the
# session did with it (AIMVAL_TEST_INSPECT in apps/client/frame_loop.cpp).
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\inspect-smoke.ps1 -Mode duel -Skin prelude-chaos-vandal-standard
# Exits 1 when the result differs from -Expect. Plays at volume 0 on the secondary monitor and
# stops every process it starts by PID.
param(
    [ValidateSet('drill', 'duel')] [string] $Mode = 'drill',
    [string] $Skin = 'prelude-chaos-vandal-standard',
    [ValidateSet('dev', 'release')] [string] $Preset = 'dev',
    [ValidateSet('inspecting', 'rejected')] [string] $Expect = 'inspecting',
    [int] $TimeoutSeconds = 300
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
node (Join-Path $root 'tools\game-guard.mjs')
if ($LASTEXITCODE -ne 0) { throw 'Game running, nothing launched.' }
$bin = Join-Path $root "build\$Preset\apps\client"
$work = Join-Path $root 'build\tmp\inspect-smoke'
$appdata = Join-Path $work 'appdata'
New-Item -ItemType Directory -Force (Join-Path $appdata 'AimVal') | Out-Null
$utf8 = New-Object Text.UTF8Encoding($false)
[IO.File]::WriteAllText((Join-Path $appdata 'AimVal\settings.json'),
    '{"volume":0,"announcerVolume":0}', $utf8)
# A worktree links these folders to the main checkout; point the client at the real folders.
# Maps load from AIMVAL_CONTENT, and the client exits when a pack root leaves them out.
function Resolve-Folder([string] $name) {
    $item = Get-Item -LiteralPath (Join-Path $root $name)
    if ($item.Target) { return @($item.Target)[0] }
    return $item.FullName
}
if (-not $env:AIMVAL_ASSETS) { $env:AIMVAL_ASSETS = Resolve-Folder 'assets-local' }
if (-not $env:AIMVAL_PACK_ROOT) { $env:AIMVAL_PACK_ROOT = Join-Path (Resolve-Folder 'assets-local') 'content' }
if (-not $env:AIMVAL_CONTENT) { $env:AIMVAL_CONTENT = Resolve-Folder 'content' }
if (-not $env:AIMVAL_UPSTREAM) { $env:AIMVAL_UPSTREAM = Join-Path (Resolve-Folder '.upstream') 'open-aim' }
$env:AIMVAL_TEST_INSPECT = '8'
$env:APPDATA = $appdata
$out = Join-Path $work ($(if ($Mode -eq 'drill') { 'drill.json' } else { 'duel.png' }))
foreach ($file in $out) { if (Test-Path $file) { Remove-Item $file } }
# The skin choice is read from the preferences file beside the output path.
[IO.File]::WriteAllText([IO.Path]::ChangeExtension($out, '.ui.json'),
    '{"skins":{"vandal":"' + $Skin + '"}}', $utf8)

function Read-SharedText([string] $path) {
    $stream = [IO.File]::Open($path, 'Open', 'Read', 'ReadWrite')
    try { (New-Object IO.StreamReader($stream)).ReadToEnd() } finally { $stream.Dispose() }
}

$stack = $null
$process = $null
$line = $null
try {
    if ($Mode -eq 'duel') {
        $stack = & (Join-Path $root 'tools\server\local-duel.ps1') -Preset $Preset | Select-Object -Last 1
        $arguments = @('--lobby', $stack.LobbyUrl, '--solo-duel', 'ascent', '--weapon', 'vandal',
            '--out', "`"$out`"", '--monitor', 'secondary')
    } else {
        $arguments = @('--play-test', 'ascent-a-main-attack-pre-aim-easy.json', '--out', "`"$out`"",
            '--monitor', 'secondary')
    }
    $clientLog = Join-Path $bin 'aimval.log'
    $mark = if (Test-Path $clientLog) { (Get-Item $clientLog).Length } else { 0 }
    $process = Start-Process -FilePath (Join-Path $bin 'aimval.exe') -WorkingDirectory $bin -PassThru `
        -ArgumentList $arguments
    $until = (Get-Date).AddSeconds($TimeoutSeconds)
    while (-not $line -and (Get-Date) -lt $until -and -not $process.HasExited) {
        Start-Sleep -Milliseconds 500
        $text = Read-SharedText $clientLog
        $line = $text.Substring([Math]::Min($mark, $text.Length)).Split("`n") |
            Where-Object { $_ -match 'Inspect test:' } | Select-Object -First 1
    }
} finally {
    if ($process -and -not $process.HasExited) { Stop-Process -Id $process.Id -Force }
    if ($stack) { Stop-Process -Id $stack.LobbyPid, $stack.ServerPid -Force -ErrorAction SilentlyContinue }
}
if (-not $line) { throw "No inspect test line within $TimeoutSeconds seconds. See $clientLog." }
$line.Trim()
if ($line -notmatch "result=$Expect") { exit 1 }
