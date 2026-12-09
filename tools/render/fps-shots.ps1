# Renders fixed offscreen poses once per A/B config so the frames can be pixel compared.
#   fps-shots.ps1 -Configs 'base=;new=depth_stream=1' -Maps ascent,triad,juliett -Poses 0,3,6
#   python -I tools/render/pixel-diff.py <Out>/base <Out>/new
param(
    [string] $Exe = (Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'build/release/apps/client/aimval.exe'),
    [string] $Out = (Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'build/tmp/fps-shots'),
    [string[]] $Configs = @('base=;new='),
    [string[]] $Maps = @('ascent', 'triad', 'juliett'),
    [string[]] $Poses = @("0", "3", "6"),
    [string] $Msaa = '4',
    [string] $MainRepo = 'C:/Users/Ryan/source/repos/AimVal'
)
$ErrorActionPreference = 'Stop'
$Configs = @($Configs | ForEach-Object { $_ -split ';' } | Where-Object { $_ })
$Maps = @($Maps | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$Poses = @($Poses | ForEach-Object { "$_" -split ',' } | Where-Object { $_ } | ForEach-Object { [int] $_ })
$gameState = & node 'C:/Users/Ryan/Documents/ai-brain/tools/game-guard.mjs'
if ($LASTEXITCODE -ne 0 -or ($gameState -match 'GAME RUNNING')) { throw 'Game guard blocked the run.' }
$exeDir = Split-Path -Parent $Exe
$env:AIMVAL_PACK_ROOT = "$MainRepo/content"
$env:AIMVAL_UPSTREAM = "$MainRepo/.upstream/open-aim"
$env:AIMVAL_ASSETS = "$MainRepo/assets-local"
foreach ($config in $Configs) {
    $name, $ab = $config -split '=', 2
    $env:AIMVAL_AB = $ab
    $dir = Join-Path $Out $name
    Remove-Item -Recurse -Force $dir -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force $dir | Out-Null
    foreach ($map in $Maps) {
        foreach ($pose in $Poses) {
            $png = Join-Path $dir "$map-$pose.png"
            $arguments = "--shot $map $pose --out `"$png`" --msaa $Msaa --af 16 --valorant-lighting"
            $process = Start-Process -FilePath $Exe -WorkingDirectory $exeDir -PassThru -WindowStyle Hidden -ArgumentList $arguments
            if (!$process.WaitForExit(120000)) { Stop-Process -Id $process.Id -Force; throw "$name $map $pose timed out" }
            if ($process.ExitCode -ne 0 -or !(Test-Path $png)) { throw "$name $map $pose exit $($process.ExitCode)" }
        }
    }
}
$env:AIMVAL_AB = $null
