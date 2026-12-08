param(
    [string]$Exe = (Join-Path $PSScriptRoot '..\build\Release\tapir.exe'),
    [string]$Log = (Join-Path $PSScriptRoot '..\build\probe-uia.log')
)

. (Join-Path $PSScriptRoot 'probe-lib.ps1')

# Verifies the popup's UI Automation tree (docs/research/uia-search-menu.md §8).
#
# The popup has no child HWNDs, so the whole UI is one custom provider tree
# reached through WM_GETOBJECT. This script asserts the shape UIA sees:
#
#   Pane "tapir"
#   +- Edit            (Value pattern, keyboard focusable)
#   +- List            (ListItem children: SelectionItem + Invoke)
#   +- Menu "More actions" (4 MenuItem children: Invoke, no ExpandCollapse)
#
# and that MenuOpened / MenuClosed events reach a UIA client. It also re-reads
# the same window as legacy MSAA (AccessibleObjectFromWindow OBJID_CLIENT) so a
# regression in the old surface shows up next to the new one.
#
# Exit code 0 means every assertion held. Any failure prints "FAIL <check>".

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes, Accessibility

Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows.Automation;
using Accessibility;

public static class ProbeUia
{
    public static readonly List<string> Log = new List<string>();
    static readonly object Gate = new object();
    public static int Failures = 0;
    public static int MenuOpenedCount = 0;
    public static int MenuClosedCount = 0;
    public static string MenuOpenedSource = "";
    public static string MenuClosedSource = "";

    [DllImport("oleacc.dll")] static extern int AccessibleObjectFromWindow(IntPtr hwnd, uint dwId, ref Guid riid,
        [MarshalAs(UnmanagedType.Interface)] out object ppvObject);

    static readonly Guid IID_IAccessible = new Guid("618736E0-3C3D-11CF-810C-00AA00389B71");
    const uint OBJID_CLIENT = 0xFFFFFFFC;

    // Demo-only triggers in src/window.cpp; they are no-ops outside --demo.
    const uint WM_APP_MENU_OPEN = 0x8000 + 41;
    const uint WM_APP_MENU_CLOSE = 0x8000 + 42;

    public static void Note(string line) { lock (Gate) { Log.Add(line); } }

    public static void Check(string name, bool ok, string detail)
    {
        if (ok) { Note("PASS " + name + (detail == null || detail.Length == 0 ? "" : "  (" + detail + ")")); }
        else { Interlocked.Increment(ref Failures); Note("FAIL " + name + (detail == null || detail.Length == 0 ? "" : "  (" + detail + ")")); }
    }

    public static string Name(AutomationElement el)
    {
        try { return el.Current.Name; }
        catch { return "<unreadable>"; }
    }

    // ---- event capture ----------------------------------------------------

    public static void OnMenuOpened(object s, AutomationEventArgs e) { Interlocked.Increment(ref MenuOpenedCount); MenuOpenedSource = Name(s as AutomationElement); Note("EVENT MenuOpened '" + MenuOpenedSource + "'"); }
    public static void OnMenuClosed(object s, AutomationEventArgs e) { Interlocked.Increment(ref MenuClosedCount); MenuClosedSource = Name(s as AutomationElement); Note("EVENT MenuClosed '" + MenuClosedSource + "'"); }

    public static void Attach(AutomationElement root)
    {
        Automation.AddAutomationEventHandler(AutomationElementIdentifiers.MenuOpenedEvent, root, TreeScope.Subtree, OnMenuOpened);
        Automation.AddAutomationEventHandler(AutomationElementIdentifiers.MenuClosedEvent, root, TreeScope.Subtree, OnMenuClosed);
        Note("event handlers attached (MenuOpened, MenuClosed, subtree)");
    }

    public static void Detach() { Automation.RemoveAllEventHandlers(); }

    // ---- legacy MSAA -----------------------------------------------------

    public static void Msaa(IntPtr hwnd)
    {
        object raw = null; var iid = IID_IAccessible;
        int hr = AccessibleObjectFromWindow(hwnd, OBJID_CLIENT, ref iid, out raw);
        var acc = raw as IAccessible;
        if (acc == null) { Check("msaa client object", false, "hr=0x" + hr.ToString("X8")); return; }
        Check("msaa client object", true, "hr=0x" + hr.ToString("X8"));
        Note("MSAA self '" + acc.get_accName(0) + "' role=" + acc.get_accRole(0) + " children=" + acc.accChildCount);
        Check("msaa root role is ROLE_SYSTEM_PANE(16)", Convert.ToInt32(acc.get_accRole(0)) == 16,
              "role=" + acc.get_accRole(0));
        for (int i = 1; i <= acc.accChildCount; i++)
        {
            try
            {
                object childRaw = acc.get_accChild(i);
                var child = childRaw as IAccessible;
                if (child == null) { Note("  " + i + " <not an IAccessible child>"); continue; }
                Note("  " + i + " '" + child.get_accName(0) + "' role=" + child.get_accRole(0) +
                     " state=0x" + Convert.ToInt32(child.get_accState(0)).ToString("X") +
                     " simpleChildren=" + child.accChildCount);
                int simpleCount = child.accChildCount;
                int print = Math.Min(simpleCount, 8);
                for (int j = 1; j <= print; j++)
                {
                    try
                    {
                        Note("      simple " + j + " '" + child.get_accName(j) +
                             "' role=" + child.get_accRole(j) +
                             " state=0x" + Convert.ToInt32(child.get_accState(j)).ToString("X"));
                    }
                    catch (Exception ex) { Note("      simple " + j + " unreadable " + ex.Message); }
                }
            }
            catch (Exception ex) { Note("  " + i + " unreadable " + ex.Message); }
        }
    }
}
'@ -ReferencedAssemblies (Get-TapirProbeReferences) -IgnoreWarnings -WarningAction SilentlyContinue

