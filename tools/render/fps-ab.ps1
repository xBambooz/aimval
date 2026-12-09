# Interleaved A/B frame time runs of one aimval.exe, switches chosen through AIMVAL_AB.
#   fps-ab.ps1 -Scene drill-sweep -Configs 'base=;new=viewmodel_prepass=1' -Runs 5
# Scenes: drill (static pose), drill-sweep (same pose, deterministic yaw and pitch sweep),
# duel-<map>[-sweep] (hosted Solo Duel, needs the live server). Games must be closed.
param(
    [string] $Exe = (Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'build/release/apps/client/aimval.exe'),
    [string] $Out = (Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'build/tmp/fps-ab'),
    [string] $Scene = 'drill-sweep',
    [string[]] $Configs = @('base='),
    [int] $Runs = 3,
    [int] $Frames = 4000,
    [int] $TimeoutSeconds = 240,
    [string] $MainRepo = 'C:/Users/Ryan/source/repos/AimVal',
    [string] $ContentRoot = 'C:/Users/Ryan/source/repos/AimVal/content'
)

$ErrorActionPreference = 'Stop'
# Configs from a -File call arrive as one string, so accept "a=;b=x=1" as well.
$Configs = @($Configs | ForEach-Object { $_ -split ';' } | Where-Object { $_ })
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$gameState = & node 'C:/Users/Ryan/Documents/ai-brain/tools/game-guard.mjs'
$gameState | Write-Host
if ($LASTEXITCODE -ne 0 -or ($gameState -match 'GAME RUNNING')) { throw 'Game guard blocked the run.' }
function Get-OtherAimVal([int] $Mine = 0) {
    @(Get-CimInstance Win32_Process -Filter "Name='aimval.exe'" | Where-Object { $_.ProcessId -ne $Mine })
}
function Wait-ForQuietGpu {
    $deadline = (Get-Date).AddMinutes(10)
    while ((Get-OtherAimVal).Count -gt 0) {
        if ((Get-Date) -gt $deadline) { throw 'Another AimVal kept running for 10 minutes.' }
        Start-Sleep -Seconds 3
    }
}
if (!(Test-Path -LiteralPath $Exe)) { throw "Missing $Exe" }
New-Item -ItemType Directory -Force $Out | Out-Null
$exeDir = Split-Path -Parent $Exe

$common = @('--smoke', '--frames', "$Frames", '--profile-passes', '--no-capture', '--monitor', 'secondary',
    '--aa', 'msaa4', '--af', '16', '--valorant-lighting', '--fps-cap', '0')
$sweep = $Scene.EndsWith('-sweep')
$core = $Scene -replace '-sweep$', ''
if ($core -eq 'drill') {
    $sceneArgs = @('--play-test', 'ascent-a-main-attack-pre-aim-easy.json', '--perf-idle')
} elseif ($core -like 'duel-*') {
    # A fixture in tools/render/fixtures pins the spawn so every run sees the same camera path.
    $fixture = Join-Path $PSScriptRoot "fixtures/perf-$core.json"
    $sceneArgs = if (Test-Path -LiteralPath $fixture) {
        @('--duel-preview', "`"$fixture`"", '--perf-idle')
    } else { @('--solo-duel', $core.Substring(5), '--perf-idle') }
} else { throw "Unknown scene $Scene" }
if ($sweep) { $sceneArgs += '--perf-sweep' }

$results = @()
for ($run = 1; $run -le $Runs; $run++) {
    foreach ($config in $Configs) {
        $name, $ab = $config -split '=', 2
        $tag = "$Scene-$name-r$run"
        $appdata = Join-Path $Out "appdata-$tag"
        New-Item -ItemType Directory -Force (Join-Path $appdata 'AimVal') | Out-Null
        [IO.File]::WriteAllText((Join-Path $appdata 'AimVal/settings.json'),
            '{"volume":0,"announcerVolume":0,"limitFpsBackground":false}')
        $report = Join-Path $Out "$tag.json"
        Remove-Item -LiteralPath $report -ErrorAction SilentlyContinue
        $env:APPDATA = $appdata
        $env:AIMVAL_PACK_ROOT = $ContentRoot
        $env:AIMVAL_UPSTREAM = Join-Path $MainRepo '.upstream/open-aim'
        $env:AIMVAL_ASSETS = Join-Path $MainRepo 'assets-local'
        $env:AIMVAL_AB = $ab
        # A solo Duel treats --out as a PNG capture, so its report is the smoke report beside the exe.
        $duelReport = Join-Path $exeDir 'smoke-report.json'
        $outArgs = if ($core -like 'duel-*') { @() } else { @('--out', "`"$report`"") }
        $arguments = ($sceneArgs + $common + $outArgs) -join ' '
        $report = Join-Path $Out "$tag.json"
        $contaminated = $true
        for ($attempt = 1; $contaminated -and $attempt -le 4; $attempt++) {
            Wait-ForQuietGpu
            Remove-Item -LiteralPath $report, $duelReport -ErrorAction SilentlyContinue
            $process = Start-Process -FilePath $Exe -WorkingDirectory $exeDir -PassThru -ArgumentList $arguments
            $contaminated = $false
            $clock = [Diagnostics.Stopwatch]::StartNew()
            while (!$process.HasExited) {
                if ($clock.Elapsed.TotalSeconds -gt $TimeoutSeconds) {
                    Stop-Process -Id $process.Id -Force
                    throw "$tag timed out (killed PID $($process.Id))."
                }
                if ((Get-OtherAimVal $process.Id).Count -gt 0) { $contaminated = $true }
                Start-Sleep -Milliseconds 400
            }
            if ($contaminated) { Write-Host "$tag overlapped another AimVal, rerunning." }
        }
        if ($contaminated) { throw "$tag kept overlapping another AimVal." }
        if ($core -like 'duel-*' -and (Test-Path -LiteralPath $duelReport)) {
            Move-Item -LiteralPath $duelReport -Destination $report -Force
        }
        # A smoke Duel can end a few frames short of the count and exit 1 with a valid report.
        $okExit = $process.ExitCode -eq 0 -or ($core -like 'duel-*' -and $process.ExitCode -eq 1)
        if (!$okExit -or !(Test-Path -LiteralPath $report)) {
            throw "$tag exit $($process.ExitCode), report missing."
        }
        $json = Get-Content -LiteralPath $report -Raw | ConvertFrom-Json
        $row = [ordered]@{ config = $name; run = $run; frame_p50 = $json.frame_time_ms.p50;
                           frame_p99 = $json.frame_time_ms.p99; frames = $json.frames }
        foreach ($pass in $json.passTimings.PSObject.Properties) {
            if ($pass.Value.samples -gt 0) {
                $row["$($pass.Name)_p50"] = $pass.Value.p50_ms
                $row["$($pass.Name)_p99"] = $pass.Value.p99_ms
                if ($null -ne $pass.Value.mean_ms) { $row["$($pass.Name)_mean"] = $pass.Value.mean_ms }
            }
        }
        $row['drawn'] = $json.map_batches.drawn
        $results += [pscustomobject]$row
        Write-Host ("{0} frame p50 {1:N3} p99 {2:N3} gpu {3:N3}" -f $tag, $row.frame_p50, $row.frame_p99, $row.gpu_frame_p50)
    }
}
$env:AIMVAL_AB = $null
$results | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $Out "$Scene-results.json") -Encoding UTF8
