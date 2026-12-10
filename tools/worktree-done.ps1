# Removes a finished AimVal worktree in one step: checks that its commits are merged, stops its
# sccache server, unlinks the shared junctions, removes the worktree and folder, deletes the
# local branch and prunes.
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\worktree-done.ps1 -Path <worktree>
#   -Into <ref,...>  refs that count as merged (default origin/dev, devtools/devtools)
#   -Force           remove even when unmerged or dirty (the work is lost)
param(
    [Parameter(Mandatory = $true)] [string]$Path,
    [string[]]$Into = @('origin/dev', 'devtools/devtools'),
    [switch]$KeepBranch,
    [switch]$Force
)
$ErrorActionPreference = 'Stop'

function Invoke-Git {
    param([string]$Dir, [string[]]$GitArgs)
    # Windows PowerShell turns native stderr into terminating errors under Stop.
    $ErrorActionPreference = 'Continue'
    $out = & git -C $Dir @GitArgs 2>&1
    return @{ Code = $LASTEXITCODE; Out = (($out | ForEach-Object { "$_" }) -join "`n").Trim() }
}

$worktree = (Resolve-Path -LiteralPath $Path).Path.TrimEnd('\')
$common = (Invoke-Git $worktree @('rev-parse', '--git-common-dir')).Out
if (-not [System.IO.Path]::IsPathRooted($common)) { $common = Join-Path $worktree $common }
$main = Split-Path -Parent (Resolve-Path -LiteralPath $common).Path
if ($worktree -eq $main.TrimEnd('\')) { throw 'This is the main checkout, not a worktree.' }

$branch = (Invoke-Git $worktree @('rev-parse', '--abbrev-ref', 'HEAD')).Out
$head = (Invoke-Git $worktree @('rev-parse', 'HEAD')).Out
$dirty = (Invoke-Git $worktree @('status', '--porcelain', '--untracked-files=no')).Out
if ($dirty -and -not $Force) { throw "Uncommitted tracked changes in $worktree. Commit them or pass -Force." }

foreach ($ref in $Into) {
    $remote, $name = $ref -split '/', 2
    Invoke-Git $main @('fetch', '-q', $remote, $name) | Out-Null
}
$mergedInto = $Into | Where-Object { (Invoke-Git $main @('merge-base', '--is-ancestor', $head, $_)).Code -eq 0 } |
    Select-Object -First 1
if (-not $mergedInto -and -not $Force) {
    throw "$branch ($($head.Substring(0, 8))) is not merged into $($Into -join ' or '). Merge it or pass -Force."
}

# Stop this worktree's sccache server; devshell.ps1 derives its port from the root path.
$sccache = Join-Path $main '.tools\sccache-v0.21.0-x86_64-pc-windows-msvc\sccache.exe'
if (Test-Path -LiteralPath $sccache) {
    $sha256 = [Security.Cryptography.SHA256]::Create()
    try {
        $hash = [BitConverter]::ToUInt32($sha256.ComputeHash([Text.Encoding]::UTF8.GetBytes($worktree.ToLowerInvariant())), 0)
    } finally {
        $sha256.Dispose()
    }
    $env:SCCACHE_SERVER_PORT = [string](4400 + ($hash % 800))
    $ErrorActionPreference = 'Continue'
    & $sccache --stop-server *> $null
    $ErrorActionPreference = 'Stop'
}

# Unlink junctions before anything deletes files: a recursive delete through one removes the target.
$links = @(Get-ChildItem -LiteralPath $worktree -Force) + @(Get-ChildItem -LiteralPath (Join-Path $worktree 'rust') -Force -ErrorAction SilentlyContinue)
foreach ($item in $links) {
    if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
        cmd /c rmdir "$($item.FullName)" | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "Could not unlink $($item.FullName)" }
    }
}
$left = @(Get-ChildItem -LiteralPath $worktree -Force -Recurse -Depth 2 -Attributes ReparsePoint -ErrorAction SilentlyContinue)
if ($left.Count) { throw "Junctions remain, nothing deleted: $($left.FullName -join ', ')" }

$removed = Invoke-Git $main @('worktree', 'remove', '--force', $worktree)
if (Test-Path -LiteralPath $worktree) {
    cmd /c rmdir /s /q "\\?\$worktree" | Out-Null
}
if (Test-Path -LiteralPath $worktree) { throw "Folder still on disk (a process may hold a file): $worktree`n$($removed.Out)" }
Invoke-Git $main @('worktree', 'prune') | Out-Null

if ($branch -ne 'HEAD' -and -not $KeepBranch) {
    $current = (Invoke-Git $main @('rev-parse', '--abbrev-ref', 'HEAD')).Out
    if ($branch -ne $current) { Invoke-Git $main @('branch', '-D', $branch) | Out-Null }
}
$state = if ($mergedInto) { "merged into $mergedInto" } else { 'forced, unmerged' }
Write-Output "Removed $worktree ($branch, $state)"
