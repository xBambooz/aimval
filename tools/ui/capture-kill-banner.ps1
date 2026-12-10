param(
    [int] $Kills = 6,
    [string] $Prefix = 'after',
    [string] $Exe = '',
    [string] $Drill = 'ascent-a-main-attack-pre-aim-easy.json',
    [string] $Upstream = $env:AIMVAL_UPSTREAM,
    [string] $PackRoot = $env:AIMVAL_PACK_ROOT,
    [string] $SettingsJson = '',
    [string] $OutputDir = 'build/validation/kill-banner'
)

# Captures the kill banner after each kill of a scripted multikill through --play-test on the
# secondary monitor without activation. AIMVAL_TEST_KILLBANNER=<kills> makes the client report
# one kill per second (the last one a headshot) and signal kb1..kbN half a second into each
# banner; this script reads each signaled frame with PrintWindow. No real mouse, keyboard or
# focus is used, APPDATA is a throwaway folder and the client is muted by --no-capture.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (!$Exe) { $Exe = Join-Path $root 'build/dev/apps/client/aimval.exe' }
$output = Join-Path $root $OutputDir
if (!$Upstream) { $Upstream = Join-Path $root '.upstream/open-aim' }
if (!$PackRoot) { $PackRoot = Join-Path $root 'content' }
$guard = & node 'C:/Users/Ryan/Documents/ai-brain/tools/game-guard.mjs'
if ($LASTEXITCODE -ne 0 -or $guard -match 'GAME RUNNING') {
    throw "Game guard blocked the kill banner capture. $guard"
}
if (!(Test-Path -LiteralPath $Exe -PathType Leaf)) { throw "Missing client $Exe." }
$running = Get-Process aimval -ErrorAction SilentlyContinue | Where-Object Path -EQ $Exe
if ($running) { throw "This AimVal build is already running (PID $($running.Id))." }
[void](New-Item -ItemType Directory -Force -Path $output)
$appdata = Join-Path $output "appdata-$Prefix"
if (Test-Path -LiteralPath $appdata) { Remove-Item -LiteralPath $appdata -Recurse -Force }
[void](New-Item -ItemType Directory -Force -Path (Join-Path $appdata 'AimVal/creator'))

$creatorDrill = Join-Path $appdata 'AimVal/creator/kill-banner.json'
$slicerPath = Join-Path $output 'slice-drill.cjs'
$slicer = @'
const fs = require('fs');
const doc = JSON.parse(fs.readFileSync(process.argv[2], 'utf8'));

doc.scene.doc.rules.duration = 60;
const code = '5a4b3c2d1e0f9a8d';
doc.item.shareCode = code;
doc.item.sceneKey = 'set-' + code;
doc.item.name = 'Kill banner capture';
doc.scene.shareCode = code;
doc.scene.sceneKey = 'set-' + code;
fs.writeFileSync(process.argv[3], JSON.stringify(doc, null, 1) + '\n');
'@
[IO.File]::WriteAllText($slicerPath, $slicer, [Text.UTF8Encoding]::new($false))
& node $slicerPath (Join-Path $Upstream "scenarios/$Drill") $creatorDrill
if ($LASTEXITCODE -ne 0) { throw 'Could not write the capture drill.' }

$report = Join-Path $output "banner-$Prefix.json"
foreach ($i in 1..$Kills) {
    $signal = [IO.Path]::ChangeExtension($report, "kb$i")
    if (Test-Path -LiteralPath $signal) { Remove-Item -LiteralPath $signal }
}

Add-Type -AssemblyName System.Drawing
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class BannerCapture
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
[void][BannerCapture]::SetProcessDpiAwarenessContext([IntPtr](-4))
$start = [Diagnostics.ProcessStartInfo]::new($Exe,
    "--play-test kill-banner.json --out `"$report`" --pipeline valorant --monitor secondary " +
    '--no-capture --reflex on --fps-cap 120')
$start.UseShellExecute = $false
$start.EnvironmentVariables['AIMVAL_UPSTREAM'] = $Upstream
$start.EnvironmentVariables['AIMVAL_PACK_ROOT'] = $PackRoot
$start.EnvironmentVariables['AIMVAL_TEST_KILLBANNER'] = "$Kills"
$start.EnvironmentVariables['APPDATA'] = $appdata
if ($SettingsJson) {
    $settingsFile = Join-Path $appdata 'capture-settings.json'
    [IO.File]::WriteAllText($settingsFile, $SettingsJson, [Text.UTF8Encoding]::new($false))
    $start.EnvironmentVariables['AIMVAL_PLAYER_SETTINGS'] = $settingsFile
}
$process = [Diagnostics.Process]::Start($start)
Write-Host "kill banner capture PID $($process.Id)"
try {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $window = [IntPtr]::Zero
    while (!$process.HasExited -and $timer.ElapsedMilliseconds -lt 15000) {
        $process.Refresh()
        $window = $process.MainWindowHandle
        if ($window -ne [IntPtr]::Zero) { break }
        Start-Sleep -Milliseconds 50
    }
    if ($window -eq [IntPtr]::Zero) {
        $errorFile = Join-Path (Split-Path -Parent $Exe) 'client-error.txt'
        if (Test-Path -LiteralPath $errorFile) { Get-Content -LiteralPath $errorFile }
        throw 'No client window.'
    }
    if ([BannerCapture]::GetForegroundWindow() -eq $window) {
        throw 'The capture client took foreground focus.'
    }
    foreach ($i in 1..$Kills) {
        $signal = [IO.Path]::ChangeExtension($report, "kb$i")
        $timer.Restart()
        while (!$process.HasExited -and $timer.ElapsedMilliseconds -lt 120000) {
            if (Test-Path -LiteralPath $signal) { break }
            Start-Sleep -Milliseconds 20
        }
        if (!(Test-Path -LiteralPath $signal)) { throw "No kb$i signal (PID $($process.Id))." }
        $rect = [BannerCapture+Rect]::new()
        if (![BannerCapture]::GetWindowRect($window, [ref]$rect)) { throw 'No window rectangle.' }
        $bitmap = [Drawing.Bitmap]::new($rect.Right - $rect.Left, $rect.Bottom - $rect.Top)
        try {
            $graphics = [Drawing.Graphics]::FromImage($bitmap)
            try {
                $dc = $graphics.GetHdc()
                try {
                    if (![BannerCapture]::PrintWindow($window, $dc, 2)) { throw 'PrintWindow failed.' }
                } finally { $graphics.ReleaseHdc($dc) }
            } finally { $graphics.Dispose() }
            $path = Join-Path $output "$Prefix-k$i.png"
            $bitmap.Save($path, [Drawing.Imaging.ImageFormat]::Png)
            Write-Host "kill banner capture $path"
        } finally { $bitmap.Dispose() }
    }
} finally {
    if (!$process.HasExited) {
        $process.Kill()
        $process.WaitForExit()
    }
    Write-Host "kill banner capture stopped PID $($process.Id) exit $($process.ExitCode)"
    $process.Dispose()
}
