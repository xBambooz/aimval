# Exports the VALORANT killfeed textures (kill icons, arrow, self marker, agent portraits) into the
# git-ignored assets layer: assets-local/ui/hud/killfeed/. The Duel killfeed in
# apps/client/ingame_hud.cpp reads them. Run only while VALORANT is closed:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools/skins/extract-killfeed.ps1
param(
    [string]$Assets = $(if ($env:AIMVAL_ASSETS) { $env:AIMVAL_ASSETS } else { 'C:/Users/Ryan/source/repos/AimVal/assets-local' }),
    [string]$GameGuard = '',
    [string]$Cue4ParseDir = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $GameGuard) { $GameGuard = Join-Path $root 'tools/game-guard.mjs' }
Push-Location -LiteralPath $root
try {
    & node $GameGuard
    if ($LASTEXITCODE -ne 0) { throw 'VALORANT is running. Stop here.' }

    if (-not $Cue4ParseDir) {
        $Cue4ParseDir = @(
            'C:/Users/Ryan/source/repos/PreludeChaos-Work/tools/CUE4Parse',
            (Join-Path (Split-Path -Parent $root) 'PreludeChaos-Work/tools/CUE4Parse')
        ) | Where-Object { Test-Path (Join-Path $_ 'CUE4Parse/CUE4Parse.csproj') } | Select-Object -First 1
        if (-not $Cue4ParseDir) { throw 'Set CUE4PARSE_DIR to a CUE4Parse checkout.' }
    }
    dotnet build tools/skins/extract/Extract.csproj -c Release -nodeReuse:false `
        -p:UseSharedCompilation=false "-p:Cue4ParseDir=$Cue4ParseDir" -v q
    if ($LASTEXITCODE -ne 0) { throw 'Extractor build failed.' }

    $bin = Join-Path $root 'build/tmp/skin-extract/bin/Release/net10.0'
    $exe = Join-Path $bin 'Extract.exe'
    $cue = if ($env:CUE4PARSE_DIR) { $env:CUE4PARSE_DIR } else { Split-Path -Parent $Cue4ParseDir }
    foreach ($dll in 'oodle-data-shared.dll', 'CUE4Parse-Natives.dll', 'zlib-ng2.dll') {
        $found = Get-ChildItem -Path $cue -Recurse -Filter $dll -ErrorAction SilentlyContinue |
            Select-Object -First 1
        if ($found -and -not (Test-Path (Join-Path $bin $dll))) { Copy-Item $found.FullName $bin }
    }

    $work = Join-Path $root 'build/tmp/killfeed-export'
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
    $env:AIMVAL_FMODEL = Join-Path $root 'FModel'
    $feed = 'UI/InGame/HUD/KillCallout/KillFeed_Assists/Textures'
    $pattern = "$feed/KillfeedIcons/|$feed/CharacterPortraits/|$feed/TX_Killfeed_Point|" +
        'UI/Shared/Icons/Character/Kilfeed/TX_Killfeed_|UI/Screens/OutOfGame/Pregame/CharacterSelectV2/Assets/tx_LtoR_Gradient'
    Push-Location -LiteralPath $bin
    try {
        & $exe export $pattern $work ue
        if ($LASTEXITCODE -ne 0) { throw 'Killfeed texture export failed.' }
    } finally {
        Pop-Location
    }

    $src = Join-Path $work 'ShooterGame/Content'
    $dst = Join-Path $Assets 'ui/hud/killfeed'
    $portraits = Join-Path $dst 'portraits'
    [void](New-Item -ItemType Directory -Path $portraits -Force)

    $copy = {
        param($from, $to)
        $full = Join-Path $src $from
        if (!(Test-Path -LiteralPath $full -PathType Leaf)) {
            throw "Missing exported killfeed texture: $full"
        }
        Copy-Item -LiteralPath $full -Destination $to -Force
        Write-Host "  $to"
    }

    & $copy "$feed/TX_Killfeed_Point.png" (Join-Path $dst 'point.png')
    & $copy "$feed/KillfeedIcons/TX_Kilfeed_Headshot.png" (Join-Path $dst 'headshot.png')
    & $copy "$feed/KillfeedIcons/TX_Kilfeed_WallPen.png" (Join-Path $dst 'wallpen.png')
    & $copy "$feed/KillfeedIcons/TX_Killfeed_MeBorder.png" (Join-Path $dst 'me_border.png')
    & $copy 'UI/Screens/OutOfGame/Pregame/CharacterSelectV2/Assets/tx_LtoR_Gradient.png' (Join-Path $dst 'gradient.png')

    # Portrait id (the file name under portraits/) to the exported texture name.
    $shared = 'UI/Shared/Icons/Character/Kilfeed'
    $agents = [ordered]@{
        astra = 'Astra'; brimstone = 'Brimstone'; chamber = 'Chamber'; clove = 'Clove'
        cypher = 'Cypher'; deadlock = 'Deadlock'; fade = 'Fade'; gekko = 'Gekko'; harbor = 'Mage'
        iso = 'Iso'; kayo = 'KAYO'; killjoy = 'Killjoy1'; neon = 'Neon'; omen = 'Omen'
        phoenix = 'Phoenix'; raze = 'Raze'; reyna = 'Reyna'; sage = 'Sage1'; skye = 'Skye'
        sova = 'Sova1'; tejo = 'Tejo'; viper = 'Viper'; vyse = 'Vyse'; waylay = 'Waylay'
        yoru = 'Yoru'
    }
    foreach ($agent in $agents.GetEnumerator()) {
        & $copy "$shared/TX_Killfeed_$($agent.Value).png" (Join-Path $portraits "$($agent.Key).png")
    }
    # Breach and Jett only exist in the killfeed folder of the HUD.
    & $copy "$feed/CharacterPortraits/TX_Killfeed_Breach.png" (Join-Path $portraits 'breach.png')
    & $copy "$feed/CharacterPortraits/TX_Killfeed_Jett.png" (Join-Path $portraits 'jett.png')
} finally {
    Pop-Location
}
