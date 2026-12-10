param(
    [ValidateSet('ads', 'hip')] [string] $Mode = 'ads',
    [string] $Exe = '',
    [string] $Drill = 'ascent-a-main-attack-pre-aim-easy.json',
    [string] $Upstream = $env:AIMVAL_UPSTREAM,
    [string] $PackRoot = $env:AIMVAL_PACK_ROOT,
    [string] $OutputDir = 'build/validation/ads-spray'
)

# Captures a 15 shot Vandal spray in a drill through --play-test on the secondary monitor without
# activation (docs/PARITY_SPECS_2026-12-09.md, ADS spray). AIMVAL_TEST_SPRAY=ads|hip makes the
# scripted input hold ADS (or not) and fire one spray where the player already looks, so no real
# mouse, keyboard or focus is used. The client signals spray8 (shot 8, viewmodel mid spray) and
# spray (shot 15, tracers and holes); this script reads each signaled frame with PrintWindow.
# APPDATA is a throwaway folder so Ryan's profile is never touched; the play-test client is muted.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (!$Exe) { $Exe = Join-Path $root 'build/release/apps/client/aimval.exe' }
$output = Join-Path $root $OutputDir
if (!$Upstream) { $Upstream = Join-Path $root '.upstream/open-aim' }
if (!(Test-Path -LiteralPath (Join-Path $Upstream "scenarios/$Drill"))) {
    throw "Missing scenario $Drill under $Upstream."
}
if (!$PackRoot) {
    $localContent = Join-Path $root 'content'
    $PackRoot = if (Test-Path -LiteralPath (Join-Path $localContent 'maps/ascent.pack')) {
        $localContent
    } else {
        [IO.Path]::GetFullPath((Join-Path $root '../../AimVal/content'))
    }
}
$guard = & node (Join-Path $root 'tools/game-guard.mjs')
if ($LASTEXITCODE -ne 0 -or $guard -match 'GAME RUNNING') {
    throw "Game guard blocked the spray capture. $guard"
}
if (!(Test-Path -LiteralPath $Exe -PathType Leaf)) { throw "Missing client $Exe." }
$running = Get-Process aimval -ErrorAction SilentlyContinue | Where-Object Path -EQ $Exe
if ($running) { throw "This AimVal build is already running (PID $($running.Id))." }
[void](New-Item -ItemType Directory -Force -Path $output)
$appdata = Join-Path $output "appdata-$Mode"
if (Test-Path -LiteralPath $appdata) { Remove-Item -LiteralPath $appdata -Recurse -Force }
[void](New-Item -ItemType Directory -Force -Path (Join-Path $appdata 'AimVal/creator'))

# Play-test resolves drills from %APPDATA%/AimVal/creator. A one target copy with a 40 second
# round keeps the round alive for the whole spray.
$creatorDrill = Join-Path $appdata 'AimVal/creator/ads-spray.json'
$slicerPath = Join-Path $output 'slice-drill.cjs'
$slicer = @'
const fs = require('fs');
const doc = JSON.parse(fs.readFileSync(process.argv[2], 'utf8'));
doc.scene.doc.spawners = doc.scene.doc.spawners.slice(0, 1);
doc.scene.doc.rules.duration = 40;
const code = '5a4b3c2d1e0f9a8c';
doc.item.shareCode = code;
doc.item.sceneKey = 'set-' + code;
doc.item.name = 'ADS spray capture';
doc.scene.shareCode = code;
doc.scene.sceneKey = 'set-' + code;
fs.writeFileSync(process.argv[3], JSON.stringify(doc, null, 1) + '\n');
'@
[IO.File]::WriteAllText($slicerPath, $slicer, [Text.UTF8Encoding]::new($false))
& node $slicerPath (Join-Path $Upstream "scenarios/$Drill") $creatorDrill
if ($LASTEXITCODE -ne 0) { throw 'Could not write the capture drill.' }

