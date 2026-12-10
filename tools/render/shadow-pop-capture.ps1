param(
    [string] $Map = 'ascent',
    [string] $Spawn = '-31,4,-44.7',
    [double] $Yaw = 1.5707963,
    [double] $WalkYaw = 90,
    [double] $WalkPitch = 10,
    [ValidateSet('forward', 'back', 'left', 'right')] [string] $Walk = 'left',
    [double] $Seconds = 4,
    [int] $Fps = 240,
    # name=AIMVAL_AB value; for example 'base=;nocull=caster_cull=0'. Flags after # are client flags.
    [string[]] $Variants = @('base='),
    [string] $Exe = '',
    [string] $OutputDir = 'build/validation/shadow-pop',
    [string] $Tag = 'run',
    [string] $Crop = '',
    [switch] $Realtime,
    [switch] $Unthreaded,
    [string] $ExtraFlags = ''
)

# Live shadow pop capture for spec C1. Runs the windowed Release client on the secondary monitor
# without activation, walks with --auto-walk (no real input) and saves every frame of the walk
# through AIMVAL_FRAME_DUMP at a fixed step of 1/Fps s, so each variant walks the same path and
# its frames compare pixel for pixel. With -Realtime it captures with PrintWindow at wall clock
# pace instead. APPDATA is a throwaway folder, the client is muted, each process is stopped by PID.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (!$Exe) { $Exe = Join-Path $root 'build/release/apps/client/aimval.exe' }
$Variants = @($Variants | ForEach-Object { $_ -split ';' } | Where-Object { $_ })
$mainRepo = 'C:/Users/Ryan/source/repos/AimVal'
$output = Join-Path $root $OutputDir
if (!(Test-Path -LiteralPath $Exe -PathType Leaf)) { throw "Missing client $Exe." }
[void](New-Item -ItemType Directory -Force -Path $output)
$exeDir = Split-Path -Parent $Exe
$drillSource = Join-Path $root ".upstream/open-aim/scenarios/$Map-a-main-attack-pre-aim-easy.json"
if (!(Test-Path -LiteralPath $drillSource)) {
    $drillSource = Join-Path $root '.upstream/open-aim/scenarios/ascent-a-main-attack-pre-aim-easy.json'
}
$spawnXyz = @($Spawn -split ',' | ForEach-Object { [double]$_ })
$walkFrames = [int]($Seconds * $Fps)
$total = $walkFrames + [int](0.5 * $Fps)

Add-Type -AssemblyName System.Drawing
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class ShadowPopWin
{
    [StructLayout(LayoutKind.Sequential)] public struct Rect { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr c);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out Rect r);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
}
'@
[void][ShadowPopWin]::SetProcessDpiAwarenessContext([IntPtr](-4))

