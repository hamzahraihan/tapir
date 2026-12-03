# Exposing the search box and the More-actions menu to UI Automation

Evidence gathered 2026-12-03 from Microsoft Learn primary sources (UIA/MSAA reference and
control-type specifications). Every claim below links to the page that owns it; quotes are
verbatim. Anything derived from the code in `src/window.cpp` is marked **Code**. Anything that
is reasoning rather than a quoted spec is marked **Inference** and must be confirmed with the
tool named in §8 before it is treated as fact.

Resolves wayfinder ticket #45. Boundary inherited from the 2026-12-03 decision: expose the
search box and the More menu; the details pane and Settings stay out (ADR-0003 §1 stands for
those two).

## Bottom line

- The existing bridge is **MSAA only**: one `IAccessible` on `OBJID_CLIENT`, results as simple
  children. That model cannot express a search field *and* a list *and* a menu in one tree,
  because simple children cannot have children. The root must become a **Pane** with child
  objects.
- Grow the existing object with **`IAccessibleEx`**, not with a second, native UIA provider.
  Microsoft documents `IAccessibleEx` as the upgrade path for exactly this case, and names
  "duplicating much of the existing functionality of the `IAccessible` implementation" as the
  thing it avoids.
- Search box: **Edit control type, `Value` pattern**, `Text` pattern deferred. Under the MSAA
  proxy `ROLE_SYSTEM_TEXT` already maps to Edit and `get_accValue` to `Value`; there is no MSAA
  equivalent of `ITextProvider`, so `Text` is not reachable without extra work.
- More menu: **`Menu` + `MenuItem` with `Invoke`, no `ExpandCollapse`.** `Menu` requires no
  patterns at all, and MSAA's `EVENT_SYSTEM_MENUPOPUPSTART/END` are the *only* documented way an
  MSAA server can produce an audible "opened / closed" boundary for a transient custom menu.
- Two defects in today's bridge fall out of the mapping tables: `accDescription` is **not
  supported** by UIA at all (row subtitles are currently invisible), and `EVENT_OBJECT_REORDER`
  has **no UIA equivalent** (result-set changes currently produce no `StructureChanged`).
- The one thing the docs cannot settle is whether Narrator verbalises *selection* changes while
  focus stays in the edit box. §7 gives a recommended focus model plus a one-function fallback,
  and §8 makes that the acceptance gate.

## 1. What the current bridge gives UIA

The bridge (`src/window.cpp:1291-1607`) is a single `IAccessible` returned for `OBJID_CLIENT`
via `LresultFromObject`. **Code:** the popup client is `ROLE_SYSTEM_LIST`, each result is a
one-based simple child `ROLE_SYSTEM_LISTITEM`.

UIA never sees `IAccessible` directly. The core service translates it:

> "In UI Automation, a core service lies between the server (provider) and the client. The core
> service makes calls to the interfaces implemented by providers and provides additional
> services, such as generating unique run-time identifiers for UI elements."
> — [UI Automation and Active Accessibility](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-msaa)

That page's role→control-type table is the contract the bridge is written against:

| MSAA | UIA |
|---|---|
| `ROLE_SYSTEM_LIST` / `ROLE_SYSTEM_LISTITEM` | List / ListItem (the same table also lists DataGrid / DataItem for the same roles) |
| `ROLE_SYSTEM_TEXT` | **Edit** |
| `ROLE_SYSTEM_MENUPOPUP` | **Menu** |
| `ROLE_SYSTEM_MENUITEM` | **MenuItem** |
| `ROLE_SYSTEM_PANE` | **Pane** |

Two documented translations the current code gets wrong:

> "`get_accDescription` … **Not supported.** `accDescription` did not have a clear specification
> in Microsoft Active Accessibility, which resulted in servers placing different pieces of
> information in this property."
> — same page, States and Properties table

**Code:** `get_accDescription` returns the row subtitle and `get_accHelp` returns it again. Only
the `get_accHelp` copy survives the translation (`get_accHelp` → `UIA_HelpTextPropertyId`), so
the subtitle *is* reaching clients, by accident of duplication. Keep one, drop the other: a
`get_accDescription` implementation is dead weight, and its presence invites the belief that
descriptions are exposed.

> "`EVENT_OBJECT_REORDER` … Not consistently used in Microsoft Active Accessibility. **No
> directly corresponding event is defined in UI Automation.**"
> — same page, Events table