$proc = $null
try {
    # A non-empty query puts rows in the list; the menu needs a selected row.
    $proc = Start-Process -FilePath $Exe -ArgumentList '--demo', '--demo-query=co' -PassThru
    $hwnd = [IntPtr]::Zero
    for ($i = 0; $i -lt 60 -and $hwnd -eq [IntPtr]::Zero; $i++) {
        Start-Sleep -Milliseconds 100
        $hwnd = (Find-TapirWindow -ProcessId $proc.Id)
    }
    if ($hwnd -eq [IntPtr]::Zero) { throw 'tapir window not found' }
    [ProbeUia]::Note("started pid=$($proc.Id) hwnd=0x" + $hwnd.ToInt64().ToString('X'))

    $window = [System.Windows.Automation.AutomationElement]::FromHandle($hwnd)
    [ProbeUia]::Attach($window)
    Start-Sleep -Milliseconds 400

    # ---- shape: Pane root -------------------------------------------------
    # AutomationElement.FromHandle returns the window's own provider root;
    # only look at children if this window is a wrapper Pane.
    $pane = $null
    if ((Get-UiaControlType $window) -eq 'Pane' -and (Get-UiaName $window) -eq 'tapir') {
        $pane = $window
    } else {
        $pane = (Find-UiaChild $window 'Pane')
    }
    [ProbeUia]::Check('uia root is Pane "tapir"',
        $pane -ne $null -and (Get-UiaControlType $pane) -eq 'Pane' -and (Get-UiaName $pane) -eq 'tapir',
        $(if ($pane -eq $null) { 'no Pane root' } else { "name='" + (Get-UiaName $pane) + "'" }))

    if ($pane -ne $null) {
        $kids = (Get-UiaChildren $pane)
        [ProbeUia]::Check('root exposes at least 2 children', $kids.Count -ge 2, "count=$($kids.Count)")

        # ---- Edit ---------------------------------------------------------
        $edit = (Find-UiaChild $pane 'Edit')
        $editOk = $edit -ne $null
        [ProbeUia]::Check('root has an Edit child', $editOk, $(if ($editOk) { "name='" + (Get-UiaName $edit) + "'" } else { 'missing' }))
        if ($editOk) {
            [ProbeUia]::Check('Edit supports Value pattern', (Test-UiaPattern $edit ([System.Windows.Automation.ValuePattern]::Pattern)), (Get-UiaPatternList $edit))
            $readOnly = $true; $value = ''
            try {
                $vp = [System.Windows.Automation.ValuePattern]$edit.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern)
                $readOnly = $vp.Current.IsReadOnly
                $value = $vp.Current.Value
            } catch { }
            [ProbeUia]::Check('Edit Value.IsReadOnly is false', -not $readOnly, "readOnly=$readOnly")
            [ProbeUia]::Check('Edit Value equals the demo query', $value -eq 'co', "value='" + $value + "'")
            $kbd = $false
            try { $kbd = $edit.Current.IsKeyboardFocusable } catch { }
            [ProbeUia]::Check('Edit is keyboard focusable', $kbd, "IsKeyboardFocusable=$kbd")
        }

        # ---- exactly one of List / Menu ------------------------------------
        $list = (Find-UiaChild $pane 'List')
        $menu = (Find-UiaChild $pane 'Menu')
        [ProbeUia]::Check('exactly one of List/Menu before Ctrl+K',
            ($list -ne $null) -xor ($menu -ne $null),
            "list=$($list -ne $null) menu=$($menu -ne $null)")

        if ($list -ne $null) {
            [ProbeUia]::Check('List is named "Search results"', (Get-UiaName $list) -eq 'Search results', "name='" + (Get-UiaName $list) + "'")
            $items = (Get-UiaChildrenOfType $list 'ListItem')
            [ProbeUia]::Check('List has ListItem children', $items.Count -gt 0, "count=$($items.Count)")
            if ($items.Count -gt 0) {
                $seen = 0
                $bad = ''
                foreach ($item in $items) {
                    $hasSel = (Test-UiaPattern $item ([System.Windows.Automation.SelectionItemPattern]::Pattern))
                    $hasInv = (Test-UiaPattern $item ([System.Windows.Automation.InvokePattern]::Pattern))
                    $seen++
                    if (-not $hasSel -or -not $hasInv) {
                        $bad += " [" + $seen + ":'" + (Get-UiaName $item) + "' " + (Get-UiaPatternList $item) + "]"
                    }
                }
                [ProbeUia]::Check("all $($items.Count) ListItems expose SelectionItem + Invoke", $bad.Length -eq 0, $bad.Trim())
                [ProbeUia]::Note("first ListItem name='" + (Get-UiaName $items[0]) + "'")
            }
        }

        # ---- open the menu and re-read -------------------------------------
        [ProbeUia]::Note('---- PostMessage WM_APP+41 (demo-only: open More actions) ----')
        Post-TapirMessage -Hwnd $hwnd -Message (0x8000 + 41) -WParam ([IntPtr]::Zero) -LParam ([IntPtr]::Zero) | Out-Null
        Start-Sleep -Milliseconds 900

        $menu = (Find-UiaChild $pane 'Menu')
        $menuOk = $menu -ne $null
        [ProbeUia]::Check('root has a Menu child while the menu is open', $menuOk, $(if ($menuOk) { "name='" + (Get-UiaName $menu) + "'" } else { 'missing' }))
        if ($menuOk) {
            [ProbeUia]::Check('Menu is named "More actions"', (Get-UiaName $menu) -eq 'More actions', "name='" + (Get-UiaName $menu) + "'")
            $menuItems = (Get-UiaChildrenOfType $menu 'MenuItem')
            [ProbeUia]::Check('Menu has 4 MenuItem children', $menuItems.Count -eq 4, "count=$($menuItems.Count)")
            $bad = ''
            foreach ($mi in $menuItems) {
                $inv = (Test-UiaPattern $mi ([System.Windows.Automation.InvokePattern]::Pattern))
                $exp = (Test-UiaPattern $mi ([System.Windows.Automation.ExpandCollapsePattern]::Pattern))
                $sel = (Test-UiaPattern $mi ([System.Windows.Automation.SelectionItemPattern]::Pattern))
                if (-not $inv) { $bad += " missing Invoke on '" + (Get-UiaName $mi) + "'" }
                if ($exp) { $bad += " unexpected ExpandCollapse on '" + (Get-UiaName $mi) + "'" }
                if ($sel) { $bad += " unexpected SelectionItem on '" + (Get-UiaName $mi) + "'" }
                [ProbeUia]::Note("  MenuItem '" + (Get-UiaName $mi) + "'  [" + (Get-UiaPatternList $mi) + "]")
            }
            [ProbeUia]::Check('every MenuItem has Invoke only (no ExpandCollapse, no SelectionItem)', $bad.Length -eq 0, $bad.Trim())
        }
        [ProbeUia]::Check('MenuOpened event fired', [ProbeUia]::MenuOpenedCount -gt 0, "count=$([ProbeUia]::MenuOpenedCount)")
[ProbeUia]::Check('MenuOpened source is the Menu element', [ProbeUia]::MenuOpenedSource -eq 'More actions', "source='$([ProbeUia]::MenuOpenedSource)'")

        [ProbeUia]::Note('---- tree while the menu is open ----')
        (Dump-UiaTree -Element $pane -Depth 0 | ForEach-Object { [ProbeUia]::Note($_) })

        [ProbeUia]::Note('---- PostMessage WM_APP+42 (demo-only: close More actions) ----')
        Post-TapirMessage -Hwnd $hwnd -Message (0x8000 + 42) -WParam ([IntPtr]::Zero) -LParam ([IntPtr]::Zero) | Out-Null
        Start-Sleep -Milliseconds 800
        $menuAfter = (Find-UiaChild $pane 'Menu')
        $listAfter = (Find-UiaChild $pane 'List')
        [ProbeUia]::Check('menu gone and List back after close',
            $menuAfter -eq $null -and $listAfter -ne $null,
            "menu=$($menuAfter -ne $null) list=$($listAfter -ne $null)")
        [ProbeUia]::Check('MenuClosed event fired', [ProbeUia]::MenuClosedCount -gt 0, "count=$([ProbeUia]::MenuClosedCount)")
[ProbeUia]::Check('MenuClosed source is the Menu element', [ProbeUia]::MenuClosedSource -eq 'More actions', "source='$([ProbeUia]::MenuClosedSource)'")

        [ProbeUia]::Note('---- legacy MSAA (OBJID_CLIENT) ----')
        [ProbeUia]::Msaa($hwnd)
    }
}
finally {
    try { [ProbeUia]::Detach() } catch { }
    if ($proc -ne $null -and -not $proc.HasExited) { $proc.Kill() }
    $lines = [ProbeUia]::Log
    $failed = [ProbeUia]::Failures
    $lines += "---- $failed failure(s) ----"
    $lines | Set-Content -Path $Log -Encoding UTF8
    $lines | ForEach-Object { $_ }
    if ($failed -ne 0) { exit 1 }
}
