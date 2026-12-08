# Shared plumbing for tapir probe scripts. Dot-source this file; it defines
# functions only and runs nothing at load.

function Get-TapirProbeReferences {
    Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes, Accessibility
    $references = New-Object System.Collections.Generic.List[string]
    $refDir = Join-Path $PSHOME 'ref'
    if (Test-Path -LiteralPath $refDir) {
        foreach ($dll in Get-ChildItem -LiteralPath $refDir -Filter '*.dll' -File) {
            $references.Add($dll.FullName)
        }
    } else {
        $references.Add('UIAutomationClient')
        $references.Add('UIAutomationTypes')
        $references.Add('Accessibility')
    }
    $references.Add([System.Windows.Automation.AutomationElement].Assembly.Location)
    $references.Add([System.Windows.Automation.AutomationPattern].Assembly.Location)
    $references.Add([Accessibility.IAccessible].Assembly.Location)
    return @($references | Where-Object { $_ } | Select-Object -Unique)
}

function Initialize-TapirProbeLib {
    if ('TapirProbeLib' -as [type]) { return }

    Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes, Accessibility
    Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
using Accessibility;

public static class TapirProbeLib
{
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr hwnd, uint msg, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumWindowsProc cb, IntPtr lParam);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr hwnd, StringBuilder name, int max);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr hwnd);
    [DllImport("user32.dll")] static extern void keybd_event(byte key, byte scan, uint flags, UIntPtr extra);
    [DllImport("oleacc.dll")] static extern int AccessibleObjectFromWindow(IntPtr hwnd, uint dwId, ref Guid riid,
        [MarshalAs(UnmanagedType.Interface)] out object ppvObject);

    delegate bool EnumWindowsProc(IntPtr hwnd, IntPtr lParam);

    static readonly Guid IID_IAccessible = new Guid("618736E0-3C3D-11CF-810C-00AA00389B71");
    const uint OBJID_CLIENT = 0xFFFFFFFC;
    const byte VK_MENU = 0x12;             // synthetic Alt tap before SetForegroundWindow
    const uint KEYEVENTF_KEYUP = 0x0002;

    public static IntPtr FindTapirWindow(int processId, string className, bool requireVisible)
    {
        IntPtr found = IntPtr.Zero;
        EnumWindows((hwnd, _) =>
        {
            uint pid; GetWindowThreadProcessId(hwnd, out pid);
            if (pid != (uint)processId) return true;
            if (requireVisible && !IsWindowVisible(hwnd)) return true;
            var name = new StringBuilder(256); GetClassNameW(hwnd, name, name.Capacity);
            if (name.ToString() == className) { found = hwnd; return false; }
            return true;
        }, IntPtr.Zero);
        return found;
    }

    public static bool PostTapirMessage(IntPtr hwnd, uint msg, IntPtr wParam, IntPtr lParam)
    {
        return PostMessage(hwnd, msg, wParam, lParam);
    }

    public static void KeybdEvent(byte key, byte scan, uint flags, UIntPtr extra)
    {
        keybd_event(key, scan, flags, extra);
    }

    public static void SyntheticAltTap()
    {
        keybd_event(VK_MENU, 0, 0, UIntPtr.Zero);
        keybd_event(VK_MENU, 0, KEYEVENTF_KEYUP, UIntPtr.Zero);
    }

    public static bool SetForeground(IntPtr hwnd, bool syntheticAltTap)
    {
        if (syntheticAltTap) SyntheticAltTap();
        return SetForegroundWindow(hwnd);
    }

    public static List<string> MsaaLines(IntPtr hwnd)
    {
        var lines = new List<string>();
        object raw = null; var iid = IID_IAccessible;
        int hr = AccessibleObjectFromWindow(hwnd, OBJID_CLIENT, ref iid, out raw);
        var acc = raw as IAccessible;
        if (acc == null) { lines.Add("MSAA client object unavailable hr=0x" + hr.ToString("X8")); return lines; }
        lines.Add("MSAA self '" + acc.get_accName(0) + "' role=" + acc.get_accRole(0) + " children=" + acc.accChildCount);
        for (int i = 1; i <= acc.accChildCount; i++)
        {
            try
            {
                object childRaw = acc.get_accChild(i);
                var child = childRaw as IAccessible;
                if (child == null) { lines.Add("  " + i + " <not an IAccessible child>"); continue; }
                lines.Add("  " + i + " '" + child.get_accName(0) + "' role=" + child.get_accRole(0) +
                     " state=0x" + Convert.ToInt32(child.get_accState(0)).ToString("X") +
                     " simpleChildren=" + child.accChildCount);
                int simpleCount = child.accChildCount;
                int print = Math.Min(simpleCount, 8);
                for (int j = 1; j <= print; j++)
                {
                    try
                    {
                        lines.Add("      simple " + j + " '" + child.get_accName(j) +
                            "' role=" + child.get_accRole(j) +
                            " state=0x" + Convert.ToInt32(child.get_accState(j)).ToString("X"));
                    }
                    catch (Exception ex) { lines.Add("      simple " + j + " unreadable " + ex.Message); }
                }
            }
            catch (Exception ex) { lines.Add("  " + i + " unreadable " + ex.Message); }
        }
        return lines;
    }
}
'@ -ReferencedAssemblies (Get-TapirProbeReferences) -IgnoreWarnings -WarningAction SilentlyContinue
}

function Find-TapirWindow {
    # Find the first visible (unless -RequireVisible:$false) window of class
    # -ClassName owned by process -ProcessId. Returns [IntPtr]::Zero when none.
    param(
        [Parameter(Mandatory = $true)][int]$ProcessId,
        [string]$ClassName = 'tapir',
        [bool]$RequireVisible = $true
    )
    Initialize-TapirProbeLib
    return [TapirProbeLib]::FindTapirWindow($ProcessId, $ClassName, $RequireVisible)
}

