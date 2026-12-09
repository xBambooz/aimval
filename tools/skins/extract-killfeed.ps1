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
    if (-not $env:AIMVAL_FMODEL) { $env:AIMVAL_FMODEL = Join-Path $root 'FModel' }
    $feed = 'UI/InGame/HUD/KillCallout/KillFeed_Assists/Textures'
    $pattern = "$feed/KillfeedIcons/|$feed/CharacterPortraits/|$feed/TX_Killfeed_Point|" +
        'UI/Shared/Icons/Character/Kilfeed/TX_Killfeed_|UI/Screens/OutOfGame/Pregame/CharacterSelectV2/Assets/tx_LtoR_Gradient|' +
        'UI/InGame/HUD/KillCallout/Assets/(TX_Hud_.+|tx_hud_dmr)\.uasset$'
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

    # KillStreamIcon references from the base weapon UIData assets.
    $weapons = [ordered]@{
        vandal = 'TX_Hud_Volcano'; phantom = 'TX_Hud_Assault_AR10A2_S'; bulldog = 'TX_Hud_Burst'
        guardian = 'tx_hud_dmr'; warden = 'TX_Hud_BattleRifle_S'; classic = 'TX_Hud_Pistol_Glock_S'
        shorty = 'TX_Hud_Pistol_SawedOff_S'; frenzy = 'TX_Hud_AutoPistol'; ghost = 'TX_Hud_Pistol_Luger_S'
        bandit = 'TX_Hud_Pistol_Compact_S'; sheriff = 'TX_Hud_Pistol_Revolver_S'; stinger = 'TX_Hud_SMG_KrissVector_S'
        spectre = 'TX_Hud_SMG_MP5_S'; bucky = 'TX_Hud_Pump'; judge = 'TX_Hud_Shotguns_Spas12_S'
        marshal = 'TX_Hud_Sniper_BoltAction_S'; outlaw = 'TX_Hud_DoubleSniper'; operator = 'TX_Hud_Operator'
        ares = 'TX_Hud_LMG'; odin = 'TX_Hud_HMG'; melee = 'TX_Hud_Knife_Standard_S'
    }
    $weaponDir = Join-Path $dst 'weapons'
    [void](New-Item -ItemType Directory -Path $weaponDir -Force)
    foreach ($weapon in $weapons.GetEnumerator()) {
        & $copy "UI/InGame/HUD/KillCallout/Assets/$($weapon.Value).png" (Join-Path $weaponDir "$($weapon.Key).png")
    }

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
