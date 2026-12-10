param(
    [string] $Exe = '',
    [string] $OutputDir = 'build/validation/spec-d/captures',
    [string] $Drill = 'ascent-a-main-attack-pre-aim-easy.json',
    [switch] $SkipMenus,
    [switch] $SkipGame,
    [switch] $SkipDrill,
    [switch] $SkipDuel
)

# Captures for the README and the bambooz.dev/aimval page: menu screens, an in-game drill and a
# Solo Duel, all on the secondary monitor through PrintWindow, with a throwaway APPDATA and no
# mouse, keyboard or focus. The duel runs against a local lobby and game server on loopback.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (!$Exe) { $Exe = Join-Path $root 'build/release/apps/client/aimval.exe' }
$output = Join-Path $root $OutputDir
$packRoot = Join-Path $root 'content'
$upstream = Join-Path $root '.upstream/open-aim'
$assets = Join-Path $root 'assets-local'

$guard = & node 'C:/Users/Ryan/Documents/ai-brain/tools/game-guard.mjs'
if ($LASTEXITCODE -ne 0 -or $guard -match 'GAME RUNNING') {
    throw "Game guard blocked the README capture. $guard"
}
if (!(Test-Path -LiteralPath $Exe -PathType Leaf)) { throw "Missing client $Exe." }
$running = Get-Process aimval -ErrorAction SilentlyContinue | Where-Object Path -EQ $Exe
if ($running) { throw "This AimVal build is already running (PID $($running.Id))." }
[void](New-Item -ItemType Directory -Force -Path $output)
$appdata = Join-Path $output 'appdata'
if (Test-Path -LiteralPath $appdata) { Remove-Item -LiteralPath $appdata -Recurse -Force }
[void](New-Item -ItemType Directory -Force -Path (Join-Path $appdata 'AimVal/creator'))
# Clean marketing shots: the angle aids (wall lines, kill order numbers) stay off for captures.
$aidOff = '{"killOrder": false, "aimLine": false, "headLines": false, "nextBotXray": false}'
$settingsFile = Join-Path $output 'capture-settings.json'
[IO.File]::WriteAllText($settingsFile,
    "{`"angleAids`": {`"easy`": $aidOff, `"other`": $aidOff}}`n",
    [Text.UTF8Encoding]::new($false))

Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class ReadmeCapture
{
    [StructLayout(LayoutKind.Sequential)]
    public struct Rect { public int Left, Top, Right, Bottom; }

    [DllImport("user32.dll")]
    public static extern bool SetProcessDpiAwarenessContext(IntPtr context);
    [DllImport("user32.dll")]
    public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr hwnd, out Rect rect);
    [DllImport("user32.dll")]
    public static extern bool PrintWindow(IntPtr hwnd, IntPtr dc, uint flags);
}
'@
[void][ReadmeCapture]::SetProcessDpiAwarenessContext([IntPtr](-4))
$secondary = @([Windows.Forms.Screen]::AllScreens | Where-Object { !$_.Primary })
if (!$secondary) { throw 'No secondary monitor found.' }

function Start-Client([string] $label, [string] $arguments) {
    $start = [Diagnostics.ProcessStartInfo]::new($Exe, $arguments)
    $start.UseShellExecute = $false
    $start.EnvironmentVariables['AIMVAL_UPSTREAM'] = $upstream
    $start.EnvironmentVariables['AIMVAL_PACK_ROOT'] = $packRoot
    $start.EnvironmentVariables['AIMVAL_ASSETS'] = $assets
    $start.EnvironmentVariables['APPDATA'] = $appdata
    $start.EnvironmentVariables['AIMVAL_PLAYER_SETTINGS'] = $settingsFile
    $process = [Diagnostics.Process]::Start($start)
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $window = [IntPtr]::Zero
    while (!$process.HasExited -and $timer.ElapsedMilliseconds -lt 30000) {
        $process.Refresh()
        $window = $process.MainWindowHandle
        if ($window -ne [IntPtr]::Zero) { break }
        Start-Sleep -Milliseconds 50
    }
    if ($window -eq [IntPtr]::Zero) {
        $errorFile = Join-Path (Split-Path -Parent $Exe) 'client-error.txt'
        if (Test-Path -LiteralPath $errorFile) { Get-Content -LiteralPath $errorFile }
        throw "No window for $label (PID $($process.Id))."
    }
    Write-Host "$label PID $($process.Id)"
    return $process
}