function Post-TapirMessage {
    param(
        [Parameter(Mandatory = $true)][IntPtr]$Hwnd,
        [Parameter(Mandatory = $true)][uint32]$Message,
        [IntPtr]$WParam = [IntPtr]::Zero,
        [IntPtr]$LParam = [IntPtr]::Zero
    )
    Initialize-TapirProbeLib
    return [TapirProbeLib]::PostTapirMessage($Hwnd, $Message, $WParam, $LParam)
}

function Set-TapirForegroundWindow {
    # SetForegroundWindow, optionally preceded by a synthetic Alt tap (the
    # documented workaround for Windows' foreground-lock restriction).
    param(
        [Parameter(Mandatory = $true)][IntPtr]$Hwnd,
        [switch]$SyntheticAltTap
    )
    Initialize-TapirProbeLib
    return [TapirProbeLib]::SetForeground($Hwnd, [bool]$SyntheticAltTap)
}

function Send-TapirSyntheticAltTap {
    Initialize-TapirProbeLib
    [TapirProbeLib]::SyntheticAltTap()
}

function Send-TapirKeybdEvent {
    param(
        [Parameter(Mandatory = $true)][byte]$Key,
        [byte]$Scan = 0,
        [uint32]$Flags = 0
    )
    Initialize-TapirProbeLib
    [TapirProbeLib]::KeybdEvent($Key, $Scan, $Flags, [UIntPtr]::Zero)
}

function Get-UiaChildren {
    param([Parameter(Mandatory = $true)][System.Windows.Automation.AutomationElement]$Element)
    Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
    $walker = [System.Windows.Automation.TreeWalker]::RawViewWalker
    $list = New-Object System.Collections.Generic.List[System.Windows.Automation.AutomationElement]
    $child = $walker.GetFirstChild($Element)
    while ($child -ne $null) {
        $list.Add($child)
        $child = $walker.GetNextSibling($child)
    }
    return $list.ToArray()
}

function Get-UiaControlType {
    param([Parameter(Mandatory = $true)][System.Windows.Automation.AutomationElement]$Element)
    try { return $Element.Current.ControlType.ProgrammaticName.Replace('ControlType.', '') }
    catch { return '<unreadable>' }
}

function Get-UiaName {
    param([Parameter(Mandatory = $true)][System.Windows.Automation.AutomationElement]$Element)
    try { return $Element.Current.Name } catch { return '<unreadable>' }
}

function Test-UiaPattern {
    param(
        [Parameter(Mandatory = $true)][System.Windows.Automation.AutomationElement]$Element,
        [Parameter(Mandatory = $true)][System.Windows.Automation.AutomationPattern]$Pattern
    )
    $ignored = $null
    return $Element.TryGetCurrentPattern($Pattern, [ref]$ignored)
}

function Get-UiaPatternList {
    param([Parameter(Mandatory = $true)][System.Windows.Automation.AutomationElement]$Element)
    Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
    $names = New-Object System.Collections.Generic.List[string]
    if (Test-UiaPattern $Element ([System.Windows.Automation.ValuePattern]::Pattern)) { $names.Add('Value') }
    if (Test-UiaPattern $Element ([System.Windows.Automation.InvokePattern]::Pattern)) { $names.Add('Invoke') }
    if (Test-UiaPattern $Element ([System.Windows.Automation.SelectionItemPattern]::Pattern)) { $names.Add('SelectionItem') }
    if (Test-UiaPattern $Element ([System.Windows.Automation.SelectionPattern]::Pattern)) { $names.Add('Selection') }
    if (Test-UiaPattern $Element ([System.Windows.Automation.ExpandCollapsePattern]::Pattern)) { $names.Add('ExpandCollapse') }
    return ($names -join ',')
}

function Find-UiaChild {
    param(
        [Parameter(Mandatory = $true)][System.Windows.Automation.AutomationElement]$Parent,
        [Parameter(Mandatory = $true)][string]$TypeName
    )
    foreach ($child in Get-UiaChildren $Parent) {
        if ((Get-UiaControlType $child) -eq $TypeName) { return $child }
    }
    return $null
}

function Get-UiaChildrenOfType {
    param(
        [Parameter(Mandatory = $true)][System.Windows.Automation.AutomationElement]$Parent,
        [Parameter(Mandatory = $true)][string]$TypeName
    )
    $list = New-Object System.Collections.Generic.List[System.Windows.Automation.AutomationElement]
    foreach ($child in Get-UiaChildren $Parent) {
        if ((Get-UiaControlType $child) -eq $TypeName) { $list.Add($child) }
    }
    return $list.ToArray()
}

function Dump-UiaTree {
    param(
        [Parameter(Mandatory = $true)][System.Windows.Automation.AutomationElement]$Element,
        [int]$Depth = 0,
        [int]$MaxDepth = 4
    )
    if ($Depth -gt $MaxDepth) { return }
    $indent = [string]::new(' ', $Depth * 2)
    $line = $indent + (Get-UiaControlType $Element) + " '" + (Get-UiaName $Element) + "'  [" + (Get-UiaPatternList $Element) + ']'
    $line
    foreach ($child in Get-UiaChildren $Element) { Dump-UiaTree -Element $child -Depth ($Depth + 1) -MaxDepth $MaxDepth }
}

function Dump-MsaaTree {
    param([Parameter(Mandatory = $true)][IntPtr]$Hwnd)
    Initialize-TapirProbeLib
    return [TapirProbeLib]::MsaaLines($Hwnd)
}