foreach ($variant in $Variants) {
    $name, $rest = $variant -split '=', 2
    $ab, $flags = ($rest + '#') -split '#', 2
    $flags = $flags.TrimEnd('#')
    $guard = & node 'C:/Users/Ryan/Documents/ai-brain/tools/game-guard.mjs'
    $guard | Write-Host
    if ($LASTEXITCODE -ne 0 -or $guard -match 'GAME RUNNING') { throw 'Game guard blocked the capture.' }
    # Another agent's aimval.exe is left alone; wait up to 10 minutes for it to exit.
    $deadline = (Get-Date).AddMinutes(10)
    while (@(Get-CimInstance Win32_Process -Filter "Name='aimval.exe'").Count) {
        if ((Get-Date) -gt $deadline) { throw 'Another aimval.exe kept running for 10 minutes.' }
        Start-Sleep -Seconds 3
    }

    $label = "$Tag-$name"
    $frames = Join-Path $output $label
    if (Test-Path -LiteralPath $frames) { Remove-Item -LiteralPath $frames -Recurse -Force }
    [void](New-Item -ItemType Directory -Force -Path $frames)
    $appdata = Join-Path $output "appdata-$label"
    if (Test-Path -LiteralPath $appdata) { Remove-Item -LiteralPath $appdata -Recurse -Force }
    [void](New-Item -ItemType Directory -Force -Path (Join-Path $appdata 'AimVal/creator'))
    # --auto-walk runs use defaults unless AIMVAL_PLAYER_SETTINGS names a file; mirror the player's
    # pipeline (threaded, Reflex boost, uncapped in the background) and keep the client muted.
    $threaded = if ($Unthreaded) { 'false' } else { 'true' }
    $pipelineFlag = if ($Unthreaded) { '' } else { '--pipeline valorant' }
    $playerSettings = Join-Path $output 'player-settings.json'
    [IO.File]::WriteAllText($playerSettings,
        "{`"volume`":0,`"announcerVolume`":0,`"limitFpsBackground`":false,`"cap`":$Fps,`"threaded`":$threaded,`"reflex`":2,`"anti_aliasing`":3,`"anisotropic_filtering`":16,`"valorant_lighting`":true}",
        [Text.UTF8Encoding]::new($false))

    $slicer = Join-Path $output 'make-drill.cjs'
    [IO.File]::WriteAllText($slicer, @'
const fs = require('fs');
const [src, dst, map, x, y, z, yaw] = process.argv.slice(2);
const doc = JSON.parse(fs.readFileSync(src, 'utf8'));
const scene = doc.scene.doc;
scene.spawners = [];
scene.blocks = [];
scene.playerSpawn = { position: { x: +x, y: +y, z: +z }, yaw: +yaw };
scene.environment.map = map;
if (scene.rules) scene.rules.duration = 120;
const code = '5a4b3c2d1e0f9a8d';
doc.item.shareCode = code; doc.item.sceneKey = 'set-' + code; doc.item.mapId = map;
doc.item.name = 'Shadow pop capture';
doc.scene.shareCode = code; doc.scene.sceneKey = 'set-' + code;
fs.writeFileSync(dst, JSON.stringify(doc, null, 1) + '\n');
'@, [Text.UTF8Encoding]::new($false))
    & node $slicer $drillSource (Join-Path $appdata 'AimVal/creator/shadowpop.json') $Map $($spawnXyz[0]) $($spawnXyz[1]) $($spawnXyz[2]) $Yaw
    if ($LASTEXITCODE -ne 0) { throw 'Could not write the capture drill.' }

    $report = Join-Path $output "$label.json"
    $arguments = "--play-test shadowpop.json --auto-walk $Walk $Seconds --auto-walk-view $WalkYaw $WalkPitch " +
        "--smoke --frames $total --out `"$report`" --monitor secondary --no-capture " +
        "--aa msaa4 --af 16 --valorant-lighting --fps-cap $Fps $pipelineFlag $ExtraFlags $flags"
    $start = [Diagnostics.ProcessStartInfo]::new($Exe, $arguments)
    $start.UseShellExecute = $false
    $start.WorkingDirectory = $exeDir
    $start.EnvironmentVariables['APPDATA'] = $appdata
    $start.EnvironmentVariables['AIMVAL_PACK_ROOT'] = "$mainRepo/content"
    $start.EnvironmentVariables['AIMVAL_UPSTREAM'] = (Join-Path $root '.upstream/open-aim')
    $start.EnvironmentVariables['AIMVAL_ASSETS'] = "$mainRepo/assets-local"
    $start.EnvironmentVariables['AIMVAL_AB'] = $ab
    $start.EnvironmentVariables['AIMVAL_PLAYER_SETTINGS'] = $playerSettings
    $start.EnvironmentVariables['AIMVAL_CAMERA_TRACE'] = (Join-Path $output "$label-trace.csv")
    if (!$Realtime) {
        $start.EnvironmentVariables['AIMVAL_FRAME_DUMP'] = $frames
        $start.EnvironmentVariables['AIMVAL_FRAME_DUMP_FPS'] = "$Fps"
    }
    $process = [Diagnostics.Process]::Start($start)
    Write-Host "capture $label PID $($process.Id) AB='$ab'"
    try {
        $timer = [Diagnostics.Stopwatch]::StartNew()
        $window = [IntPtr]::Zero
        $index = 0
        while (!$process.HasExited -and $timer.Elapsed.TotalSeconds -lt 600) {
            $process.Refresh()
            if ($window -eq [IntPtr]::Zero) {
                $window = $process.MainWindowHandle
            } elseif ([ShadowPopWin]::GetForegroundWindow() -eq $window) {
                throw "AimVal took foreground focus (PID $($process.Id))."
            }
            if ($Realtime -and $window -ne [IntPtr]::Zero) {
                $rect = New-Object ShadowPopWin+Rect
                [void][ShadowPopWin]::GetWindowRect($window, [ref]$rect)
                $bitmap = [Drawing.Bitmap]::new($rect.Right - $rect.Left, $rect.Bottom - $rect.Top)
                $graphics = [Drawing.Graphics]::FromImage($bitmap)
                $dc = $graphics.GetHdc()
                [void][ShadowPopWin]::PrintWindow($window, $dc, 2)
                $graphics.ReleaseHdc($dc)
                $graphics.Dispose()
                $bitmap.Save((Join-Path $frames ('frame_{0:D5}.png' -f $index++)), [Drawing.Imaging.ImageFormat]::Png)
                $bitmap.Dispose()
            } else {
                Start-Sleep -Milliseconds 100
            }
        }
        if (!$process.HasExited) { throw "Timed out (PID $($process.Id))." }
        if ($Crop) { & python (Join-Path $PSScriptRoot 'shadow-pop.py') reduce $frames --crop $Crop --keep-every 60 }
        Write-Host "$label exit $($process.ExitCode), $((Get-ChildItem $frames -Filter frame_*.png).Count) frames, $([int]$timer.Elapsed.TotalSeconds) s"
    } finally {
        if (!$process.HasExited) { $process.Kill() }
        $process.Dispose()
    }
}
