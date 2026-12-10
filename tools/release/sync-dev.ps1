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
# The dev tools branch lives in a private repo. Its URL comes from the local Git remote named
# devtools, so no private name or token is stored in this public script. Git authenticates with
# the gh credential helper of the user that runs the task.
$toolsRemote = (& git -C $repo remote get-url devtools 2>$null)
if ($LASTEXITCODE -ne 0 -or -not $toolsRemote) {
    throw "Add the private dev tools remote first: git -C $repo remote add devtools <private repo URL>"
}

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

function Get-RemoteTip([string] $Branch, [string] $Url = $remote) {
    $ErrorActionPreference = 'Continue'
    $ref = & git ls-remote --exit-code $Url "refs/heads/$Branch" 2>$null
    $found = $LASTEXITCODE -eq 0
    $ErrorActionPreference = 'Stop'
    if ($found) { ($ref -split '\s+')[0] } else { '' }
}

function Read-Marker([string] $Path) {
    if (Test-Path -LiteralPath $Path) { (Get-Content -LiteralPath $Path -Encoding ASCII -Raw).Trim() } else { '' }
}

# Dev tools live only on the private devtools repo and never reach dev or main. The Dev channel builds
# devtools with dev merged in locally, so the sync task never needs to push.
function Sync-Channel([string] $Channel, [string] $Branch, [string] $Work, [string] $ToolsBranch) {
    $checkout = Join-Path $Work 'source'
    $lastPublished = Join-Path $Work 'published.txt'
    $lastSources = Join-Path $Work 'published-sources.txt'
    $lastVersion = Join-Path $Work 'published-version.txt'
    New-Item -ItemType Directory -Force -Path $Work | Out-Null
    Start-Transcript -Path (Join-Path $Work 'sync.log') | Out-Null
    try {
        $commit = Get-RemoteTip $Branch
        if (-not $commit) {
            Write-Host "GitHub has no $Branch branch yet."
            return
        }
        $tools = if ($ToolsBranch) { Get-RemoteTip $ToolsBranch $toolsRemote } else { '' }
        $sources = if ($tools) { "$commit $tools" } else { $commit }
        $published = Read-Marker $lastPublished
        $publishedSources = Read-Marker $lastSources
        if (-not $publishedSources) { $publishedSources = $published }
        if ($publishedSources -eq $sources) {
            Write-Host "$Channel $sources is already published."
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
        if ($tools) {
            Invoke-Git -C $checkout fetch --quiet --no-tags $toolsRemote "refs/heads/${ToolsBranch}"
            $tools = Invoke-Git -C $checkout rev-parse FETCH_HEAD
            $sources = "$commit $tools"
        }
        $old = @($publishedSources -split ' ')
        $docsOnly = $published -and (Test-DocsOnly $checkout $old[0] $commit) -and
            (-not $tools -or ($old.Count -gt 1 -and (Test-DocsOnly $checkout $old[1] $tools)))
        if ($docsOnly) {
            Write-Host "$Channel skipped ${sources}: only docs changed since $publishedSources."
            Set-Content -LiteralPath $lastSources -Value $sources -Encoding ASCII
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
        if ($tools) {
            Invoke-Git -C $checkout checkout --quiet -B $ToolsBranch $tools
            & git -C $checkout merge-base --is-ancestor $commit $tools
            if ($LASTEXITCODE -ne 0) {
                $ErrorActionPreference = 'Continue'
                & git -C $checkout -c user.name=aimval-sync -c user.email=sync@aimval.invalid merge `
                    --quiet --no-ff --no-edit -m "Merge dev $($commit.Substring(0, 12)) into devtools" $commit
                $merged = $LASTEXITCODE -eq 0
                if (-not $merged) { & git -C $checkout merge --abort 2>$null }
                $ErrorActionPreference = 'Stop'
                if (-not $merged) {
                    throw "GitHub $ToolsBranch conflicts with $Branch $commit. Merge $Branch into $ToolsBranch by hand and push."
                }
            }
            $Branch = $ToolsBranch
        } else {
            Invoke-Git -C $checkout checkout --quiet -B $Branch $commit
        }
        $built = Invoke-Git -C $checkout rev-parse HEAD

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
            & $publish -Channel dev -Branch $Branch -KeepSetup -GitHubRemote $remote -ToolsRemote $toolsRemote
        } else {
            # Live ships the public setup, so new installs start on the newest release.
            & $publish -Channel live -Branch main -GitHubRemote $remote
            Set-Content -LiteralPath $lastVersion -Value $version -Encoding ASCII
        }
        Set-Content -LiteralPath $lastPublished -Value $built -Encoding ASCII
        Set-Content -LiteralPath $lastSources -Value $sources -Encoding ASCII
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
        @{ Name = 'live'; Branch = 'main'; Work = Join-Path $repo 'build/github-live'; Tools = '' },
        @{ Name = 'dev'; Branch = 'dev'; Work = Join-Path $repo 'build/github-dev'; Tools = 'devtools' }
    )) {
        try {
            Sync-Channel $channel.Name $channel.Branch $channel.Work $channel.Tools
        } catch {
            # One broken channel must not hold back the other.
            if (-not $failure) { $failure = $_ }
        }
    }
    if ($failure) { throw $failure }
} finally {
    $lock.Dispose()
}
