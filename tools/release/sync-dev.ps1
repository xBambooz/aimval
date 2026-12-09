[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^[a-f0-9]{40}$')]
    [string] $MinimumCommit,
    [switch] $CheckOnly
)

# Publishes GitHub main to the Live channel and GitHub dev to the Dev channel.
# Task Scheduler runs this every minute; each channel keeps its own checkout and log.
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$remote = 'https://github.com/xBambooz/aimval.git'

function Invoke-Git {
    & git @args
    if ($LASTEXITCODE -ne 0) { throw "Git failed with exit code $LASTEXITCODE." }
}

# Commits that only touch these paths change nothing a player installs.
function Test-DocsOnly([string] $Checkout, [string] $From, [string] $To) {
    $ErrorActionPreference = 'Continue'
    & git -C $Checkout cat-file -e "$From^{commit}" 2>$null
    if ($LASTEXITCODE -ne 0) { return $false }
    $paths = & git -C $Checkout diff --name-only $From $To
    if ($LASTEXITCODE -ne 0) { return $false }
    if (-not $paths) { return $true }
    foreach ($path in $paths) {
        if ($path -eq 'PATCH_NOTES.md') { return $false }
        if (-not ($path -like 'docs/*' -or $path -like '*.md')) { return $false }
    }
    return $true
}

function Sync-Channel([string] $Channel, [string] $Branch, [string] $Work) {
    $checkout = Join-Path $Work 'source'
    $lastPublished = Join-Path $Work 'published.txt'
    $lastVersion = Join-Path $Work 'published-version.txt'
    New-Item -ItemType Directory -Force -Path $Work | Out-Null
    Start-Transcript -Path (Join-Path $Work 'sync.log') | Out-Null
    try {
        $ErrorActionPreference = 'Continue'
        $ref = & git ls-remote --exit-code $remote "refs/heads/$Branch" 2>$null
        $found = $LASTEXITCODE -eq 0
        $ErrorActionPreference = 'Stop'
        if (-not $found) {
            Write-Host "GitHub has no $Branch branch yet."
            return
        }
        $commit = ($ref -split '\s+')[0]
        $published = if (Test-Path -LiteralPath $lastPublished) {
            (Get-Content -LiteralPath $lastPublished -Encoding ASCII -Raw).Trim()
        } else { '' }
        if ($published -eq $commit) {
            Write-Host "$Channel $commit is already published."
            return
        }
        if (-not (Test-Path -LiteralPath (Join-Path $checkout '.git'))) {
            # Seed objects from the local checkout so GitHub only sends what is missing.
            Invoke-Git init --quiet $checkout
            Invoke-Git -C $checkout fetch --quiet --no-tags $repo 'refs/heads/*:refs/remotes/local/*'
        }
        Invoke-Git -C $checkout fetch --quiet --no-tags $remote "refs/heads/$Branch"
        $commit = Invoke-Git -C $checkout rev-parse FETCH_HEAD
        & git -C $checkout merge-base --is-ancestor $MinimumCommit $commit
        if ($LASTEXITCODE -ne 0) {
            Write-Host "Waiting for GitHub $Branch to include $MinimumCommit."
            return
        }
        if ($published -and (Test-DocsOnly $checkout $published $commit)) {
            Write-Host "$Channel skipped ${commit}: only docs changed since $published."
            Set-Content -LiteralPath $lastPublished -Value $commit -Encoding ASCII
            return
        }
        $version = ((Invoke-Git -C $checkout show "${commit}:vcpkg.json") -join "`n" |
            ConvertFrom-Json).'version-string'
        if ($Channel -eq 'live' -and (Test-Path -LiteralPath $lastVersion) -and
            (Get-Content -LiteralPath $lastVersion -Encoding ASCII -Raw).Trim() -eq $version) {
            Write-Host "Live already has $version. Run publish-live.bat to release the next version."
            return
        }
        if ($CheckOnly) {
            Write-Host "Ready to publish GitHub $Branch at $commit to $Channel."
            return
        }
        & node (Join-Path $repo 'tools/game-guard.mjs')
        if ($LASTEXITCODE -eq 1) { return }
        if ($LASTEXITCODE -ne 0) { throw 'Could not check for a running game.' }
        if (Invoke-Git -C $checkout status --porcelain) { throw "The $Channel build checkout has changes." }
        Invoke-Git -C $checkout checkout --quiet -B $Branch $commit

        $pin = Get-Content -LiteralPath (Join-Path $checkout 'upstream.lock.json') -Encoding UTF8 -Raw |
            ConvertFrom-Json
        $upstream = Join-Path $checkout $pin.localClone
        if (-not (Test-Path -LiteralPath (Join-Path $upstream '.git'))) {
            $localUpstream = Join-Path $repo $pin.localClone
            if (Test-Path -LiteralPath (Join-Path $localUpstream '.git')) {
                Invoke-Git clone --quiet --local --no-checkout $localUpstream $upstream
            } else {
                Invoke-Git init --quiet $upstream
            }
            Invoke-Git -C $upstream config core.longpaths true
        }
        # A missing commit is expected after a pin bump. Windows PowerShell turns git's stderr
        # into a terminating error under Stop, so probe with Continue and read the exit code.
        $ErrorActionPreference = 'Continue'
        & git -C $upstream cat-file -e "$($pin.commit)^{commit}" 2>$null
        $pinned = $LASTEXITCODE -eq 0
        $ErrorActionPreference = 'Stop'
        if (-not $pinned) {
            Invoke-Git -C $upstream fetch --quiet --no-tags $pin.repo $pin.commit
        }
        Invoke-Git -C $upstream checkout --quiet --detach $pin.commit
        $env:AIMVAL_UPSTREAM = $upstream
        $env:AIMVAL_TOOLS = Join-Path $repo '.tools'
        $env:AIMVAL_RELEASE_ASSETS = Join-Path $repo 'assets-local'
        $publish = Join-Path $checkout 'tools/release/publish.ps1'
        if ($Channel -eq 'dev') {
            & $publish -Channel dev -Branch dev -KeepSetup -GitHubRemote $remote
        } else {
            # Live ships the public setup, so new installs start on the newest release.
            & $publish -Channel live -Branch main -GitHubRemote $remote
            Set-Content -LiteralPath $lastVersion -Value $version -Encoding ASCII
        }
        Set-Content -LiteralPath $lastPublished -Value $commit -Encoding ASCII
    } finally {
        Stop-Transcript | Out-Null
    }
}

$lockDirectory = Join-Path $repo 'build/github-dev'
New-Item -ItemType Directory -Force -Path $lockDirectory | Out-Null
try {
    $lock = [IO.File]::Open((Join-Path $lockDirectory 'sync.lock'), 'OpenOrCreate', 'ReadWrite', 'None')
} catch [IO.IOException] {
    if (($_.Exception.HResult -band 65535) -eq 32) { return }
    throw
}
try {
    $failure = $null
    foreach ($channel in @(
        @{ Name = 'live'; Branch = 'main'; Work = Join-Path $repo 'build/github-live' },
        @{ Name = 'dev'; Branch = 'dev'; Work = Join-Path $repo 'build/github-dev' }
    )) {
        try {
            Sync-Channel $channel.Name $channel.Branch $channel.Work
        } catch {
            # One broken channel must not hold back the other.
            if (-not $failure) { $failure = $_ }
        }
    }
    if ($failure) { throw $failure }
} finally {
    $lock.Dispose()
}
