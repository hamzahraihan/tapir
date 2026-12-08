param(
    [string]$Exe = (Join-Path $PSScriptRoot '..\build\Release\tapir.exe'),
    [string]$OutDir = (Join-Path $PSScriptRoot '..\assets'),
    [int]$Scale = 2,
    [int]$Fps = 20,
    [double]$DurationSeconds = 7.0,
    [switch]$KeepFrames,
    [switch]$SkipHero,
    # Optional fixture loaded by the demo build via --demo-config. Demo runs read
    # no config.toml, so captures are hermetic by default; pass a fixture to prove
    # a theme/backdrop that differs from the built-in defaults.
    [string]$DemoConfig = '',
    # Demo-only high-contrast override. Actual colors come from Windows system
    # colors; this switch forces the high-contrast rendering path without changing
    # machine-wide accessibility settings.
    [switch]$HighContrast
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

if (-not ('TapirCapture' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;

public static class TapirCapture
{
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }

    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc callback, IntPtr lParam);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr hwnd, StringBuilder name, int max);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr hwnd, out RECT rect);
    [DllImport("user32.dll")] static extern bool ShowWindow(IntPtr hwnd, int command);
    [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr hwnd);
    [DllImport("user32.dll")] static extern bool PostMessage(IntPtr hwnd, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("dwmapi.dll")] static extern int DwmGetWindowAttribute(IntPtr hwnd, int attribute, out RECT rect, int size);

    delegate bool EnumProc(IntPtr hwnd, IntPtr lParam);
    const uint WM_CHAR = 0x0102;
    const uint WM_KEYDOWN = 0x0100;
    const int SW_MINIMIZE = 6;
    const int SW_RESTORE = 9;
    const int DWMWA_EXTENDED_FRAME_BOUNDS = 9;

    public static IntPtr FindPopup(int pid)
    {
        IntPtr found = IntPtr.Zero;
        EnumWindows((hwnd, _) =>
        {
            uint owner;
            GetWindowThreadProcessId(hwnd, out owner);
            if (owner != (uint)pid || !IsWindowVisible(hwnd)) return true;
            var name = new StringBuilder(64);
            GetClassName(hwnd, name, name.Capacity);
            if (name.ToString() != "tapir") return true;
            found = hwnd;
            return false;
        }, IntPtr.Zero);
        return found;
    }

    public static RECT Bounds(IntPtr hwnd)
    {
        RECT rect;
        int size = Marshal.SizeOf(typeof(RECT));
        if (DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, out rect, size) != 0)
            GetWindowRect(hwnd, out rect);
        return rect;
    }

    public static IntPtr[] MinimizeOthers(int pid)
    {
        var minimized = new List<IntPtr>();
        EnumWindows((hwnd, _) =>
        {
            uint owner;
            GetWindowThreadProcessId(hwnd, out owner);
            if (owner == (uint)pid || !IsWindowVisible(hwnd)) return true;
            ShowWindow(hwnd, SW_MINIMIZE);
            minimized.Add(hwnd);
            return true;
        }, IntPtr.Zero);
        return minimized.ToArray();
    }

    public static void Restore(IntPtr[] handles)
    {
        foreach (IntPtr hwnd in handles) ShowWindow(hwnd, SW_RESTORE);
    }

    public static void Focus(IntPtr hwnd) { SetForegroundWindow(hwnd); }
    public static void Char(IntPtr hwnd, char value) { PostMessage(hwnd, WM_CHAR, new IntPtr(value), IntPtr.Zero); }
    public static void Key(IntPtr hwnd, int virtualKey) { PostMessage(hwnd, WM_KEYDOWN, new IntPtr(virtualKey), IntPtr.Zero); }
}
'@
}

function Get-WallpaperPath {
    try {
        $path = Get-ItemPropertyValue -LiteralPath 'HKCU:\Control Panel\Desktop' -Name 'Wallpaper' -ErrorAction Stop
        if ($path -and (Test-Path -LiteralPath $path)) { return [string]$path }
    } catch {
    }
    return ''
}