**Code:** `notifyStructureChanged` sends only `EVENT_OBJECT_REORDER`. **Inference:** today a UIA
client is never told that the result set changed; it learns about a new row only when a
`SELECTION`/`FOCUS` event arrives for a child id it has not seen. §6 fixes this with
`CREATE`/`SHOW`, the events that *do* map to `UIA_StructureChangedEventId`.

## 2. Search box: Edit, with `Value` (not `Text`)

**Role.** `ROLE_SYSTEM_TEXT` → Edit is the documented mapping, so the choice is already made by
the framework — the work is in the properties, not the type.

**Text vs Value.** The Edit specification is stricter than the summary table, and the two
conflict. The control-type page says:

> "All edit controls must support the Text control pattern because detailed information must
> always be available for assistive technology clients."
> — [Edit Control Type](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-supporteditcontroltype)

> "All edit controls that take a string must expose the Value control pattern."
> — same page

while the pattern matrix lists Edit as *must support: none*, with Text and Value merely
*conditional*:

> "| Edit | None | RangeValue, Text, Value | None |"
> — [Control Types and Their Supported Control Patterns](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-controlpatternmapping)

Decide by what the bridge can actually deliver. `Text` is a full text object model
(`DocumentRange`, `GetSelection`, `GetVisibleRanges`, `RangeFromChild`, `RangeFromPoint`, plus
`TextChanged` / `TextSelectionChanged`; [Text and TextRange Control Patterns](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-implementingtextandtextrange)).
The MSAA→UIA property table has no row that produces it: `get_accValue` maps only to
`UIA_ValueValuePropertyId` / `UIA_RangeValueValuePropertyId`. **Inference:** an MSAA-only
provider therefore yields an Edit with `Value` and no `Text`.

Microsoft treats that as the compatibility-first shape rather than a defect:

> "`IValueProvider` complements `ITextProvider` by providing a programmatic way to change the
> text. It also offers greater compatibility with assistive technology client applications,
> including those based on legacy technologies such as Microsoft Active Accessibility. When both
> control patterns are implemented, the TextChanged event … and AutomationPropertyChanged event
> … are equivalent for the Value property. **Both events must be supported.**"
> — [Value Control Pattern](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-implementingvalue)

So: **`Value` is the pattern to implement now; `Text` is a later increment** (via
`IRawElementProviderSimple` + `ITextProvider` on the field object, §4). Record the gap instead
of faking it.

**Properties that matter, with the rules that constrain them:**

| Property | Value | Rule |
|---|---|---|
| `Name` | `Search apps` / `Search clipboard` | "The **Name** property should never contain the textual contents of the edit control." (Edit page) |
| `Value` | the query string | `Value` pattern, `IsReadOnly = FALSE`; implement `SetValue` as `app.text.replace(...)` so Inspect's `Value.SetValue` action is not a lie |
| `HelpText` | placeholder while empty (`Search apps...`) | "If an edit control contains placeholder text (for example, a cue banner), the text should be used as the **HelpText** property" (Edit page) — this is `get_accHelp`, which the bridge already implements |
| `IsPassword` | `FALSE` | "Must be set to **TRUE** on edit controls that contain passwords" (Edit page) — the clipboard history itself must never be exposed as a password field, only the query box is exposed |
| `IsKeyboardFocusable` | `TRUE` | `STATE_SYSTEM_FOCUSABLE` (mapping table) |
| `AcceleratorKey` | none | `get_accKeyboardShortcut` → `UIA_AccessKeyPropertyId` / `UIA_AcceleratorKeyPropertyId` |
| `BoundingRectangle` | search row rect | `accLocation` |

`UIA_AutomationFocusChangedEventId` is a required event for the Edit type, so the field must be
the target of a focus event at least once per popup show (§6).

## 3. More menu: `Menu`/`MenuItem`, not a list with `Selection`

**Why Menu.** The items are commands that fire once and dismiss. `MenuItem` is specified for
that: "If the control executes a single action or command, implement `IInvokeProvider`"
([MenuItem Control Type](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-supportmenuitemcontroltype)),
and "The name of the menu item control is the text used to label it."

**Why not `List` + `Selection`.** `ListItem` is not optional about it — *must support:
`SelectionItem`* ([pattern matrix](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-controlpatternmapping)) —
and the container must follow:

> "If a control supports the List control type that supports selection, the control must
> implement the Selection control pattern when a selection state is maintained between the items
> contained in the control."
> — [List Control Type](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-supportlistcontroltype)