$settingsPath = Join-Path $output 'player-settings.json'
$settings = @'
{
  "bulletTracers": {
    "enabled": true,
    "mode": "custom",
    "player": {
      "enabled": true,
      "color": "#ff00ff",
      "brightness": 3.0,
      "width": 0.05,
      "length": 30.0,
      "lifetime": 6.0,
      "frequency": 1,
      "random": false
    },
    "enemy": { "enabled": false, "color": "#ff8066", "brightness": 2.0, "width": 0.03,
               "length": 8.0, "lifetime": 0.5, "frequency": 1, "random": false },
    "skins": {}
  }
}
'@
[IO.File]::WriteAllText($settingsPath, $settings, [Text.UTF8Encoding]::new($false))
$report = Join-Path $output "spray-$Mode.json"
$stages = @{ 'adsequip' = "vandal-$Mode-equip.png"; 'spray8' = "vandal-$Mode-shot8.png"; 'spray' = "vandal-$Mode.png" }
foreach ($stage in $stages.Keys) {
    $signal = [IO.Path]::ChangeExtension($report, $stage)
    if (Test-Path -LiteralPath $signal) { Remove-Item -LiteralPath $signal }
}

Add-Type -AssemblyName System.Drawing
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class SprayCapture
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
[void][SprayCapture]::SetProcessDpiAwarenessContext([IntPtr](-4))
$start = [Diagnostics.ProcessStartInfo]::new($Exe,
    "--play-test ads-spray.json --out `"$report`" --pipeline valorant --monitor secondary " +
    '--no-capture --reflex on --fps-cap 120')
$start.UseShellExecute = $false
$start.EnvironmentVariables['AIMVAL_UPSTREAM'] = $Upstream
$start.EnvironmentVariables['AIMVAL_PACK_ROOT'] = $PackRoot
$start.EnvironmentVariables['AIMVAL_PLAYER_SETTINGS'] = $settingsPath
$start.EnvironmentVariables['AIMVAL_TEST_SPRAY'] = $Mode
$start.EnvironmentVariables['APPDATA'] = $appdata
$process = [Diagnostics.Process]::Start($start)
Write-Host "spray capture $Mode PID $($process.Id)"
try {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $window = [IntPtr]::Zero
    while (!$process.HasExited -and $timer.ElapsedMilliseconds -lt 10000) {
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
    if ([SprayCapture]::GetForegroundWindow() -eq $window) {
        throw 'The capture client took foreground focus.'
    }
    foreach ($stage in @('adsequip', 'spray8', 'spray')) {
        $signal = [IO.Path]::ChangeExtension($report, $stage)
        $timer.Restart()
        while (!$process.HasExited -and $timer.ElapsedMilliseconds -lt 300000) {
            if (Test-Path -LiteralPath $signal) { break }
            Start-Sleep -Milliseconds 20
        }
        if (!(Test-Path -LiteralPath $signal)) { throw "No $stage signal (PID $($process.Id))." }
        # The client holds the signaled frame for 250 ms, so read it inside that hold.
        $rect = [SprayCapture+Rect]::new()
        if (![SprayCapture]::GetWindowRect($window, [ref]$rect)) { throw 'No window rectangle.' }
        $bitmap = [Drawing.Bitmap]::new($rect.Right - $rect.Left, $rect.Bottom - $rect.Top)
        try {
            $graphics = [Drawing.Graphics]::FromImage($bitmap)
            try {
                $dc = $graphics.GetHdc()
                try {
                    if (![SprayCapture]::PrintWindow($window, $dc, 2)) { throw 'PrintWindow failed.' }
                } finally { $graphics.ReleaseHdc($dc) }
            } finally { $graphics.Dispose() }
            $path = Join-Path $output $stages[$stage]
            $bitmap.Save($path, [Drawing.Imaging.ImageFormat]::Png)
            Write-Host "spray capture $stage $path"
        } finally { $bitmap.Dispose() }
    }
} finally {
    if (!$process.HasExited) {
        $process.Kill()
        $process.WaitForExit()
    }
    Write-Host "spray capture stopped PID $($process.Id)"
    $process.Dispose()
}