function New-Background([int]$width, [int]$height) {
    $bitmap = [System.Drawing.Bitmap]::new($width, $height)
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    try {
        $graphics.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
        $wallpaper = Get-WallpaperPath
        if ($wallpaper) {
            $image = [System.Drawing.Image]::FromFile($wallpaper)
            try {
                $graphics.DrawImage($image, 0, 0, $width, $height)
            } finally {
                $image.Dispose()
            }
        } else {
            $brush = [System.Drawing.Drawing2D.LinearGradientBrush]::new(
                [System.Drawing.Rectangle]::new(0, 0, $width, $height),
                [System.Drawing.Color]::FromArgb(20, 22, 34),
                [System.Drawing.Color]::FromArgb(48, 32, 62),
                [System.Drawing.Drawing2D.LinearGradientMode]::Vertical)
            try { $graphics.FillRectangle($brush, 0, 0, $width, $height) } finally { $brush.Dispose() }
        }
        $overlay = [System.Drawing.SolidBrush]::new([System.Drawing.Color]::FromArgb(110, 10, 12, 18))
        try { $graphics.FillRectangle($overlay, 0, 0, $width, $height) } finally { $overlay.Dispose() }
    } finally {
        $graphics.Dispose()
    }
    return $bitmap
}

function Add-RoundedPath([System.Drawing.Drawing2D.GraphicsPath]$path, [System.Drawing.Rectangle]$rect, [float]$radius) {
    $diameter = $radius * 2
    $path.AddArc($rect.Left, $rect.Top, $diameter, $diameter, 180, 90)
    $path.AddArc($rect.Right - $diameter, $rect.Top, $diameter, $diameter, 270, 90)
    $path.AddArc($rect.Right - $diameter, $rect.Bottom - $diameter, $diameter, $diameter, 0, 90)
    $path.AddArc($rect.Left, $rect.Bottom - $diameter, $diameter, $diameter, 90, 90)
    $path.CloseFigure()
}

function Save-Composite([System.Drawing.Bitmap]$background, [System.Drawing.Bitmap]$popup, [int]$x, [int]$y, [string]$path) {
    $frame = [System.Drawing.Bitmap]$background.Clone()
    $graphics = [System.Drawing.Graphics]::FromImage($frame)
    try {
        $graphics.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
        $graphics.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
        $target = [System.Drawing.Rectangle]::new($x, $y, $popup.Width, $popup.Height)
        for ($i = 8; $i -ge 1; $i--) {
            $spread = $i * 3
            $shadowRect = [System.Drawing.Rectangle]::new(
                $target.Left - $spread, $target.Top - $spread + 4,
                $target.Width + 2 * $spread, $target.Height + 2 * $spread)
            $shadowPath = [System.Drawing.Drawing2D.GraphicsPath]::new()
            try {
                Add-RoundedPath $shadowPath $shadowRect ([float](16 * $Scale))
                $alpha = [int](7 + (8 - $i) * 5)
                $brush = [System.Drawing.SolidBrush]::new([System.Drawing.Color]::FromArgb($alpha, 0, 0, 0))
                try { $graphics.FillPath($brush, $shadowPath) } finally { $brush.Dispose() }
            } finally {
                $shadowPath.Dispose()
            }
        }
        $graphics.DrawImage($popup, $target, 0, 0, $popup.Width, $popup.Height, [System.Drawing.GraphicsUnit]::Pixel)
        $frame.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
    } finally {
        $graphics.Dispose()
        $frame.Dispose()
    }
}