That is two extra patterns (`ISelectionProvider`, `ISelectionItemProvider`) and a false
statement to the user: "selected" implies a persisted choice, while the More menu is a cursor
over transient commands. The deciding argument is announcement, not semantics:

> "Menu controls must raise the **UIA_MenuOpenedEventId** event when they appear on the screen.
> The UIA_MenuOpenedEventId event will include the text of the control. The
> **UIA_MenuClosedEventId** event must be raised when a menu disappears from the screen."
> — [Menu Control Type](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-supportmenucontroltype)

A list has no "opened" event. Structure changes are the closest thing, and
`EVENT_OBJECT_REORDER` does not even reach UIA (§1). With a custom-drawn menu the boundary is
obtainable:

> "**EVENT_SYSTEM_MENUPOPUPSTART** … Servers send this event for custom menus, which are user
> interface elements that function as menus but are not created in the standard way."
> — [Event Constants](https://learn.microsoft.com/en-us/windows/win32/winauto/event-constants)

> "`EVENT_SYSTEM_MENUPOPUPSTART` | `UIA_MenuOpenedEventId`" / "`EVENT_SYSTEM_MENUPOPUPEND` |
> `UIA_MenuClosedEventId`"
> — [Events table, UI Automation and Active Accessibility](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-msaa)

**ExpandCollapse: not needed, and the ticket's framing should say so.** `Menu` requires no
patterns at all ("There are no required control patterns for the Menu control type"). For a menu
item, ExpandCollapse is conditional only "If the control can be expanded or collapsed" — i.e. for
a submenu, which tapir does not have. ExpandCollapse belongs to the element that *opens* a
popup (a Button or a MenuItem owning a submenu), and tapir has no such element: `Ctrl+K` is a
keyboard command with a painted keycap in the footer, not an interactive control. If the footer
keycap is ever exposed as a Button, *that* element gets ExpandCollapse
(`STATE_SYSTEM_HASPOPUP` → menu-item `ExpandCollapseExpandCollapseStatePropertyId`, mapping
table) and the menu still does not.

**Name.** `More actions` on the Menu node; `Ctrl+K` as its `get_accKeyboardShortcut`. Menu
"does not require a **Name** property to be set, or it could have the same name as the
associated control".

**Where it hangs.** "Menu controls should appear under the control that their information is
referring to. … Context menu controls are a special case. They may appear as children of the
desktop or of a top level application window." (Menu page). Keeping it as a child of the popup
pane is legal and keeps the whole popup one fragment.

**The filter box inside the menu.** The Menu type explicitly allows it — "A menu control can
contain other controls, such as edit controls and combo boxes, within its structure" — but tapir
reuses the *same* search row, geometrically outside the menu card. Keep the edit as a **sibling**
of the Menu (root: search, then either list or menu) rather than nesting it; the tree then stays
truthful about what is where.

## 4. Growing the handler without a second result-list implementation

`IAccessibleEx` is the documented mechanism:

> "This interface can be implemented on custom controls that also implement the IAccessible
> interface, to provide added support for UI Automation **without the cost of a full UI
> Automation provider implementation**."
> — [IAccessibleEx](https://learn.microsoft.com/en-us/windows/win32/api/uiautomationcore/nn-uiautomationcore-iaccessibleex)

> "The control developer could supply a complete UI Automation provider for the control, but this
> would mean **duplicating much of the existing functionality of the IAccessible implementation**:
> for example, navigation and common properties. Instead, the developer can continue to rely on
> IAccessible to supply this functionality, while adding support for control-specific properties
> through IRangeValueProvider."
> — [Adding UI Automation Functionality to Active Accessibility Servers](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-usingiaccessibleex)

The documented steps are exactly the four things tapir needs:

1. "Implement `IServiceProvider` on the accessible object so that the `IAccessibleEx` interface
   can be found on this or a separate object." (Clients "cannot rely on QueryInterface to obtain
   this interface"; they call `IServiceProvider::QueryService`.)
2. "Implement `IAccessibleEx` on the accessible object."
3. "Create distinct accessible objects for any Microsoft Active Accessibility child items, which
   in Microsoft Active Accessibility might have been represented by the `IAccessible` interface on
   the parent object (for example, list items)."
4. "Implement `IRawElementProviderSimple` on all the accessible objects" and "the appropriate
   control pattern interfaces on the accessible objects."

**Precondition, and it is the load-bearing one:** "the baseline Microsoft Active Accessibility
object hierarchy must contain no errors or inconsistencies (such as a child object whose parent
object does not list it as a child), and must not conflict with UI Automation specifications."
(same page). So the tree must be made correct *first*, then decorated.

### Recommended shape

```
Pane  "tapir"                        (ROLE_SYSTEM_PANE, was ROLE_SYSTEM_LIST)
├─ Edit "Search apps"                (ROLE_SYSTEM_TEXT, Value)
├─ List "Search results"             (ROLE_SYSTEM_LIST)      ── one of these two,
│  ├─ ListItem "Visual Studio Code"  (simple children, unchanged row code)   never both
│  └─ …
└─ Menu "More actions"               (ROLE_SYSTEM_MENUPOPUP)
   └─ MenuItem "Open"                (ROLE_SYSTEM_MENUITEM, Invoke)
```

Root role change is unavoidable: a List may not contain an Edit. "A list control must not have
items that have a hierarchical relationship other than being grouped together" (List page), and
the List's permitted children are "ListItem, DataItem, Group, ScrollBar" only. **Consequence for
ADR-0003:** "The popup client is `ROLE_SYSTEM_LIST`" must be amended, and any probe that assumes
`OBJID_CLIENT == the list` breaks.

### No duplication

One class, parameterised by node role — not one class per node kind:

```
enum class Node { Root, Search, Results, Row, Menu, MenuItem };
struct AccessibleNode : IAccessible, IAccessibleEx, IServiceProvider,
                        IRawElementProviderSimple {
    AppState& app; Node kind; std::size_t index;
};
```

Every `IAccessible` method body is the existing one, switched on `kind` at the two or three
points where `AccessibleRoot` currently tests `isSelfChild`. The row helpers
(`resultTitle`, `resultSubtitle`, `rowScreenRect`, `rowVisibleInViewport`, `selectResult`,
`activateSelected`) are reused verbatim; `AccessibleRoot` becomes `Node::Root`. The row branch
of `get_accName`/`get_accRole`/`get_accState`/`accLocation`/`accDoDefaultAction` is not
rewritten, only re-parented.

`get_accChild` returns a cached `AccessibleNode` for the child slots, and `get_accParent`
returns the parent node's `IAccessible`:

- Root children: `Search` (fixed slot 1) + `Results` or `Menu` (slot 2). Contiguous because MSAA
  child counts are `1..N`; the *meaning* of slot 2 changes with state, which is why runtime ids
  must not be derived from child ids (§5).
- `Results` children: rows as simple children, one-based — unchanged, and already documented in
  code as "one-based result indices, so a row keeps the same ID regardless of how many rows are
  scrolled into view".
- `Menu` children: `moreItems[0..moreCount)` as simple children.

`GetObjectForChild` is for simple children only, and the docs are explicit about the boundary:

> "*idChild* must represent an actual MSAA child element, **not an object that has its own
> IAccessible interface**."
> — [IAccessibleEx::GetObjectForChild](https://learn.microsoft.com/en-us/windows/win32/api/uiautomationcore/nf-uiautomationcore-iaccessibleex-getobjectforchild)

So: rows and menu items come from `Results`/`Menu`.`GetObjectForChild(idChild)`; the `Search`,
`Results` and `Menu` nodes are reached through `get_accChild` and expose `IAccessibleEx`
themselves. `GetIAccessiblePair` on each returns the parent `IAccessible` plus its own child id.
Cache the child objects ("This implementation returns a new instance each time; an implementation
can cache these if desired") — caching is not just an optimisation here, it is what makes
identity stable for clients holding an element while the user types.

## 5. RuntimeId

Two layers, and they are not the same mechanism.

**Synthesised by the core service.** For nodes with no `IAccessibleEx`, UIA generates the id:
"provides additional services, such as generating unique run-time identifiers for UI elements"
(msaa page). The proxy's identity test is then a fallback comparison:

> "The MSAA-to-UIA Proxy uses the runtime identifier (together with the window handle) to
> determine if two interface instances refer to the same underlying element. If
> `IAccessibleEx::GetRuntimeId` is not implemented, the proxy performs field-by-field comparisons
> on the two `IAccessible` objects to determine if they are equivalent, which is less efficient."
> — [IAccessibleEx::GetRuntimeId](https://learn.microsoft.com/en-us/windows/win32/api/uiautomationcore/nf-uiautomationcore-iaccessibleex-getruntimeid)

**Provider-defined, for stable identity.** The contract:

> "The runtime identifier is a provider-defined array of integers, the first item of which must be
> **UiaAppendRuntimeId**. The runtime identifier must be unique within the parent window."
> — same page

> "Other elements should return an array that contains UiaAppendRuntimeId …, followed by a value
> that is unique within an instance of the fragment."
> — [IRawElementProviderFragment::GetRuntimeId](https://learn.microsoft.com/en-us/windows/win32/api/uiautomationcore/nf-uiautomationcore-irawelementproviderfragment-getruntimeid)

**Requirements for tapir, with reasons:**

1. **Implement `GetRuntimeId` on every node that has an `IAccessibleEx`.** Since root slot 2 is
   the list in one state and the menu in another, a child-id-derived identity would claim that
   `(hwnd, 2)` is "the same element" before and after `Ctrl+K`. That is the failure mode the
   provider-defined id exists to prevent.
2. **Tag by kind and index, not by child slot:** `{ UiaAppendRuntimeId, kind * 1000 + index }`
   with a fixed `kind` per `Node` value. The example in the docs is the same idea ("the index of
   the item within the list"). Keep the tag inside the 32-bit range and document the packing.
3. **The `Search` node's id must be constant for the process lifetime.** It is the element
   Narrator tracks while the user types; if its id changes on a mode switch, focus tracking and
   "read the current item" keys lose their anchor.
4. **Row ids may change when the query changes** — that is a genuinely different element, and
   clients are expected to re-query after `StructureChanged`. Do not try to keep row identity
   across a new query; `RuntimeId` guarantees identity, not persistence.
5. **`UiaAppendRuntimeId` requires `Uiautomationcore.h`.** That is a system header/library
   (`UiautomationCore.lib`), not a third-party dependency, so AGENTS.md §2 is satisfied — but the
   link line changes and the ADR should say so, the way ADR-0003 recorded `oleacc`.

## 6. Event sequencing

One rule governs all of it:

> "Servers call **NotifyWinEvent** to announce the event to the system **after the event has
> occurred**; they must never notify the system of an event before the event has occurred."
> — [NotifyWinEvent](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-notifywinevent)

And a re-entrancy warning that changes where the call goes:

> "if any clients are listening for that event in-context, their event handlers, which typically
> send `WM_GETOBJECT` and call `IAccessible` methods, will execute **before NotifyWinEvent
> returns**. … If you need to do extra setup to allow for this, you should do so before you call
> NotifyWinEvent, not after."
> — same page

**Code:** today the order is already right in the important places — `openMoreMenu` sets
`moreMenuOpen`/`moreFilter`/`moreSelected`/`moreCount` *then* calls `notifyStructureChanged`
(`window.cpp:700-707`); `onContentChanged` calls `refreshResults` before notifying
(`window.cpp:709-718`). Keep that invariant and state it: **mutate → `draw` → notify**. Never
notify from inside a render path.

| Moment | MSAA events, in order | UIA the proxy produces |
|---|---|---|
| Popup shown | `EVENT_OBJECT_SHOW`(self) → `EVENT_OBJECT_FOCUS`(**Search**) | `StructureChanged`, `FocusChanged` |
| Keystroke accepted | `EVENT_OBJECT_VALUECHANGE`(**Search**) → `EVENT_OBJECT_SELECTION`(row 1) → `EVENT_OBJECT_FOCUS`(row 1) *if §7 option B* | `ValueValue` property change, `SelectionItem_ElementSelected`, `FocusChanged` |
| Result set changed | `EVENT_OBJECT_REORDER`(Results) **+** `EVENT_OBJECT_CREATE`(new row ids) / `EVENT_OBJECT_DESTROY`(dropped ids) | `StructureChanged` |
| `Tab` (mode switch) | `EVENT_OBJECT_NAMECHANGE`(**Search**) → `EVENT_OBJECT_FOCUS`(**Search**) | `Name` property change, `FocusChanged` |
| `Ctrl+K` opens menu | `EVENT_OBJECT_REORDER`(Root) → `EVENT_SYSTEM_MENUPOPUPSTART`(**Menu**) → `EVENT_OBJECT_SELECTION`(item 1) | `StructureChanged`, **`MenuOpened`**, `SelectionItem_ElementSelected` |
| Menu highlight moves | `EVENT_OBJECT_SELECTION`(item n) | `SelectionItem_ElementSelected` |
| `Esc` / `Enter` closes menu | `EVENT_SYSTEM_MENUPOPUPEND`(**Menu**) → `EVENT_OBJECT_REORDER`(Root) → `EVENT_OBJECT_FOCUS`(**Search**) | **`MenuClosed`**, `StructureChanged`, `FocusChanged` |
| Menu filter typed | `EVENT_OBJECT_VALUECHANGE`(**Search**) → `EVENT_OBJECT_REORDER`(Menu) | `ValueValue` change, `StructureChanged` |
| Popup hidden | `EVENT_OBJECT_HIDE`(self) | `StructureChanged` |

Notes and citations:

- `MenuOpened` / `MenuClosed` are the reason this table exists; see §3 for the mapping.
- The **`FOCUS` on `Search` before the first row's `SELECTION`** matters at show time. Today
  `notifyAccessibleFocus` fires for `selectedChildId` (`window.cpp:92-94`), i.e. the first row; with
  an edit field that would announce a result before the user has typed anything.
- `EVENT_OBJECT_NAMECHANGE` is the only lever available for the mode switch, because
  `EVENT_SYSTEM_ALERT` is not translated: "`EVENT_SYSTEM_ALERT` | **No equivalent**" (events
  table). Changing the `Name` and re-raising `FOCUS` is the documented-compatible approximation;
  it is also honest, since the field's accessible name really did change. **Inference:** whether a
  client re-reads a name change on an already-focused element, and whether it honours a repeated
  focus event for the same element, is client behaviour and is not specified on Learn — hence §8.
- `EVENT_OBJECT_SELECTION` → `UIA_SelectionItem_ElementSelectedEventId`, and
  `EVENT_OBJECT_VALUECHANGE` → "`UIA_RangeValueValuePropertyId` and `UIA_ValueValuePropertyId`
  changed" (events table). Both are the events the Edit and MenuItem specifications require.
- **`STATE_SYSTEM_FOCUSED` no longer belongs on a row.** Per the state table it maps to
  `UIA_HasKeyboardFocusPropertyId`, and "Triggers WinEvent state change? N". With an edit field,
  exactly one element may claim it (`window.cpp:1390-1399` currently sets it on the root and on
  the selected row whenever `app.focused`).
- Keep `STATE_SYSTEM_SELECTED` on the highlighted row and menu item: that is what produces
  `UIA_SelectionItemIsSelectedPropertyId`.

**`UiaRaiseNotificationEvent` is tempting and currently out of reach.** It would announce
arbitrary strings ("Clipboard mode, 5 items") with no focus move:

> "`UiaRaiseNotificationEvent` … `[in] provider` The provider node where the notification event
> occurred." … "If your window uses the `WS_POPUP` style, it must also implement the Window
> Control Pattern and handle the `WM_GETOBJECT` message."
> — [UiaRaiseNotificationEvent](https://learn.microsoft.com/en-us/windows/win32/api/uiautomationcoreapi/nf-uiautomationcoreapi-uiaraisenotificationevent)

tapir's popup is `WS_POPUP` and does not implement the Window pattern, so this is a real increment
(a `Window`-pattern provider plus a verified notification path), not a free win. Record it as a
follow-up, not as v0.2 scope.

## 7. Focus model, and why keyboard-only users are not trapped

Only one `HWND` has focus — the popup — and keys are routed by `handleKey` in `window.cpp`. So
"focus" in the accessible tree is a **provider claim**, not a Win32 fact. That gives two coherent
options:

**Option A (recommended): the edit holds UIA focus in every state.** The highlighted row or menu
item carries `SelectionItem` selected only. Rationale: it is the truthful answer to "where do
keystrokes go", it keeps Narrator's typing echo anchored to the editable element, `Esc` and `Tab`
are handled before any selection logic, and there is never a state where focus sits on an element
the user cannot type into. Cost: relies on the client announcing selection changes in a
non-focused container (a pattern command palettes and comboboxes use, but not something the UIA
docs specify for Narrator).

**Option B (fallback): UIA focus follows the active option.** Focus is reported on the highlighted
row/menu item, so every `Up`/`Down` is a `FocusChanged` announcement; the first typed character
moves focus back to the edit. Rationale: maximally compatible with readers that follow focus.
Cost: a focus event on every arrow key, and a focus bounce on the first keystroke after an arrow.

Choose A, but keep the choice behind a single function — one `uiaFocusTarget(app)` returning the
`(Node, index)` that `get_accFocus` and every `FOCUS` event use. Switching to B is then a
one-function change, which matters because the decision rests on an unspecified client behaviour
(§8). **Code:** the existing bridge effectively implements B for rows today
(`selectedChildId` + `STATE_SYSTEM_FOCUSED` on the selected row), so B is the smaller diff and A
is the better behaviour; the research does not license pretending otherwise in the ADR.

No-trap checklist, all reachable without a mouse:

- `Esc` must always be handled by the app, never consumed by a menu: menu open → close menu;
  query non-empty → clear; else hide. (AGENTS.md §4.5 already specifies this order.)
- `Tab` must never move UIA focus to something the keyboard cannot leave; with Option A the edit
  owns focus permanently, so `Tab` cannot strand the user.
- On hide, focus must be restored to the stored previous window *before* the
  `EVENT_OBJECT_HIDE`, so the reader's focus returns with the popup's disappearance rather than
  falling to the desktop.
- `accSelect(SELFLAG_TAKEFOCUS)` on a row must not claim focus that the edit owns; keep it
  setting Win32 focus on the popup and selecting the row (`window.cpp:1460-1476`).

## 8. Verification, and the acceptance gate

**Inspect — structure and properties.** Inspect "can select any UI element and view its
accessibility data. You can view both Microsoft UI Automation properties and control patterns and
Microsoft Active Accessibility (MSAA) properties."
([Inspect](https://learn.microsoft.com/en-us/windows/win32/winauto/inspect-objects)). The same page
opens with: "Inspect is a legacy tool. We recommend Accessibility Insights instead." Use Inspect
for the tree and Accessibility Insights for the citable audit.

Procedure: UIA mode → *Options ▸ Display unsupported properties* → *Watch Focus*; then drive tapir
by keyboard. Check, per element:

- `Pane` → one `Edit`, plus `List` **or** `Menu`, never both.
- `Edit`: `ControlType=Edit`, `Name=Search apps`, `HelpText=Search apps...` while empty, `Value=`
  the query, `IsKeyboardFocusable=True`, `HasKeyboardFocus=True`, `IsPassword=False`. With
  *Display unsupported properties* on, confirm `IsTextPatternAvailable=False` and record that as
  the known gap, not as a surprise.
- `List`: `Name=Search results`, `ItemCount` matches the visible rows, selected row has
  `IsSelected=True`.
- `Menu`: `Name=More actions`, `AcceleratorKey=Ctrl+K`; children `MenuItem` with
  `IsInvokePatternAvailable=True` and `IsExpandCollapsePatternAvailable=False`.
- Action menu: `Value.SetValue` on the edit writes the query; `Invoke` on a menu item runs the
  action and closes the menu. This is the "does the pattern actually work" check, and it is the
  one that a role-only implementation fails.

**AccEvent — events and their order.** "AccEvent … lets developers and testers to validate that
an application's UI elements raise proper Microsoft UI Automation and Microsoft Active Accessibility
events when UI changes occur"
([AccEvent](https://learn.microsoft.com/en-us/windows/win32/winauto/accessible-event-watcher)).
Two passes:

1. UIA Events mode, *Settings ▸ Global Events ▸ FocusChangedEvent*, scope = the tapir window,
   *All Descendants*. Walk §6's table row by row and confirm one UIA event per MSAA event, in the
   stated order.
2. WinEvents (Out of Context) mode with *Name*, *Role*, *State* enabled; this is where a
   `MENUPOPUPSTART` that never fires (because the menu is not an `HMENU`) shows up immediately.
   That is the single most likely surprise in this design.

**Narrator — the utterance script.** This is the acceptance test; nothing above proves a reader
will speak. `Ctrl+Win+Enter`, then:

| Step | Expected, at minimum |
|---|---|
| Hotkey | the search field's name and role, e.g. "Search apps, edit" |
| Type `vs` | typed characters echoed; result count or first row announced |
| `Down` / `Up` | the row title, position and set size, and that it is a list item |
| `Ctrl+K` | a menu boundary ("More actions, menu") then the first action |
| `Down` / `Up` in menu | each action name, with position in the menu |
| `Esc` | menu closed, back to results — **not** the window closing |
| `Tab` | the mode change is audible (clipboard vs apps) |
| `Enter` on a menu item | action performed, menu gone, popup state announced |
| `Esc` twice more | query cleared, then popup gone and focus back in the previous app |

**Acceptance gate.** v0.2 is done when: (a) all nine rows of the table above produce audible
output in one continuous Narrator session; (b) AccEvent shows `MenuOpened`, `MenuClosed`,
`SelectionItem_ElementSelected` and a `ValueValue` change, and no `FocusChanged` storm (more than
one focus event per keystroke); (c) Inspect's `Value.SetValue` and `Invoke` actions work; (d)
`Esc`/`Tab` never leave focus anywhere but the edit or the previous window. If (a) fails only on
the row/menu-item announcements, switch `uiaFocusTarget` to Option B (§7) and re-run — that is the
designed escape hatch, not a redesign.

## 9. Open questions this answer surfaces

1. **Narrator + selection without focus (Option A vs B).** Unspecified in Microsoft's UIA docs.
   Resolved empirically by the §8 script; keep `uiaFocusTarget` as the switch.
2. **Is `ITextProvider` needed for typing echo and IME?** If Option A's echo fails, a minimal
   `ITextProvider` (DocumentRange + GetSelection + RangeFromPoint) on the edit via
   `IRawElementProviderSimple` is the next increment — a large one, and it needs its own ticket.
3. **Does the proxy actually forward `EVENT_SYSTEM_MENUPOPUPSTART` for a non-`HMENU` menu?** The
   docs say servers send it and the mapping table maps it; end-to-end behaviour is unverified.
   AccEvent pass 2 answers it, and if it fails the fallback is a `StructureChanged` +
   `FocusChanged` pair with no "menu closed" announcement.
4. **Exact `UIA_StructureChangedEventId` fidelity for a virtualized list.** `CREATE`/`DESTROY` per
   row is correct per the mapping but noisy while typing; `REORDER` is silent to UIA. Decide
   whether the `SELECTION` event is sufficient (it carries title, position and set size) and drop
   the structure event for keystroke-driven refreshes, keeping it for menu and mode transitions.
5. **Compact mode.** Collapsed, the tree is Pane → Edit only. Confirm the `StructureChanged` on
   expand/collapse is enough for a client to re-query, and that a client holding a stale row
   element gets a clean `S_FALSE` rather than a crash (the current `validChild` guard should
   cover it).
6. **Should the footer (mode, `Enter Open`, `Esc`, `Ctrl+K More`) become a `StatusBar`/toolbar?**
   Out of v0.2 scope, but it is the natural home for the "what can I press" announcement, and it
   would retire the `NAMECHANGE` hack for mode switches.
7. **ADR-0003 amendment.** §1's "Only the result list is exposed" and "The popup client is
   `ROLE_SYSTEM_LIST`" both become false; the details pane and Settings stay out, so the sentence
   needs to be rewritten rather than deleted.

## References

- [UI Automation and Active Accessibility](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-msaa) — role→control-type, property, state and event mapping tables.
- [Edit Control Type](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-supporteditcontroltype)
- [Value Control Pattern](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-implementingvalue)
- [Text and TextRange Control Patterns](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-implementingtextandtextrange)
- [Menu Control Type](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-supportmenucontroltype)
- [MenuItem Control Type](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-supportmenuitemcontroltype)
- [List Control Type](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-supportlistcontroltype)
- [Control Types and Their Supported Control Patterns](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-controlpatternmapping)
- [Event Constants](https://learn.microsoft.com/en-us/windows/win32/winauto/event-constants)
- [Event Identifiers](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-event-ids)
- [NotifyWinEvent](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-notifywinevent)
- [Adding UI Automation Functionality to Active Accessibility Servers](https://learn.microsoft.com/en-us/windows/win32/winauto/uiauto-usingiaccessibleex)
- [IAccessibleEx](https://learn.microsoft.com/en-us/windows/win32/api/uiautomationcore/nn-uiautomationcore-iaccessibleex) · [GetObjectForChild](https://learn.microsoft.com/en-us/windows/win32/api/uiautomationcore/nf-uiautomationcore-iaccessibleex-getobjectforchild) · [GetIAccessiblePair](https://learn.microsoft.com/en-us/windows/win32/api/uiautomationcore/nf-uiautomationcore-iaccessibleex-getiaccessiblepair) · [GetRuntimeId](https://learn.microsoft.com/en-us/windows/win32/api/uiautomationcore/nf-uiautomationcore-iaccessibleex-getruntimeid)
- [IRawElementProviderFragment::GetRuntimeId](https://learn.microsoft.com/en-us/windows/win32/api/uiautomationcore/nf-uiautomationcore-irawelementproviderfragment-getruntimeid)
- [UiaRaiseNotificationEvent](https://learn.microsoft.com/en-us/windows/win32/api/uiautomationcoreapi/nf-uiautomationcoreapi-uiaraisenotificationevent)
- [Inspect](https://learn.microsoft.com/en-us/windows/win32/winauto/inspect-objects) · [AccEvent](https://learn.microsoft.com/en-us/windows/win32/winauto/accessible-event-watcher)
