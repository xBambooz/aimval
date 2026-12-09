# Stages the VALORANT out-of-game UI sounds named in data/audio/lobby-sfx.json (party join,
# party leave, chat tick, match found) into the git-ignored local assets layer as
# media/lobby/<name>.wav. The repo never commits this audio; the release ships the WAVs.
# Run it while VALORANT is closed:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools/audio/extract-lobby-sfx.ps1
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

    if (-not $Cue4ParseDir) { $Cue4ParseDir = $env:CUE4PARSE_DIR }
    if (-not $Cue4ParseDir) {
        $Cue4ParseDir = @(
            'C:/Users/Ryan/source/repos/PreludeChaos-Work/tools/CUE4Parse',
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
    if (-not $env:AIMVAL_FMODEL) { $env:AIMVAL_FMODEL = Join-Path $root 'FModel' }

    $manifest = Get-Content -Raw -Encoding UTF8 (Join-Path $root 'data/audio/lobby-sfx.json') |
        ConvertFrom-Json
    $vgm = if ($env:AIMVAL_VGMSTREAM) { $env:AIMVAL_VGMSTREAM } else {
        Join-Path $env:AIMVAL_FMODEL 'Output/.data/vgmstream-cli.exe'
    }
    if (-not (Test-Path $vgm)) { throw "Missing vgmstream: $vgm" }

    $outDir = Join-Path $Assets 'media/lobby'
    $workRoot = Join-Path $root ('build/tmp/lobby-sfx-' + [guid]::NewGuid().ToString('N'))
    [void](New-Item -ItemType Directory -Path $outDir, $workRoot -Force)
    try {
        foreach ($entry in $manifest.events.PSObject.Properties) {
            $work = Join-Path $workRoot $entry.Name
            $pattern = [regex]::Escape($entry.Value.event) + '\.uasset'
            Push-Location $bin
            try {
                & cmd.exe /d /c ('"' + $exe + '" sounds "' + $pattern + '" "' + $work + '" >nul 2>nul')
                $code = $LASTEXITCODE
            } finally { Pop-Location }
            if ($code -ne 0) { throw "Sound extraction failed for $($entry.Name)." }
            $wem = Get-ChildItem $work -Recurse -Filter '*.wem' -ErrorAction SilentlyContinue |
                Sort-Object FullName | Select-Object -First 1
            if (-not $wem) { throw "No media found for $($entry.Value.event)." }
            $short = Join-Path $workRoot ($entry.Name + '.wem')
            Copy-Item -LiteralPath $wem.FullName -Destination $short
            $wav = Join-Path $outDir ($entry.Name + '.wav')
            & cmd.exe /d /c ('"' + $vgm + '" -o "' + $wav + '" "' + $short + '" >nul 2>nul')
            if ($LASTEXITCODE -ne 0) { throw "WEM conversion failed: $($wem.FullName)" }
            Write-Host "$($entry.Name): $($wem.BaseName) -> $wav"
        }
    } finally {
        Remove-Item -LiteralPath $workRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
} finally {
    Pop-Location
}
