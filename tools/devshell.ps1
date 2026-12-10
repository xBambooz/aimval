$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$toolsDir = Join-Path $root '.tools'
if ($env:AIMVAL_TOOLS) {
    $toolsDir = [IO.Path]::GetFullPath($env:AIMVAL_TOOLS)
}

$cmakeBin = Join-Path $toolsDir 'cmake-3.31.10-windows-x86_64/bin'
$ninjaBin = Join-Path $toolsDir 'ninja-1.13.1'
$sccacheBin = Join-Path $toolsDir 'sccache-v0.21.0-x86_64-pc-windows-msvc'
$vcpkgDir = Join-Path $toolsDir 'vcpkg'
foreach ($path in @("$cmakeBin/cmake.exe", "$ninjaBin/ninja.exe", "$sccacheBin/sccache.exe", "$vcpkgDir/vcpkg.exe")) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        throw "Missing $path. Run tools/bootstrap.ps1 first."
    }
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vsArgs = @('-latest', '-version', '[17.0,18.0)', '-products', '*',
    '-requires', 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64', '-property', 'installationPath')
$vs = & $vswhere @vsArgs
if ($LASTEXITCODE -ne 0 -or -not $vs) { throw 'Visual Studio 2022 C++ build tools are required.' }
$vcvars = Join-Path $vs 'VC/Auxiliary/Build/vcvars64.bat'
$originalPath = $env:PATH
try {
    # VsDevCmd invokes vswhere by name even when cmd skips current-directory lookup.
    $env:PATH = "$(Split-Path -Parent $vswhere);$originalPath"
    $variables = & cmd.exe /d /c ('call "{0}" >nul && set' -f $vcvars)
    if ($LASTEXITCODE -ne 0) { throw "vcvars64 failed (exit $LASTEXITCODE)." }
} finally {
    $env:PATH = $originalPath
}
foreach ($line in $variables) {
    if ($line -match '^([^=]+)=(.*)$') {
        [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process')
    }
}

$env:PATH = (@($cmakeBin, $ninjaBin, $sccacheBin) + ($env:PATH -split ';' |
    Where-Object { $_ -and $_ -ne $cmakeBin -and $_ -ne $ninjaBin -and $_ -ne $sccacheBin })) -join ';'
$env:AIMVAL_TOOLS = $toolsDir
$env:VCPKG_ROOT = $vcpkgDir
$env:VCPKG_DOWNLOADS = Join-Path $toolsDir 'downloads'
$env:VCPKG_DEFAULT_BINARY_CACHE = Join-Path $toolsDir 'binary-cache'
# Shared compiler cache outside the worktree so every checkout hits the same one.
$sccacheCache = Join-Path $env:LOCALAPPDATA 'aimval-sccache'
$env:SCCACHE_DIR = $sccacheCache
$env:SCCACHE_CACHE_SIZE = '20G'
# Normalize the source root so separate worktrees produce identical cache keys.
$env:SCCACHE_BASEDIRS = $root
# Base dirs are fixed when a server starts, so give each checkout its own server
# (same shared disk cache) instead of letting the first worktree win the port.
$sha256 = [Security.Cryptography.SHA256]::Create()
try {
    $rootHash = [BitConverter]::ToUInt32(
        $sha256.ComputeHash([Text.Encoding]::UTF8.GetBytes($root.ToLowerInvariant())), 0)
} finally {
    $sha256.Dispose()
}
$env:SCCACHE_SERVER_PORT = [string](4400 + ($rootHash % 800))
$env:TEMP = Join-Path $root 'build/tmp'
$env:TMP = $env:TEMP
$null = New-Item -ItemType Directory -Force -Path @(
    $env:TEMP, $env:VCPKG_DOWNLOADS, $env:VCPKG_DEFAULT_BINARY_CACHE, $sccacheCache
)
