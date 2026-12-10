[CmdletBinding()]
param(
    [switch] $DryRun
)

# Releases GitHub dev to Live: raises the version by one (0.1.9 becomes 0.2.0), pushes that
# commit to dev and main, tags it, then starts the sync task that publishes main to Live.
# Works in a temporary worktree, so the checkout you run it from is never touched.
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$remote = 'origin'

function Invoke-Git {
    $output = & git @args
    if ($LASTEXITCODE -ne 0) { throw "git $($args -join ' ') failed with exit code $LASTEXITCODE." }
    $output
}

function Get-NextVersion([string] $Version) {
    if ($Version -notmatch '^(\d+)\.(\d+)\.(\d+)$') { throw "vcpkg.json version $Version is not X.Y.Z." }
    $major = [int] $Matches[1]; $minor = [int] $Matches[2]; $patch = [int] $Matches[3] + 1
    if ($patch -gt 9) { $patch = 0; $minor++ }
    if ($minor -gt 9) { $minor = 0; $major++ }
    "$major.$minor.$patch"
}

# The "## <version>" section that patch-notes.mjs just wrote into PATCH_NOTES.md, so the
# GitHub release carries the same short notes as the launcher.
function Get-ReleaseNotes([string[]] $Lines, [string] $Version) {
    $inside = $false
    $body = foreach ($line in $Lines) {
        if ($line -match '^##\s+(.+?)\s*$') {
            $inside = ($Matches[1] -ceq $Version)
            continue
        }
        if ($inside) { $line }
    }
    ($body -join "`n").Trim()
}

Invoke-Git -C $repo fetch --quiet $remote dev main --tags | Out-Null
$dev = (Invoke-Git -C $repo rev-parse "$remote/dev").Trim()
$main = (Invoke-Git -C $repo rev-parse "$remote/main").Trim()
& git -C $repo merge-base --is-ancestor $main $dev
if ($LASTEXITCODE -ne 0) {
    throw 'GitHub main has commits that dev lacks. Merge main into dev first, then run this again.'
}
# Dev tools must never reach main: they live only on the devtools branch.
$ErrorActionPreference = 'Continue'
& git -C $repo cat-file -e "${dev}:apps/client/devtools" 2>$null
$hasTools = $LASTEXITCODE -eq 0
$ErrorActionPreference = 'Stop'
if ($hasTools) {
    throw 'GitHub dev contains apps/client/devtools. Dev tools belong only on the devtools branch; revert them from dev first.'
}
$current = ((Invoke-Git -C $repo show "${dev}:vcpkg.json") -join "`n" | ConvertFrom-Json).'version-string'
$next = Get-NextVersion $current
$count = (Invoke-Git -C $repo rev-list --count "$main..$dev").Trim()
Write-Host "Live release $next (from $current): $count new commits from dev."
if ($DryRun) {
    Write-Host 'Dry run. Nothing was changed or pushed.'
    return
}
& git -C $repo rev-parse --verify --quiet "refs/tags/v$next" | Out-Null
if ($LASTEXITCODE -eq 0) { throw "Tag v$next already exists." }

