#pragma once

#include "clipboard.h"
#include "config.h"
#include "render_palette.h"
#include "util/details_layout.h"

#include <cstddef>
#include <cstdint>
#include <d2d1.h>
#include <dwrite.h>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <wrl/client.h>

namespace tapir::render {

// True when Windows high-contrast mode (SPI_GETHIGHCONTRAST / HCF_HIGHCONTRASTON)
// is active. Palette colors switch to system colors while this is on.
bool highContrastActive() noexcept;

// Windows text-size factor (Settings > Accessibility > Text size), clamped
// to [1, 2]; 1.0 when the query fails. Window sizing scales row/bar
// heights by it (popup_logic scaled-height helpers) to match the tiers.
float textScaleFactor() noexcept;

// Fixed row/bar heights live in popup_logic's scaled-height helpers
// (searchRowHeightDip and friends, factor 1.0 = the old bases); callers
// pass render::textScaleFactor() so sizing and drawing share one value.
inline constexpr float kDetailsPaneWidthDip =
    static_cast<float>(details_layout::kWidthDip);

struct SearchRowView {
    std::wstring_view text;
    std::wstring_view placeholder;
    std::wstring_view ghost;
    // AI9: live IME composition, spliced into the drawn text at the caret
    // and underlined; empty when no composition is in flight. Display-only
    // - the buffer keeps the committed text.
    std::wstring_view composition;
    std::size_t compositionCaret = 0;
    std::wstring_view activeModeLabel;
    std::wstring_view inactiveModeLabel;
    std::wstring_view modeKey;
    // 0: activeModeLabel is the current mode, 1: inactiveModeLabel is.
    std::size_t activeModeIndex = 0;
    std::size_t caret = 0;
    std::pair<std::size_t, std::size_t> selection{0, 0};
    bool focused = false;
    // AU9: on phase of the caret blink (the window drives it with a one-shot
    // timer only while visible, focused and not in demo mode; true = solid
    // whenever the blink is not running).
    bool caretVisible = true;
    // AF11(v): a filter is active (non-empty query/filter text) — the
    // search-row glyph tints to the accent so the state is visible in
    // the search row itself, not only in the command-bar funnel.
    bool filtered = false;
    // AJ11/AU12: draw the visible clear button of the More menu's filter
    // field while the filter is non-empty. The query field has no clear
    // button - its clear path is the Esc ladder (owner decision).
    bool showFilterClear = false;
    wchar_t glyph = 0;
    // AR6: the search row is the popup's top band, so this is the FULL popup
    // width (list + details pane when the pane is open) - the list column is
    // the part left of DetailsView::widthDip.
    float widthDip = 680.0f;
    float heightDip = 62.0f; // base; draw() always sets the scaled value
    unsigned dpi = 96;
};

struct ResultRowView {
    std::wstring_view title;
    std::wstring_view subtitle;
    clipboard::ClipboardKind kind = clipboard::ClipboardKind::Text;
    std::wstring_view timestampLabel;
    // Clipboard rows only: draw the pin marker on the title line.
    bool pinned = false;
    const std::uint32_t* matched = nullptr;
    std::size_t matchedCount = 0;
    bool selected = false;
    bool hovered = false;
    // DIP offset of the selection pill while it slides from the previous row.
    float pillOffsetDip = 0.0f;
    // Opt in to path/URL-aware tail ellipsis (keeps the last path component).
    bool tailEllipsis = false;
    // X2: opt in to a simple tail ellipsis (prefix + "…") for Text/Code
    // clipboard titles, which otherwise clip mid-word with no ellipsis.
    bool simpleTailEllipsis = false;
    ID2D1Bitmap* icon = nullptr;
    // Apps rows without a cached shell icon draw a letter tile immediately
    // instead of a blank tile; `kIconReadyMessage` swaps the real icon in.
    bool letterTile = false;
};

struct SectionView {
    std::wstring_view text;
    std::size_t firstRow = 0;
    std::size_t rowCount = 0;
};

struct MenuRowView {
    std::wstring_view label;
    bool selected = false;
    // AG8e: group caption in the help list - drawn as a section label with
    // no row chrome and never selectable.
    bool header = false;
};

struct MoreMenuView {
    const MenuRowView* rows = nullptr;
    std::size_t rowCount = 0;
    // AD10: viewport slice (absolute first row + how many draw); zero
    // visibleRowCount falls back to drawing every row (legacy callers).
    std::size_t firstVisibleRow = 0;
    std::size_t visibleRowCount = 0;
    // AD7: help rows are explanations, not actions — the painter drops
    // the selection pill (focus accent stays) so they don't read as
    // actionable.
    bool help = false;
    // "For <selected item>" naming line at the top of the card; empty when
    // the menu has no selected item to name (the band is then omitted).
    std::wstring_view itemLabel;
};

struct CommandBarView {
    std::wstring_view primaryKey;
    std::wstring_view primaryLabel;
    std::wstring_view moreKey;
    std::wstring_view moreLabel;
    // Left-segment clipboard hints (Delete, Pin); empty in Apps mode, where
    // Delete edits the query instead of removing an entry.
    std::wstring_view deleteKey;
    std::wstring_view deleteLabel;
    std::wstring_view pinKey;
    std::wstring_view pinLabel;
    // Right-arrow completion hint, present only while a ghost completion is
    // visible in the search row; empty otherwise.
    std::wstring_view completeKey;
    std::wstring_view completeLabel;
    // Clipboard copy-only hint (right segment, between primary and Actions);
    // empty in Apps mode, where Shift+Enter has no action.
    std::wstring_view shiftEnterKey;
    std::wstring_view shiftEnterLabel;
    // Undo hint (left segment), present only while a deletion undo snapshot
    // exists; empty otherwise.
    std::wstring_view undoKey;
    std::wstring_view undoLabel;
    // Clear-all confirm cap (left segment, kind 8), present only while the
    // clear-all arm is live; clicking it runs the same confirm handler as
    // the second Ctrl+Shift+Delete (W3). Empty otherwise.
    std::wstring_view confirmKey;
    std::wstring_view confirmLabel;
    // Z7: Details cap (left segment, kind 9), present in Clipboard mode
    // while the details pane is closed and a selection exists; clicking
    // (or Ctrl+D) toggles the pane like the menu's Toggle details item.
    std::wstring_view detailsKey;
    std::wstring_view detailsLabel;
    // AF2: true while the Delete cap is visible-but-dimmed (caret end,
    // collapsed selection — forward delete would no-op). The painter
    // draws it dimmed and spoken hints never present it as actionable.
    bool deleteDimmed = false;
    // AF8: "?" Help cap (right segment, kind 10), next to Actions,
    // present while the More menu is closed; clicking opens the help
    // list directly (one level instead of Ctrl+K, then Help last).
    std::wstring_view helpKey;
    std::wstring_view helpLabel;
    bool showMore = true;
    bool showFilter = false;
    wchar_t filterGlyph = 0;
    // True when the caps need a second line (caps-only overflow, AE6);
    // assembly and window height share this one builder-computed flag.
    bool wrapped = false;
    // AE6: total bar lines the builder sized for — caps lines (1, or 2
    // when wrapped) plus the status sentence's own line when present.
    // 0 = unset (legacy/manual views derive from `wrapped`).
    int barLines = 0;
};

struct DetailsView {
    bool show = false;
    std::wstring_view text;
    std::wstring_view label;
    std::wstring_view emptyLabel;
    std::wstring_view footerType;
    std::wstring_view footerCharCount;
    std::wstring_view footerCopied;
    float scrollDip = 0;
    bool monospace = false;
    float widthDip = kDetailsPaneWidthDip;
    // AR6: the pane's wanted height BELOW the search row (the pane starts at
    // the search band's bottom edge); the popup is
    // search + max(list content, this).
    float heightDip = 400.0f;
};

struct PaletteView {
    SearchRowView search;
    const ResultRowView* rows = nullptr;
    std::size_t rowCount = 0;
    // Up to two headers; firstRow is the index of the first row in that section.
    const SectionView* sections = nullptr;
    std::size_t sectionCount = 0;
    // Absolute result index of the first visible row; section boundaries are
    // absolute result indices so they stay correct while the list is scrolled.
    std::size_t firstVisibleRow = 0;
    // Total result rows behind the visible window (scroll thumb sizing).
    std::size_t totalRowCount = 0;
    // Absolute selected result index (offscreen-selection edge cue).
    std::size_t selectedRow = 0;
    bool highContrast = false;
    // Transient status sentence in the command bar (#77): one short line —
    // a failure, a did-nothing notice, a confirmation, or the clear-all
    // arm prompt; empty unless one is live. Cleared by clearStatus on
    // query-changing edits, mode switch, Esc-clear or hide (see the
    // clearStatus call sites in window.cpp); it never stacks. It CAN
    // change the bar height: a sentence that does not fit beside the caps
    // wraps the bar to two lines (buildCommandBar's estimated verdict;
    // the renderer re-decides measured at draw time and Z2 feeds that
    // verdict back into the window height).
    std::wstring_view status;
    std::wstring_view emptyLabel;
    bool showEmptyState = false;
    bool listVisible = false;
    MoreMenuView menu;
    CommandBarView commands;
    unsigned dpi = 96;
    bool acrylic = false;
    // AR4/AR8: pointer position (DIP) over the popup from the last pointer
    // move, (-1,-1) when outside or unknown. Drives hover cues for caps,
    // mode pills, the menu filter's clear button and the scroll thumbs;
    // never layout.
    float pointerXDip = -1.0f;
    float pointerYDip = -1.0f;
    // AR4: a thumb being dragged reads accent, like a hover.
    bool listThumbDragged = false;
    bool detailsThumbDragged = false;
    DetailsView details;
};

// AH15: the list scroll thumb from the most recent draw (DIP), so the
// window can hit-test and drag it instead of leaving a scrollbar-looking
// affordance inert.
struct ScrollThumbInfo {
    bool shown = false;
    float leftDip = 0.0f;
    float topDip = 0.0f; // absolute within the popup
    float widthDip = 0.0f;
    float heightDip = 0.0f;
    float trackTopDip = 0.0f;
    float trackHeightDip = 0.0f;
    std::size_t totalRows = 0;
    std::size_t visibleRows = 0;
    // AP6: affine coefficients of the content-aware list mapping (header
    // bands counted as content, not rows) for the drag inverse.
    float dragRowsPerDip = 0.0f;
    float dragRowBias = 0.0f;
    // AJ9: for non-row scrollables (the details pane) the measured maximum
    // scroll in DIP; the drag maps the thumb top onto [0, maxScrollDip].
    float maxScrollDip = 0.0f;
};

class Painter {
public:
    struct Impl;

