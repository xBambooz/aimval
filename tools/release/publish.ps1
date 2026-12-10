[CmdletBinding(DefaultParameterSetName = 'Build')]
param(
    [Parameter(ParameterSetName = 'Build', Mandatory = $true)]
    [ValidateSet('dev', 'live')]
    [string] $Channel,
    [Parameter(ParameterSetName = 'Promote', Mandatory = $true)]
    [ValidatePattern('^[A-Za-z0-9][A-Za-z0-9.+-]*$')]
    [string] $Promote,
    [switch] $DryRun,
    [string] $LocalRoot,
    [ValidatePattern('^[0-9]+$')]
    [string] $LocalRevision,
    [switch] $SkipContent,
    [string] $LocalTestFilter,
    [Parameter(ParameterSetName = 'Build')]
    [switch] $KeepSetup,
    [Parameter(ParameterSetName = 'Build')]
    [switch] $KeepLauncher,
    [Parameter(ParameterSetName = 'Build')]
    [string] $GitHubRemote,
    # Private remote that holds the devtools branch (Dev builds of the merged devtools branch).
    [Parameter(ParameterSetName = 'Build')]
    [string] $ToolsRemote,
    # GitHub branch the channel builds from: dev for Dev, main for Live. devtools is a local
    # merge of the private devtools and GitHub dev made by sync-dev.ps1.
    [ValidateSet('dev', 'devtools', 'main')]
    [string] $Branch
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$publish = Join-Path $PSScriptRoot 'publish.mjs'

function Invoke-Checked {
    param([string] $Program, [string[]] $Arguments)
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program failed with exit code $LASTEXITCODE." }
}

Push-Location -LiteralPath $repo
try {
    if ($LocalRevision -and (-not $LocalRoot -or $Promote)) {
        throw 'LocalRevision requires a local channel build.'
    }
    if ($SkipContent -and (-not $LocalRoot -or $Promote)) {
        throw 'SkipContent requires a local channel build.'
    }
    if ($LocalTestFilter -and (-not $LocalRoot -or $Promote)) {
        throw 'LocalTestFilter requires a local channel build.'
    }
    $status = Invoke-Checked git @('status', '--porcelain', '--untracked-files=all')
    if ($status) { throw 'Publishing requires a clean Git tree.' }
    if ($Promote) { $Channel = 'live' }
    $promotion = if ($Promote) { $Promote } else { '-' }
    $Channel = $Channel.ToLowerInvariant()
    if ($KeepLauncher -and $Channel -ne 'dev') { throw 'KeepLauncher requires Dev.' }
    $omitSetup = $KeepSetup -or $KeepLauncher
    if (-not $Branch) { $Branch = if ($Channel -eq 'dev') { 'dev' } else { 'main' } }
    if (-not $Promote -and -not $LocalRoot) {
        $commit = Invoke-Checked git @('rev-parse', 'HEAD')
        $tip = Invoke-Checked git @('rev-parse', "refs/heads/$Branch")
        if ($commit -ne $tip) { throw "$Channel publishes must build the current $Branch commit." }
    }
    if ($LocalRoot) { $LocalRoot = [IO.Path]::GetFullPath($LocalRoot) }
    $destination = if ($LocalRoot) { $LocalRoot } else { '/var/www/aimval' }
    if ($DryRun) {
        Write-Host "Dry run for $Channel ($promotion) to $destination. No build or transfer."
        return
    }

    Invoke-Checked node @((Join-Path $repo 'tools/game-guard.mjs'))
    if (-not $LocalRoot) {
        foreach ($name in @(
            'BAMBOOZ_DEPLOY_HOST', 'BAMBOOZ_DEPLOY_USER', 'BAMBOOZ_DEPLOY_KEY', 'AIMVAL_SIGNING_KEY'
        )) {
            $value = [Environment]::GetEnvironmentVariable($name, 'User')
            if ($value) { [Environment]::SetEnvironmentVariable($name, $value, 'Process') }
        }
        if (-not $env:AIMVAL_SIGNING_KEY) {
            $env:AIMVAL_SIGNING_KEY = Join-Path $env:USERPROFILE '.secrets/aimval-release-ed25519.key'
        }
        if (-not (Get-Command ssh.exe -ErrorAction SilentlyContinue) -or
            -not (Get-Command scp.exe -ErrorAction SilentlyContinue)) {
            $gitSsh = Join-Path $env:ProgramFiles 'Git/usr/bin'
            if ((Test-Path "$gitSsh/ssh.exe") -and (Test-Path "$gitSsh/scp.exe")) {
                $env:PATH = "$gitSsh;$env:PATH"
            } else {
                throw 'OpenSSH or Git for Windows with SSH and SCP is required for publishing.'
            }
        }
    }
    $null = New-Item -ItemType Directory -Force -Path 'build/tmp'
    $prepare = @($publish, 'prepare', '-')
    if ($LocalRoot) { $prepare += $LocalRoot }
    $key = Invoke-Checked node $prepare
    $testKey = if ($LocalRoot) { $key } else { '' }
    & "$repo/tools/bootstrap.ps1"
    . "$repo/tools/devshell.ps1"
    $revision = if ($LocalRevision) { $LocalRevision } else { '0' }
    Invoke-Checked cmake @('--preset', 'release', "-DAIMVAL_TEST_PUBLIC_KEY=$testKey",
        "-DAIMVAL_LOCAL_REVISION=$revision", "-DAIMVAL_KEEP_SETUP=$omitSetup",
        "-DAIMVAL_KEEP_LAUNCHER=$($KeepLauncher.IsPresent)")
    Invoke-Checked cmake @('--build', '--preset', 'release')
    $tests = @('--preset', 'release')
    if ($LocalTestFilter) { $tests += @('-R', $LocalTestFilter) }
    Invoke-Checked ctest $tests

    $status = Invoke-Checked git @('status', '--porcelain', '--untracked-files=all')
    if ($status) { throw 'The build changed the Git tree.' }
    if (-not $Promote -and -not $LocalRoot) {
        $head = Invoke-Checked git @('rev-parse', 'HEAD')
        & git merge-base --is-ancestor $commit "refs/heads/$Branch"
        if ($commit -ne $head -or $LASTEXITCODE -ne 0) {
            throw "The build checkout changed or its commit was removed from $Branch."
        }
    }
    if ($GitHubRemote) {
        # The branch may advance while the build runs; the built commit only has to stay on it.
        # The next sync publishes the newer tip.
        $branchRemote = $GitHubRemote
        if ($Branch -eq 'devtools') {
            if (-not $ToolsRemote) { throw 'A devtools build needs -ToolsRemote, the private devtools repo.' }
            $branchRemote = $ToolsRemote
        }
        Invoke-Checked git @('fetch', '--quiet', '--no-tags', $branchRemote,
            "+refs/heads/${Branch}:refs/remotes/published/$Branch")
        & git merge-base --is-ancestor HEAD "refs/remotes/published/$Branch"
        $onGitHub = $LASTEXITCODE -eq 0
        if (-not $onGitHub -and $Branch -eq 'devtools') {
            # A local merge of devtools (first parent) and dev (second parent): both must be pushed.
            Invoke-Checked git @('fetch', '--quiet', '--no-tags', $GitHubRemote,
                '+refs/heads/dev:refs/remotes/published/dev')
            $parents = @((Invoke-Checked git @('rev-list', '--parents', '-n', '1', 'HEAD')) -split ' ')
            if ($parents.Count -eq 3) {
                & git merge-base --is-ancestor $parents[1] 'refs/remotes/published/devtools'
                $toolsOk = $LASTEXITCODE -eq 0
                & git merge-base --is-ancestor $parents[2] 'refs/remotes/published/dev'
                $onGitHub = $toolsOk -and $LASTEXITCODE -eq 0
            }
        }
        if (-not $onGitHub) {
            throw "The built commit is no longer on GitHub $Branch. Run the publisher again."
        }
    }
    $arguments = @($publish, $Channel, $promotion)
    if ($LocalRoot) { $arguments += $LocalRoot }
    if ($LocalRoot) { $arguments += $(if ($LocalRevision) { $LocalRevision } else { '-' }) }
    if ($SkipContent) { $arguments += '--skip-content' }
    if ($omitSetup) { $arguments += '--keep-setup' }
    if ($KeepLauncher) { $arguments += '--keep-launcher' }
    Invoke-Checked node $arguments
} finally {
    Pop-Location
}
