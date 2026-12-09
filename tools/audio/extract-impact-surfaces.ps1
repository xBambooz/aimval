# Extracts VALORANT per-surface bullet impact clips into the git-ignored assets-local layer and
# writes data/audio/impact-surfaces.json (surface to layered clips).
# Map material bindings for impact-only surfaces (Glass, Tree and so on) come from
# tools/audio/extract-footstep-surfaces.ps1, which writes data/footstep-materials.json.
# Run with: powershell -NoProfile -ExecutionPolicy Bypass -File tools/audio/extract-impact-surfaces.ps1
param(
    [string]$Assets = $(if ($env:AIMVAL_ASSETS) { $env:AIMVAL_ASSETS } else { Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'assets-local' }),
    [string]$Cue4ParseDir = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
Push-Location $root
try {
    & node (Join-Path $root 'tools/game-guard.mjs')
    if ($LASTEXITCODE -ne 0) { throw 'VALORANT is running. Stop here.' }

    if (-not $Cue4ParseDir) {
        $Cue4ParseDir = @(
            (Join-Path (Split-Path -Parent $root) 'PreludeChaos-Work/tools/CUE4Parse'),
            (Join-Path $env:USERPROFILE 'cue4parse')
        ) | Where-Object { Test-Path (Join-Path $_ 'CUE4Parse/CUE4Parse.csproj') } | Select-Object -First 1
        if (-not $Cue4ParseDir) { throw 'Set CUE4PARSE_DIR to a CUE4Parse checkout.' }
    }
    dotnet build tools/skins/extract/Extract.csproj -c Release -nodeReuse:false `
        -p:UseSharedCompilation=false "-p:Cue4ParseDir=$Cue4ParseDir" -v q
    if ($LASTEXITCODE -ne 0) { throw 'Extractor build failed.' }

    $bin = Join-Path $root 'build/tmp/skin-extract/bin/Release/net10.0'
    $exe = Join-Path $bin 'Extract.exe'
    $nativeRoot = if ($env:CUE4PARSE_DIR) { $env:CUE4PARSE_DIR } else { Split-Path -Parent $Cue4ParseDir }
    foreach ($dll in 'oodle-data-shared.dll', 'CUE4Parse-Natives.dll', 'zlib-ng2.dll') {
        $found = Get-ChildItem -Path $nativeRoot -Recurse -Filter $dll -ErrorAction SilentlyContinue |
            Select-Object -First 1
        if ($found -and -not (Test-Path (Join-Path $bin $dll))) { Copy-Item $found.FullName (Join-Path $bin $dll) }
    }
    $env:AIMVAL_FMODEL = if ($env:AIMVAL_FMODEL) { $env:AIMVAL_FMODEL } else { Join-Path $root 'FModel' }
    $vgm = Join-Path $env:AIMVAL_FMODEL 'Output/.data/vgmstream-cli.exe'
    if (-not (Test-Path $vgm)) { throw "Missing vgmstream: $vgm" }

    $work = Join-Path $env:TEMP 'aimval-impact-surfaces'
    if (Test-Path $work) { Remove-Item -LiteralPath $work -Recurse -Force }
    [void](New-Item -ItemType Directory -Path $work -Force)
    $vocabulary = Join-Path $root 'tools/audio/footstep-surface-names.txt'

    Push-Location $bin
    try {
        & $exe wwisetree 'Events_Bullet_Impacts/Play_Bullet_Impact' (Join-Path $work 'tree') $vocabulary
        if ($LASTEXITCODE -ne 0) { throw 'Impact event dump failed.' }
    } finally { Pop-Location }
    if (Get-Process -Name 'VALORANT-Win64-Shipping' -ErrorAction SilentlyContinue) {
        throw 'Impact extraction stopped because VALORANT is running.'
    }

    $destination = Join-Path $Assets 'media/impacts'
    if (Test-Path -LiteralPath $destination) { Remove-Item -LiteralPath $destination -Recurse -Force }
    & node tools/audio/impact-surfaces.mjs (Join-Path $work 'tree') $vgm $Assets (Join-Path $root 'data')
    if ($LASTEXITCODE -ne 0) { throw 'Impact surface build failed.' }
} finally { Pop-Location }