    Painter(const Painter&) = delete;
    Painter& operator=(const Painter&) = delete;
    Painter(Painter&&) noexcept;
    Painter& operator=(Painter&&) noexcept;
    ~Painter();

    static std::optional<Painter> create(
        Microsoft::WRL::ComPtr<ID2D1RenderTarget> target, const Settings& settings);

    void draw(const PaletteView& view);
    // Mode (0=Apps, 1=Clipboard) whose search-row pill contains the DIP
    // point, or -1. Rects are the most recent draw's, expanded to a 32 DIP
    // minimum target (AU11) while the pill paints unchanged; the hover cue
    // tracks the drawn pill, not the band (AX6).
    int modePillAt(float xDip, float yDip) const;
    // AX6: mode whose DRAWN pill contains the DIP point, or -1. This is the
    // hover cue's extent (what the wash/outline lights); modePillAt keeps the
    // 32 DIP minimum click/hand band.
    int modePillCueAt(float xDip, float yDip) const;
    // AJ11/AU12: whether the point is on the More menu filter's clear button
    // from the most recent search-row draw (false when it was not drawn).
    // AU2: the tested rect is exactly the drawn box - what the pointer lights
    // is what clicks.
    bool filterClearButtonAt(float xDip, float yDip) const;
    // AE4: caret index (code units, surrogate-snapped) for a click in
    // the search/query text area of the most recent draw, or -1 when
    // the point is outside the text box / search band. Uses the same
    // metrics and caret-window as the painted caret.
    int caretIndexAt(float xDip, float yDip) const;
    // Command-bar cap at the DIP point, or -1: 1 primary (Enter/Esc slot),
    // 2 Actions/Esc slot, 3 Del, 4 Pin, 5 Undo, 6 Shift+Enter, 7 Complete,
    // 8 clear-all Confirm, 9 Details, 10 Help (F1).
    // Rects cover glyph+label and are those of the most recent draw.
    int capAt(float xDip, float yDip) const;
    // X5: line on which the given cap kind (1 primary, 2 Actions/Esc,
    // 3 Del, 4 Pin, 5 Undo, 6 Shift+Enter, 7 Complete, 8 Confirm,
    // 9 Details, 10 Help) was drawn in the most recent command-bar draw: 0 not
    // drawn, 1 line 1, 2 line 2; -1 when no bar frame has been drawn yet
    // (caller falls back to its estimates). Lets the spoken bar hints
    // consume the measured drawn set (previous frame, ≤1 frame lag)
    // instead of re-estimating widths.
    int drawnCapLine(int kind) const;
    // Z2: whether the most recent bar draw's MEASURED layout decision
    // needs two lines (popup::barLayoutNeedsWrap): 1 needs wrap, 0 fits
    // one line, -1 no bar frame drawn yet. The window feeds a verdict
    // that disagrees with the height verdict back into its height once.
    int drawnBarWrapped() const;
    // AL11: whether the most recent bar draw dropped every secondary
    // right cap to preserve the primary's keycap (AJ12 branch). The
    // spoken hints consult it so they never promise a cap the latest
    // measured draw did not paint, even at a static extreme width where
    // no further frame is guaranteed.
    bool secondaryRightDropped() const;
    // Y5: measured maximum details-pane scroll offset (DIP) from the most
    // recent draw (0 when the pane was hidden or its text fits). The
    // window clamps the stored wheel offset to it so wheel-up responds
    // immediately instead of traversing stored overshoot.
    float detailsMaxScrollDip() const;
    // AH15: list scroll thumb geometry from the most recent draw (empty
    // when hidden or rows fit); the drag hit-test uses it.
    ScrollThumbInfo scrollThumb() const;
    // AJ9: details-pane scroll thumb geometry from the most recent draw
    // (empty when hidden or the text fits); the drag hit-test uses it.
    ScrollThumbInfo detailsThumb() const;
    // AI9: the painted caret box (DIP) from the most recent search-row
    // draw; the window anchors the IME composition/candidate windows here.
    // `valid` is false when no caret was painted (row hidden or too narrow).
    struct CaretPointInfo {
        float xDip = 0.0f;
        float topDip = 0.0f;
        float bottomDip = 0.0f;
        bool valid = false;
    };
    CaretPointInfo imeCaretPoint() const;
    void setTarget(Microsoft::WRL::ComPtr<ID2D1RenderTarget> target);
    void applySettings(const Settings& settings);
    void clearTextCache() noexcept;

private:
    explicit Painter(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> impl_;
};

} // namespace tapir::render
