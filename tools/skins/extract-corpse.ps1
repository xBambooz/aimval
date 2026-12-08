param(
    [string]$Assets = '',
    [string]$Cue4ParseDir = 'C:/Users/Ryan/source/repos/PreludeChaos-Work/tools/CUE4Parse'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $Assets) { $Assets = Join-Path $root 'assets-local' }
$destination = Join-Path $Assets 'vfx/corpse'
Push-Location -LiteralPath $root
try {
    & node tools/game-guard.mjs
    if ($LASTEXITCODE -ne 0) { throw 'Game guard failed.' }
    & dotnet build tools/skins/extract/Extract.csproj -c Release -nodeReuse:false `
        -p:UseSharedCompilation=false "-p:Cue4ParseDir=$Cue4ParseDir" -v q
    if ($LASTEXITCODE -ne 0) { throw 'Extractor build failed.' }
    $bin = Join-Path $root 'build/tmp/skin-extract/bin/Release/net10.0'
    foreach ($dll in 'oodle-data-shared.dll', 'CUE4Parse-Natives.dll', 'zlib-ng2.dll') {
        $found = Get-ChildItem -Path (Split-Path -Parent $Cue4ParseDir) -Recurse -Filter $dll -ErrorAction SilentlyContinue |
            Select-Object -First 1
        if ($found -and -not (Test-Path (Join-Path $bin $dll))) { Copy-Item -LiteralPath $found.FullName -Destination $bin }
    }
    $exe = Join-Path $bin 'Extract.exe'
    $meshes = 'VFX/Meshes/ChinaCorpse(_Light)?_SM\.uasset$'
    $textures = 'VFX/Textures/Old/(T_ChinaCorpseProxy(_Mask)?|Static_TEX)\.uasset$|' +
        'VFX/Textures/NoiseDissolve/HardEdges_TEX\.uasset$|' +
        'VFX/Textures/AlphaGradient/(T_Mask_Gradient_Falloff|Gradient3soft_Beam_TEX)\.uasset$|' +
        'VFX/Textures/Mask/(BeamGlow_TEX|00_White_DIFF)\.uasset$|' +
        'UI/Shared/Icons/Character/Thumbnails/TX_Character_Thumb_'
    $materials = 'VFX/Materials/(ChinaCorpseHologram_MI|ChinaCorpseLight_MI|ChinaCorpseProxy_MAT|MultiCircles_MI)\.uasset$|' +
        'Characters/_Core/FXC_CorpseReplace\.uasset$'
    Push-Location -LiteralPath $bin
    try {
        & $exe export $meshes (Join-Path $destination 'gltf') gltf
        if ($LASTEXITCODE -ne 0) { throw 'Corpse mesh export failed.' }
        & $exe export $textures (Join-Path $destination 'textures') ue
        if ($LASTEXITCODE -ne 0) { throw 'Corpse texture export failed.' }
        & $exe json $materials (Join-Path $destination 'json')
        if ($LASTEXITCODE -ne 0) { throw 'Corpse material export failed.' }
    } finally { Pop-Location }
    & python tools/fmodel_inspect.py (Join-Path $destination 'json')
    if ($LASTEXITCODE -ne 0) { throw 'Corpse material inspection failed.' }
} finally { Pop-Location }
