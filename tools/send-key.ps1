param(
    [Parameter(Mandatory = $true)][int]$ProcessId,
    [byte]$Key = 0x4B,
    [switch]$Ctrl,
    [string]$Screenshot
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

if (-not ('TapirKeyChord' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;

public static class TapirKeyChord
{
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc callback, IntPtr lParam);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr hwnd, StringBuilder name, int max);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr hwnd);
    [DllImport("user32.dll")] static extern bool PostMessage(IntPtr hwnd, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")] static extern void keybd_event(byte key, byte scan, uint flags, UIntPtr extra);
    [DllImport("dwmapi.dll")] static extern int DwmGetWindowAttribute(IntPtr hwnd, int attribute, out RECT rect, int size);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr hwnd, out RECT rect);

    delegate bool EnumProc(IntPtr hwnd, IntPtr lParam);
    const uint WM_KEYDOWN = 0x0100;
    const uint WM_KEYUP = 0x0101;
    const uint KEYEVENTF_KEYUP = 0x0002;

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
        if (DwmGetWindowAttribute(hwnd, 9, out rect, Marshal.SizeOf(typeof(RECT))) != 0)
            GetWindowRect(hwnd, out rect);
        return rect;
    }

    public static void Send(IntPtr hwnd, byte key, bool ctrl)
    {
        SetForegroundWindow(hwnd);
        System.Threading.Thread.Sleep(300);
        if (ctrl) keybd_event(0x11, 0, 0, UIntPtr.Zero);
        System.Threading.Thread.Sleep(80);
        PostMessage(hwnd, WM_KEYDOWN, new IntPtr(key), IntPtr.Zero);
        System.Threading.Thread.Sleep(80);
        PostMessage(hwnd, WM_KEYUP, new IntPtr(key), IntPtr.Zero);
        if (ctrl) keybd_event(0x11, 0, KEYEVENTF_KEYUP, UIntPtr.Zero);
    }

}
'@
}

$deadline = [DateTime]::UtcNow.AddSeconds(8)
$hwnd = [IntPtr]::Zero
while ([DateTime]::UtcNow -lt $deadline) {
    $hwnd = [TapirKeyChord]::FindPopup($ProcessId)
    if ($hwnd -ne [IntPtr]::Zero) { break }
    Start-Sleep -Milliseconds 50
}
if ($hwnd -eq [IntPtr]::Zero) { throw "No visible tapir popup for PID $ProcessId" }

[TapirKeyChord]::Send($hwnd, $Key, [bool]$Ctrl)
if ($Screenshot) {
    $parent = Split-Path -Parent $Screenshot
    if ($parent -and -not (Test-Path -LiteralPath $parent)) { New-Item -ItemType Directory -Path $parent -Force | Out-Null }
    $bounds = [TapirKeyChord]::Bounds($hwnd)
    $width = $bounds.Right - $bounds.Left
    $height = $bounds.Bottom - $bounds.Top
    $bitmap = [System.Drawing.Bitmap]::new($width, $height)
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    try { $graphics.CopyFromScreen($bounds.Left, $bounds.Top, 0, 0, [System.Drawing.Size]::new($width, $height)) }
    finally { $graphics.Dispose() }
    $bitmap.Save($Screenshot, [System.Drawing.Imaging.ImageFormat]::Png)
    $bitmap.Dispose()
    Write-Output "SCREENSHOT=$Screenshot"
}
Write-Output "KEY_SENT pid=$ProcessId key=0x$('{0:X2}' -f $Key) ctrl=$([bool]$Ctrl)"
exit 0