function Get-PopupBitmap([IntPtr]$hwnd, [int]$scale) {
    $bounds = [TapirCapture]::Bounds($hwnd)
    $width = $bounds.Right - $bounds.Left
    $height = $bounds.Bottom - $bounds.Top
    if ($width -le 0 -or $height -le 0) { throw "Invalid popup bounds: $width x $height" }
    $raw = [System.Drawing.Bitmap]::new($width, $height)
    $graphics = [System.Drawing.Graphics]::FromImage($raw)
    try {
        $graphics.CopyFromScreen($bounds.Left, $bounds.Top, 0, 0, [System.Drawing.Size]::new($width, $height))
    } finally {
        $graphics.Dispose()
    }
    $scaled = [System.Drawing.Bitmap]::new($width * $scale, $height * $scale)
    $scaledGraphics = [System.Drawing.Graphics]::FromImage($scaled)
    try {
        $scaledGraphics.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
        $scaledGraphics.DrawImage($raw, 0, 0, $scaled.Width, $scaled.Height)
    } finally {
        $scaledGraphics.Dispose()
        $raw.Dispose()
    }
    return $scaled
}

function Wait-ForPopup([System.Diagnostics.Process]$process, [int]$timeoutMs = 8000) {
    $deadline = [DateTime]::UtcNow.AddMilliseconds($timeoutMs)
    while ([DateTime]::UtcNow -lt $deadline) {
        if ($process.HasExited) { throw "Demo process exited before showing a window: $($process.ExitCode)" }
        $hwnd = [TapirCapture]::FindPopup($process.Id)
        if ($hwnd -ne [IntPtr]::Zero) { return $hwnd }
        Start-Sleep -Milliseconds 50
    }
    throw 'Timed out waiting for the popup window'
}

function Start-Demo([string]$query, [string]$mode = 'apps') {
    $arguments = @('--demo', "--demo-query=$query")
    if ($mode) { $arguments += "--demo-mode=$mode" }
    if ($DemoConfig) { $arguments += "--demo-config=$DemoConfig" }
    if ($HighContrast) { $arguments += "--demo-high-contrast" }
    $process = Start-Process -FilePath $Exe -ArgumentList $arguments -PassThru
    try {
        $hwnd = Wait-ForPopup $process
        $minimized = @([TapirCapture]::MinimizeOthers($process.Id))
        foreach ($handle in $minimized) {
            if (-not ($script:Minimized -contains $handle)) {
                $script:Minimized += $handle
            }
        }
        [TapirCapture]::Focus($hwnd) | Out-Null
        Start-Sleep -Milliseconds 450
        return [pscustomobject]@{ Process = $process; Hwnd = $hwnd }
    } catch {
        if (-not $process.HasExited) { Stop-Process -Id $process.Id -Force }
        throw
    }
}

function Stop-Demo($session) {
    if ($session -and $session.Process -and -not $session.Process.HasExited) {
        Stop-Process -Id $session.Process.Id -Force
    }
}

function Save-Still([System.Drawing.Bitmap]$background, [string]$query, [string]$mode, [string]$path, [switch]$SendTab) {
    $session = $null
    try {
        $session = Start-Demo $query $mode
        if ($SendTab) { [TapirCapture]::Key($session.Hwnd, 0x09) | Out-Null; Start-Sleep -Milliseconds 350 }
        [TapirCapture]::Focus($session.Hwnd) | Out-Null
        $popup = Get-PopupBitmap $session.Hwnd $Scale
        try {
            $x = [int](($background.Width - $popup.Width) / 2)
            $y = 48 * $Scale
            Save-Composite $background $popup $x $y $path
        } finally {
            $popup.Dispose()
        }
    } finally {
        Stop-Demo $session
    }
}