function Save-Shot($process, [string] $name) {
    $process.Refresh()
    $window = $process.MainWindowHandle
    if ([ReadmeCapture]::GetForegroundWindow() -eq $window) {
        throw "$name took foreground focus."
    }
    $rect = [ReadmeCapture+Rect]::new()
    if (![ReadmeCapture]::GetWindowRect($window, [ref]$rect)) { throw "No window rectangle for $name." }
    $bounds = [Drawing.Rectangle]::FromLTRB($rect.Left, $rect.Top, $rect.Right, $rect.Bottom)
    $bitmap = [Drawing.Bitmap]::new($bounds.Width, $bounds.Height)
    try {
        $graphics = [Drawing.Graphics]::FromImage($bitmap)
        try {
            $dc = $graphics.GetHdc()
            try {
                if (![ReadmeCapture]::PrintWindow($window, $dc, 2)) { throw "PrintWindow failed for $name." }
            } finally { $graphics.ReleaseHdc($dc) }
        } finally { $graphics.Dispose() }
        $center = $bitmap.GetPixel([int]($bounds.Width / 2), [int]($bounds.Height / 2))
        if (($center.R -bor $center.G -bor $center.B) -eq 0) { throw "Black client area in $name." }
        $path = Join-Path $output "$name.png"
        $bitmap.Save($path, [Drawing.Imaging.ImageFormat]::Png)
        Write-Host "$name $($bounds.Width)x$($bounds.Height) $path"
    } finally { $bitmap.Dispose() }
}

function Stop-Client($process) {
    if ($process -and !$process.HasExited) {
        $process.Kill()
        $process.WaitForExit()
    }
    if ($process) { $process.Dispose() }
}

try {
    if (!$SkipMenus) {
        foreach ($screen in @('lobby', 'online', 'sens')) {
            $process = Start-Client $screen "--menu-screen $screen --menu-size 1920x1080 --rml-ui --monitor 2 --no-capture"
            try {
                Start-Sleep -Milliseconds 900
                Save-Shot $process "menu-$screen"
            } finally { Stop-Client $process }
        }
    }
    if (!$SkipGame) {
        if (!$SkipDrill) {
            $report = Join-Path $output 'drill-report.json'
            $process = Start-Client 'drill' ("--play-test $Drill --out `"$report`" " +
                '--pipeline valorant --monitor secondary --no-capture --reflex on --fps-cap 240')
            $drillLabel = [IO.Path]::GetFileNameWithoutExtension($Drill)
            try {
                foreach ($seconds in @(5, 9, 13)) {
                    $due = [Diagnostics.Stopwatch]::StartNew()
                    while ($due.Elapsed.TotalSeconds -lt $seconds -and !$process.HasExited) {
                        Start-Sleep -Milliseconds 200
                    }
                    Save-Shot $process "$drillLabel-$seconds"
                }
            } finally { Stop-Client $process }
        }

        if (!$SkipDuel) {
            $stack = & (Join-Path $root 'tools/server/local-duel.ps1') -Preset release
            try {
                $process = Start-Client 'duel' ("--lobby $($stack.LobbyUrl) --solo-duel ascent " +
                    '--weapon vandal --bot-rank 5 --monitor secondary --no-capture --fps-cap 60')
                try {
                    foreach ($seconds in @(10, 14, 18)) {
                        $due = [Diagnostics.Stopwatch]::StartNew()
                        while ($due.Elapsed.TotalSeconds -lt $seconds -and !$process.HasExited) {
                            Start-Sleep -Milliseconds 200
                        }
                        Save-Shot $process "duel-$seconds"
                    }
                } finally { Stop-Client $process }
            } finally {
                foreach ($pidValue in @($stack.LobbyPid, $stack.ServerPid)) {
                    $child = Get-Process -Id $pidValue -ErrorAction SilentlyContinue
                    if ($child) { $child.Kill(); $child.WaitForExit() }
                }
            }
        }
    }
} finally {
    $errorFile = Join-Path (Split-Path -Parent $Exe) 'client-error.txt'
    if (Test-Path -LiteralPath $errorFile) { Write-Host "client-error.txt: $(Get-Content -LiteralPath $errorFile -Raw)" }
}