$work = Join-Path ([IO.Path]::GetTempPath()) ("aimval-release-" + [Guid]::NewGuid().ToString('N').Substring(0, 8))
Invoke-Git -C $repo worktree add --quiet --detach $work $dev | Out-Null
try {
    $file = Join-Path $work 'vcpkg.json'
    $text = [IO.File]::ReadAllText($file)
    $pattern = '("version-string"\s*:\s*")' + [regex]::Escape($current) + '"'
    if ([regex]::Matches($text, $pattern).Count -ne 1) { throw 'Could not find the version in vcpkg.json.' }
    $text = [regex]::Replace($text, $pattern, '${1}' + $next + '"')
    [IO.File]::WriteAllText($file, $text, (New-Object Text.UTF8Encoding $false))
    # Patch notes: this release's section comes from Next release, or from the user facing commits
    # since the previous Live tag when Next release is empty. Next release is then reset.
    $since = ''
    $ErrorActionPreference = 'Continue'
    $tag = & git -C $repo describe --tags --abbrev=0 --match 'v*' $main 2>$null
    if ($LASTEXITCODE -eq 0 -and $tag) { $since = $tag.Trim() }
    $ErrorActionPreference = 'Stop'
    & node (Join-Path $PSScriptRoot 'patch-notes.mjs') live $work $next $since
    if ($LASTEXITCODE -ne 0) { throw 'Could not write the patch notes section.' }
    Invoke-Git -C $work add vcpkg.json PATCH_NOTES.md | Out-Null
    Invoke-Git -C $work commit --quiet -m "Release $next" | Out-Null
    # dev first: if someone pushed to dev meanwhile this fails and nothing reaches main.
    Invoke-Git -C $work push --quiet $remote "HEAD:refs/heads/dev" | Out-Null
    Invoke-Git -C $work tag "v$next" | Out-Null
    Invoke-Git -C $work push --quiet $remote "HEAD:refs/heads/main" "refs/tags/v$next" | Out-Null
    $commit = (Invoke-Git -C $work rev-parse HEAD).Trim()
} finally {
    Invoke-Git -C $repo worktree remove --force $work | Out-Null
}
Invoke-Git -C $repo fetch --quiet $remote dev main | Out-Null
Write-Host "Pushed Release $next ($commit) to dev and main."

# GitHub release: AimValSetup.exe as the only asset. The setup exe downloads the game from
# bambooz.dev, so nothing else belongs in the release. The stable link
# https://github.com/xBambooz/aimval/releases/latest/download/AimValSetup.exe resolves to the
# newest release, which is why every Live publish gets one. The setup itself is the bootstrapper
# from the last Live build; it installs whatever version the Live channel serves.
$tag = "v$next"
$setup = Join-Path $repo 'build/github-live/source/build/release/apps/setup/AimValSetup.exe'
if (-not (Test-Path -LiteralPath $setup -PathType Leaf)) {
    $setup = Join-Path $repo 'build/release/apps/setup/AimValSetup.exe'
}
if (-not (Test-Path -LiteralPath $setup -PathType Leaf)) {
    throw 'No AimValSetup.exe found under build. Build the release preset first.'
}
if (-not (Get-Command gh -ErrorAction SilentlyContinue)) {
    throw 'The GitHub CLI (gh) is required to create the release.'
}
$lines = [string[]] (Invoke-Git -C $repo show "${commit}:PATCH_NOTES.md")
$notes = Get-ReleaseNotes $lines $next
if (-not $notes) { $notes = "- AimVal $next for Windows." }
$notesFile = Join-Path ([IO.Path]::GetTempPath()) "aimval-release-notes-$next.md"
[IO.File]::WriteAllText($notesFile, $notes + "`n", (New-Object Text.UTF8Encoding $false))
Push-Location $repo
try {
    $ErrorActionPreference = 'Continue'
    & gh release view $tag --json tagName 2>$null | Out-Null
    $exists = $LASTEXITCODE -eq 0
    $ErrorActionPreference = 'Stop'
    if ($exists) {
        & gh release upload $tag $setup --clobber 2>&1 | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "gh release upload $tag failed with exit code $LASTEXITCODE." }
        & gh release edit $tag --title "AimVal $next" --notes-file $notesFile 2>&1 | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "gh release edit $tag failed with exit code $LASTEXITCODE." }
        Write-Host "Updated the GitHub release $tag."
    } else {
        & gh release create $tag $setup --title "AimVal $next" --notes-file $notesFile 2>&1 | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "gh release create $tag failed with exit code $LASTEXITCODE." }
        Write-Host "Created the GitHub release $tag with AimValSetup.exe."
    }
} finally {
    Pop-Location
    Remove-Item -LiteralPath $notesFile -ErrorAction SilentlyContinue
}

$task = Get-ScheduledTask -TaskName 'AimVal Dev sync' -ErrorAction SilentlyContinue
if ($task) {
    if ($task.State -ne 'Running') { Start-ScheduledTask -TaskName 'AimVal Dev sync' }
    Write-Host 'Live publishes in about 10 minutes. Progress: build\github-live\sync.log'
} else {
    Write-Host 'The AimVal Dev sync task is missing, so Live will not publish on its own.'
}