function New-Hero([System.Drawing.Bitmap]$background, [string]$heroPath, [string]$framesDir) {
    $session = $null
    try {
        $session = Start-Demo '' 'apps'
        New-Item -ItemType Directory -Force -Path $framesDir | Out-Null
        Get-ChildItem -LiteralPath $framesDir -Filter 'frame_*.png' -ErrorAction SilentlyContinue | Remove-Item -Force
        $total = [int][Math]::Ceiling($DurationSeconds * $Fps)
        $frameInterval = 1000.0 / $Fps
        $watch = [System.Diagnostics.Stopwatch]::StartNew()
        $typed = 0
        $enterSent = $false
        $query = 'co'
        for ($frame = 1; $frame -le $total; $frame++) {
            $elapsed = $watch.Elapsed.TotalSeconds
            $nextType = [int](($elapsed - 0.35) / 0.28)
            while ($typed -lt $query.Length -and $nextType -gt $typed) {
                [TapirCapture]::Char($session.Hwnd, $query[$typed]) | Out-Null
                $typed++
            }
            if (-not $enterSent -and $elapsed -ge 4.6) {
                [TapirCapture]::Key($session.Hwnd, 0x0D) | Out-Null
                $enterSent = $true
            }
            [TapirCapture]::Focus($session.Hwnd) | Out-Null
            $popup = Get-PopupBitmap $session.Hwnd $Scale
            try {
                $x = [int](($background.Width - $popup.Width) / 2)
                $y = 48 * $Scale
                Save-Composite $background $popup $x $y (Join-Path $framesDir ('frame_{0:D4}.png' -f $frame))
            } finally {
                $popup.Dispose()
            }
            $targetMs = $frame * $frameInterval
            $remaining = $targetMs - $watch.Elapsed.TotalMilliseconds
            if ($remaining -gt 0) { Start-Sleep -Milliseconds ([int]$remaining) }
        }
        $pattern = Join-Path $framesDir 'frame_%04d.png'
        & ffmpeg -y -framerate $Fps -i $pattern -filter_complex 'split[a][b];[a]palettegen=stats_mode=diff[p];[b][p]paletteuse=dither=sierra2_4a' -loop 0 $heroPath
        if ($LASTEXITCODE -ne 0) { throw "ffmpeg failed with exit code $LASTEXITCODE" }
    } finally {
        Stop-Demo $session
    }
}

if (-not (Test-Path -LiteralPath $Exe)) { throw "Executable not found: $Exe" }
if ($DemoConfig -and -not (Test-Path -LiteralPath $DemoConfig -PathType Leaf)) {
    throw "Demo config fixture not found: $DemoConfig"
}
if ($DemoConfig) { $DemoConfig = (Resolve-Path -LiteralPath $DemoConfig).ProviderPath }
if (-not $SkipHero) {
    $ffmpeg = Get-Command ffmpeg -ErrorAction SilentlyContinue
    if (-not $ffmpeg) { throw 'ffmpeg is required to encode the hero GIF' }
}

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$shotsDir = Join-Path $OutDir 'screenshots'
New-Item -ItemType Directory -Force -Path $shotsDir | Out-Null

$script:Minimized = @()
$background = New-Background (1600 * $Scale) (620 * $Scale)
try {
    Save-Still $background 'co' 'apps' (Join-Path $shotsDir 'apps-code.png')
    Save-Still $background 'chr' 'apps' (Join-Path $shotsDir 'apps-chr.png')
    Save-Still $background '' 'clipboard' (Join-Path $shotsDir 'clipboard.png')
    # Compact mode hides the list for an empty Apps query, so the Recent group
    # only shows in the expanded variant.
    Save-Still $background '' 'apps-expanded' (Join-Path $shotsDir 'apps-recent.png')
    Save-Still $background '' 'apps' (Join-Path $shotsDir 'apps-compact.png')
    if (-not $SkipHero) {
        $framesDir = Join-Path $PSScriptRoot '..\build\capture-frames'
        New-Hero $background (Join-Path $OutDir 'hero.gif') $framesDir
        if (-not $KeepFrames) {
            Remove-Item -LiteralPath $framesDir -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
} finally {
    $background.Dispose()
    if ($script:Minimized.Count -gt 0) { [TapirCapture]::Restore([IntPtr[]]$script:Minimized) }
}
