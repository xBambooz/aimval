# Extracts VALORANT per-surface footsteps and landings into the git-ignored assets-local layer and
# writes data/audio/footstep-surfaces.json (surface to clips) and data/footstep-materials.json (map GLB
# material name to surface).
# Run with: powershell -NoProfile -ExecutionPolicy Bypass -File tools/audio/extract-footstep-surfaces.ps1
param(
    [string]$Assets = $(if ($env:AIMVAL_ASSETS) { $env:AIMVAL_ASSETS } else { Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'assets-local' }),
    [string]$Cue4ParseDir = '',
    [string]$Maps = '',
    [string]$Boot = 'QuietSneaker'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
Push-Location $root
try {
    & node (Join-Path $root 'tools/game-guard.mjs')
    if ($LASTEXITCODE -ne 0) { throw 'VALORANT is running. Stop here.' }
    if (-not $Maps) { $Maps = Join-Path $root '.upstream/open-aim/app/site/aim-maps' }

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

    $work = Join-Path $env:TEMP 'aimval-footstep-surfaces'
    if (Test-Path $work) { Remove-Item -LiteralPath $work -Recurse -Force }
    [void](New-Item -ItemType Directory -Path $work -Force)
    $vocabulary = Join-Path $root 'tools/audio/footstep-surface-names.txt'
    $materialPattern = Join-Path $work 'materials.rx'
    [IO.File]::WriteAllText($materialPattern, (& node tools/audio/footstep-surfaces.mjs --materials $Maps), [Text.UTF8Encoding]::new($false))

    Push-Location $bin
    try {
        $events = "Events_FS_Final_Test/$Boot/Play_FS_${Boot}_(Run|Land)\."
        & $exe wwisetree $events (Join-Path $work 'tree') $vocabulary
        if ($LASTEXITCODE -ne 0) { throw 'Footstep event dump failed.' }
        & $exe json 'ShooterGame/Content/Environment/PhysicalMaterials/' (Join-Path $work 'pm')
        if ($LASTEXITCODE -ne 0) { throw 'Physical material export failed.' }
        & $exe json "@$materialPattern" (Join-Path $work 'mi')
        if ($LASTEXITCODE -ne 0) { throw 'Material instance export failed.' }
        # Instances without their own PhysMaterial inherit it, so export parent materials up the chain.
        for ($depth = 0; $depth -lt 6; $depth++) {
            $parentPattern = (& node (Join-Path $root 'tools/audio/footstep-surfaces.mjs') --parents (Join-Path $work 'mi')) -join ''
            if (-not $parentPattern) { break }
            [IO.File]::WriteAllText((Join-Path $work 'parents.rx'), $parentPattern, [Text.UTF8Encoding]::new($false))
            & $exe json "@$(Join-Path $work 'parents.rx')" (Join-Path $work 'mi')
            if ($LASTEXITCODE -ne 0) { throw 'Parent material export failed.' }
        }
    } finally { Pop-Location }
    if (Get-Process -Name 'VALORANT-Win64-Shipping' -ErrorAction SilentlyContinue) {
        throw 'Footstep extraction stopped because VALORANT is running.'
    }

    $destination = Join-Path $Assets 'media/footsteps'
    if (Test-Path -LiteralPath $destination) { Remove-Item -LiteralPath $destination -Recurse -Force }
    & node tools/audio/footstep-surfaces.mjs (Join-Path $work 'tree') (Join-Path $work 'mi') (Join-Path $work 'pm') $Maps $vgm $Assets (Join-Path $root 'data')
    if ($LASTEXITCODE -ne 0) { throw 'Footstep surface build failed.' }
} finally { Pop-Location }
