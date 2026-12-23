#include "render.h"

#include "popup_logic.h"
#include "util/text.h"
#include "util/text_layout_cache.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cwctype>
#include <optional>
#include <string>
#include <utility>
#include <windows.h>

namespace tapir::render {
namespace {

using Microsoft::WRL::ComPtr;

// The result-row title column starts 12 DIP past the icon tile (see
// drawResultRow); the right inset is the timestamp's rail (and the pin
// marker's when it is the only trailing guest, AU13), from
// popup::resultRowRightInsetDip scaled with the text factor, so the right
// edge holds a value, never a type label.

// One scrollbar weight everywhere (AO14): the result list, the details
// pane and the More menu draw the same 4 DIP track + thumb, so the drag
// bands the window derives from the recorded width match too.
constexpr float kScrollThumbWidthDip = 4.0f;

// Text-tier boxes inside the scaled result row (title 20, subtitle /
// timestamp 16, details label 20) have no popup helper; scale them with
// the same rounding so they track their row at textScale > 1.
float scaledTextBoxDip(float baseDip, float factor) noexcept {
    return std::round(baseDip * factor);
}

D2D1_COLOR_F toColor(const Rgb& c, float alpha = 1.0f) noexcept {
    return D2D1::ColorF(static_cast<float>(c.r) / 255.0f,
                        static_cast<float>(c.g) / 255.0f,
                        static_cast<float>(c.b) / 255.0f, alpha);
}

std::wstring pickFont(IDWriteFactory* factory, const wchar_t* primary,
                      const wchar_t* fallback) {
    ComPtr<IDWriteFontCollection> fonts;
    if (SUCCEEDED(factory->GetSystemFontCollection(&fonts, FALSE))) {
        UINT32 index = 0;
        BOOL found = FALSE;
        if (SUCCEEDED(fonts->FindFamilyName(primary, &index, &found)) && found) {
            return std::wstring(primary);
        }
    }
    return std::wstring(fallback);
}

void configureFormat(IDWriteTextFormat* format) noexcept {
    format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
}

void configureWrappedFormat(IDWriteTextFormat* format) noexcept {
    format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    // AO7: the details pane is the only full-text surface and has no
    // horizontal scroll, so unbreakable runs (URLs, hashes, base64) must
    // break anywhere instead of being clipped past the pane edge; the
    // measured height then wraps and the vertical scroll reaches all of it.
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_EMERGENCY_BREAK);
}

std::wstring_view trimLeading(std::wstring_view text) noexcept {
    while (!text.empty() && (text.front() == L' ' || text.front() == L'\t')) {
        text.remove_prefix(1);
    }
    return text;
}

wchar_t tailDelimiter(std::wstring_view text) noexcept {
    // AO19: the classifier treats a `www.`-led string as a Link too, and a
    // link's components split on '/', not '\' (which never occurs in it).
    if (text.find(L"://") != std::wstring_view::npos) return L'/';
    if (text.size() >= 4 && std::towlower(text[0]) == L'w' &&
        std::towlower(text[1]) == L'w' && std::towlower(text[2]) == L'w' &&
        text[3] == L'.') {
        return L'/';
    }
    return L'\\';
}

} // namespace

struct CachedLayout {
    ComPtr<IDWriteTextLayout> layout;
    float width = 0.0f;
};

// Details-pane text can be up to 1 MB. Caching a layout for that much text
// costs far more memory than re-creating it on each draw, so only short
// details text goes into the bounded cache.
constexpr std::size_t kMaxCachedDetailsChars = 65536;

struct Painter::Impl {
    ComPtr<ID2D1RenderTarget> target;
    Settings::Theme theme;
    PaletteColors colors;
    bool highContrast = false;
    ComPtr<IDWriteFactory> write;
    // AO5/AP5: one ellipsis trimming sign PER text format, so a truncated
    // 11pt label or 12pt status line ellipsizes at its own size instead of
    // at the 19pt search size the single shared sign was created from.
    // Filled lazily; cleared whenever createFormats rebuilds the formats.
    struct TrimSign {
        IDWriteTextFormat* format = nullptr;
        ComPtr<IDWriteInlineObject> sign;
    };
    std::array<TrimSign, 24> trimSigns{};
    std::size_t trimSignCount = 0;
    ComPtr<ID2D1SolidColorBrush> background;
    ComPtr<ID2D1SolidColorBrush> backgroundTint;
    ComPtr<ID2D1SolidColorBrush> foreground;
    ComPtr<ID2D1SolidColorBrush> muted;
    ComPtr<ID2D1SolidColorBrush> ghostText;
    // AV2: inert-cap text (key and label of a dimmed cap), distinct from the
    // ghost completion token.
    ComPtr<ID2D1SolidColorBrush> disabledText;
    ComPtr<ID2D1SolidColorBrush> statusText;
    ComPtr<ID2D1SolidColorBrush> failureText;
    ComPtr<ID2D1SolidColorBrush> accent;
    ComPtr<ID2D1SolidColorBrush> selection;
    // AO10: the query's own text selection needs a legible wash - the row
    // selection brush (0.10 alpha) is nearly invisible behind glyphs.
    ComPtr<ID2D1SolidColorBrush> textSelection;
    ComPtr<ID2D1SolidColorBrush> selectionForeground;
    ComPtr<ID2D1SolidColorBrush> hover;
    // AI1: the hover outline is an inspect cue, not a second selection -
    // a soft accent stroke instead of the full-strength accent that read
    // louder than the selection fill.
    ComPtr<ID2D1SolidColorBrush> hoverOutline;
    ComPtr<ID2D1SolidColorBrush> border;
    ComPtr<ID2D1SolidColorBrush> surface;
    ComPtr<ID2D1SolidColorBrush> separator;
    ComPtr<ID2D1SolidColorBrush> detailsBackground;
    ComPtr<ID2D1SolidColorBrush> key;
    ComPtr<IDWriteTextFormat> textFormat;
    ComPtr<IDWriteTextFormat> placeholderFormat;
    ComPtr<IDWriteTextFormat> glyphFormat;
    ComPtr<IDWriteTextFormat> pinFormat;
    ComPtr<IDWriteTextFormat> titleFormat;
    ComPtr<IDWriteTextFormat> titleStrongFormat;
    ComPtr<IDWriteTextFormat> tileLetterFormat;
    ComPtr<IDWriteTextFormat> subtitleFormat;
    // AQ6: help explanations wrap over up to two lines in their taller row.
    ComPtr<IDWriteTextFormat> helpFormat;
    ComPtr<IDWriteTextFormat> emptyLabelFormat;
    ComPtr<IDWriteTextFormat> labelFormat;
    ComPtr<IDWriteTextFormat> keyFormat;
    ComPtr<IDWriteTextFormat> sectionFormat;
    ComPtr<IDWriteTextFormat> modeFormat;
    ComPtr<IDWriteTextFormat> statusFormat;
    // AH16: plain notices draw in normal weight so weight (plus the ✕ and
    // hue) separates them from failure sentences, which stay semibold.
    ComPtr<IDWriteTextFormat> statusNoticeFormat;
    float textScale = 1.0f;
    // AV4: distance from the middle of a centered line box to its baseline
    // for the title and stamp formats (from DWRITE_LINE_METRICS), so the
    // timestamp shares the title's baseline instead of its box center.
    float titleBaselineFromCenter = 0.0f;
    float labelBaselineFromCenter = 0.0f;
    // AR4/AR8: the pointer position (px, client coordinates) of the frame
    // being drawn, or negative when the pointer is outside/unknown. Hover
    // cues for caps, mode pills, the menu filter's clear button and the
    // scroll thumbs test against it; it never changes layout.
    float pointerX = -1.0f;
    float pointerY = -1.0f;
    // AY7: the target's DPI scale (dpi / 96) for this frame; 1 hairline
    // separators snap to whole device pixels with it (popup::snapHairline).
    float dpiScale = 1.0f;
    // AR4: a thumb the window is dragging reads accent, like a hover.
    bool listThumbDragged = false;
    bool detailsThumbDragged = false;
    ComPtr<IDWriteTextFormat> detailsFormat;
    ComPtr<IDWriteTextFormat> detailsMonoFormat;
    tapir::util::BoundedTextLayoutCache<CachedLayout> layoutCache;
    CachedLayout scratchLayout;
    // AJ10: one-slot layout cache for details text above the bounded
    // cache's cap. Keyed by text hash + size + content width, so a wheel
    // notch (scroll only) reuses the layout and its measured height
    // instead of rebuilding a 1 MB text layout per notch.
    std::uint64_t largeDetailsHash = 0;
    std::size_t largeDetailsSize = 0;
    float largeDetailsWidth = 0.0f;
    // AO12: the slot also holds monospace layouts now, so the format is
    // part of its key (same text at the same width in the other format
    // must not be reused).
    bool largeDetailsMono = false;
    CachedLayout largeDetailsLayout;
    // Mode-pill hit rects from the most recent search-row draw (DIPs);
    // empty while the menu's Actions pill is shown. Only the two mode
    // pills are stored - the Tab chip is a passive hint (AG8d) - so the
    // third slot is spare capacity.
    std::array<popup::ModePillHit, 3> modePills{};
    std::size_t modePillCount = 0;
    float modePillTopDip = 0.0f;
    float modePillHeightDip = 0.0f;
    // AX6: the DRAWN pill rects (DIP) beside the 32 DIP band above - the
    // hover cue tracks these, while clicks and the hand cursor keep the
    // band. Same count as modePills.
    std::array<popup::ModePillHit, 3> modePillCues{};
    float modePillCueTopDip = 0.0f;
    float modePillCueHeightDip = 0.0f;
    // AJ11/AU12: the More menu filter's clear button rect (DIP) from the
    // most recent search-row draw; shown only while it was actually painted.
    bool filterClearShown = false;
    float filterClearLeftDip = 0.0f;
    float filterClearTopDip = 0.0f;
    float filterClearWidthDip = 0.0f;
    float filterClearHeightDip = 0.0f;
    // AE4 caret-at-point geometry from the most recent search-row draw.
    std::wstring caretText;
    std::size_t caretFirstVisible = 0;
    float caretTextXDip = 0.0f;
    float caretTextWDip = 0.0f;
    // AP13: width of the leading ellipsis drawn when the query scrolled
    // horizontally; the click mapping starts after it.
    float caretLeadDip = 0.0f;
    float caretSearchHeightDip = 0.0f;
    bool caretGeomValid = false;
    // AI9: the painted caret box (DIP) from the most recent search-row
    // draw - the IME composition/candidate windows anchor here.
    float caretPointXDip = 0.0f;
    float caretPointTopDip = 0.0f;
    float caretPointBottomDip = 0.0f;
    bool caretPointValid = false;
    // Clickable command-bar cap rects (DIP, glyph+label) from the most
    // recent draw. Kinds: 1 primary, 2 Actions/Esc slot, 3 Del, 4 Pin,
    // 5 Undo, 6 Shift+Enter, 7 ghost Complete, 8 clear-all Confirm,
    // 9 Details, 10 Help (F1).
    // drawnCapLine[kind] (X5): line the kind was drawn on in that draw
    // (0 not drawn, 1 line 1, 2 line 2); barDrawnValid is false until a
    // command bar has actually been drawn. drawnBarWrapped (Z2) is the
    // measured needs-wrap verdict of that draw (-1 none, 0 fits, 1 wrap).
    std::array<int, 11> drawnCapLine{}; // kinds 1..10 (AF8 adds Help)
    bool barDrawnValid = false;
    int drawnBarWrapped = -1;
    // AL11: the most recent draw's draw-time secondary-right drop (the
    // AJ12 primary-preservation branch) recorded explicitly, so the
    // spoken hints can refuse every secondary right cap from the latest
    // measured draw instead of re-promising one from the estimate or a
    // previous frame at a static extreme width.
    bool secondaryRightDropped = false;
    // AH15: the list scroll thumb geometry of the most recent draw.
    ScrollThumbInfo scrollThumb;
    // AP12: the sliding selection pill of the most recent draw, in list
    // coordinates (DIP): recorded per selected row, painted after all rows
    // so the slide across the row gap is never clipped to nothing.
    bool slidePillValid = false;
    float slidePillTopDip = 0.0f;
    float slidePillBottomDip = 0.0f;
    // AY9: the drawn hover pill (px) of the most recent row draw. The scroll
    // thumb's forgiving hover band overlaps this right-edge strip, and a
    // pointer on the pill belongs to the hovered row, so the thumb yields.
    bool hoverPillValid = false;
    float hoverPillLeft = 0.0f;
    float hoverPillRight = 0.0f;
    float hoverPillTop = 0.0f;
    float hoverPillBottom = 0.0f;
    // AJ9: the details-pane scroll thumb geometry of the most recent draw.
    ScrollThumbInfo detailsThumb;
    struct CapHit {
        float left = 0.0f;
        float top = 0.0f;
        float width = 0.0f;
        float height = 0.0f;
        int kind = -1;
    };
    // AY1: sized above the true per-draw maximum - the kMaxBarCaps left set
    // (line 1 plus the yielded line-2 caps, which are disjoint, so together
    // they are one left set) plus the kMaxBarCaps right caps, with headroom -
    // so storeCap never silently drops a painted cap (the hover cue reads
    // the last stored one).
    std::array<CapHit, 2 * popup::kMaxBarCaps + 4> caps{};
    std::size_t capCount = 0;
    // Y5: measured max details scroll (DIP) from the most recent pane draw.
    float detailsMaxScrollDip = 0.0f;
};

namespace {

using Impl = Painter::Impl;

// AR4/AR8: is the pointer of this frame inside `rect` (px)? False when the
// pointer is outside the popup or unknown, so hover cues never stick.
bool pointerIn(const Impl& p, const D2D1_RECT_F& rect) noexcept {
    return p.pointerX >= rect.left && p.pointerX <= rect.right &&
           p.pointerY >= rect.top && p.pointerY <= rect.bottom;
}

// AY9: is the pointer on the hover pill drawn by the most recent row pass?
bool pointerInHoverPill(const Impl& p) noexcept {
    return p.hoverPillValid && p.pointerX >= p.hoverPillLeft &&
           p.pointerX <= p.hoverPillRight && p.pointerY >= p.hoverPillTop &&
           p.pointerY <= p.hoverPillBottom;
}

Rgb sysColor(int index) noexcept {
    const COLORREF color = GetSysColor(index);
    return Rgb{static_cast<std::uint8_t>(GetRValue(color)),
               static_cast<std::uint8_t>(GetGValue(color)),
               static_cast<std::uint8_t>(GetBValue(color))};
}

SystemPalette currentSystemPalette() noexcept {
    SystemPalette palette;
    palette.window = sysColor(COLOR_WINDOW);
    palette.windowText = sysColor(COLOR_WINDOWTEXT);
    palette.highlight = sysColor(COLOR_HIGHLIGHT);
    palette.highlightText = sysColor(COLOR_HIGHLIGHTTEXT);
    palette.buttonFace = sysColor(COLOR_BTNFACE);
    return palette;
}

IDWriteTextFormat* formatFor(Impl& p, tapir::util::TextFormatId id) noexcept {
    switch (id) {
        case tapir::util::TextFormatId::text: return p.textFormat.Get();
        case tapir::util::TextFormatId::placeholder: return p.placeholderFormat.Get();
        case tapir::util::TextFormatId::glyph: return p.glyphFormat.Get();
        case tapir::util::TextFormatId::title: return p.titleFormat.Get();
        case tapir::util::TextFormatId::titleStrong: return p.titleStrongFormat.Get();
        case tapir::util::TextFormatId::subtitle: return p.subtitleFormat.Get();
        case tapir::util::TextFormatId::label: return p.labelFormat.Get();
        case tapir::util::TextFormatId::key: return p.keyFormat.Get();
        case tapir::util::TextFormatId::details: return p.detailsFormat.Get();
        case tapir::util::TextFormatId::detailsMono: return p.detailsMonoFormat.Get();
    }
    return nullptr;
}

// AP5: the ellipsis trimming sign for `format`, created once per format -
// the sign's glyph is sized by the format it is made from, so a 19pt sign
// under an 11pt label was oversized.
IDWriteInlineObject* trimmingSignFor(Impl& p, IDWriteTextFormat* format) noexcept {
    if (format == nullptr) return nullptr;
    for (std::size_t i = 0; i < p.trimSignCount; ++i) {
        if (p.trimSigns[i].format == format) return p.trimSigns[i].sign.Get();
    }
    if (p.trimSignCount >= p.trimSigns.size()) return nullptr;
    ComPtr<IDWriteInlineObject> sign;
    if (FAILED(p.write->CreateEllipsisTrimmingSign(format, &sign))) return nullptr;
    Impl::TrimSign& slot = p.trimSigns[p.trimSignCount++];
    slot.format = format;
    slot.sign = std::move(sign);
    return slot.sign.Get();
}

const CachedLayout* layoutFor(Impl& p, tapir::util::TextFormatId id,
                              std::wstring_view text, float maxWidth, float height,
                              bool trim, bool cacheable = true) {
    if (text.empty() || maxWidth <= 0.0f || height <= 0.0f) return nullptr;

    std::optional<tapir::util::TextLayoutKey> key;
    if (cacheable) {
        key.emplace(tapir::util::TextLayoutKey{id, std::wstring(text), maxWidth, height, trim});
        if (const CachedLayout* cached = p.layoutCache.find(*key)) return cached;
    }

    IDWriteTextFormat* format = formatFor(p, id);
    if (format == nullptr) return nullptr;

    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(p.write->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()),
                                          format, maxWidth, height, &layout))) {
        return nullptr;
    }
    if (trim) {
        DWRITE_TRIMMING trimming{};
        trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
        if (FAILED(layout->SetTrimming(&trimming, trimmingSignFor(p, format)))) return nullptr;
    }
    if (FAILED(layout->SetMaxWidth(maxWidth))) return nullptr;

    DWRITE_TEXT_METRICS metrics{};
    if (FAILED(layout->GetMetrics(&metrics))) return nullptr;

    CachedLayout entry;
    entry.layout = std::move(layout);
    entry.width = std::min(metrics.widthIncludingTrailingWhitespace, maxWidth);
    if (!key) {
        p.scratchLayout = std::move(entry);
        return &p.scratchLayout;
    }
    p.layoutCache.insert(*key, std::move(entry));
    return p.layoutCache.find(*key);
}

// Uncached layout for the few formats that have no TextFormatId slot (section
// headers, mode pills) and for tail-preserving trimming.
// The caller draws immediately, before the next custom layout is made.
const CachedLayout* customLayout(Impl& p, IDWriteTextFormat* format,
                                 std::wstring_view text, float maxWidth, float height,
                                 bool trim, wchar_t delimiter = 0) {
    if (format == nullptr || text.empty() || maxWidth <= 0.0f || height <= 0.0f) {
        return nullptr;
    }
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(p.write->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()),
                                          format, maxWidth, height, &layout))) {
        return nullptr;
    }
    if (trim) {
        DWRITE_TRIMMING trimming{};
        trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
        trimming.delimiter = delimiter;
        trimming.delimiterCount = 1;
        if (FAILED(layout->SetTrimming(&trimming, trimmingSignFor(p, format)))) return nullptr;
    }
    if (FAILED(layout->SetMaxWidth(maxWidth))) return nullptr;

    DWRITE_TEXT_METRICS metrics{};
    if (FAILED(layout->GetMetrics(&metrics))) return nullptr;

    p.scratchLayout.layout = std::move(layout);
    p.scratchLayout.width = std::min(metrics.widthIncludingTrailingWhitespace, maxWidth);
    return &p.scratchLayout;
}

float measurePrefix(Impl& p, tapir::util::TextFormatId id,
                    std::wstring_view text, float maxWidth, float height,
                    std::size_t upto) {
    const std::size_t n = upto < text.size() ? upto : text.size();
    const CachedLayout* layout = layoutFor(p, id, text.substr(0, n), maxWidth, height, true);
    return layout == nullptr ? 0.0f : layout->width;
}

bool recreateBrushes(Impl& p) {
    p.colors = effectivePalette(p.theme, p.highContrast);
    const PaletteColors& c = p.colors;
    const bool hc = p.highContrast;
    const float hoverAlpha = hc ? 1.0f : 0.05f;
    const float borderAlpha = hc ? 1.0f : 0.10f;
    const float detailsBackgroundAlpha = hc ? 1.0f : 0.55f;
    const float separatorAlpha = hc ? 1.0f : 0.55f;

    const Rgb hoverColor = hc ? c.surface : c.selection;
    const Rgb keyColor = hc ? readableOn(c.surface, c.foreground, c.background) : c.foreground;

    const auto makeBrush = [&p](Rgb color, float alpha,
                                ComPtr<ID2D1SolidColorBrush>& out) {
        return SUCCEEDED(p.target->CreateSolidColorBrush(toColor(color, alpha), &out));
    };

    bool ok = true;
    ok = makeBrush(c.background, 1.0f, p.background) && ok;
    // Z3: the tint alpha is the floor-clamped effective opacity, matching
    // the opacity effectivePalette corrected against.
    ok = makeBrush(c.background, effectiveBackdropOpacity(p.theme.backdropOpacity),
                   p.backgroundTint) && ok;
    ok = makeBrush(c.foreground, 1.0f, p.foreground) && ok;
    ok = makeBrush(c.muted, 1.0f, p.muted) && ok;
    ok = makeBrush(c.ghostText, 1.0f, p.ghostText) && ok;
    ok = makeBrush(c.disabledText, 1.0f, p.disabledText) && ok;
    ok = makeBrush(c.statusText, 1.0f, p.statusText) && ok;
    ok = makeBrush(c.failureText, 1.0f, p.failureText) && ok;
    ok = makeBrush(c.accent, 1.0f, p.accent) && ok;
    // AT9: ground-aware selection fill (see selectionFill) - the selection
    // token's 10% wash vanishes on the bright light presets, so there the
    // foreground supplies a wash that reads; HC keeps the solid selection.
    const SelectionFill selection = selectionFill(c, hc);
    ok = makeBrush(selection.color, selection.alpha, p.selection) && ok;
    // AO10: a stronger wash for the selected query text (the row fill's
    // 0.10 alpha is imperceptible as a text highlight). HC keeps the
    // solid ground the dedicated HC path already draws.
    ok = makeBrush(c.selection, hc ? 1.0f : 0.35f, p.textSelection) && ok;
    ok = makeBrush(c.selectionForeground, 1.0f, p.selectionForeground) && ok;
    ok = makeBrush(hoverColor, hoverAlpha, p.hover) && ok;
    ok = makeBrush(hc ? c.foreground : c.accent, hc ? 1.0f : 0.55f,
                   p.hoverOutline) && ok;
    ok = makeBrush(c.foreground, borderAlpha, p.border) && ok;
    ok = makeBrush(c.surface, 1.0f, p.surface) && ok;
    ok = makeBrush(c.surface, detailsBackgroundAlpha, p.detailsBackground) && ok;
    ok = makeBrush(c.muted, separatorAlpha, p.separator) && ok;
    ok = makeBrush(keyColor, 1.0f, p.key) && ok;
    return ok;
}

// AV4: with paragraph alignment CENTER a single line sits at
// (boxH - lineH) / 2 from the box top, so its baseline is boxH / 2 +
// (baseline - lineH / 2). The parenthesized term is all a caller needs to
// align two different formats on one baseline, and it does not depend on
// the box height.
float baselineFromCenter(IDWriteFactory* write, IDWriteTextFormat* format) {
    if (write == nullptr || format == nullptr) return 0.0f;
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(write->CreateTextLayout(L"Ag", 2, format, 1024.0f, 1024.0f, &layout)) ||
        !layout) {
        return 0.0f;
    }
    DWRITE_LINE_METRICS line{};
    UINT32 count = 0;
    if (FAILED(layout->GetLineMetrics(&line, 1, &count)) || count == 0) return 0.0f;
    return line.baseline - line.height * 0.5f;
}

bool createFormats(Impl& p) {
    const float factor = textScaleFactor();
    p.textScale = factor;
    const std::wstring textFamily =
        pickFont(p.write.Get(), p.theme.font.c_str(), L"Segoe UI");
    const std::wstring glyphFamily = pickFont(p.write.Get(), L"Segoe Fluent Icons",
                                               L"Segoe MDL2 Assets");
    const std::wstring monoFamily = pickFont(p.write.Get(), L"Cascadia Mono", L"Consolas");

    const auto makeFormat = [&](const std::wstring& family, float size,
                                 DWRITE_FONT_WEIGHT weight,
                                 ComPtr<IDWriteTextFormat>& out) {
        return SUCCEEDED(p.write->CreateTextFormat(
            family.c_str(), nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, size * factor, L"en-US", &out));
    };

    if (!makeFormat(textFamily, 19.0f, DWRITE_FONT_WEIGHT_NORMAL, p.textFormat) ||
        !makeFormat(textFamily, 19.0f, DWRITE_FONT_WEIGHT_NORMAL, p.placeholderFormat) ||
        !makeFormat(glyphFamily, 20.0f, DWRITE_FONT_WEIGHT_NORMAL, p.glyphFormat) ||
        !makeFormat(glyphFamily, 16.0f, DWRITE_FONT_WEIGHT_NORMAL, p.pinFormat) ||
        !makeFormat(textFamily, 14.0f, DWRITE_FONT_WEIGHT_MEDIUM, p.titleFormat) ||
        // AT4: matched runs need a non-hue cue that survives any pastel
        // accent - bold against the medium body weight, not one semibold step.
        !makeFormat(textFamily, 14.0f, DWRITE_FONT_WEIGHT_BOLD, p.titleStrongFormat) ||
        !makeFormat(textFamily, 15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, p.tileLetterFormat) ||
        !makeFormat(textFamily, 11.0f, DWRITE_FONT_WEIGHT_NORMAL, p.subtitleFormat) ||
        // AQ6: the help list's wrapped explanation body (same 14pt tier as
        // the action rows, word-wrapped instead of one clipped line).
        !makeFormat(textFamily, 14.0f, DWRITE_FONT_WEIGHT_NORMAL, p.helpFormat) ||
        // AL10: the empty-state label draws at the 12pt notice tier (AJ12)
        // in this CENTERED format (its alignment is set below); it is the
        // only centered text in the popup.
        !makeFormat(textFamily, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, p.emptyLabelFormat) ||
        !makeFormat(textFamily, 11.0f, DWRITE_FONT_WEIGHT_NORMAL, p.labelFormat) ||
        !makeFormat(textFamily, 11.0f, DWRITE_FONT_WEIGHT_NORMAL, p.keyFormat) ||
        !makeFormat(textFamily, 11.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, p.sectionFormat) ||
        !makeFormat(textFamily, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, p.modeFormat) ||
        !makeFormat(textFamily, 12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, p.statusFormat) ||
        !makeFormat(textFamily, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, p.statusNoticeFormat) ||
        !makeFormat(textFamily, 14.0f, DWRITE_FONT_WEIGHT_NORMAL, p.detailsFormat) ||
        !makeFormat(monoFamily, 14.0f, DWRITE_FONT_WEIGHT_NORMAL, p.detailsMonoFormat)) {
        return false;
    }
    configureFormat(p.textFormat.Get());
    configureFormat(p.placeholderFormat.Get());
    configureFormat(p.glyphFormat.Get());
    configureFormat(p.pinFormat.Get());
    // The pin marker is right-aligned with the timestamp below it.
    p.pinFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    configureFormat(p.titleFormat.Get());
    configureFormat(p.titleStrongFormat.Get());
    configureFormat(p.tileLetterFormat.Get());
    p.tileLetterFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    p.tileLetterFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    configureFormat(p.subtitleFormat.Get());
    configureWrappedFormat(p.helpFormat.Get());
    // AR5: a help explanation owns a two-line row, so a one-line sentence
    // centers in its band instead of hugging the top with dead space below
    // (the details formats keep NEAR: they are documents that scroll).
    p.helpFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    configureFormat(p.emptyLabelFormat.Get());
    // The one centered label: notice-tier size, centered on its row (AL10).
    p.emptyLabelFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    configureFormat(p.labelFormat.Get());
    configureFormat(p.keyFormat.Get());
    configureFormat(p.sectionFormat.Get());
    configureFormat(p.modeFormat.Get());
    configureFormat(p.statusFormat.Get());
    configureFormat(p.statusNoticeFormat.Get());
    configureWrappedFormat(p.detailsFormat.Get());
    configureWrappedFormat(p.detailsMonoFormat.Get());
    // AP5: the formats above are new objects - drop the trimming signs
    // cached for the previous ones (each is recreated on first use, at its
    // own format's size).
    p.trimSigns = {};
    p.trimSignCount = 0;
    // AV4: the timestamp is a smaller format in a shorter box; its box center
    // coincides with the title's but its baseline does not. Cache both
    // baselines' offset from their box centers so the row can align them.
    p.titleBaselineFromCenter = baselineFromCenter(p.write.Get(), p.titleFormat.Get());
    p.labelBaselineFromCenter = baselineFromCenter(p.write.Get(), p.labelFormat.Get());
    return true;
}

float drawSegment(Impl& p, tapir::util::TextFormatId id, ID2D1Brush* brush,
                    std::wstring_view text, float x, float y, float maxW, float h,
                    bool trim = true) {
    const CachedLayout* cached = layoutFor(p, id, text, maxW, h, trim);
    if (cached == nullptr || cached->layout == nullptr) return 0.0f;
    p.target->DrawTextLayout(D2D1::Point2F(x, y), cached->layout.Get(), brush,
                               D2D1_DRAW_TEXT_OPTIONS_NONE);
    return cached->width;
}

float drawSegmentCustom(Impl& p, IDWriteTextFormat* format, ID2D1Brush* brush,
                        std::wstring_view text, float x, float y, float maxW, float h,
                        bool trim = true, wchar_t delimiter = 0) {
    const CachedLayout* cached = customLayout(p, format, text, maxW, h, trim, delimiter);
    if (cached == nullptr || cached->layout == nullptr) return 0.0f;
    p.target->DrawTextLayout(D2D1::Point2F(x, y), cached->layout.Get(), brush,
                              D2D1_DRAW_TEXT_OPTIONS_CLIP);
    return cached->width;
}

float textWidth(Impl& p, tapir::util::TextFormatId id, std::wstring_view text,
                  float maxW, float h) {
    const CachedLayout* cached = layoutFor(p, id, text, maxW, h, true);
    return cached == nullptr ? 0.0f : cached->width;
}

// Measure with an uncached format (no TextFormatId slot), mirroring the
// trim=false layout drawSegmentCustom uses to draw it.
float textWidthCustom(Impl& p, IDWriteTextFormat* format, std::wstring_view text,
                      float maxW, float h) {
    const CachedLayout* cached = customLayout(p, format, text, maxW, h, false);
    return cached == nullptr ? 0.0f : cached->width;
}

void fillRounded(Impl& p, const D2D1_RECT_F& rect, float radius, ID2D1Brush* brush) {
    p.target->FillRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), brush);
}

// AP8: the one selection-accent pill shape - 4 DIP wide, full band height,
// 2 DIP radius - shared by the result list's key pill and the More menu's
// action bar (the menu's old 3 DIP bar with 6/8 DIP insets was a different
// shape from the list's). The help list's position tick reuses it muted.
void fillAccentPill(Impl& p, float left, float top, float bottom, float scale,
                    ID2D1Brush* brush) {
    if (bottom <= top) return;
    fillRounded(p, D2D1::RectF(left, top, left + 4.0f * scale, bottom), 2.0f * scale,
                brush);
}

float keyCap(Impl& p, std::wstring_view label, float x, float y, float scale,
             ID2D1Brush* brushOverride = nullptr, bool emphasized = false,
             float maxWidth = 0.0f);

// Segoe Fluent Icons code points, with Segoe MDL2 Assets fallbacks chosen where
// the older font has the same glyph. No image assets and no D2D geometry needed.
wchar_t kindGlyph(clipboard::ClipboardKind kind) noexcept {
    switch (kind) {
        case clipboard::ClipboardKind::Link:   return 0xE71B; // Link
        case clipboard::ClipboardKind::Code:   return 0xE943; // Code
        case clipboard::ClipboardKind::Path:   return 0xE8B7; // Folder
        case clipboard::ClipboardKind::Image:  return 0xE8B9; // Picture
        default:                               return 0xE8A5; // Document
    }
}

void drawKindGlyph(Impl& p, clipboard::ClipboardKind kind,
                   const D2D1_RECT_F& tile, float scale) {
    const wchar_t glyph = kindGlyph(kind);
    const float boxW = tile.right - tile.left - 4.0f * scale;
    const float boxH = tile.bottom - tile.top - 4.0f * scale;
    if (boxW <= 0.0f || boxH <= 0.0f) return;
    const CachedLayout* cached =
        customLayout(p, p.glyphFormat.Get(), std::wstring_view(&glyph, 1),
                     boxW, boxH, false);
    if (cached == nullptr || cached->layout == nullptr) return;
    // AO2: the shared glyph format is leading-aligned; center this draw on
    // its layout (the letter tile's format already centers) so the kind
    // glyph sits in the middle of the tile, not 2 DIP from its left edge.
    cached->layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    p.target->DrawTextLayout(D2D1::Point2F(tile.left + 2.0f * scale,
                                           tile.top + 2.0f * scale),
                              cached->layout.Get(), p.muted.Get(),
                              D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

// Fallback shown the moment an app row has no cached shell icon: a rounded
// surface tile (already filled by the caller) with the app name's first letter
// in the accent color. The real icon replaces it when kIconReadyMessage arrives.
void drawLetterTile(Impl& p, std::wstring_view name, const D2D1_RECT_F& tile) {
    const wchar_t letter = tapir::popup::letterTileInitial(name);
    const float w = tile.right - tile.left;
    const float h = tile.bottom - tile.top;
    if (w <= 0.0f || h <= 0.0f || p.tileLetterFormat == nullptr) return;
    const CachedLayout* cached =
        customLayout(p, p.tileLetterFormat.Get(), std::wstring_view(&letter, 1),
                     w, h, false);
    if (cached == nullptr || cached->layout == nullptr) return;
    p.target->DrawTextLayout(D2D1::Point2F(tile.left, tile.top),
                              cached->layout.Get(), p.accent.Get(),
                              D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

// Segoe Fluent Icons "Pin"; Segoe MDL2 Assets carries the same code point, so the
// fallback needs no separate table. Font only: no image asset is shipped.
constexpr wchar_t kPinGlyph = 0xE718;

// Pinned clipboard rows show the font's pin marker right-aligned on the title
// line, just above the timestamp. The glyph family ships a single weight, so
// the marker draws once at its natural weight - no double-draw faux bold.
void drawPinGlyph(Impl& p, float x, float y, float width, float height,
                  float scale, ID2D1Brush* brush) {
    (void)scale;
    const wchar_t glyph = kPinGlyph;
    const CachedLayout* cached = customLayout(
        p, p.pinFormat.Get(), std::wstring_view(&glyph, 1), width, height, false);
    if (cached == nullptr || cached->layout == nullptr || brush == nullptr) return;
    p.target->DrawTextLayout(D2D1::Point2F(x, y), cached->layout.Get(),
                              brush, D2D1_DRAW_TEXT_OPTIONS_NONE);
}

// fitToWidth is defined below with the command bar; the search-row
// placeholder fit (AS2) and drawHighlightedTitle's mode-0 segments (Y7.11)
// already need its word-boundary fit.
std::wstring fitToWidth(Impl& p, IDWriteTextFormat* format, std::wstring_view text,
                        float maxW, float h, bool wordBoundary = false);

void drawSearchRow(Impl& p, const SearchRowView& view, float scale) {
    const float width = view.widthDip * scale;
    const float height = view.heightDip * scale;
    // AP10: the 16 DIP glyph inset scales with the text factor like the glyph
    // box and the text column (16 + 20 + 16 = the 52 DIP column base), so at
    // 2.0x the glyph sits 32 DIP in with a 16 DIP gap to the text, not a
    // fixed 16 DIP inset with a 48 DIP gap.
    const float glyphX = 16.0f * p.textScale * scale;
    // Glyph box scales with the text tier (W10); the text column below is
    // 16 + box + 16 DIP, so a 40 DIP box at factor 2.0 (ends at 56 DIP)
    // never crowds the text.
    const float glyphBoxDip = popup::searchGlyphBoxDip(p.textScale);
    const float glyphW = glyphBoxDip * scale;
    // AB8/AO20: the 52 DIP text column scales with the factor via the
    // shared popup helper; it already contains the scaled glyph box and
    // both 16 DIP gaps (the old extra glyph-box growth double-counted it).
    const float textX = popup::searchTextColumnDip(p.textScale) * scale;

    std::wstring_view active = view.activeModeLabel;
    std::wstring_view inactive = view.inactiveModeLabel;
    std::wstring_view modeKey = view.modeKey;
    if (view.activeModeIndex == 1) std::swap(active, inactive);

    const float pillH = popup::pillHeightDip(p.textScale);
    const float capH = popup::keycapHeightDip(p.textScale);
    // AR3: the pill is sized as label + 16 DIP (text-scaled), so its label
    // inset must be the same scaled half-padding - a fixed 8 DIP hugged the
    // left edge once the pill grew with the text factor.
    const float pillInset = scaledTextBoxDip(8.0f, p.textScale) * scale;
    // AC5: the pill measure box scales with the text factor (120 DIP
    // base) so it cannot saturate and under-measure at 1.5x-2x text.
    const float pillMeasure = popup::pillMeasureBoxDip(p.textScale) * scale;
    // AE3: pill/key paddings scale with the text factor (same rounding
    // the popup estimators use), byte-identical at factor 1.0.
    const float activeW = active.empty()
                              ? 0.0f
                              : textWidthCustom(p, p.modeFormat.Get(), active,
                                                pillMeasure, pillH * scale) +
                                    scaledTextBoxDip(16.0f, p.textScale) * scale;
    // AQ7: the inactive pill draws in the same type tier and inset as the
    // active one (it used to be a smaller, tighter label), so the pair
    // reads as one control in two states.
    const float inactiveW = inactive.empty()
                                ? 0.0f
                                : textWidthCustom(p, p.modeFormat.Get(), inactive,
                                                  pillMeasure, pillH * scale) +
                                      scaledTextBoxDip(16.0f, p.textScale) * scale;
    // AU5: the Tab hint draws as plain text (AI11), so it reserves only its
    // text width - the old +12 DIP keycap padding left a dead tail after it.
    const float keyW = modeKey.empty()
                           ? 0.0f
                           : textWidth(p, tapir::util::TextFormatId::key, modeKey,
                                       80.0f * scale, capH * scale);
    // AJ11/AU12: the More menu filter's clear button is a square
    // keycap-sized control drawn right after the filter text, before the
    // Actions pill (AT8); it participates in the AH12 yield chain (clear,
    // then the pill) so the filter field keeps its legible minimum.
    const float clearBoxW = capH * scale;
    // AU5: one gap between neighbouring search-row controls (clear/pills/Tab).
    // AW8: scaled with the text factor like the pill insets and keycap
    // paddings it sits between (identical at factor 1.0).
    const float gapW = popup::controlGapDip(p.textScale) * scale;
    // AD11: mode pills occupy FIXED slots (Apps left, Clipboard right)
    // in both modes, so a mode switch restyles a slot instead of
    // swapping pill positions. Slot widths measure each label in the
    // mode format either way, keeping the pair's total stable.
    const bool modePair =
        (active == L"Apps" || active == L"Clipboard") && !inactive.empty();
    const auto fixedSlotW = [&](std::wstring_view label) {
        return label.empty()
                   ? 0.0f
                   : textWidthCustom(p, p.modeFormat.Get(), label,
                                     pillMeasure, pillH * scale) +
                         scaledTextBoxDip(16.0f, p.textScale) * scale;
    };
    const float appsSlotW =
        modePair ? fixedSlotW(view.activeModeIndex == 0 ? active : inactive)
                 : 0.0f;
    const float clipboardSlotW =
        modePair ? fixedSlotW(view.activeModeIndex == 1 ? active : inactive)
                 : 0.0f;
    // AH12: the query field is the one thing this row must always show.
    // At extreme narrow widths with 2.0x text the pills + Tab chip can eat
    // the whole row (the old early return then drew NOTHING - no query, no
    // pills, no chip). Yield the passive Tab chip first, then the inactive
    // pill, then the active pill, keeping a legible minimum for the text.
    // The menu row has no Tab chip or mode pills: there the filter's clear
    // button yields before its Actions pill.
    constexpr float kMinSearchTextDip = 48.0f;
    bool showTabChip = keyW > 0.0f;
    bool showFilterClear = view.showFilterClear;
    bool showPairActive = modePair;
    bool showPairInactive = modePair;
    bool showActivePill = !modePair && !active.empty();
    bool showInactivePill = !modePair && !inactive.empty();
    float slotW = 0.0f;
    float textW = 0.0f;
    const auto recomputeSearchSlots = [&]() {
        float pills = 0.0f;
        int pillCount = 0;
        if (modePair) {
            if (showPairActive) {
                pills += view.activeModeIndex == 0 ? appsSlotW : clipboardSlotW;
                ++pillCount;
            }
            if (showPairInactive) {
                pills += view.activeModeIndex == 0 ? clipboardSlotW : appsSlotW;
                ++pillCount;
            }
        } else {
            if (showActivePill) {
                pills += activeW;
                ++pillCount;
            }
            if (showInactivePill) {
                pills += inactiveW;
                ++pillCount;
            }
        }
        // AU5: the same gap separates every pair of neighbouring controls -
        // the two pills used to touch while only the Tab hint had air.
        if (pillCount > 1) pills += gapW * static_cast<float>(pillCount - 1);
        slotW = pills + (showTabChip ? keyW : 0.0f) +
                (showTabChip && pills > 0.0f ? gapW : 0.0f) +
                (showFilterClear ? clearBoxW + gapW : 0.0f);
        // AU10: use the same 16 DIP right margin the final slot clamp below
        // keeps, so the 48 DIP yield test measures the box the layout really
        // gives the text (the old 12 DIP pad made the floor a 44 DIP box).
        textW = width - textX - slotW - 16.0f * scale;
    };
    recomputeSearchSlots();
    const auto textPaintDip = [&]() {
        // AU2/AW10: the menu filter's clear button paints beside the text
        // (not in the slot group), so its box plus one full gap comes out of
        // the text's paint width too - the filter text never runs under it.
        // Its slot width above is unchanged. The query field has no clear
        // button, so it uses the full text box.
        return textW -
               (showFilterClear ? clearBoxW + 2.0f * gapW : 0.0f);
    };
    const auto starved = [&]() {
        // AP9: the 48 DIP floor is text, so it scales with the text factor
        // like every other search-row measure - at 2.0x the query keeps
        // room for ~4 characters before the inactive pill yields.
        return textPaintDip() < kMinSearchTextDip * p.textScale * scale;
    };
    if (starved()) { showTabChip = false; recomputeSearchSlots(); }
    if (starved()) { showFilterClear = false; recomputeSearchSlots(); }
    if (starved() && modePair) { showPairInactive = false; recomputeSearchSlots(); }
    if (starved()) { showInactivePill = false; recomputeSearchSlots(); }
    // AL9: the ACTIVE pill (the pair's active slot in modePair, the single
    // active pill otherwise) is the last mode affordance and never yields:
    // at extreme sizes (320 DIP at 1.5x text) at least the current mode
    // stays visible instead of the chain surrendering every affordance
    // down to the bare search glyph. If even that starves the text box
    // below zero, the clamp under the early return keeps a caret sliver
    // painted beside the pill rather than a blank row.
    if (textW <= 0.0f) {
        textW = std::min(24.0f * scale, std::max(0.0f, width - textX));
    }
    // AO18: the pill group keeps its 16 DIP right margin. When the query
    // box would run under it, the text gives way (its box shrinks to the
    // group's left edge) instead of the group sliding into the 12 DIP
    // right padding - the old shift guard was always true when a slot
    // existed, so the group always ended at 12 DIP.
    const float slotX = width - 16.0f * scale - slotW;
    if (slotX > textX) textW = std::min(textW, slotX - textX);
    // AU2: the menu filter's clear button paints beside the text, so the
    // text draws into this reduced box (see textPaintDip) while its slot
    // width stays reserved above.
    const float textPaintW = std::max(0.0f, textPaintDip());
    // Y7.8: clear last draw's pill rects BEFORE the early return below,
    // so a too-narrow frame cannot leave stale pills clickable.
    p.modePillCount = 0;
    p.filterClearShown = false;
    p.caretGeomValid = false;
    if (textW <= 0.0f || width <= 0.0f || height <= 0.0f) return;

    if (view.glyph != 0) {
        // AF11(v): filtered state tints the search-row glyph to the
        // accent, mirroring the command-bar funnel below.
        drawSegment(p, tapir::util::TextFormatId::glyph,
                    view.filtered ? p.accent.Get() : p.muted.Get(),
                    std::wstring_view(&view.glyph, 1), glyphX, 0.0f, glyphW, height);
    }

    // Z8.11: caret-visible horizontal window for over-long queries. When
    // the text is wider than its box (only then — gated by the cached
    // saturated measure), draw from the smallest start index whose span
    // to the caret fits, so typing at the end (and a mid-text caret) stays
    // visible instead of clipping the tail with the caret pinned past the
    // edge. Stateless: the window recomputes from (text, caret) each draw.
    //
    // AI9: a live IME composition is spliced into the drawn text at the
    // caret (the buffer does not contain it yet), underlined below, with
    // the caret placed inside it. The splice is display-only: click-to-
    // caret mapping is disabled while composing so no index ever crosses
    // the buffer/composition boundary.
    const bool composing = !view.composition.empty();
    std::wstring composedText;
    std::size_t compositionStart = 0;
    std::size_t compositionEnd = 0;
    if (composing) {
        const std::size_t at =
            view.caret < view.text.size() ? view.caret : view.text.size();
        composedText.reserve(view.text.size() + view.composition.size());
        composedText.append(view.text.substr(0, at));
        composedText.append(view.composition);
        composedText.append(view.text.substr(at));
        compositionStart = at;
        compositionEnd = at + view.composition.size();
    }
    const std::wstring_view shownText =
        composing ? std::wstring_view(composedText) : view.text;
    const std::size_t shownCaret =
        composing ? compositionStart +
                        std::min(view.compositionCaret, view.composition.size())
                  : (view.caret < view.text.size() ? view.caret : view.text.size());
    const std::size_t textN = shownText.size();
    const std::size_t caretAt = shownCaret;
    IDWriteTextFormat* textFormat = formatFor(p, tapir::util::TextFormatId::text);
    const auto searchWidthOf = [&](std::wstring_view part) {
        return textFormat != nullptr
                   ? textWidthCustom(p, textFormat, part, 10000.0f * scale, height)
                   : 0.0f;
    };
    std::size_t firstVisible = 0;
    // AP13/AQ2: the leading ellipsis is part of the window - measure it
    // before the search so the suffix fits beside it (the old order fit the
    // suffix to the full box, then trimmed it again under the ellipsis).
    const float ellipsisW =
        (textN > 0 && textFormat != nullptr)
            ? measurePrefix(p, tapir::util::TextFormatId::text, L"\u2026", textPaintW,
                            height, 1)
            : 0.0f;
    const float ellipsisReserve = ellipsisW < textPaintW ? ellipsisW : 0.0f;
    // AQ1: the overflow test is the untrimmed full width. The old cached
    // gate measured a TRIMMED layout, which reports less than the box
    // exactly when the text overflows, so the window never engaged.
    if (textN > 0 && textFormat != nullptr && searchWidthOf(shownText) > textPaintW) {
        firstVisible = popup::caretWindowStart(
            shownText, caretAt, textPaintW - ellipsisReserve,
            [&](std::size_t from, std::size_t count) {
                return searchWidthOf(shownText.substr(from, count));
            });
    }
    const std::wstring_view visibleText = shownText.substr(firstVisible);
    // AP13: once the caret window scrolls the query, mark the hidden prefix
    // with a leading ellipsis at the text box's left edge (the right edge
    // trims through the layout) so the line does not read as starting
    // mid-word. It takes its measured width from the text box, and relX /
    // the click-to-caret mapping start after it.
    const float leadW = firstVisible > 0 ? ellipsisReserve : 0.0f;
    const float baseX = textX + leadW;
    const auto relX = [&](std::size_t idx) {
        idx = popup::snapToCodePointBoundary(shownText, idx);
        if (idx <= firstVisible) return baseX;
        const float drawnW = std::max(0.0f, textPaintW - leadW);
        // AS5: take the x from the DRAWN layout's own hit test instead of
        // summing logical prefix widths - a bidi run reverses visual order,
        // so prefix arithmetic puts the caret (and the selection wash) on
        // the wrong side of the text.
        const CachedLayout* drawn =
            (textFormat != nullptr && !visibleText.empty() && drawnW > 0.0f)
                ? layoutFor(p, tapir::util::TextFormatId::text, visibleText,
                            drawnW, height, true)
                : nullptr;
        if (drawn != nullptr && drawn->layout != nullptr) {
            const std::size_t local = idx - firstVisible;
            FLOAT px = 0.0f;
            FLOAT py = 0.0f;
            DWRITE_HIT_TEST_METRICS metric{};
            if (local >= visibleText.size()) {
                if (SUCCEEDED(drawn->layout->HitTestTextPosition(
                        static_cast<UINT32>(visibleText.size() - 1), TRUE, &px,
                        &py, &metric))) {
                    return baseX + px;
                }
            } else if (SUCCEEDED(drawn->layout->HitTestTextPosition(
                           static_cast<UINT32>(local), FALSE, &px, &py,
                           &metric))) {
                return baseX + px;
            }
        }
        // Fallback (no layout): the old logical-prefix measure.
        if (firstVisible == 0) {
            return textX + measurePrefix(p, tapir::util::TextFormatId::text, shownText,
                                         textPaintW, height, idx);
        }
        return baseX + std::min(
                           searchWidthOf(shownText.substr(firstVisible,
                                                          idx - firstVisible)),
                           drawnW);
    };

    // AP2: the caret, the selection wash and the IME underline span the text
    // LINE, not the whole row - the row height scales with the text factor
    // while the line box stays centered inside it (paragraph alignment
    // CENTER). Read the line metrics from the layout that is drawn anyway;
    // the pre-AP2 fixed insets are the fallback when no metrics arrive.
    float lineHeight = std::max(0.0f, height - 24.0f * scale);
    {
        const CachedLayout* lineProbe =
            shownText.empty()
                ? layoutFor(p, tapir::util::TextFormatId::placeholder,
                            view.placeholder, textW, height, true)
                : layoutFor(p, tapir::util::TextFormatId::text, visibleText, textPaintW,
                            height, true);
        DWRITE_LINE_METRICS lineMetrics{};
        UINT32 lineCount = 0;
        if (lineProbe != nullptr && lineProbe->layout != nullptr &&
            SUCCEEDED(lineProbe->layout->GetLineMetrics(&lineMetrics, 1, &lineCount)) &&
            lineCount > 0 && lineMetrics.height > 0.0f) {
            lineHeight = std::min(lineMetrics.height, height);
        }
    }
    const float lineTop = (height - lineHeight) * 0.5f;
    const float lineBottom = lineTop + lineHeight;
    // AV6: the caret and the IME composition underline belong to the text,
    // so both follow the text-size factor (rounded to whole DIP) like the
    // glyphs - a hairline caret beside 2x text was a low-vision regression.
    const float caretW = popup::textStrokeDip(1.0f, p.textScale) * scale;
    const float compositionUnderlineH =
        popup::textStrokeDip(2.0f, p.textScale) * scale;

    // AE4: remember the painted text geometry so a click in the query
    // field can be mapped back to a caret index with the same metrics.
    // AI9: skipped while composing (the drawn text is not the buffer).
    if (!composing) {
        p.caretText.assign(view.text);
        p.caretFirstVisible = firstVisible;
        p.caretTextXDip = textX / scale;
        p.caretTextWDip = textPaintW / scale;
        p.caretLeadDip = leadW / scale;
        p.caretSearchHeightDip = height / scale;
        p.caretGeomValid = true;
    }
    // AI9: the IME composition/candidate windows anchor at the painted
    // caret; remember its DIP box for positionImeWindows.
    const float caretXPaint = relX(caretAt);
    p.caretPointXDip = caretXPaint / scale;
    p.caretPointTopDip = lineTop / scale;
    p.caretPointBottomDip = lineBottom / scale;
    p.caretPointValid = true;

    if (shownText.empty()) {
        // AS2: the compact placeholder is a chain of hints - fit it tail-aware
        // like the status sentence, so the LAST hint (after the final " · ")
        // survives at narrow widths instead of being the first thing trimmed.
        std::wstring placeholderShown(view.placeholder);
        IDWriteTextFormat* placeholderFormat =
            formatFor(p, tapir::util::TextFormatId::placeholder);
        if (!view.placeholder.empty() && placeholderFormat != nullptr &&
            textW > 0.0f &&
            textWidthCustom(p, placeholderFormat, view.placeholder,
                            10000.0f * scale, height) > textW) {
            const popup::HintSegments parts =
                popup::lastHintSegment(view.placeholder);
            if (!parts.tail.empty()) {
                constexpr std::wstring_view kJoin = L" \u00B7 ";
                const float tailW = textWidthCustom(
                    p, placeholderFormat, parts.tail, 10000.0f * scale, height);
                const float joinW = textWidthCustom(
                    p, placeholderFormat, kJoin, 10000.0f * scale, height);
                const float placeholderEllipsisW = textWidthCustom(
                    p, placeholderFormat, L"\u2026", 10000.0f * scale, height);
                const float headBudget = textW - tailW - joinW;
                if (headBudget >= placeholderEllipsisW) {
                    placeholderShown = fitToWidth(
                        p, placeholderFormat, parts.head, headBudget, height, true);
                    placeholderShown.append(kJoin);
                    placeholderShown.append(parts.tail);
                } else {
                    // AT1: the tail cannot share the row with any head - keep
                    // the teaching hint alone (end-trimmed) instead of
                    // character-trimming the whole chain, which used to drop
                    // exactly the hint that has no other home in this state.
                    // Below one ellipsis width the fit returns empty and the
                    // full chain stays as the clipped fallback.
                    std::wstring tailShown = fitToWidth(
                        p, placeholderFormat, parts.tail, textW, height);
                    if (!tailShown.empty()) placeholderShown = std::move(tailShown);
                }
            }
        }
        drawSegment(p, tapir::util::TextFormatId::placeholder, p.muted.Get(),
                    placeholderShown, textX, 0.0f, textW, height);
    } else {
        // AP13: the leading ellipsis marking a scrolled-off prefix. AU14: it
        // abbreviates the query, so it draws in the query's own foreground
        // token, not the muted one.
        if (leadW > 0.0f) {
            drawSegment(p, tapir::util::TextFormatId::text, p.foreground.Get(), L"\u2026",
                         textX, 0.0f, leadW + scale, height);
        }
        const std::size_t n = textN;
        std::size_t first = view.selection.first < n ? view.selection.first : n;
        std::size_t last = view.selection.second < n ? view.selection.second : n;
        if (composing) first = last = caretAt; // no selection mapping across the splice
        if (first > last) std::swap(first, last);

        if (p.highContrast && first != last) {
            // AS5: a bidi range can paint right-to-left, so its x pair is
            // normalized before it is used as a rectangle. relX snaps its
            // indices to code-point boundaries itself (AB9b).
            const float xa = relX(first);
            const float xb = relX(last);
            const float x1 = std::min(xa, xb);
            const float x2 = std::max(xa, xb);
            drawSegment(p, tapir::util::TextFormatId::text, p.foreground.Get(),
                        visibleText, baseX, 0.0f, textPaintW - leadW, height);
            p.target->FillRectangle(D2D1::RectF(x1, lineTop, x2, lineBottom),
                                     p.selection.Get());
            // AT5: repaint the WHOLE visible line clipped to the wash, not
            // the logical substring re-laid at x1 - a bidi run's visual
            // order only survives in the full layout (the old repaint
            // mirrored the selected glyphs against the wash).
            p.target->PushAxisAlignedClip(
                D2D1::RectF(x1, lineTop, x2, lineBottom),
                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            drawSegment(p, tapir::util::TextFormatId::text,
                        p.selectionForeground.Get(), visibleText, baseX, 0.0f,
                        textPaintW - leadW, height);
            p.target->PopAxisAlignedClip();
        } else {
            // AA7.11: paint the selection wash UNDER the glyphs (the
            // old order tinted the ink itself); the wash still reads
            // as the highlight behind the selected text.
            if (first != last) {
                // AS5: normalize the bidi range's visual extent.
                const float xa = relX(first);
                const float xb = relX(last);
                const float x1 = std::min(xa, xb);
                const float x2 = std::max(xa, xb);
                // AO10: the dedicated text-selection wash (0.35), not the
                // 0.10 row-fill brush, so the selected query reads as
                // selected before a replace/delete. AP2: the wash spans the
                // text line, not the row's fixed insets.
                p.target->FillRectangle(D2D1::RectF(x1, lineTop, x2, lineBottom),
                                         p.textSelection.Get());
            }
            drawSegment(p, tapir::util::TextFormatId::text, p.foreground.Get(), visibleText,
                         baseX, 0.0f, textPaintW - leadW, height);
        }
        if (composing && compositionEnd > compositionStart) {
            // AI9: underline the composition run (the drawn text shows it
            // inline; the IME's own composition window is suppressed).
            const float xa = relX(std::max(compositionStart, firstVisible));
            const float xb = relX(compositionEnd);
            // AS5: normalize the bidi run's visual extent.
            const float x1 = std::min(xa, xb);
            const float x2 = std::max(xa, xb);
            if (x2 > x1) {
                p.target->FillRectangle(
                    D2D1::RectF(x1, lineBottom - compositionUnderlineH, x2, lineBottom),
                    p.accent.Get());
            }
        }
    }

    if (!composing && !view.text.empty() && !view.ghost.empty() &&
        view.selection.first == view.selection.second && view.caret == view.text.size()) {
        const float caretX = relX(view.caret);
        // AU2/AW10: the menu filter's clear button owns the space after its
        // text, so the ghost is capped to the paint box - the two never
        // overlap (the menu itself draws no ghost, window.cpp empties it).
        const float ghostMaxW = std::max(0.0f, textX + textPaintW - caretX - caretW);
        // AU8: start the ghost one caret width right of the caret itself, so
        // the caret no longer paints over the completion's first glyph.
        // AV6: the caret width follows the text factor.
        drawSegment(p, tapir::util::TextFormatId::text,
                    p.ghostText.Get(), view.ghost, caretX + caretW,
                    0.0f, ghostMaxW, height);
    }

    // AU9: the caret hides on the blink's off phase (a one-shot timer in the
    // window flips caretVisible only while visible, focused and not demo).
    // AX7: a ranged selection is the caret's stand-in - drawing both put the
    // accent caret on the selection wash (re-shown kept query, Ctrl+A). A
    // live composition keeps its caret: its wash maps to the splice point.
    if (view.focused && view.caretVisible &&
        (composing || view.selection.first == view.selection.second)) {
        const float caretX = relX(caretAt);
        p.target->FillRectangle(D2D1::RectF(caretX, lineTop,
                                             caretX + caretW, lineBottom),
                                 p.accent.Get());
    }

    // AU2/AU12: the More menu filter's clear button hugs the painted filter
    // text instead of sitting at the row's far right (where an x read as
    // window-close chrome, ~380 DIP from the text it clears). Its width stays
    // reserved in slotW and in the AH12 yield chain above; the drawn box IS
    // the hit rect (filterClearButtonAt reads exactly these stored fields, no
    // expansion). The query field has no such button (owner decision).
    if (showFilterClear) {
        // The visible layout's measured right edge, clamped to the paint box.
        const float textRight =
            baseX + std::min(searchWidthOf(visibleText),
                             std::max(0.0f, textPaintW - leadW));
        const float clearX =
            popup::filterClearLeftDip(textRight, slotX, clearBoxW, gapW);
        const float boxTop = (height - clearBoxW) * 0.5f;
        const D2D1_RECT_F box =
            D2D1::RectF(clearX, boxTop, clearX + clearBoxW, boxTop + clearBoxW);
        const bool clearHovered = pointerIn(p, box);
        // AR2/AU2: a visible container at rest - the same surface chip a
        // keycap wears - so the x reads as a button, not decoration; the
        // hover swaps the fill and firms the outline on the same rect.
        // AY13: one small-control radius (4 DIP, the keycap's) instead of a
        // percentage of the box that drifted to 5.5 DIP.
        fillRounded(p, box, 4.0f * scale,
                    clearHovered ? p.hover.Get() : p.surface.Get());
        p.target->DrawRoundedRectangle(
            D2D1::RoundedRect(box, 4.0f * scale, 4.0f * scale),
            clearHovered ? p.hoverOutline.Get() : p.border.Get(), scale);
        // AJ11/AO17: clear affordance on the icon font (the same glyph
        // family as every other affordance), centered in its square box.
        constexpr wchar_t kClearGlyph = 0xE894; // Segoe Fluent Icons "Clear"
        const std::wstring_view clearGlyph(&kClearGlyph, 1);
        const float markW = textWidth(p, tapir::util::TextFormatId::glyph, clearGlyph,
                                      clearBoxW, clearBoxW);
        drawSegment(p, tapir::util::TextFormatId::glyph, p.muted.Get(), clearGlyph,
                    clearX + (clearBoxW - markW) * 0.5f, boxTop, clearBoxW, clearBoxW);
        p.filterClearShown = true;
        p.filterClearLeftDip = clearX / scale;
        p.filterClearTopDip = boxTop / scale;
        p.filterClearWidthDip = clearBoxW / scale;
        p.filterClearHeightDip = clearBoxW / scale;
    }

    // AO18: the slot group starts at the 16 DIP right margin (slotX,
    // computed with the text box above); the text box was already shrunk
    // so it never runs under the slot group.
    float x = slotX;
    const float pillTop = (height - pillH * scale) * 0.5f;
    // Remember the mode pills' rects for click-to-switch hit-testing. Only
    // the Apps/Clipboard pill pair is clickable; the menu's Actions pill
    // (inactive empty) stores nothing.
    p.modePillCount = 0;
    // AU11: the tested band is a 32 DIP minimum target around the drawn pill
    // (the search row is tall enough), so a click just above or below the
    // pill still switches mode. AX6: the band is for clicks and the hand
    // cursor; the hover cue itself tracks the drawn pill.
    const popup::HitRect pillBand =
        popup::expandedHitRect(0.0f, pillTop / scale, 32.0f, pillH, 32.0f);
    p.modePillTopDip = pillBand.top;
    p.modePillHeightDip = pillBand.height;
    // AX6: the drawn pill's own rect drives the hover cue (the band above
    // only the click/hand target).
    p.modePillCueTopDip = pillTop / scale;
    p.modePillCueHeightDip = pillH;
    // AL5: whether any pill actually painted — the Tab chip's 8 DIP gap
    // is reserved in slotW only beside pills (recomputeSearchSlots), so
    // the painter must advance by it only in that case.
    bool drewPill = false;
    // AU2/AU12: the menu filter's clear button draws beside the filter text
    // (above); its slot width stays reserved here so the pill group's anchor
    // and the yield rank (clear, then the Actions pill) do not move.
    if (showFilterClear) x += clearBoxW + gapW;
    if (modePair) {
        // AD11: fixed slots — Apps always left, Clipboard always right;
        // the active slot restyles in place on a mode switch. Hit rects
        // store the SLOT's mode (0 Apps, 1 Clipboard), not the role.
        // AR10: the two "active tab" idioms are intentional, not drift.
        // Here the pill is a mode TOGGLE inside the search field, so it uses
        // the popup's one selection idiom (wash + accent text, like the
        // selected result row). The Settings sidebar uses a solid accent
        // chip because it is a navigation rail on an opaque window, not a
        // toggle beside editable text.
        // AH12: a slot yielded under width starvation is not drawn and not
        // stored, so hit-testing never outlives the painted pill.
        const std::wstring_view slotLabels[2] = {
            view.activeModeIndex == 0 ? active : inactive,
            view.activeModeIndex == 1 ? active : inactive};
        const float slotWidths[2] = {appsSlotW, clipboardSlotW};
        for (int slot = 0; slot < 2; ++slot) {
            const bool isActive =
                static_cast<std::size_t>(slot) == view.activeModeIndex;
            if (isActive ? !showPairActive : !showPairInactive) continue;
            // AU5: the one gap constant separates the pair (mirrored in
            // recomputeSearchSlots' pill sum).
            if (drewPill) x += gapW;
            const float wdt = slotWidths[slot];
            // AU11: store/light the expanded target, draw the pill as before.
            const popup::HitRect hit = popup::expandedHitRect(
                x / scale, pillTop / scale, wdt / scale, pillH, 32.0f);
            if (p.modePillCount < p.modePills.size()) {
                // AU11: the band is the click/hand target; AX6: the cue
                // tracks the drawn pill, so both rects are stored.
                p.modePills[p.modePillCount] = {hit.left, hit.width, slot};
                p.modePillCues[p.modePillCount] = {x / scale, wdt / scale, slot};
                ++p.modePillCount;
            }
            const D2D1_RECT_F pill =
                D2D1::RectF(x, pillTop, x + wdt, pillTop + pillH * scale);
            // AR8: both pills are click targets - a hovered one gets the
            // same calm wash the result rows use, so the pointer state is
            // visible, not only the hand cursor. High contrast keeps its
            // system-color grounds untouched and cues with the outline only
            // (the hover brush is opaque surface there).
            // AX6: the cue tracks the DRAWN pill, while the stored hit rect
            // above (and the hand cursor) keep the 32 DIP band - the wash
            // and outline never promise a bigger pill than the one painted.
            const bool hovered = pointerIn(p, pill);
            const bool hoverWash = hovered && !p.highContrast;
            if (isActive) {
                ID2D1Brush* pillTextBrush =
                    p.highContrast ? p.selectionForeground.Get() : p.accent.Get();
                fillRounded(p, pill, pillH * 0.5f * scale, p.selection.Get());
                // AS9: the active pill already sits on the selection wash -
                // stacking the hover wash on it read as a colour wobble, not
                // a state. Hover is the outline in every mode (as HC always
                // drew it); the inactive pill keeps its wash + outline.
                if (hovered) {
                    p.target->DrawRoundedRectangle(
                        D2D1::RoundedRect(pill, pillH * 0.5f * scale,
                                          pillH * 0.5f * scale),
                        p.hoverOutline.Get(), scale);
                }
                drawSegmentCustom(p, p.modeFormat.Get(), pillTextBrush,
                                  slotLabels[slot], x + pillInset, pillTop,
                                  wdt - 2.0f * pillInset, pillH * scale, false);
            } else {
                if (hoverWash) fillRounded(p, pill, pillH * 0.5f * scale, p.hover.Get());
                drawSegmentCustom(p, p.modeFormat.Get(), p.muted.Get(),
                                  slotLabels[slot], x + pillInset, pillTop,
                                  wdt - 2.0f * pillInset, pillH * scale, false);
                // AQ7: a border-token outline, not full-opacity muted - the
                // inactive pill used to carry more weight than the active one.
                // AR8: the outline firms up while hovered.
                p.target->DrawRoundedRectangle(
                    D2D1::RoundedRect(pill, pillH * 0.5f * scale,
                                      pillH * 0.5f * scale),
                    hovered ? p.hoverOutline.Get() : p.border.Get(), scale);
            }
            drewPill = true;
            x += wdt;
        }
    } else {
        if (showActivePill) {
            // AS3/AW9: this lone Actions/Help pill only names the menu
            // context while the menu is open - it is a label, not a control
            // (no hit rect is stored; modePillAt knows only the Apps/
            // Clipboard pair and the click handler gates pills off while the
            // menu is open). Draw it like the passive Tab hint: muted text
            // with no selection wash that would promise a click. The pair
            // above keeps the wash + accent active-tab idiom because it
            // really toggles.
            drawSegmentCustom(p, p.modeFormat.Get(), p.muted.Get(), active,
                              x + pillInset, pillTop, activeW - 2.0f * pillInset,
                              pillH * scale, false);
            drewPill = true;
            x += activeW;
        }
        if (showInactivePill) {
            if (drewPill) x += gapW; // AU5: one gap between neighbouring pills
            const D2D1_RECT_F pill = D2D1::RectF(x, pillTop, x + inactiveW,
                                                 pillTop + pillH * scale);
            const bool hovered = pointerIn(p, pill);
            if (hovered && !p.highContrast) {
                fillRounded(p, pill, pillH * 0.5f * scale, p.hover.Get());
            }
            drawSegmentCustom(p, p.modeFormat.Get(), p.muted.Get(), inactive,
                              x + pillInset, pillTop, inactiveW - 2.0f * pillInset,
                              pillH * scale, false);
            // AB9c: a subtle visible outline so the inactive pill reads as
            // a clickable place, not bare text (its hit rect exists, AA7.5).
            // AQ7: border token, same tier/inset as the active pill.
            // AR8: the outline firms up while hovered.
            p.target->DrawRoundedRectangle(
                D2D1::RoundedRect(pill, pillH * 0.5f * scale,
                                  pillH * 0.5f * scale),
                hovered ? p.hoverOutline.Get() : p.border.Get(), scale);
            drewPill = true;
            x += inactiveW;
        }
    }
    if (showTabChip) {
        // AL5: advance past the Tab chip's own width as well as its gap.
        // The gap mirrors slotW's pills-only reservation (AU5: same constant).
        if (drewPill) x += gapW;
        // AI11: the Tab chip is a passive KEYBOARD hint, not a clickable cap
        // (AG8d) - draw it as plain muted text instead of a keycap box that
        // looks like every clickable cap beside it. AU5: it reserves only its
        // text width (no keycap padding), so the hint leaves no dead tail.
        // The AH12 yield order is untouched.
        drawSegment(p, tapir::util::TextFormatId::label, p.muted.Get(), modeKey, x,
                    (height - capH * scale) * 0.5f, keyW, capH * scale);
        x += keyW;
    }
}

// fitToWidth is declared above (before drawSearchRow).

float drawHighlightedTitle(Impl& p, const ResultRowView& row, float x, float y,
                            float maxW, float h, bool highContrast) {
    float used = 0.0f;
    std::size_t pos = 0;
    const wchar_t delimiter = row.tailEllipsis ? tailDelimiter(row.title) : 0;
    const bool onHighlight = highContrast && row.selected;
    ID2D1Brush* bodyBrush = onHighlight ? p.selectionForeground.Get() : p.foreground.Get();
    ID2D1Brush* matchBrush = onHighlight ? p.selectionForeground.Get() : p.accent.Get();
    // Tail modes for the final segment: 0 plain, 1 path/URL-aware
    // trimming (Link/Path), 2 simple measured prefix+ellipsis (X2,
    // Text/Code — DirectWrite trimming does not engage under NO_WRAP,
    // so the fit is measured here like fitToWidth does for the status).
    // AW6: whether the last part had to trim (and so already drew an
    // ellipsis) - nothing after a truncated part may stack a second marker
    // or paint past the first one.
    bool lastPartTrimmed = false;
    // AY3: once any part drew its truncation marker, nothing may paint after
    // it - the old loop and tail kept drawing into the sliver the trimmed
    // layout left free, putting text after the ellipsis.
    bool truncated = false;
    const auto drawPart = [&](tapir::util::TextFormatId id, ID2D1Brush* brush,
                               std::wstring_view part, int tailMode) {
        lastPartTrimmed = false;
        const float remaining = std::max(0.0f, maxW - used);
        if (tailMode == 1) {
            IDWriteTextFormat* format = formatFor(p, id);
            lastPartTrimmed =
                format != nullptr &&
                textWidthCustom(p, format, part, 10000.0f, h) > remaining;
            used += drawSegmentCustom(p, format, brush, part, x + used, y,
                                       remaining, h, true, delimiter);
        } else if (tailMode == 2) {
            IDWriteTextFormat* format = formatFor(p, id);
            if (format == nullptr || remaining <= 0.0f) return;
            const float wide = 10000.0f;
            if (textWidthCustom(p, format, part, wide, h) <= remaining) {
                used += drawSegmentCustom(p, format, brush, part, x + used, y,
                                           remaining, h, false);
                return;
            }
            std::size_t lo = 0;
            std::size_t hi = part.size();
            while (lo < hi) {
                const std::size_t mid = lo + (hi - lo + 1) / 2;
                std::wstring probe(part.substr(0, mid));
                probe.push_back(L'\u2026');
                if (textWidthCustom(p, format, probe, wide, h) <= remaining) {
                    lo = mid;
                } else {
                    hi = mid - 1;
                }
            }
            if (lo == 0 &&
                textWidthCustom(p, format, L"\u2026", wide, h) > remaining) {
                return; // below one ellipsis width: draw nothing (W9)
            }
            // AO4: the search runs in code units; never cut a surrogate pair.
            lo = popup::snapToCodePointBoundary(part, lo);
            std::wstring fitted(part.substr(0, lo));
            fitted.push_back(L'\u2026');
            lastPartTrimmed = true;
            used += drawSegmentCustom(p, format, brush, fitted, x + used, y,
                                       remaining, h, false);
        } else {
            // Y7.11: a mode-0 segment that does not fit ellipsizes at a
            // word boundary instead of hard-clipping mid-word (matched-gap
            // segments before a highlighted char, plain title tails).
            // Link/Path (mode 1) and Text/Code tail (mode 2) unchanged.
            IDWriteTextFormat* format = formatFor(p, id);
            if (format == nullptr ||
                textWidthCustom(p, format, part, 10000.0f, h) <= remaining) {
                used += drawSegment(p, id, brush, part, x + used, y, remaining, h);
            } else {
                const std::wstring fitted = fitToWidth(p, format, part, remaining,
                                                       h, true);
                lastPartTrimmed = !fitted.empty();
                used += drawSegment(p, id, brush, fitted, x + used, y, remaining, h);
            }
        }
        truncated = truncated || lastPartTrimmed;
    };
    // AS5: splitting a title into logical-order segments and painting them
    // left-to-right reorders bidi text (an RTL run's visual order is the
    // reverse of its logical order). Such a title draws as ONE layout at any
    // width: matched runs become text ranges with their own drawing effect
    // (accent brush) and weight (bold, as titleStrong, AT4) while the whole
    // title fits; an overflowing title draws the same single layout trimmed
    // with an ellipsis and no ranges (AW2: a range effect cannot follow bidi
    // reordering, but the text is never repainted as reordered segments).
    //
    // AW5: the same one-layout draw serves LTR titles with matched runs that
    // fit, so kerning and ligatures survive across a run boundary; only the
    // truncating LTR case keeps segmentation (its per-segment tail fitting is
    // what preserves a path/URL tail).
    const auto forEachMatchRun = [&](auto&& fn) {
        // AO11: scoring indices are UTF-16 code units and can point inside a
        // surrogate pair. Snap each to its code-point start and coalesce
        // adjacent matches into one strong run, so a pair (or base + mark)
        // matched on several units draws whole, once, instead of as isolated
        // surrogates or detached marks.
        std::size_t runStart = 0;
        for (std::size_t i = 0; i < row.matchedCount; ++i) {
            const std::size_t match =
                popup::snapToCodePointBoundary(row.title, row.matched[i]);
            if (match >= row.title.size()) continue;
            std::size_t end = popup::nextCodePointBoundary(row.title, match);
            while (i + 1 < row.matchedCount) {
                const std::size_t next =
                    popup::snapToCodePointBoundary(row.title, row.matched[i + 1]);
                if (next > end) break;
                end = std::max(end, popup::nextCodePointBoundary(row.title, next));
                ++i;
            }
            const std::size_t start = std::max(match, runStart);
            if (end <= start) continue;
            fn(start, end);
            runStart = end;
        }
    };
    const auto applyMatchRanges = [&](IDWriteTextLayout* layout) {
        forEachMatchRun([&](std::size_t start, std::size_t end) {
            const DWRITE_TEXT_RANGE range{static_cast<UINT32>(start),
                                          static_cast<UINT32>(end - start)};
            layout->SetDrawingEffect(matchBrush, range);
            layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, range);
        });
    };
    IDWriteTextFormat* const titleFormat =
        formatFor(p, tapir::util::TextFormatId::title);
    if (popup::textHasRtl(row.title)) {
        ComPtr<IDWriteTextLayout> layout;
        if (titleFormat != nullptr && maxW > 0.0f &&
            SUCCEEDED(p.write->CreateTextLayout(
                row.title.data(), static_cast<UINT32>(row.title.size()),
                titleFormat, maxW, h, &layout)) &&
            layout) {
            DWRITE_TEXT_METRICS metrics{};
            if (SUCCEEDED(layout->GetMetrics(&metrics))) {
                const auto trimAndDraw = [&]() {
                    DWRITE_TRIMMING trimming{};
                    trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
                    layout->SetTrimming(&trimming,
                                        trimmingSignFor(p, titleFormat));
                    layout->SetMaxWidth(maxW);
                    p.target->DrawTextLayout(D2D1::Point2F(x, y), layout.Get(),
                                              bodyBrush, D2D1_DRAW_TEXT_OPTIONS_NONE);
                    return maxW;
                };
                if (metrics.widthIncludingTrailingWhitespace <= maxW + 0.5f) {
                    applyMatchRanges(layout.Get());
                    // AX3: bold matched runs widen the layout, so the fit
                    // verdict is only trustworthy when re-read after the
                    // ranges are applied.
                    DWRITE_TEXT_METRICS styled{};
                    if (SUCCEEDED(layout->GetMetrics(&styled)) &&
                        styled.widthIncludingTrailingWhitespace <= maxW + 0.5f) {
                        layout->SetMaxWidth(maxW);
                        p.target->DrawTextLayout(D2D1::Point2F(x, y), layout.Get(),
                                                  bodyBrush,
                                                  D2D1_DRAW_TEXT_OPTIONS_NONE);
                        return std::min(styled.widthIncludingTrailingWhitespace, maxW);
                    }
                    // AX3/AW2: the bold ranges overflowed the box. Drop them
                    // and trim this SAME layout - never fall through to the
                    // segmented draw, which repaints a bidi title in logical
                    // order left-to-right.
                    const DWRITE_TEXT_RANGE all{0, static_cast<UINT32>(row.title.size())};
                    layout->SetDrawingEffect(nullptr, all);
                    layout->SetFontWeight(titleFormat->GetFontWeight(), all);
                }
                return trimAndDraw();
            }
        }
        // AY12/AX3: layout creation or metrics failed - never fall through
        // to the segmented draw, which repaints a bidi title in logical
        // order left-to-right. Best effort: one plain trimmed layout.
        return drawSegment(p, tapir::util::TextFormatId::title, bodyBrush,
                           row.title, x, y, maxW, h);
    }
    // AW5: a matched LTR title that fits draws once with ranges; plain titles
    // keep the cached single-layout path below (no per-frame layout churn).
    if (row.matchedCount > 0 && titleFormat != nullptr && maxW > 0.0f) {
        ComPtr<IDWriteTextLayout> layout;
        if (SUCCEEDED(p.write->CreateTextLayout(
                row.title.data(), static_cast<UINT32>(row.title.size()),
                titleFormat, maxW, h, &layout)) &&
            layout) {
            DWRITE_TEXT_METRICS metrics{};
            if (SUCCEEDED(layout->GetMetrics(&metrics)) &&
                metrics.widthIncludingTrailingWhitespace <= maxW + 0.5f) {
                applyMatchRanges(layout.Get());
                // AX3: the bold ranges widen the layout; only draw the one-
                // layout version when it still fits, else fall through to
                // the segmented truncating path below.
                DWRITE_TEXT_METRICS styled{};
                if (SUCCEEDED(layout->GetMetrics(&styled)) &&
                    styled.widthIncludingTrailingWhitespace <= maxW + 0.5f) {
                    p.target->DrawTextLayout(D2D1::Point2F(x, y), layout.Get(),
                                              bodyBrush, D2D1_DRAW_TEXT_OPTIONS_NONE);
                    return std::min(styled.widthIncludingTrailingWhitespace, maxW);
                }
            }
        }
    }
    // viaAlias sets matchedCount to 0, so alias matches draw a plain title.
    // The truncating case still segments (see AW5 above); the coalescing
    // rule matches forEachMatchRun.
    for (std::size_t i = 0; i < row.matchedCount && used < maxW; ++i) {
        const std::size_t match =
            popup::snapToCodePointBoundary(row.title, row.matched[i]);
        if (match < pos || match >= row.title.size()) continue;
        std::size_t end = popup::nextCodePointBoundary(row.title, match);
        while (i + 1 < row.matchedCount) {
            const std::size_t next =
                popup::snapToCodePointBoundary(row.title, row.matched[i + 1]);
            if (next > end) break;
            end = std::max(end, popup::nextCodePointBoundary(row.title, next));
            ++i;
        }
        if (match > pos) {
            drawPart(tapir::util::TextFormatId::title, bodyBrush,
                      row.title.substr(pos, match - pos), 0);
        }
        if (truncated) break;
        drawPart(tapir::util::TextFormatId::titleStrong, matchBrush,
                 row.title.substr(match, end - match), 0);
        if (truncated) break;
        pos = end;
    }
    if (pos < row.title.size() && !truncated) {
        const int tailMode = row.tailEllipsis ? 1 : (row.simpleTailEllipsis ? 2 : 0);
        if (used < maxW) {
            drawPart(tapir::util::TextFormatId::title, bodyBrush,
                     row.title.substr(pos), tailMode);
        }
        // AY3: an exact-fit run leaves `used == maxW`, so the old bare
        // ellipsis at `x + maxW - ellipsisW` painted over the last glyph.
        // There is no room left to mark the cut without corrupting the run,
        // so it stays unmarked (a trimmed part above already carries its
        // own marker, and below one ellipsis width there is nothing to
        // draw, W9).
    }
    return used;
}

void drawResultRow(Impl& p, const ResultRowView& row, float y, float width,
                    float height, float scale, bool highContrast) {
    const D2D1_RECT_F area = D2D1::RectF(8.0f * scale, y + 2.0f * scale,
                                          width - 8.0f * scale, y + height - 2.0f * scale);
    if (row.selected) {
        fillRounded(p, area, 8.0f * scale, p.selection.Get());
        // AP12: the pill slides between rows (pillOffsetDip) while the fill
        // stays snapped. Record it in list coordinates; draw() paints it
        // after the rows, unclipped across the gap. Clamping it to this
        // row's band (the old code) collapsed it to nothing at progress 0
        // and grew it in from the edge, so the slide was never visible.
        p.slidePillValid = true;
        p.slidePillTopDip = area.top / scale + row.pillOffsetDip;
        p.slidePillBottomDip = area.bottom / scale + row.pillOffsetDip;
    } else if (row.hovered) {
        // AI1: the hover marks the CAPS target while it differs from the
        // selection. It stays deliberately quieter than the selection:
        // a 1 DIP soft-accent outline (no doubled stroke) plus the
        // right-edge pill that mirrors the selection's left pill.
        fillRounded(p, area, 8.0f * scale, p.hover.Get());
        p.target->DrawRoundedRectangle(
            D2D1::RoundedRect(area, 8.0f * scale, 8.0f * scale),
            p.hoverOutline.Get(), 1.0f * scale);
        // AJ1: the hover pill is the exact mirror of the selection's left
        // pill - same 4 DIP width, full row height, 2 DIP radius - so the
        // pair reads as one cue with two ends. Only the fill/outline stay
        // calmer, which is what distinguishes inspect from selected.
        // AO6: the HC hover ground is `surface`, not the highlight ground
        // selectionForeground was derived for - the accent is corrected
        // against both window and surface, so it stays legible there.
        // AQ11: both pills sit 12 DIP from their edge, clear of the 16 DIP
        // trailing-value inset - at 14 the hover pill ran 2 DIP under the
        // timestamp's last glyph.
        fillAccentPill(p, width - 16.0f * scale, area.top, area.bottom, scale,
                       p.accent.Get());
        // AY9: record the pill so the scroll thumb's hover band can yield.
        p.hoverPillValid = true;
        p.hoverPillLeft = width - 16.0f * scale;
        p.hoverPillRight = width - 12.0f * scale;
        p.hoverPillTop = area.top;
        p.hoverPillBottom = area.bottom;
    }

    // Icon tile scales with the text tier (32 DIP at factor 1.0, centered
    // in the row); the title column starts 12 DIP past it, which keeps
    // the factor-1.0 layout (68 DIP) byte-identical.
    const float tileDip = popup::iconTileSizeDip(p.textScale);
    const float tileTopDip = std::max(0.0f, (height / scale - tileDip) * 0.5f);
    const float tileLeftDip = popup::resultTileLeftDip(p.textScale); // AB8
    const D2D1_RECT_F tile = D2D1::RectF(tileLeftDip * scale, y + tileTopDip * scale,
                                          (tileLeftDip + tileDip) * scale,
                                          y + (tileTopDip + tileDip) * scale);
    fillRounded(p, tile, 6.0f * scale, p.surface.Get());
    if (row.icon != nullptr) {
        p.target->DrawBitmap(row.icon, tile, 1.0f,
                              D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    } else if (row.letterTile) {
        drawLetterTile(p, row.title, tile);
    } else {
        drawKindGlyph(p, row.kind, tile, scale);
    }
    // AU15: one surface step with no edge let dark shell icons (Command
    // Prompt) vanish into dark presets - the tile read as an empty square.
    // The border token outlines it on every theme; drawn last so the icon
    // never covers the edge.
    p.target->DrawRoundedRectangle(
        D2D1::RoundedRect(tile, 6.0f * scale, 6.0f * scale), p.border.Get(), scale);

    // AE3: the tile→title gap scales with the text tier like the tile.
    const float titleLeftDip =
        tileLeftDip + tileDip + scaledTextBoxDip(12.0f, p.textScale);
    const float textX = titleLeftDip * scale;
    const float textW =
        std::max(1.0f, width - textX - popup::resultRowRightInsetDip(p.textScale) * scale);

    // Optical centering in the fixed row: a two-line block (title +
    // subtitle) already spans the row centered; a title-only row centers
    // its single line instead of hugging the top. A timestamp alone does
    // not make a second line — it rides the title baseline (below).
    // Inner text boxes scale with the text tier (scaledTextBoxDip) so the
    // scaled title/subtitle lines keep their 6/20/26 DIP relationships.
    const float factor = p.textScale;
    const float titleBoxH = scaledTextBoxDip(20.0f, factor);
    const float subBoxH = scaledTextBoxDip(16.0f, factor);
    const float subOffsetY = scaledTextBoxDip(26.0f, factor);
    const bool twoLine = !row.subtitle.empty();
    const float titleY =
        twoLine ? y + scaledTextBoxDip(6.0f, factor) * scale
                : y + (height - titleBoxH * scale) * 0.5f;

    // Measure the timestamp up front (W2): when it rides the title
    // baseline (single-line rows) the title must reserve its width, or a
    // long title overdraws it. On two-line rows it rides the subtitle
    // line and the title is untouched.
    const bool hasStamp = !row.timestampLabel.empty();
    // AY8: the hover pill sits at the row's right edge (16 DIP in, drawn
    // above) on the stamp's own rail, so while it paints the stamp stops
    // 4 DIP short of it and drops the one-pixel slack that reached in.
    const bool hoverPill = row.hovered && !row.selected;
    // AA7.4: the stamp now carries "Kind · time" (longer than the old
    // bare relative time), so the measure box grows to fit it whole;
    // the title reserve below consumes the measured stamp width.
    const float stampWDip =
        hasStamp ? textWidth(p, tapir::util::TextFormatId::label,
                             row.timestampLabel, scaledTextBoxDip(220.0f, factor),
                             subBoxH * scale) /
                       scale
                 : 0.0f;
    const bool stampOnTitle = hasStamp && row.subtitle.empty();

    // The marker is a shape, not a label: it sits on the title line so the
    // title stops short of it and nothing lands in the right label slot.
    float titleW = textW;
    // AO3: the trailing column's inset scales with the text factor, the same
    // helper the title reserve and pinMarkerLayout use. The timestamp always
    // stops on this one rail; the pin moves around IT (AU13).
    const float stampRightDip = width / scale - popup::resultRowRightInsetDip(p.textScale);
    // AR9: the stamp is a guest on the title/subtitle line - cap it so the
    // text column keeps the same 32 DIP * factor minimal run the pin marker
    // guarantees, and never start it left of the text column (it used to
    // reserve up to 220 DIP with no floor and could start left of the title).
    const popup::TimestampColumn stamp =
        hasStamp ? popup::timestampColumnLayout(titleLeftDip, stampRightDip,
                                                stampWDip, factor)
                 : popup::TimestampColumn{};
    if (row.pinned) {
        const popup::PinMarker marker =
            popup::pinMarkerLayout(width / scale, titleLeftDip, factor);
        if (marker.width > 0.0f) {
            // AU13: when the timestamp shares the title line the pin sits
            // just left of it instead of pushing the stamp 16 DIP off the
            // shared right rail - a mixed list used to end its timestamps on
            // two rails. Without a title-line stamp the marker keeps the
            // right-inset slot. AW1: beside the stamp, the pin still owes the
            // title its minimal run - pinLeftBesideStampDip returns 0 (drop)
            // when the stamp's cap and the pin together would crush it.
            const float pinLeftDip =
                stampOnTitle && stamp.widthDip > 0.0f
                    ? popup::pinLeftBesideStampDip(stamp.xDip, marker.width,
                                                   titleLeftDip, factor)
                    : marker.left;
            if (pinLeftDip > 0.0f) {
                ID2D1Brush* pinBrush =
                    highContrast
                        ? (row.selected ? p.selectionForeground.Get()
                                        : p.foreground.Get())
                        : p.accent.Get();
                drawPinGlyph(p, pinLeftDip * scale, titleY,
                             marker.width * scale,
                             popup::pinGlyphHeightDip(factor) * scale, scale,
                             pinBrush);
                titleW =
                    std::max(1.0f, (pinLeftDip - scaledTextBoxDip(8.0f, factor) -
                                   titleLeftDip) * scale);
            }
        }
    }
    if (stampOnTitle) {
        // The title stops at whichever trailing guest comes first: the pin
        // beside the stamp (AU13) or the stamp itself.
        titleW = std::min(
            titleW,
            popup::titleWidthReservingTimestampDip(textW / scale, stamp.widthDip,
                                                   true, factor) *
                scale);
    }
    drawHighlightedTitle(p, row, textX, titleY, titleW, titleBoxH * scale,
                         highContrast);

    float subtitleW = textW;
    const bool onHighlight = highContrast && row.selected;
    ID2D1Brush* mutedBrush = onHighlight ? p.selectionForeground.Get() : p.muted.Get();
    if (hasStamp) {
        // No subtitle: the timestamp rides the title baseline (AV4: measured
        // from DWRITE_LINE_METRICS - the two boxes share a center but not a
        // baseline, 11pt vs 14pt) instead of a phantom second line.
        const float stampY =
            row.subtitle.empty()
                ? titleY + (titleBoxH - subBoxH) * 0.5f * scale +
                      (p.titleBaselineFromCenter - p.labelBaselineFromCenter) * scale
                : y + subOffsetY * scale;
        const float stampShownDip =
            hoverPill ? std::min(stamp.widthDip,
                                 std::max(0.0f, stampRightDip - 4.0f - stamp.xDip))
                      : stamp.widthDip;
        if (stampShownDip > 0.0f) {
            drawSegment(p, tapir::util::TextFormatId::label, mutedBrush,
                        row.timestampLabel, stamp.xDip * scale, stampY,
                        stampShownDip * scale + (hoverPill ? 0.0f : scale),
                        subBoxH * scale);
            subtitleW =
                std::max(1.0f, stamp.xDip * scale - textX -
                                   scaledTextBoxDip(8.0f, factor) * scale);
        }
    }
    if (!row.subtitle.empty()) {
        if (row.tailEllipsis) {
            drawSegmentCustom(p, p.subtitleFormat.Get(), mutedBrush, row.subtitle,
                              textX, y + subOffsetY * scale, subtitleW, subBoxH * scale,
                              true, tailDelimiter(row.subtitle));
        } else {
            drawSegment(p, tapir::util::TextFormatId::subtitle, mutedBrush,
                         row.subtitle, textX, y + subOffsetY * scale, subtitleW,
                         subBoxH * scale);
        }
    }
}

float keyCap(Impl& p, std::wstring_view label, float x, float y, float scale,
             ID2D1Brush* brushOverride, bool emphasized, float maxWidth) {
    const float capHeight = popup::keycapHeightDip(p.textScale) * scale;
    // AC5: measure box scales with the text factor (160 DIP base).
    // AY4: a caller can cap the keycap's text (the 320 DIP floor with the
    // armed confirm chord) so a never-yielding cap cannot starve the
    // primary; the layout trims with its own ellipsis inside the box.
    const float measureBox = popup::keycapMeasureBoxDip(p.textScale) * scale;
    const float boxW =
        maxWidth > 0.0f
            ? std::min(measureBox,
                       std::max(0.0f, maxWidth - scaledTextBoxDip(12.0f, p.textScale) * scale))
            : measureBox;
    const float labelW = textWidth(p, tapir::util::TextFormatId::key, label,
                                    boxW, capHeight);
    // AE3: keycap padding/gap scale with the text factor (the estimator
    // mirrors these exact terms — see estimatedCapBlockDip).
    const float capW = labelW + scaledTextBoxDip(12.0f, p.textScale) * scale;
    const D2D1_RECT_F capRect = D2D1::RectF(x, y, x + capW, y + capHeight);
    // AU7: in HC the accent is corrected for text CONTRAST, so an accented
    // primary cap read as the same light chip as every other cap. Emphasize
    // structurally instead - the system highlight ground with highlight text,
    // like the active mode pill - so "Enter is primary" survives the
    // accessibility palette.
    const bool hcEmphasis = emphasized && p.highContrast;
    fillRounded(p, capRect, 4.0f * scale,
                hcEmphasis ? p.selection.Get() : p.surface.Get());
    // AR8: every cap is clickable but looked identical under the pointer -
    // give a hovered keycap the row-hover wash and its soft outline.
    // AS7: the hover cue follows the STORED hit rect (the whole cap block,
    // keycap + label, as clipped), not the keycap-only box: the hand and the
    // click already cover the block, so hovering its label half must light
    // the same extent. storeCap runs immediately before every keyCap call.
    // AU3: the wash and outline paint over that same stored rect (clamped to
    // the cap's line), not the keycap-only box - the label half of the
    // target used to light nothing.
    D2D1_RECT_F cueRect = capRect;
    if (p.capCount > 0) {
        const Impl::CapHit& hit = p.caps[p.capCount - 1];
        cueRect = D2D1::RectF(hit.left * scale, hit.top * scale,
                             (hit.left + hit.width) * scale,
                             (hit.top + hit.height) * scale);
    }
    if (pointerIn(p, cueRect)) {
        if (!hcEmphasis) fillRounded(p, cueRect, 4.0f * scale, p.hover.Get());
        p.target->DrawRoundedRectangle(
            D2D1::RoundedRect(cueRect, 4.0f * scale, 4.0f * scale),
            p.hoverOutline.Get(), scale);
    }
    drawSegment(p, tapir::util::TextFormatId::key,
                hcEmphasis ? p.selectionForeground.Get()
                           : (brushOverride != nullptr ? brushOverride
                                                       : p.key.Get()),
                label, x + scaledTextBoxDip(6.0f, p.textScale) * scale, y,
                labelW + scale, capHeight);
    return capW;
}

// Returns the card's bottom edge (the command bar draws there while the
// menu is open); the search-height top when nothing was drawn.
float drawMoreMenu(Impl& p, const MoreMenuView& menu, float width, float scale) {
    const float factor = p.textScale;
    // AQ6: help rows wrap, so they are two action rows tall.
    // AS1: captions are compact section headers instead - per-row heights
    // from the one shared source (popup::menuRowHeightDip) that the viewport
    // count, hit-testing and AT rects consume too.
    const float rowPad = popup::menuRowPaddingDip(factor);
    const float cardPad = popup::menuCardPaddingDip(factor);
    // AY5: the card's side margin is the command bar's own scaled margin
    // (16 DIP at factor 1.0), not a fixed 16 beside a bar that grows -
    // hit-testing and the AT rects receive the same value.
    const float sideMargin = popup::commandBarMarginDip(factor) * scale;
    const float menuWidth = width - 2.0f * sideMargin;
    const float y = popup::searchRowHeightDip(factor) * scale +
                    popup::menuTopGapDip(factor) * scale;
    if (menuWidth <= 0.0f) return y;
    if (menu.rowCount == 0 && menu.rows == nullptr) return y;

    const bool empty = menu.rowCount == 0;
    // AD10: draw only the visible viewport slice; the card height,
    // hit-testing and AT rects all key on the same slice.
    const std::size_t firstRow =
        empty ? 0 : std::min(menu.firstVisibleRow, menu.rowCount - 1);
    const std::size_t visibleCount =
        empty ? 1
              : (menu.visibleRowCount > 0
                     ? std::min(menu.visibleRowCount,
                                menu.rowCount - firstRow)
                     : menu.rowCount - firstRow);
    const std::size_t count = visibleCount;
    // AS1: caption flags for the absolute row order (the one row property the
    // mixed-height sums need).
    std::array<bool, popup::kMaxMoreActions> headerFlags{};
    const std::size_t flagCount = std::min(menu.rowCount, headerFlags.size());
    for (std::size_t i = 0; i < flagCount; ++i) {
        headerFlags[i] = menu.rows[i].header;
    }
    const std::span<const bool> flags(headerFlags.data(), flagCount);
    const float plainPitchDip = popup::menuRowPitchDip(menu.help, factor);
    const float visibleBandDip =
        empty ? plainPitchDip
              : popup::menuRowsHeightDip(flags, menu.help, factor, firstRow, count);
    const float x = sideMargin;
    // AQ13: the text column's insets scale with the text factor like every
    // band in the menu (the list header indent does); the card's side margin
    // above now scales with the same factor and is shared with hit-testing.
    const float textInset = scaledTextBoxDip(20.0f, factor);
    const float textTrailing = scaledTextBoxDip(12.0f, factor);
    // Naming band for the selected item (section-header height, muted
    // section-style text); omitted entirely when there is no item to name.
    const float headerHeight =
        menu.itemLabel.empty() ? 0.0f : popup::sectionHeaderHeightDip(factor) * scale;
    const float menuHeight =
        headerHeight + visibleBandDip * scale + cardPad * scale;
    const D2D1_RECT_F card = D2D1::RectF(x, y, x + menuWidth, y + menuHeight);
    fillRounded(p, card, 8.0f * scale, p.surface.Get());
    // AG8f: the card outline is chrome, not text - use the subtle border
    // token (foreground at the 0.10 alpha convention) instead of a
    // full-opacity muted stroke that read as heavy as the labels.
    p.target->DrawRoundedRectangle(D2D1::RoundedRect(card, 8.0f * scale, 8.0f * scale),
                                    p.border.Get(), scale);

    if (!menu.itemLabel.empty()) {
        // AP14: the naming band is the surface's TITLE, not another group
        // caption - it draws in the mode-pill tier (12pt semibold) at full
        // foreground, so it never reads as a sibling of the Keyboard/Mouse
        // captions below (which keep the muted section style).
        // AY11: the mode format centers its line, so the text box must be the
        // whole band - the old y+rowPad box centered the title 3 DIP low.
        drawSegmentCustom(p, p.modeFormat.Get(), p.foreground.Get(), menu.itemLabel,
                           x + textInset * scale, y,
                           menuWidth - (textInset + textTrailing) * scale,
                           headerHeight);
    }

    float rowY = y + headerHeight + rowPad * scale;
    for (std::size_t i = 0; i < count; ++i) {
        const bool selected = !empty && menu.rows[firstRow + i].selected;
        const bool headerRow = !empty && menu.rows[firstRow + i].header;
        // AS1: the row's own band - captions are compact, explanations keep
        // the two-line help pitch (the same source as the viewport count).
        const float rowBandDip =
            empty ? plainPitchDip
                  : popup::menuRowBandDip(menu.help, headerRow, factor);
        const float rowBand = rowBandDip * scale;
        const D2D1_RECT_F row = D2D1::RectF(x + 4.0f * scale, rowY,
                                             x + menuWidth - 4.0f * scale,
                                             rowY + rowBand - 2.0f * scale);
        if (headerRow) {
            // AG8e: group caption - section-style muted text, no row
            // chrome, no selection, sits a touch lower to separate groups.
            drawSegmentCustom(p, p.sectionFormat.Get(), p.muted.Get(),
                               menu.rows[firstRow + i].label, x + textInset * scale,
                               rowY + 4.0f * scale,
                               menuWidth - (textInset + textTrailing) * scale,
                               rowBand - 6.0f * scale);
            rowY += rowBand;
            continue;
        }
        if (selected && !menu.help) {
            // AD7/AF8: help rows carry NO action chrome at all — no
            // selection fill and no accent bar (the bar made explained
            // text look actionable; Enter/Esc closes, said in the band).
            // Keyboard position in help reads from the label weight
            // below (foreground vs muted), not from action chrome.
            // AY13: the surface radius (8 DIP) the result rows and card use.
            fillRounded(p, row, 8.0f * scale, p.selection.Get());
            fillAccentPill(p, x + 8.0f * scale, row.top, row.bottom, scale,
                           p.highContrast ? p.selectionForeground.Get()
                                          : p.accent.Get());
        } else if (selected && menu.help) {
            // AM10: the keyboard position in help read from label weight
            // alone (foreground vs muted) - too faint a cue. A subdued
            // muted tick at the bar position (no fill, no accent) marks
            // the row without the actionable chrome AF8 removed: help
            // rows stay non-actionable (Enter/Esc closes, said in the
            // band), the tick only says "you are here". AP8: the tick is
            // the same 4 DIP full-height pill, only muted.
            fillAccentPill(p, x + 8.0f * scale, row.top, row.bottom, scale,
                           p.muted.Get());
        }
        const std::wstring_view label =
            empty ? (menu.help ? L"No matching help" : L"No actions")
                  : menu.rows[firstRow + i].label;
        // AV5: the empty menu message keeps the action rows' 14pt tier - an
        // 11pt subtitle made it read as a different kind of text.
        const tapir::util::TextFormatId labelFormat = tapir::util::TextFormatId::title;
        ID2D1Brush* labelBrush =
            selected && p.highContrast ? p.selectionForeground.Get() : p.foreground.Get();
        // AY10: the empty message is a notice, not an action row - muted
        // while real rows keep their foreground weight.
        if (empty) labelBrush = p.muted.Get();
        if (menu.help) {
            // AF8: non-interactive styling — unselected help rows sit
            // muted; the keyboard-highlighted explanation alone is full
            // foreground (position cue, not an action affordance).
            labelBrush = selected ? p.foreground.Get() : p.muted.Get();
        }
        if (menu.help) {
            // AQ6: the explanation wraps inside its two-line row; a longer
            // one ellipsizes on the last line instead of vanishing mid-word.
            drawSegmentCustom(p, p.helpFormat.Get(), labelBrush, label,
                              x + textInset * scale, rowY,
                              menuWidth - (textInset + textTrailing) * scale,
                              rowBand - 2.0f * scale);
        } else {
            drawSegment(p, labelFormat, labelBrush, label, x + textInset * scale, rowY,
                        menuWidth - (textInset + textTrailing) * scale,
                        rowBand - 2.0f * scale);
        }
        rowY += rowBand;
    }
    // AO8: the card is a scrolling viewport when the work-area cap hides rows;
    // the list's 4 DIP track + thumb at the card's right edge is the overflow
    // cue (same pure geometry, shown only when rows differ; AR4 keeps the
    // non-draggable menu thumb at the calm muted rest weight).
    {
        const float trackTop = y + headerHeight + rowPad * scale;
        // AS1: the thumb maps mixed row heights - visible band against the
        // whole band, offset by the rows above the viewport.
        const float totalBandDip =
            empty ? plainPitchDip
                  : popup::menuRowsHeightDip(flags, menu.help, factor, 0,
                                             menu.rowCount);
        const float offsetBandDip =
            empty ? 0.0f
                  : popup::menuRowsHeightDip(flags, menu.help, factor, 0, firstRow);
        const popup::ScrollThumbGeometry thumb = popup::scrollThumbForBands(
            totalBandDip, visibleBandDip, offsetBandDip, visibleBandDip);
        if (thumb.show) {
            const float trackX = x + menuWidth - 8.0f * scale;
            const float trackBottom = trackTop + visibleBandDip * scale;
            fillRounded(p, D2D1::RectF(trackX, trackTop,
                                        trackX + kScrollThumbWidthDip * scale,
                                        trackBottom), scale, p.separator.Get());
            const float thumbTop = trackTop + thumb.offsetDip * scale;
            // AR4: the menu thumb is not draggable, so it keeps the calm
            // rest weight the list/pane thumbs use when idle.
            fillRounded(p, D2D1::RectF(trackX, thumbTop,
                                        trackX + kScrollThumbWidthDip * scale,
                                        thumbTop + thumb.heightDip * scale),
                         scale, p.muted.Get());
        }
    }
    return y + menuHeight;
}

void drawDetailsPane(Impl& p, const DetailsView& view, float x, float y, float width,
                      float height, float scale) {
    // Y5: reset per draw; set from the measured metrics below.
    p.detailsMaxScrollDip = 0.0f;
    p.detailsThumb = ScrollThumbInfo{};
    if (width <= 0.0f || height <= 0.0f) return;

    p.target->FillRectangle(D2D1::RectF(x, y, x + width, y + height),
                             p.detailsBackground.Get());
    // AY7: the pane's left rule is vertical; snap its x to device pixels.
    const popup::SnappedHairlineDip leftRule = popup::snapHairline(x, p.dpiScale);
    p.target->FillRectangle(
        D2D1::RectF(leftRule.start, y, leftRule.start + leftRule.thickness, y + height),
        p.separator.Get());

    // AT7: the padding and the label gap scale with the text factor like the
    // height floor reserves them (detailsPaneChromeDip), so the label band
    // and footer never crowd the text at 1.5x-2x.
    const float pad = scaledTextBoxDip(16.0f, p.textScale) * scale;
    const float labelGap = scaledTextBoxDip(8.0f, p.textScale) * scale;
    const float contentX = x + pad;
    const float contentW = width - 2.0f * pad;
    const bool hasFooter = !view.footerType.empty() || !view.footerCharCount.empty() ||
                           !view.footerCopied.empty();
    // Y7.7: the footer always stacks on two lines. The old three-thirds
    // row was dead code: the pane is a fixed 280 DIP (details_layout
    // kWidthDip), so contentW is 248 DIP at factor 1 and never reaches a
    // 300 DIP thirds threshold. ui-spec makes no thirds promise for the
    // details footer (its Details pane line describes only showing the
    // full text and wheel scrolling), so the dead branch is removed.
    const bool footerStacked = hasFooter;
    // Footer band and boxes scale with the text tier (V3): bands 24/44
    // DIP and the 18 DIP box at factor 1.0, via the shared popup helpers.
    const float footerH =
        hasFooter ? popup::detailsFooterBandDip(footerStacked, p.textScale) * scale
                  : 0.0f;
    const float footerBoxH = popup::detailsFooterBoxDip(p.textScale) * scale;
    const float contentBottom = y + height - pad - footerH;
    if (contentW <= 0.0f || contentBottom <= y + pad) return;

    // AL13: label and scrolling text clip separately (one shared clip
    // let scrolled lines paint over the label, resting mid-glyph).
    const float labelH = scaledTextBoxDip(20.0f, p.textScale) * scale;
    p.target->PushAxisAlignedClip(D2D1::RectF(contentX, y + pad,
                                               contentX + contentW, y + pad + labelH),
                                   D2D1_ANTIALIAS_MODE_ALIASED);

    // AY2: the pane's label is its title, not a caption of the footer below
    // it - the same mode-pill tier and foreground weight the menu naming
    // band uses (AP14), inside the 20 DIP band the chrome already reserves.
    drawSegmentCustom(p, p.modeFormat.Get(), p.foreground.Get(), view.label,
                      contentX, y + pad, contentW, labelH);
    p.target->PopAxisAlignedClip();

    const float textY = y + pad + labelH + labelGap;
    const float textH = contentBottom - textY;
    DWRITE_TEXT_METRICS metrics{};
    bool hasMetrics = false;
    // AO15: the line-snapped offset the text was drawn at; the scroll thumb
    // below must use the same value (0 until the layout measured).
    float paintedScrollPx = 0.0f;
    if (textH > 0.0f) {
        bool hasText = false;
        for (const wchar_t ch : view.text) {
            if (ch != L' ' && ch != L'\t' && ch != L'\r' && ch != L'\n') {
                hasText = true;
                break;
            }
        }
        if (hasText) {
            // AO12: mono details takes the same cache path as proportional
            // text - the format id is part of the layout key, so the two
            // never collide, and large text of either format reuses the
            // one slot below.
            const tapir::util::TextFormatId detailsId =
                view.monospace ? tapir::util::TextFormatId::detailsMono
                               : tapir::util::TextFormatId::details;
            const CachedLayout* cached = nullptr;
            if (view.text.size() <= kMaxCachedDetailsChars) {
                cached = layoutFor(p, detailsId, view.text, contentW, 1.0e6f,
                                    false, true);
            } else {
                // AJ10: text above the bounded cache's cap gets one dedicated
                // slot, so wheel notches and hover churn on the same entry
                // reuse both the layout and the measured height.
                // Caveat: the key is a 64-bit FNV-1a hash + size + width. A
                // collision (astronomically unlikely) would reuse the wrong
                // layout; the size check narrows it further but does not make
                // it impossible. Cost: hashing is O(text) per draw - linear
                // but cheap (a few hundred microseconds at 1 MB) next to the
                // CreateTextLayout/GetMetrics it replaces.
                const std::uint64_t hash = tapir::util::textHash(view.text);
                if (p.largeDetailsLayout.layout != nullptr &&
                    hash == p.largeDetailsHash &&
                    view.text.size() == p.largeDetailsSize &&
                    contentW == p.largeDetailsWidth &&
                    view.monospace == p.largeDetailsMono) {
                    cached = &p.largeDetailsLayout;
                } else {
                    const CachedLayout* made = layoutFor(
                        p, detailsId, view.text,
                        contentW, 1.0e6f, false, false);
                    if (made != nullptr) {
                        p.largeDetailsHash = hash;
                        p.largeDetailsSize = view.text.size();
                        p.largeDetailsWidth = contentW;
                        p.largeDetailsMono = view.monospace;
                        p.largeDetailsLayout = *made;
                        cached = &p.largeDetailsLayout;
                    }
                }
            }
            // AO15: the thumb must use the same line-snapped offset the
            // text is drawn at, so keep the painted value here.
            if (cached != nullptr && cached->layout != nullptr) {
                float scroll = view.scrollDip * scale;
                if (SUCCEEDED(cached->layout->GetMetrics(&metrics))) {
                    hasMetrics = true;
                    const float maxScrollPx =
                        std::max(0.0f, metrics.height - textH);
                    scroll = std::clamp(scroll, 0.0f, maxScrollPx);
                    // Y5: publish the same maximum (in DIP) the display
                    // clamp derives, so the stored offset can be clamped.
                    p.detailsMaxScrollDip =
                        scale > 0.0f ? maxScrollPx / scale : 0.0f;
                    // AL13: rest on whole lines (flush at the maximum),
                    // never clipped mid-glyph at the text top.
                    if (scale > 0.0f && metrics.lineCount > 0) {
                        const float lineHeightDip =
                            (metrics.height /
                             static_cast<float>(metrics.lineCount)) /
                            scale;
                        scroll = popup::snappedDetailsScrollDip(
                                     scroll / scale, lineHeightDip,
                                     maxScrollPx / scale) *
                                 scale;
                    }
                    paintedScrollPx = scroll;
                }
                p.target->PushAxisAlignedClip(
                    D2D1::RectF(contentX, textY, contentX + contentW, contentBottom),
                    D2D1_ANTIALIAS_MODE_ALIASED);
                p.target->DrawTextLayout(D2D1::Point2F(contentX, textY - scroll),
                                          cached->layout.Get(), p.foreground.Get(),
                                          D2D1_DRAW_TEXT_OPTIONS_CLIP);
                p.target->PopAxisAlignedClip();
            }
        } else {
            drawSegment(p, tapir::util::TextFormatId::details, p.muted.Get(), view.emptyLabel,
                         contentX, textY, contentW, textH, false);
        }
    }

    if (hasFooter) {
        // Stacked footer (Y7.7: no thirds row — see footerStacked above).
        const float footerTop = y + height - pad - footerH;
        // AY7: snapped to whole device pixels (see snapHairline).
        const popup::SnappedHairlineDip footerRule =
            popup::snapHairline(footerTop, p.dpiScale);
        p.target->FillRectangle(D2D1::RectF(contentX, footerRule.start,
                                             contentX + contentW,
                                             footerRule.start + footerRule.thickness),
                                p.separator.Get());
        const float line1Y = footerTop + scaledTextBoxDip(4.0f, p.textScale) * scale;
        const float line2Y = footerTop + scaledTextBoxDip(24.0f, p.textScale) * scale;
        if (popup::detailsFooterStacksColumns(contentW / scale)) {
            // AB8 min-width guard: below 180 DIP the 45/55% columns
            // crush, so line 1 carries the type alone and line 2 the
            // copied time with the char count.
            std::wstring line2(view.footerCopied);
            if (!view.footerCopied.empty() && !view.footerCharCount.empty())
                line2 += L" \u00b7 ";
            line2.append(view.footerCharCount);
            drawSegment(p, tapir::util::TextFormatId::label, p.muted.Get(), view.footerType,
                         contentX, line1Y, contentW, footerBoxH);
            drawSegment(p, tapir::util::TextFormatId::label, p.muted.Get(), line2,
                         contentX, line2Y, contentW, footerBoxH);
        } else {
            // AQ3: size the type column to its own measured text and give
            // the rest to the copied stamp. The old 45/55 split left the
            // stamp ~112 DIP of its ~146 DIP cross-year width ("18 Dec 2026
            // 3:24 PM"), so the time of day was trimmed away.
            const float typeMeasured =
                textWidth(p, tapir::util::TextFormatId::label, view.footerType,
                          contentW, footerBoxH);
            const float typeW =
                typeMeasured > 0.0f ? std::min(contentW, typeMeasured + scale)
                                    : 0.0f;
            drawSegment(p, tapir::util::TextFormatId::label, p.muted.Get(), view.footerType,
                         contentX, line1Y, typeW, footerBoxH);
            const float stampX =
                contentX + (typeW > 0.0f ? typeW + 8.0f * scale : 0.0f);
            drawSegment(p, tapir::util::TextFormatId::label, p.muted.Get(), view.footerCopied,
                         stampX, line1Y,
                         std::max(0.0f, contentX + contentW - stampX), footerBoxH);
            drawSegment(p, tapir::util::TextFormatId::label, p.muted.Get(),
                         view.footerCharCount, contentX, line2Y, contentW, footerBoxH);
        }
    }

    // Track + thumb only when the content actually overflows the pane.
    if (hasMetrics && metrics.height > textH + scale) {
        // AO14: the details pane uses the same 4 DIP track/thumb as the
        // result list (right edge 4 DIP inside the pane, like the list's),
        // so the window's 16 DIP drag band is identical for both.
        const float trackX = x + width - 8.0f * scale;
        const float trackTop = y + pad + labelH + labelGap;
        const float trackH = contentBottom - trackTop;
        if (trackH > 0.0f) {
            fillRounded(p, D2D1::RectF(trackX, trackTop,
                                        trackX + kScrollThumbWidthDip * scale,
                                        trackTop + trackH), scale, p.separator.Get());
            const float visible = std::clamp(textH / std::max(metrics.height, textH),
                                              0.05f, 1.0f);
            const float thumbH = std::max(8.0f * scale, trackH * visible);
            const float maxScroll = std::max(scale, metrics.height - textH);
            // AO15: same snapped offset the text was drawn at.
            const float scroll = std::clamp(paintedScrollPx, 0.0f, maxScroll);
            const float thumbY = trackTop + (trackH - thumbH) * (scroll / maxScroll);
            const D2D1_RECT_F thumbRect =
                D2D1::RectF(trackX, thumbY,
                            trackX + kScrollThumbWidthDip * scale, thumbY + thumbH);
            // AR4: same rest/hot rule (and forgiving band) as the list thumb.
            const D2D1_RECT_F thumbBand =
                D2D1::RectF(thumbRect.left - 6.0f * scale, thumbRect.top,
                            thumbRect.right + 6.0f * scale, thumbRect.bottom);
            const bool thumbHot =
                p.detailsThumbDragged || pointerIn(p, thumbBand);
            fillRounded(p, thumbRect, scale,
                        thumbHot ? p.accent.Get() : p.muted.Get());
            // AJ9: record the same geometry the list thumb records, so the
            // window can drag this thumb instead of leaving it inert.
            p.detailsThumb.shown = true;
            p.detailsThumb.leftDip = trackX / scale;
            p.detailsThumb.topDip = thumbY / scale;
            p.detailsThumb.widthDip = kScrollThumbWidthDip;
            p.detailsThumb.heightDip = thumbH / scale;
            p.detailsThumb.trackTopDip = trackTop / scale;
            p.detailsThumb.trackHeightDip = trackH / scale;
            p.detailsThumb.maxScrollDip = maxScroll / scale;
        }
    }
}

// AX2/AW7: the primary cap's one emphasis brush. The accent is an emphasis
// only while it out-contrasts the muted secondary keys on the keycap ground;
// in light presets a dark accent can measure below muted, so foreground (the
// strongest text token) takes over there. One helper so the full and the
// ellipsized primary branches cannot disagree.
ID2D1Brush* emphasisKeyBrush(Impl& p) {
    return tapir::render::accentOutContrastsMuted(
               p.colors.accent, p.colors.muted, p.colors.surface)
               ? p.accent.Get()
               : p.foreground.Get();
}

void drawActionBlock(Impl& p, std::wstring_view key, std::wstring_view label,
                     float x, float capY, float height, float scale,
                     bool dimmed = false, bool subdued = false,
                     bool emphasized = false, float keyMaxWidth = 0.0f) {
    // AF2/AV2: a dimmed cap (Delete at the caret end) draws in the dedicated
    // disabled token for both key and label - visible, but clearly inert,
    // and never the ghost completion token (which means "suggestion").
    // AG3: a subdued cap (the secondary-cap step) keeps its label but loses
    // the key's full-weight foreground, so the primary and Actions read
    // first. AV3: at rest every cap but the primary and Actions is subdued;
    // while a status is live the rank-1 contextual hints keep that step.
    // AT3: the primary cap carries the one emphasis of the bar - its keycap
    // text in the accent - so Enter no longer reads identical to every
    // secondary cap. The label stays muted like the rest. AW7: the accent is
    // only an emphasis while it out-contrasts the muted secondary keys on
    // the keycap ground; in light presets a dark accent can measure below
    // muted, so foreground (the strongest text token) takes over there.
    ID2D1Brush* const keyBrush =
        emphasized
            ? emphasisKeyBrush(p)
            : (dimmed ? p.disabledText.Get()
                      : (subdued ? p.muted.Get() : nullptr));
    const float capW =
        keyCap(p, key, x, capY, scale, keyBrush, emphasized, keyMaxWidth);
    const std::wstring_view text = trimLeading(label);
    if (text.empty()) return;
    const float labelW = textWidth(p, tapir::util::TextFormatId::label, text,
                                    popup::commandCapLabelMeasureDip(p.textScale) * scale,
                                    height);
    // AR7: the keycap-to-label gap scales with the text factor exactly like
    // blockWidth's measure - a fixed 6 DIP drew the label inside the space
    // the hit rect and wrap decision had budgeted at 2x.
    drawSegment(p, tapir::util::TextFormatId::label,
                dimmed ? p.disabledText.Get() : p.muted.Get(), text,
                 x + capW + scaledTextBoxDip(6.0f, p.textScale) * scale, capY,
                 labelW + scale, popup::keycapHeightDip(p.textScale) * scale);
}

// Longest prefix of `text` (plus an ellipsis) that fits `maxW` at this
// format, or the text unchanged when it fits. DirectWrite trimming does
// not engage under NO_WRAP, so the status sentence ellipsizes manually
// instead of hard-clipping mid-word. With `wordBoundary` (status head
// only, X11) the fitted prefix backs off to its last space where one
// exists, so the ellipsis does not land mid-word ("Delet…").
std::wstring fitToWidth(Impl& p, IDWriteTextFormat* format, std::wstring_view text,
                        float maxW, float h, bool wordBoundary) {
    const float wide = 10000.0f;
    if (textWidthCustom(p, format, text, wide, h) <= maxW) return std::wstring(text);
    std::size_t lo = 0;
    std::size_t hi = text.size();
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo + 1) / 2;
        std::wstring probe(text.substr(0, mid));
        probe.push_back(L'\u2026');
        if (textWidthCustom(p, format, probe, wide, h) <= maxW) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    // Z8.3: below one ellipsis width draw nothing (mirror the mode-2
    // guard) instead of a clipped ellipsis sliver.
    if (lo == 0 &&
        textWidthCustom(p, format, L"\u2026", wide, h) > maxW) {
        return {};
    }
    if (wordBoundary) lo = popup::wordBoundaryPrefixLength(text, lo);
    // AO4: the binary search runs in code units; never cut a surrogate pair.
    lo = popup::snapToCodePointBoundary(text, lo);
    std::wstring fitted(text.substr(0, lo));
    fitted.push_back(L'\u2026');
    return fitted;
}

void drawCommandBar(Impl& p, const CommandBarView& bar, std::wstring_view status,
                    float y, float width, float height, float scale) {
    // AQ8: the bar's top rule is a divider like every other one (the search/
    // list rule and the details dividers use the separator token); `surface`
    // vanished against the card in high contrast. AY7: snapped to whole
    // device pixels so it stays crisp at fractional DPI.
    const popup::SnappedHairlineDip topRule = popup::snapHairline(y, p.dpiScale);
    p.target->FillRectangle(
        D2D1::RectF(0.0f, topRule.start, width, topRule.start + topRule.thickness),
        p.separator.Get());
    p.capCount = 0;
    p.drawnCapLine.fill(0);
    p.secondaryRightDropped = false;
    p.barDrawnValid = true;
    const float capH = popup::keycapHeightDip(p.textScale);
    // AE6 stable cap homes: caps lines sit at the TOP of the bar in
    // every state (line 1, plus line 2 when the caps alone overflow);
    // the status sentence owns its line BELOW them when present, so a
    // sentence arriving never moves a cap. `height` is the full bar
    // (barLines builder-sized lines).
    const bool hasStatusTop = !status.empty();
    // AH16: the status format follows the sentence class - plain notices
    // draw in normal weight, ✕ failures in semibold.
    IDWriteTextFormat* statusFormat =
        (!status.empty() && status.front() == L'\u2715') ? p.statusFormat.Get()
                                                        : p.statusNoticeFormat.Get();
    const int barLinesTotal =
        bar.barLines > 0 ? bar.barLines
                         : (bar.wrapped ? 2 : 1) + (hasStatusTop ? 1 : 0);
    const float singleH = height / static_cast<float>(barLinesTotal);
    // AC11: the hit band is the FULL line height, not the keycap-only
    // 22 DIP box — the whole line the cap sits on is clickable.
    const auto storeCap = [&](float x, float w, int kind, int line = 1) {
        const float hitTop = (line == 2 ? y + singleH : y) / scale;
        if (kind >= 1 && kind <= 10) p.drawnCapLine[static_cast<std::size_t>(kind)] = line;
        if (p.capCount < p.caps.size()) {
            p.caps[p.capCount++] = {x / scale, hitTop, w / scale, singleH / scale, kind};
        }
    };
    const float capY = y + (singleH - capH * scale) * 0.5f;
    const float capY2 = y + singleH + (singleH - capH * scale) * 0.5f;
    const float barMargin = popup::commandBarMarginDip(p.textScale) * scale; // AB8
    // AW8: the inter-cap gap follows the text factor like the cap paddings;
    // the same value feeds decideBarLayout and every advance below, so the
    // wrap verdict matches the drawn bar.
    const float capGap = popup::commandCapGapDip(p.textScale) * scale;
    float left = barMargin;
    if (bar.showFilter && bar.filterGlyph != 0) {
        // AS8: the funnel only shows while a filter is active, so it carries
        // the same accent emphasis as the search-row mode glyph (the word
        // below stays muted - one state, one accent, no second signal).
        drawSegment(p, tapir::util::TextFormatId::glyph, p.accent.Get(),
                     std::wstring_view(&bar.filterGlyph, 1), left, y,
                     popup::funnelGlyphBoxDip(p.textScale) * scale, singleH);
        left += popup::funnelAdvanceDip(p.textScale) * scale;
        // Always spell the glyph out (U8): a lone funnel glyph explains
        // nothing at narrow configured widths. The estimator mirrors this.
        {
            const float labelW = textWidth(p, tapir::util::TextFormatId::label,
                                            L"filter", 100.0f * scale, singleH);
            drawSegment(p, tapir::util::TextFormatId::label, p.muted.Get(), L"filter",
                         left, y, labelW + scale, singleH);
            left += labelW + popup::controlGapDip(p.textScale) * scale;
        }
    }
    const auto blockWidth = [&](std::wstring_view key, std::wstring_view label) {
        // AC5: the 320/300 DIP measure boxes scale with the text factor
        // (the confirm cap's long chord key "Ctrl+Shift+Delete" exceeds
        // the 160 DIP box the short keys use, and at 1.5x-2x text even
        // that box would saturate fixed).
        const float capW = textWidth(p, tapir::util::TextFormatId::key, key,
                                      popup::commandCapKeyMeasureDip(p.textScale) * scale,
                                      capH * scale) +
                           scaledTextBoxDip(12.0f, p.textScale) * scale;
        const float labelW = textWidth(p, tapir::util::TextFormatId::label,
                                        trimLeading(label),
                                        popup::commandCapLabelMeasureDip(p.textScale) * scale,
                                        singleH);
        return capW + scaledTextBoxDip(6.0f, p.textScale) * scale + labelW;
    };

    // The single measured bar decision (popup::decideBarLayout): caps
    // compete only with the caps (AE6) — they yield in rank order —
    // Pin, Del, Undo, Complete, then (unwrapped only) the secondary
    // right caps — until the caps fit; the primary never hides (it
    // ellipsizes below). The status sentence never enters the caps
    // fit: it owns its own line below the caps lines (drawn at the end
    // of this function, middle-shortened there with its remedy tail
    // kept, W1/X3). The confirm cap (rank 0) never yields: while armed
    // it IS the mouse confirm path. In wrapped mode every right cap
    // anchors on caps line 1 and yielded left caps flow to caps line 2.
    // Widths here are MEASURED with the real formats (the estimator's
    // per-char estimates feed the same decision at assembly time).
    const bool hasStatus = !status.empty();
    const float statusW =
        hasStatus ? textWidthCustom(p, statusFormat, status,
                                     10000.0f * scale, singleH)
                  : 0.0f;
    const float statusFloorW =
        hasStatus ? textWidthCustom(p, statusFormat,
                                     popup::statusFloorText(status),
                                     10000.0f * scale, singleH)
                  : 0.0f;

    // Left caps in builder order (Del, Pin, Undo, Complete, Confirm,
    // Details) with their yield ranks and hit kinds (3 Del, 4 Pin,
    // 5 Undo, 7 Complete, 8 Confirm, 9 Details).
    struct LeftCap {
        std::wstring_view key;
        std::wstring_view label;
        int kind;
    };
    std::array<LeftCap, 6> leftCaps{};
    std::array<popup::BarCapText, 6> leftTexts{};
    std::array<float, 6> leftWidthsPx{};
    std::size_t leftCount = 0;
    const auto addLeftCap = [&](std::wstring_view key, std::wstring_view label,
                                int yieldRank, int kind) {
        if (!key.empty()) {
            leftTexts[leftCount] = {key, label, yieldRank};
            leftCaps[leftCount] = {key, label, kind};
            leftWidthsPx[leftCount] = blockWidth(key, label);
            ++leftCount;
        }
    };
    // AF5: Complete joins the rank-1 yield group (Pin/Details/Complete
    // yield before the destructive Del and the Undo cap).
    addLeftCap(bar.deleteKey, bar.deleteLabel, 2, 3);
    addLeftCap(bar.pinKey, bar.pinLabel, 1, 4);
    addLeftCap(bar.undoKey, bar.undoLabel, 3, 5);
    addLeftCap(bar.completeKey, bar.completeLabel, 1, 7);
    addLeftCap(bar.confirmKey, bar.confirmLabel, 0, 8);
    addLeftCap(bar.detailsKey, bar.detailsLabel, 1, 9);

    // Present right caps in builder order (primary, Shift+Enter, Actions);
    // all anchor on line 1 in both modes.
    struct RightCap {
        std::wstring_view key;
        std::wstring_view label;
        int kind;
    };
    std::array<RightCap, 4> rightCaps{};
    std::array<popup::BarCapText, 4> rightTexts{};
    std::array<float, 4> rightWidthsPx{};
    std::size_t rightCount = 0;
    int primaryIdx = -1;
    const auto addRight = [&](std::wstring_view key, std::wstring_view label,
                              int yieldRank, int kind) {
        if (!key.empty()) {
            if (primaryIdx < 0 && kind == 1) primaryIdx = static_cast<int>(rightCount);
            rightTexts[rightCount] = {key, label, yieldRank};
            rightCaps[rightCount] = {key, label, kind};
            rightWidthsPx[rightCount] = blockWidth(key, label);
            ++rightCount;
        }
    };
    // AW3: right caps yield by rank (Help, then Shift+Enter, then Actions)
    // so the primary's verb survives at the width floor; the primary is
    // rank 0 and never yields.
    addRight(bar.primaryKey, bar.primaryLabel, 0, 1);
    addRight(bar.shiftEnterKey, bar.shiftEnterLabel, 2, 6);
    if (bar.showMore) addRight(bar.moreKey, bar.moreLabel, 3, 2);
    // AF8: the "?" Help cap sits next to Actions (drawn to its right);
    // its key is empty while the menu is open, so it stays out then.
    addRight(bar.helpKey, bar.helpLabel, 1, 10);

    const auto toDip = [&](std::span<const float> widthsPx) {
        // Block widths excluding inter-cap gaps, in DIP (see the helper).
        std::array<float, popup::kMaxBarCaps> dip{};
        for (std::size_t i = 0; i < widthsPx.size(); ++i) dip[i] = widthsPx[i] / scale;
        return dip;
    };
    const std::array<float, popup::kMaxBarCaps> leftDip =
        toDip(std::span<const float>(leftWidthsPx.data(), leftCount));
    const std::array<float, popup::kMaxBarCaps> rightDip =
        toDip(std::span<const float>(rightWidthsPx.data(), rightCount));
    const popup::BarLayoutDecision decision = popup::decideBarLayout(
        width / scale, bar.wrapped, left / scale,
        std::span<const popup::BarCapText>(leftTexts.data(), leftCount),
        std::span<const float>(leftDip.data(), leftCount),
        std::span<const popup::BarCapText>(rightTexts.data(), rightCount),
        std::span<const float>(rightDip.data(), rightCount), statusW / scale,
        statusFloorW / scale, hasStatus, popup::commandBarMarginDip(p.textScale),
        popup::commandCapGapDip(p.textScale));
    // Z2: record this MEASURED verdict for the window's height feedback.
    p.drawnBarWrapped = popup::barLayoutNeedsWrap(decision) ? 1 : 0;

    // Left-segment hints on caps line 1 in builder order; caps the
    // decision yields flow to caps line 2 (from the left margin) when
    // wrapped — they stay visible and clickable (V1/V2, AA1
    // wrap-on-yield). An unwrapped first-frame yield is corrected by
    // the window's Z2 measured-verdict redraw before it settles. The
    // status sentence draws last, on its own line below the caps lines
    // (AE6), so it can never collide with either caps line.
    // AQ9: lay the line-1 left caps out before anything paints, so the
    // primary's allocation is known while the rank-0 confirm cap can still
    // give up its LABEL (never its keycap): the primary keycap is never
    // squeezed to nothing by a label it could have dropped.
    std::array<float, 6> leftX{};
    std::array<float, 6> leftDrawW{};
    std::array<bool, 6> leftDrawn{};
    std::array<bool, 6> leftLabel{};
    // AY4: keycap text cap per left cap (0 = uncapped), set when the armed
    // confirm chord would otherwise starve the primary.
    std::array<float, 6> leftKeyMaxW{};
    const auto layoutLeftLine1 = [&]() {
        // AR1: line 1 starts where the funnel filter indicator ends (`left`
        // is the post-funnel x, exactly barMargin when no funnel painted) -
        // the shared decision already budgets the funnel through
        // leadingWidthDip, so painting caps from barMargin again drew the
        // first cap's keycap over the glyph and the word `filter` and left
        // Complete's hit rect over it. Line 2 keeps the plain margin.
        float cursor = left;
        for (std::size_t i = 0; i < leftCount; ++i) {
            if (!leftDrawn[i]) continue;
            leftX[i] = cursor;
            cursor += leftDrawW[i] + capGap;
        }
        return cursor;
    };
    for (std::size_t i = 0; i < leftCount; ++i) {
        leftDrawn[i] = i >= decision.leftCount || decision.leftShown[i];
        leftDrawW[i] = leftWidthsPx[i];
        leftLabel[i] = true;
    }
    float leftLine1End = layoutLeftLine1();

    float xLine1 = width - barMargin;
    float primaryAvailPx = -1.0f;
    bool dropSecondaryRight = false;
    const auto keycapWidthOf = [&](std::wstring_view key) {
        return textWidth(p, tapir::util::TextFormatId::key, key,
                         popup::keycapMeasureBoxDip(p.textScale) * scale,
                         capH * scale) +
               scaledTextBoxDip(12.0f, p.textScale) * scale;
    };
    if (decision.primaryEllipsized && primaryIdx >= 0) {
        float otherExtent = 0.0f;
        bool anyOther = false;
        for (std::size_t i = 0; i < rightCount; ++i) {
            if (static_cast<int>(i) == primaryIdx ||
                (i < decision.rightCount && !decision.rightShown[i])) {
                continue;
            }
            if (anyOther) otherExtent += capGap;
            otherExtent += rightWidthsPx[i];
            anyOther = true;
        }
        if (anyOther) otherExtent += capGap; // gap after the primary
        // AC11 B(h): the right reserve is the scaled bar margin, the
        // same edge the decision reserved and the caps anchor to. AE6:
        // no status term — the sentence is on its own line below.
        primaryAvailPx =
            width - barMargin - capGap - leftLine1End - otherExtent;
        // AJ12: the primary is never hidden. When the wrapped right segment
        // cannot hold even its keycap beside the secondary caps, this draw
        // gives the secondary caps up instead of squeezing the primary to
        // nothing (AL11: recorded in secondaryRightDropped so the spoken
        // hints refuse them from this latest measured draw, never lagging
        // on a previous frame's promise). The left segment has already
        // yielded everything it can by the time the decision ellipsizes.
        const float minPrimaryPx =
            popup::ellipsizedPrimaryMinWidthDip(rightCaps[primaryIdx].key,
                                                p.textScale) * scale;
        if (primaryAvailPx < minPrimaryPx && anyOther) {
            dropSecondaryRight = true;
            p.secondaryRightDropped = true;
            primaryAvailPx = width - barMargin - capGap - leftLine1End;
        }
        // AQ9: still below the minimum - the never-yielding confirm cap gives
        // up its label (its keycap and hit rect stay; the armed status
        // sentence already explains it) before the primary loses its keycap.
        if (primaryAvailPx < minPrimaryPx) {
            for (std::size_t i = 0; i < leftCount; ++i) {
                if (!leftDrawn[i] || leftCaps[i].kind != 8) continue;
                const float capW = keycapWidthOf(leftCaps[i].key);
                const float labelPart =
                    leftDrawW[i] - capW -
                    scaledTextBoxDip(6.0f, p.textScale) * scale;
                if (labelPart <= 0.0f) continue;
                leftDrawW[i] = capW;
                leftLabel[i] = false;
                leftLine1End = layoutLeftLine1();
                primaryAvailPx =
                    width - barMargin - capGap - leftLine1End;
                break;
            }
        }
        // AY4: the label is gone and the primary is still short - the armed
        // chord's keycap (Ctrl+Shift+Delete at 2x text) is the last thing
        // that can give. Trim its key text down to the deficit, floored at
        // an ellipsis plus the keycap padding so the cap stays legible and
        // clickable, instead of letting the primary clamp to nothing.
        if (primaryAvailPx < minPrimaryPx) {
            for (std::size_t i = 0; i < leftCount; ++i) {
                if (!leftDrawn[i] || leftCaps[i].kind != 8) continue;
                const float ellipsisPx =
                    textWidth(p, tapir::util::TextFormatId::key, L"\u2026",
                              popup::keycapMeasureBoxDip(p.textScale) * scale,
                              capH * scale);
                const float minCapPx =
                    ellipsisPx + scaledTextBoxDip(12.0f, p.textScale) * scale;
                const float wanted =
                    std::max(minCapPx,
                             leftDrawW[i] - (minPrimaryPx - primaryAvailPx));
                if (wanted < leftDrawW[i]) {
                    leftDrawW[i] = wanted;
                    leftKeyMaxW[i] = wanted;
                    leftLabel[i] = false;
                    leftLine1End = layoutLeftLine1();
                    primaryAvailPx =
                        width - barMargin - capGap - leftLine1End;
                }
                break;
            }
        }
    }
    for (std::size_t i = 0; i < leftCount; ++i) {
        if (!leftDrawn[i]) continue;
        storeCap(leftX[i], leftDrawW[i], leftCaps[i].kind);
        // AG3/AV3: the secondary-cap step. At rest every left cap is
        // secondary (the primary sits on the right), so all their keys
        // recede to muted and the bar reads primary > Actions > the rest.
        // While feedback is on screen the rank-1 contextual caps
        // (Pin/Complete/Details) keep that step and the destructive Del,
        // the undo cap and the confirm cap regain full weight. No layout,
        // label, hit-test or spoken change.
        const bool subdued =
            !hasStatus || leftCaps[i].kind == 4 || leftCaps[i].kind == 7 ||
            leftCaps[i].kind == 9;
        drawActionBlock(p, leftCaps[i].key,
                        leftLabel[i] ? leftCaps[i].label : std::wstring_view{},
                        leftX[i], capY, singleH, scale,
                        bar.deleteDimmed && leftCaps[i].kind == 3, subdued,
                        false, leftKeyMaxW[i]);
    }
    float left2 = barMargin;
    // AC6: yielded caps flow to line 2 in the decision's stabilized
    // yield-rank order (Pin, Complete, Details, Del, Undo — AF5 ranks), so each cap
    // kind keeps the same relative line-2 position in every state.
    if (bar.wrapped) {
        for (std::size_t n = 0; n < decision.line2Count; ++n) {
            const std::size_t i = decision.line2Order[n];
            if (i >= leftCount) continue;
            const float bw = leftWidthsPx[i];
            // X6: clamp line-2 extents into the bar rect — a cap that
            // would run past the right margin draws (and hit-tests) only
            // within the remaining bar width, clipped to its slot.
            const float line2Right = width - barMargin;
            const float avail2 = line2Right - left2;
            if (avail2 > 0.0f) {
                const float drawnBw = std::min(bw, avail2);
                // AU6: a cap that does not fit is never amputated mid-keycap
                // (the typography rule asks every trimmed surface for `…`):
                // it draws its keycap plus a fitted label, the keycap alone,
                // or nothing at all - and when nothing draws, drawnCapLine
                // stays 0 so the spoken hints drop it too.
                const float keycapW = keycapWidthOf(leftCaps[i].key);
                if (drawnBw >= keycapW) {
                    std::wstring fitted;
                    std::wstring_view label = leftCaps[i].label;
                    if (drawnBw < bw) {
                        const float labelAvail =
                            drawnBw - keycapW -
                            scaledTextBoxDip(6.0f, p.textScale) * scale;
                        IDWriteTextFormat* labelFormat =
                            formatFor(p, tapir::util::TextFormatId::label);
                        if (labelAvail > 0.0f && labelFormat != nullptr) {
                            fitted = fitToWidth(p, labelFormat,
                                                trimLeading(leftCaps[i].label),
                                                labelAvail, capH * scale, true);
                        }
                        label = fitted;
                    }
                    p.target->PushAxisAlignedClip(
                        D2D1::RectF(left2, capY2, left2 + drawnBw,
                                    capY2 + capH * scale),
                        D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                    storeCap(left2, drawnBw, leftCaps[i].kind, 2);
                    drawActionBlock(p, leftCaps[i].key, label, left2, capY2,
                                    singleH, scale,
                                    bar.deleteDimmed && leftCaps[i].kind == 3,
                                    !hasStatus || leftCaps[i].kind == 4 ||
                                        leftCaps[i].kind == 7 ||
                                        leftCaps[i].kind == 9);
                    p.target->PopAxisAlignedClip();
                }
            }
            left2 += bw + capGap;
        }
    }

    // Right caps draw right-to-left (Actions, Shift+Enter, primary) on
    // line 1. The primary is never hidden: when the decision ellipsizes
    // it, its label shrinks to the width the decision left it (keycap
    // plus as much label as fits, ellipsis included).
    for (std::size_t n = rightCount; n-- > 0;) {
        if (n < decision.rightCount && !decision.rightShown[n]) continue;
        if (dropSecondaryRight && static_cast<int>(n) != primaryIdx) continue;
        // No availability gate (W9): at extreme-narrow widths the old
        // `primaryAvailPx >= 0` check skipped ellipsizing entirely and
        // the full primary overdraw the left segment. Below the
        // keycap+ellipsis minimum the label gives way to the keycap alone.
        const bool ellipsizePrimary =
            decision.primaryEllipsized && static_cast<int>(n) == primaryIdx;
        if (ellipsizePrimary) {
            const float capW = keycapWidthOf(rightCaps[n].key);
            const float availPx =
                popup::clampedAllocationDip(primaryAvailPx, primaryAvailPx);
            const float minPrimaryPx =
                popup::ellipsizedPrimaryMinWidthDip(rightCaps[n].key,
                                                    p.textScale) *
                scale;
            const float labelAvail =
                availPx >= minPrimaryPx
                    ? availPx - capW - scaledTextBoxDip(6.0f, p.textScale) * scale
                    : -1.0f;
            std::wstring fitted;
            float fittedW = 0.0f;
            if (labelAvail > 0.0f) {
                const std::wstring_view text = trimLeading(rightCaps[n].label);
                const float ellipsisW = textWidth(
                    p, tapir::util::TextFormatId::label, L"\u2026",
                    popup::commandCapLabelMeasureDip(p.textScale) * scale,
                    capH * scale);
                if (!text.empty() && labelAvail >= ellipsisW) {
                    fitted = fitToWidth(p, p.labelFormat.Get(), text, labelAvail,
                                        capH * scale);
                    fittedW = textWidth(p, tapir::util::TextFormatId::label, fitted,
                                        popup::commandCapLabelMeasureDip(p.textScale) * scale,
                                        capH * scale);
                }
            }
            const float drawnW =
                capW + (fitted.empty()
                            ? 0.0f
                            : scaledTextBoxDip(6.0f, p.textScale) * scale + fittedW);
            xLine1 -= drawnW;
            // X6: the keycap-alone width can still exceed the allocation
            // beside the left caps/status at extreme narrow widths.
            // Clamp the painted/hit extent to the allocation (right-
            // anchored, clipped) so it never overpaints the left segment.
            const float clampedW = std::min(drawnW, availPx);
            if (clampedW > 0.0f) {
                const float visibleLeft = xLine1 + (drawnW - clampedW);
                p.target->PushAxisAlignedClip(
                    D2D1::RectF(visibleLeft, capY, xLine1 + drawnW,
                                capY + capH * scale),
                    D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                storeCap(visibleLeft, clampedW, rightCaps[n].kind);
                // AT3: the ellipsized branch is the primary by construction
                // (ellipsizePrimary), so its surviving keycap keeps the
                // bar's one emphasis (AU7: structural highlight in HC).
                // AX2: the same accent-vs-foreground decision as the full
                // primary block (AW7), never the accent unconditionally.
                const float drawnCapW =
                    keyCap(p, rightCaps[n].key, xLine1, capY, scale,
                           emphasisKeyBrush(p), true);
                if (!fitted.empty()) {
                    drawSegment(p, tapir::util::TextFormatId::label, p.muted.Get(),
                                 fitted,
                                 xLine1 + drawnCapW +
                                     scaledTextBoxDip(6.0f, p.textScale) * scale,
                                 capY, fittedW + scale, capH * scale);
                }
                p.target->PopAxisAlignedClip();
            }
            bool shownBelow = false;
            for (std::size_t j = 0; j < n; ++j) {
                shownBelow = shownBelow || j >= decision.rightCount ||
                             decision.rightShown[j];
            }
            if (shownBelow) xLine1 -= capGap;
            continue;
        }
        const float bw = rightWidthsPx[n];
        xLine1 -= bw;
        storeCap(xLine1, bw, rightCaps[n].kind);
        drawActionBlock(p, rightCaps[n].key, rightCaps[n].label, xLine1, capY, singleH,
                        scale, false,
                        // AG3/AV3: the secondary-cap step. At rest
                        // Shift+Enter and Help are secondary (the primary
                        // and Actions keep full weight); during feedback
                        // AG3 keeps its own set - only Shift+Enter recedes,
                        // Help stays full as the spec says.
                        hasStatus
                            ? rightCaps[n].kind == 6
                            : (rightCaps[n].kind != 1 && rightCaps[n].kind != 2),
                        // AT3: the primary keycap keeps the bar's one
                        // emphasis in every bar state.
                        static_cast<int>(n) == primaryIdx);
        bool shownBelow = false;
        for (std::size_t j = 0; j < n; ++j) {
            shownBelow = shownBelow || j >= decision.rightCount || decision.rightShown[j];
        }
        if (shownBelow) xLine1 -= capGap;
    }
    // AE6: the status sentence owns the line BELOW the caps lines when
    // present, with the full bar width (minus margins) to itself — caps
    // never yield for it and never move when it arrives. When the
    // sentence exceeds even that width, the MIDDLE gives (quoted
    // preview / cause shortens, ellipsis before the tail) so the
    // remedy tail survives (W1/X3 floor intact on its own line);
    // below one ellipsis width nothing draws rather than a bare `…` (W9).
    if (!status.empty()) {
        // Own line BELOW the caps lines: offset by the caps-line count
        // (barLinesTotal minus the status line itself), never keyed on
        // the wrapped flag — unwrapped+status still reserves its line.
        const float capsLines = static_cast<float>(
            std::max(0, barLinesTotal - (hasStatusTop ? 1 : 0)));
        const float statusY = y + capsLines * singleH;
        const float available = std::max(0.0f, width - 2.0f * barMargin);
        if (available > 0.0f) {
            const float ellipsisW =
                textWidthCustom(p, statusFormat, L"\u2026",
                                10000.0f * scale, singleH);
            std::wstring shown;
            bool haveShown = false;
            if (statusW <= available) {
                shown = std::wstring(status);
                haveShown = true;
            } else {
                const std::wstring_view tail = popup::statusRemedyTail(status);
                if (!tail.empty()) {
                    const float tailW = textWidthCustom(
                        p, statusFormat, tail, 10000.0f * scale, singleH);
                    const float headBudget = available - tailW;
                    if (headBudget >= ellipsisW) {
                        // AU4: below the measured floor width the fitted head
                        // would cut inside "✕ first-word" and leave an
                        // anonymous remedy tail exactly when the sentence is
                        // hardest to read. Fit the floor prefix instead -
                        // the ✕ and the verb survive beside the kept tail.
                        const bool floorFits = available >= statusFloorW;
                        const std::wstring_view head =
                            floorFits
                                ? status.substr(0, status.size() - tail.size())
                                : popup::statusFloorPrefix(status);
                        shown = fitToWidth(p, statusFormat, head,
                                           headBudget, singleH, true);
                        shown.append(tail);
                        haveShown = true;
                    }
                }
                if (!haveShown && available >= ellipsisW) {
                    // Y1: the untailed fit word-bounds too (the armed
                    // prompt has no remedy tail) — no bare mid-word stub
                    // where a boundary exists in the fitted run.
                    shown = fitToWidth(p, statusFormat, status,
                                       available, singleH, true);
                    haveShown = true;
                }
            }
            if (haveShown && !shown.empty()) {
                // ✕-prefixed sentences are failures: corrected accent token.
                // AS10: the class comes from the ORIGINAL sentence - the
                // fitted text can lose its ✕ when the remedy tail survives
                // but the head budget does not, and a failure must not turn
                // into a plain notice exactly when it is hardest to read.
                const bool failure = status.front() == L'\u2715';
                ID2D1Brush* statusBrush =
                    failure ? p.failureText.Get() : p.statusText.Get();
                const CachedLayout* laid = customLayout(p, statusFormat, shown,
                                                        available, singleH, true);
                if (laid != nullptr && laid->layout != nullptr) {
                    p.target->DrawTextLayout(D2D1::Point2F(barMargin, statusY),
                                              laid->layout.Get(), statusBrush,
                                              D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    // AI8/AP3: the hue distance between failure and notice
                    // text is nominal at the opacity floor, so the failure
                    // also carries a non-hue shape cue - a short underline
                    // under the GLYPHS. The band is CENTER-aligned, so the
                    // old band-bottom line sat ~10 DIP below the sentence;
                    // center the measured text and hang the line below it.
                    if (failure) {
                        DWRITE_TEXT_METRICS statusMetrics{};
                        const float textHeight =
                            SUCCEEDED(laid->layout->GetMetrics(&statusMetrics))
                                ? std::min(statusMetrics.height, singleH)
                                : singleH;
                        const float underlineY =
                            statusY + (singleH + textHeight) * 0.5f + 1.0f * scale;
                        p.target->FillRectangle(
                            D2D1::RectF(barMargin, underlineY,
                                        barMargin + std::min(laid->width, available),
                                        underlineY + 2.0f * scale),
                            statusBrush);
                    }
                }
            }
        }
    }
}

} // namespace

Painter::Painter(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}
Painter::Painter(Painter&&) noexcept = default;
Painter& Painter::operator=(Painter&&) noexcept = default;
Painter::~Painter() = default;

bool highContrastActive() noexcept {
    HIGHCONTRASTW highContrast{};
    highContrast.cbSize = sizeof(highContrast);
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(highContrast), &highContrast, 0) !=
               FALSE &&
           (highContrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

// Windows text-size factor (Settings > Accessibility > Text size), clamped
// to a sane range; 1.0 when the query fails. Applied at format creation so
// every tier scales together; the target DPI still handles display scaling.
// Declared in render.h so window sizing can scale row/bar heights with it.
#ifndef SPI_GETTEXTSCALEFACTOR
#define SPI_GETTEXTSCALEFACTOR 0x0094
#endif
float textScaleFactor() noexcept {
    float value = 1.0f;
    if (SystemParametersInfoW(SPI_GETTEXTSCALEFACTOR, 0, &value, 0) && value > 0.0f) {
        if (value < 1.0f) return 1.0f;
        if (value > 2.0f) return 2.0f;
        return value;
    }
    return 1.0f;
}

PaletteColors effectivePalette(const Settings::Theme& theme, bool highContrast) noexcept {
    if (!highContrast) return effectivePalette(theme, false, SystemPalette{});
    return effectivePalette(theme, true, currentSystemPalette());
}

PaletteColors effectivePalette(const Settings::Theme& theme) noexcept {
    return effectivePalette(theme, highContrastActive());
}

std::optional<Painter> Painter::create(ComPtr<ID2D1RenderTarget> target,
                                        const Settings& settings) {
    if (!target) return std::nullopt;

    auto impl = std::make_unique<Impl>();
    impl->target = std::move(target);

    IUnknown* rawWrite = nullptr;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                    &rawWrite)) || rawWrite == nullptr) {
        return std::nullopt;
    }
    impl->write.Attach(static_cast<IDWriteFactory*>(rawWrite));

    impl->theme = settings.theme;
    impl->highContrast = highContrastActive();
    if (!recreateBrushes(*impl) || !createFormats(*impl)) return std::nullopt;

    return Painter(std::move(impl));
}

int Painter::caretIndexAt(float xDip, float yDip) const {
    if (!impl_ || !impl_->caretGeomValid) return -1;
    const Impl& p = *impl_;
    if (yDip < 0.0f || yDip >= p.caretSearchHeightDip) return -1;
    if (xDip < p.caretTextXDip || xDip >= p.caretTextXDip + p.caretTextWDip)
        return -1;
    const std::wstring_view text(p.caretText);
    const std::size_t lo = p.caretFirstVisible;
    if (text.empty()) return 0;
    // AP13: the painted text starts after the leading ellipsis, so the click
    // offset is measured from there; a click on the ellipsis itself maps to
    // the first visible index.
    const float relDip = xDip - p.caretTextXDip - p.caretLeadDip;
    if (relDip <= 0.0f) return static_cast<int>(lo);
    // AQ2: the painted suffix is fitted to the box minus the ellipsis, so the
    // click mapping is bounded by the same width (the window search above
    // guarantees the suffix fits; this keeps the inverse honest if a click
    // lands on the last painted pixel).
    const float suffixDip = std::max(0.0f, p.caretTextWDip - p.caretLeadDip);
    if (suffixDip <= 0.0f) return static_cast<int>(lo);
    const float clickDip = std::min(relDip, suffixDip);
    // AS5: map the click through the DRAWN layout's own hit test instead of
    // a prefix-width binary search - bidi runs reverse visual order, so
    // prefix arithmetic maps clicks to the wrong index in RTL text.
    Impl& mp = const_cast<Impl&>(p);
    IDWriteTextFormat* textFormat =
        formatFor(mp, tapir::util::TextFormatId::text);
    if (textFormat == nullptr) return static_cast<int>(lo);
    const std::wstring_view visible = text.substr(lo);
    const float h = p.caretSearchHeightDip;
    const CachedLayout* drawn =
        layoutFor(mp, tapir::util::TextFormatId::text, visible, suffixDip, h, true);
    if (drawn == nullptr || drawn->layout == nullptr) return static_cast<int>(lo);
    BOOL trailingHit = FALSE;
    BOOL inside = FALSE;
    DWRITE_HIT_TEST_METRICS hit{};
    if (FAILED(drawn->layout->HitTestPoint(clickDip, h * 0.5f, &trailingHit,
                                          &inside, &hit))) {
        return static_cast<int>(lo);
    }
    const std::size_t index =
        lo + hit.textPosition + (trailingHit ? hit.length : 0);
    return static_cast<int>(popup::snapToCodePointBoundary(text, index));
}

Painter::CaretPointInfo Painter::imeCaretPoint() const {
    if (!impl_) return {};
    return CaretPointInfo{impl_->caretPointXDip, impl_->caretPointTopDip,
                          impl_->caretPointBottomDip, impl_->caretPointValid};
}

int Painter::modePillAt(float xDip, float yDip) const {
    if (!impl_) return -1;
    return popup::modePillAt(xDip, yDip, impl_->modePillTopDip, impl_->modePillHeightDip,
                             std::span<const popup::ModePillHit>(
                                 impl_->modePills.data(), impl_->modePillCount));
}

int Painter::modePillCueAt(float xDip, float yDip) const {
    if (!impl_) return -1;
    // AX6: the drawn pill, not the expanded band - this is the extent the
    // hover wash/outline paints, so the repaint key must follow it.
    return popup::modePillAt(xDip, yDip, impl_->modePillCueTopDip,
                             impl_->modePillCueHeightDip,
                             std::span<const popup::ModePillHit>(
                                 impl_->modePillCues.data(), impl_->modePillCount));
}

bool Painter::filterClearButtonAt(float xDip, float yDip) const {
    if (!impl_ || !impl_->filterClearShown) return false;
    // AU2: the stored rect is the drawn box (the hover cue lights the same
    // one) - no hidden expansion, so what the pointer sees is what clicks.
    return xDip >= impl_->filterClearLeftDip &&
           xDip <= impl_->filterClearLeftDip + impl_->filterClearWidthDip &&
           yDip >= impl_->filterClearTopDip &&
           yDip <= impl_->filterClearTopDip + impl_->filterClearHeightDip;
}

int Painter::capAt(float xDip, float yDip) const {
    if (!impl_) return -1;
    for (std::size_t i = 0; i < impl_->capCount; ++i) {
        const Impl::CapHit& r = impl_->caps[i];
        if (xDip >= r.left && xDip < r.left + r.width && yDip >= r.top &&
            yDip < r.top + r.height) {
            return r.kind;
        }
    }
    return -1;
}

int Painter::drawnCapLine(int kind) const {
    if (!impl_ || !impl_->barDrawnValid) return -1;
    if (kind < 1 || kind > 10) return 0;
    return impl_->drawnCapLine[static_cast<std::size_t>(kind)];
}

int Painter::drawnBarWrapped() const {
    if (!impl_ || !impl_->barDrawnValid) return -1;
    return impl_->drawnBarWrapped;
}

bool Painter::secondaryRightDropped() const {
    if (!impl_ || !impl_->barDrawnValid) return false;
    return impl_->secondaryRightDropped;
}

float Painter::detailsMaxScrollDip() const {
    return impl_ != nullptr ? impl_->detailsMaxScrollDip : 0.0f;
}

ScrollThumbInfo Painter::scrollThumb() const {
    return impl_ != nullptr ? impl_->scrollThumb : ScrollThumbInfo{};
}

ScrollThumbInfo Painter::detailsThumb() const {
    return impl_ != nullptr ? impl_->detailsThumb : ScrollThumbInfo{};
}

void Painter::setTarget(ComPtr<ID2D1RenderTarget> target) {
    if (!impl_ || !target) return;
    impl_->target = std::move(target);
    recreateBrushes(*impl_);
}

void Painter::applySettings(const Settings& settings) {
    if (!impl_) return;
    const bool fontChanged = impl_->theme.font != settings.theme.font;
    impl_->theme = settings.theme;
    impl_->highContrast = highContrastActive();
    impl_->layoutCache.clear();
    impl_->largeDetailsLayout.layout.Reset();
    impl_->largeDetailsHash = 0;
    impl_->largeDetailsMono = false;
    if (!recreateBrushes(*impl_)) return;
    // Recreate formats when the font or the Windows text-size factor moved
    // (createFormats re-reads the factor and stores it).
    if (fontChanged || textScaleFactor() != impl_->textScale) createFormats(*impl_);
}

void Painter::draw(const PaletteView& view) {
    if (!impl_ || !impl_->target) return;
    Impl& p = *impl_;
    if (p.highContrast != view.highContrast) {
        p.highContrast = view.highContrast;
        recreateBrushes(p);
    }
    // All geometry below is in DIPs: the render target's DPI (set in
    // gfx::create/resize) performs the physical scaling, so the manual
    // dpi/96 factor is 1.0 here. Do not reintroduce it — that would
    // double-scale layout while glyphs stayed small.
    const float scale = 1.0f;
    p.capCount = 0;
    p.caretGeomValid = false;
    p.caretPointValid = false;
    p.drawnCapLine.fill(0);
    p.barDrawnValid = false;
    p.drawnBarWrapped = -1;
    p.secondaryRightDropped = false;
    p.scrollThumb = ScrollThumbInfo{};
    p.detailsThumb = ScrollThumbInfo{};
    p.slidePillValid = false;
    p.hoverPillValid = false;
    // If the text-size factor moved without an applySettings recreation
    // (e.g. a settings broadcast that skipped it), recreate formats and
    // drop cached layouts here so no frame mixes old/new text metrics.
    if (textScaleFactor() != p.textScale) {
        p.layoutCache.clear();
        p.largeDetailsLayout.layout.Reset();
        p.largeDetailsHash = 0;
        p.largeDetailsMono = false;
        if (!createFormats(p)) return;
    }
    const float textFactor = p.textScale;
    // AR4/AR8: the pointer of this frame drives the hover cues (never
    // layout); the drag flags let a held thumb read accent.
    p.pointerX = view.pointerXDip * scale;
    p.pointerY = view.pointerYDip * scale;
    {
        // AY7: geometry is DIPs and the target DPI does the physical scaling
        // (gfx sets it), so read it here to keep hairline rules on whole
        // device pixels.
        float dpiX = 96.0f;
        float dpiY = 96.0f;
        p.target->GetDpi(&dpiX, &dpiY);
        p.dpiScale = dpiX > 0.0f ? dpiX / 96.0f : 1.0f;
    }
    p.listThumbDragged = view.listThumbDragged;
    p.detailsThumbDragged = view.detailsThumbDragged;
    // AR6: the search row is the popup's top band and spans the full width;
    // the details pane is the right column of everything below it.
    const float width = view.search.widthDip * scale;
    const bool showDetails = view.details.show && view.details.widthDip > 0.0f &&
                              view.details.heightDip > 0.0f;
    const float paneWidth = showDetails ? view.details.widthDip * scale : 0.0f;
    const float listWidth = width - paneWidth;
    const float searchHeight = view.search.heightDip * scale;
    const float rowHeight = popup::resultRowHeightDip(textFactor) * scale;
    const float headerHeight = popup::sectionHeaderHeightDip(textFactor) * scale;
    // AE6: builder-sized line count (caps lines + status own line);
    // manual views without it derive from the wrapped flag + status.
    const float barLinesDraw =
        view.commands.barLines > 0
            ? static_cast<float>(view.commands.barLines)
            : (view.commands.wrapped ? 2.0f : 1.0f) +
                  (!view.status.empty() ? 1.0f : 0.0f);
    const float barHeight =
        popup::commandBarHeightDip(textFactor) * scale * barLinesDraw;
    const bool listVisible = view.listVisible;
    const float shownRows = view.rowCount > 0 ? static_cast<float>(view.rowCount)
                                               : (view.showEmptyState ? 1.0f : 0.0f);

    // Scroll-aware header reserve (W4+Z8.6): headers of sections that
    // intersect the drawn window reserve height — including the section
    // containing the first visible row when scrolled mid-section — the
    // same set the draw loop below actually paints. (The old
    // `firstRow < rowCount` compared an absolute index against the window
    // size, reserving scrolled-off headers as a blank strip.)
    const std::size_t sectionLimit =
        (listVisible && view.sections != nullptr)
            ? std::min<std::size_t>(view.sectionCount, 2)
            : 0;
    std::size_t headerCount = 0;
    std::array<std::size_t, 2> sectionFirstRows{};
    if (sectionLimit > 0) {
        for (std::size_t i = 0; i < sectionLimit; ++i) {
            sectionFirstRows[i] = view.sections[i].firstRow;
        }
        headerCount = popup::visibleSectionHeaderCount(
            std::span<const std::size_t>(sectionFirstRows.data(), sectionLimit),
            view.firstVisibleRow, view.rowCount);
    }

    const float listHeight = listVisible
                                 ? static_cast<float>(headerCount) * headerHeight +
                                       shownRows * rowHeight + barHeight
                                 : 0.0f;
    // AO1: a live status sentence in the compact collapsed state gets one
    // command-bar line under the search row (desiredHeightDip reserves the
    // same line), so Esc's dismiss step has a visible target. The open menu
    // draws its own bar below the card instead.
    const bool statusOnlyLine =
        !listVisible && view.menu.rows == nullptr && !view.status.empty();
    // AR6: everything below the search band - the list column's content, or
    // the details pane's wanted height, whichever is taller (window sizing
    // keeps them equal today, so this is the same popup height as before).
    const float listAreaHeight =
        listHeight +
        (statusOnlyLine ? popup::commandBarHeightDip(textFactor) * scale : 0.0f);
    const float detailsAreaHeight =
        showDetails ? view.details.heightDip * scale : 0.0f;
    const float height =
        searchHeight + std::max(listAreaHeight, detailsAreaHeight);
    if (width <= 0.0f || height <= 0.0f) return;
    // AQ4: the solid-fallback frame follows everything painted, not just the
    // content height - with the details pane hidden the More menu card and
    // its command bar draw below `height`, and the old frame closed through
    // the card.
    float frameBottom = height;

    p.target->BeginDraw();
    const D2D1_SIZE_F targetSize = p.target->GetSize();
    const bool acrylic = view.acrylic && !p.highContrast;
    if (acrylic) {
        p.target->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        p.target->FillRectangle(
            D2D1::RectF(0.0f, 0.0f, targetSize.width, targetSize.height),
            p.backgroundTint.Get());
    } else {
        p.target->Clear(toColor(p.colors.background));
    }

    drawSearchRow(p, view.search, scale);
    // AW11: the More menu is content below the search band too - with the
    // menu open the list is hidden, but the band still needs its rule (the
    // old condition dropped it exactly in the Actions/Help state).
    if (listVisible || showDetails || view.menu.rows != nullptr) {
        // AP7: the spec's rule between the search row and the results
        // (docs/ui-spec.md 4.1 diagram) - one separator-weight line at the
        // search band's bottom edge, the same token the details pane's
        // dividers use. AR6: it spans the full width because both columns
        // (list and details pane) start below it.
        // AY7: snapped to whole device pixels (see snapHairline).
        const popup::SnappedHairlineDip rule =
            popup::snapHairline(searchHeight, p.dpiScale);
        p.target->FillRectangle(
            D2D1::RectF(0.0f, rule.start, width, rule.start + rule.thickness),
            p.separator.Get());
    }
    if (listVisible) {
        float y = searchHeight;
        const auto drawHeader = [&](std::wstring_view text) {
            const float headerOffset = popup::headerTextOffsetDip(textFactor) * scale;
            // AC5: the header indent scales with the text factor (28 DIP
            // base) with the tile column it aligns to.
            // AJ12: title case as specified ("Best match", not "BEST MATCH") -
            // the uppercase pass was louder than the spec's small muted label
            // and cost a string copy per header.
            drawSegmentCustom(p, p.sectionFormat.Get(), p.muted.Get(),
                               text,
                               popup::headerTextIndentDip(textFactor) * scale,
                               y + headerOffset, listWidth - 40.0f * scale,
                               headerHeight - headerOffset, false);
            y += headerHeight;
        };

        if (view.showEmptyState) {
            // No section header above the empty label: the window
            // zeroes sectionCount in this state (headerCount is 0), so
            // there is never a header to draw here (X10 dead draw).
            const float emptyLabelH = popup::emptyLabelHeightDip(textFactor);
            // AJ12/AL10: the recovery hint was the smallest text on screen
            // (11pt) while it is the only guidance in this state - draw it
            // at the notice tier (12pt) so it reads as information, not a
            // whisper, and CENTERED (emptyLabelFormat, per ui-spec §4.1:
            // "centered muted label"), not with the left-aligned status
            // notice format the label was accidentally drawn with.
            // AM22: NO_WRAP + centered clips a long remedy label at both
            // ends on a narrow list (320 DIP). Fit it tail-aware like
            // the status line (W1): the remedy after the em dash stays
            // whole, the head ellipsizes at a word boundary.
            const float emptyAvail = std::max(0.0f, listWidth - 32.0f * scale);
            const float emptyBoxH = emptyLabelH * scale;
            std::wstring emptyShown(view.emptyLabel);
            if (emptyAvail > 0.0f &&
                textWidthCustom(p, p.emptyLabelFormat.Get(), view.emptyLabel,
                                10000.0f, emptyBoxH) > emptyAvail) {
                const std::wstring_view tail =
                    popup::statusRemedyTail(view.emptyLabel);
                bool fitted = false;
                if (!tail.empty()) {
                    const float tailW = textWidthCustom(
                        p, p.emptyLabelFormat.Get(), tail, 10000.0f, emptyBoxH);
                    const float headBudget = emptyAvail - tailW;
                    const float ellipsisW = textWidthCustom(
                        p, p.emptyLabelFormat.Get(), L"\u2026", 10000.0f, emptyBoxH);
                    if (headBudget >= ellipsisW) {
                        const std::wstring_view head = view.emptyLabel.substr(
                            0, view.emptyLabel.size() - tail.size());
                        emptyShown = fitToWidth(p, p.emptyLabelFormat.Get(), head,
                                                headBudget, emptyBoxH, true);
                        emptyShown.append(tail);
                        fitted = true;
                    }
                }
                if (!fitted) {
                    emptyShown = fitToWidth(p, p.emptyLabelFormat.Get(),
                                            view.emptyLabel, emptyAvail,
                                            emptyBoxH, true);
                }
            }
            drawSegmentCustom(p, p.emptyLabelFormat.Get(), p.muted.Get(), emptyShown,
                               16.0f * scale,
                               y + rowHeight * 0.5f - emptyLabelH * 0.5f * scale,
                               emptyAvail, emptyBoxH);
            y += rowHeight;
        } else {
            std::size_t nextSection = 0;
            bool anySelectedVisible = false;
            float firstRowTop = searchHeight;
            for (std::size_t i = 0; i < view.rowCount; ++i) {
                const std::size_t absoluteRow = view.firstVisibleRow + i;
                // Bound by sectionLimit, NOT the reserved headerCount: a
                // scrolled-off leading section must be skippable so a
                // later in-window header ("Other") still draws (W4).
                // Z8.6: at the first visible row, the section CONTAINING
                // that row (started above the window) still paints its
                // header once, pinned above the row — visible rows are
                // never unlabelled mid-section.
                while (nextSection < sectionLimit &&
                       view.sections[nextSection].firstRow < absoluteRow) {
                    const bool containsRow =
                        nextSection + 1 >= sectionLimit ||
                        view.sections[nextSection + 1].firstRow > absoluteRow;
                    if (i == 0 && containsRow) {
                        drawHeader(view.sections[nextSection].text);
                    }
                    ++nextSection;
                }
                if (nextSection < sectionLimit &&
                    view.sections[nextSection].firstRow == absoluteRow) {
                    drawHeader(view.sections[nextSection].text);
                    ++nextSection;
                }
                if (i == 0) firstRowTop = y;
                anySelectedVisible = anySelectedVisible || view.rows[i].selected;
                drawResultRow(p, view.rows[i], y, listWidth, rowHeight, scale,
                              view.highContrast);
                y += rowHeight;
            }

            // AP12: the sliding selection pill paints over the rows (and
            // header bands) but inside the list band, so the 100 ms slide
            // reads across the gap between rows instead of being clipped
            // to nothing at progress 0. AI1/AJ1: the selection owns the
            // KEYS - full-height left pill over the selection fill; the
            // hover pill is its exact mirror (same 4 DIP width and height,
            // right edge), so the pair reads as one cue with two ends.
            if (p.slidePillValid) {
                p.target->PushAxisAlignedClip(
                    D2D1::RectF(0.0f, searchHeight, listWidth, y),
                    D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                // AQ11: 12 DIP inset - the exact mirror of the hover pill
                // (and clear of the 16 DIP trailing-value inset).
                fillAccentPill(p, 12.0f * scale, p.slidePillTopDip * scale,
                               p.slidePillBottomDip * scale, scale,
                               view.highContrast ? p.selectionForeground.Get()
                                                 : p.accent.Get());
                p.target->PopAxisAlignedClip();
            }

            // Offscreen-selection cue: when wheel scrolling has taken the
            // selected row out of the window, a short chevron in the right
            // gutter of the nearest edge row points toward it (apex up when
            // the selection is above, down when below). The gutter spot
            // (centered 18 DIP from the edge, arms ±6) stays clear of the
            // icon tile, the right-inset timestamp zone and the 4 DIP thumb
            // track at -8..-4 (its right arm ends 12 DIP from the edge);
            // the chevron hugs the row's edge band, clear of the
            // title/subtitle lines, and is clipped to the edge row's rect so
            // it can never paint into a neighbouring row.
            // AX4: the hover pill sits on the same right edge (16..12 DIP from
            // it) and the chevron's right arm reaches it, so the cue yields
            // while its edge row is the hovered row instead of painting
            // across the pill.
            const bool selectedOffscreen =
                !anySelectedVisible && view.rowCount > 0 &&
                view.totalRowCount > 0 &&
                view.selectedRow < view.totalRowCount;
            const bool above = view.selectedRow < view.firstVisibleRow;
            const bool edgeRowHovered =
                selectedOffscreen &&
                view.rows[above ? 0 : view.rowCount - 1].hovered;
            if (selectedOffscreen && !edgeRowHovered) {
                const float edgeTop = above ? firstRowTop : y - rowHeight;
                const float cx = listWidth - 18.0f * scale;
                // AQ10: the apex sat exactly on the clip edge, so the 3 DIP
                // stroke lost half its width. Keep a full stroke (1.5 DIP)
                // plus an antialias margin inside the clip; the arms follow.
                const float apexY = above ? edgeTop + 4.0f * scale
                                          : y - 4.0f * scale;
                const float armY = above ? apexY + 5.0f * scale
                                         : apexY - 5.0f * scale;
                p.target->PushAxisAlignedClip(
                    D2D1::RectF(8.0f * scale, edgeTop + 2.0f * scale,
                                listWidth - 8.0f * scale, edgeTop + rowHeight - 2.0f * scale),
                    D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                // X11: 3.0 DIP stroke (was 2.5) on the existing muted
                // token so the edge cue reads at small sizes.
                p.target->DrawLine(D2D1::Point2F(cx - 6.0f * scale, armY),
                                   D2D1::Point2F(cx, apexY), p.muted.Get(),
                                   3.0f * scale);
                p.target->DrawLine(D2D1::Point2F(cx, apexY),
                                   D2D1::Point2F(cx + 6.0f * scale, armY),
                                   p.muted.Get(), 3.0f * scale);
                p.target->PopAxisAlignedClip();
            }

            // Scroll-position indicator, mirroring the details pane: a 4 DIP
            // separator track with a thumb at the list's right edge, only
            // while rows overflow. AR4: the thumb is muted at rest and
            // accent while hovered or dragged. Drawn over the rows' right
            // inset margin (timestamps end 16 DIP from the edge); never a
            // hit target here — the window widens its drag band.
            const float trackHeightDip = (y - searchHeight) / scale;
            // AP6: the track spans header bands as well as rows, so map the
            // thumb through the CONTENT (rows + headers) - a row-only
            // fraction made the thumb too long and drifted it once a header
            // showed. The affine coefficients ride along for the drag
            // inverse.
            popup::ThumbContentLayout thumbContent;
            thumbContent.rowHeightDip = rowHeight / scale;
            thumbContent.headerHeightDip = headerHeight / scale;
            thumbContent.headersTotal = sectionLimit;
            // Headers strictly above the window's first row: a header at the
            // window top (section starts at firstVisibleRow) belongs to the
            // visible band, not to the content above it, so the thumb is
            // flush with the track top at scroll 0. A pinned header
            // (scrolled mid-section) is counted here and also as visible,
            // which the track-end clamp absorbs.
            for (std::size_t i = 0; i < sectionLimit; ++i) {
                if (sectionFirstRows[i] < view.firstVisibleRow) ++thumbContent.headersBefore;
            }
            thumbContent.headersVisible = headerCount;
            const popup::ScrollThumbGeometry thumb = popup::listScrollThumbInContent(
                view.totalRowCount, view.rowCount, view.firstVisibleRow, trackHeightDip,
                thumbContent);
            if (thumb.show) {
                const float trackX = listWidth - 8.0f * scale;
                fillRounded(p, D2D1::RectF(trackX, searchHeight,
                                            trackX + kScrollThumbWidthDip * scale, y),
                            scale, p.separator.Get());
                const float thumbTop = searchHeight + thumb.offsetDip * scale;
                const D2D1_RECT_F thumbRect =
                    D2D1::RectF(trackX, thumbTop,
                                trackX + kScrollThumbWidthDip * scale,
                                thumbTop + thumb.heightDip * scale);
                // AR4: the thumb is a control, not the loudest accent on
                // screen - muted at rest, accent while hovered or dragged.
                // Hover uses the same forgiving 6 DIP band the press hit
                // test widens the 4 DIP thumb to.
                const D2D1_RECT_F thumbBand =
                    D2D1::RectF(thumbRect.left - 6.0f * scale, thumbRect.top,
                                thumbRect.right + 6.0f * scale, thumbRect.bottom);
                // AY9: the band reaches 6 DIP left of the thumb, onto the
                // hover pill's strip - a pointer there belongs to the row.
                const bool thumbHot =
                    p.listThumbDragged ||
                    (pointerIn(p, thumbBand) && !pointerInHoverPill(p));
                fillRounded(p, thumbRect, scale,
                            thumbHot ? p.accent.Get() : p.muted.Get());
                // AH15: record the geometry so the window can drag it.
                p.scrollThumb.shown = true;
                p.scrollThumb.leftDip = trackX / scale;
                p.scrollThumb.topDip = thumbTop / scale;
                // AP6: the drag inverse consumes the content mapping's
                // coefficients, not the row-only fraction.
                p.scrollThumb.dragRowsPerDip = thumb.rowsPerDip;
                p.scrollThumb.dragRowBias = thumb.rowBiasDip;
                // AJ12/AO14: record the width actually drawn, so the
                // documented 16 DIP drag band (4 + 6 + 6) is the real one
                // and matches the details pane's.
                p.scrollThumb.widthDip = kScrollThumbWidthDip;
                p.scrollThumb.heightDip = thumb.heightDip;
                p.scrollThumb.trackTopDip = searchHeight / scale;
                p.scrollThumb.trackHeightDip = trackHeightDip;
                p.scrollThumb.totalRows = view.totalRowCount;
                p.scrollThumb.visibleRows = view.rowCount;
            }
        }
        // AT2: the bar is the list column's footer, not the rows' tail -
        // when the details pane makes the window taller than the list
        // content, it anchors to the bottom instead of floating mid-window.
        // In the ordinary case height - barHeight == y exactly.
        const float barY = std::max(y, height - barHeight);
        drawCommandBar(p, view.commands, view.status, barY, listWidth, barHeight, scale);
    } else if (statusOnlyLine) {
        // AO1: collapsed list, live sentence: one bar line carrying only the
        // status (no caps - the collapsed state never showed them).
        CommandBarView statusBar;
        statusBar.barLines = 1;
        drawCommandBar(p, statusBar, view.status, searchHeight, listWidth,
                       popup::commandBarHeightDip(textFactor) * scale, scale);
    }
    if (showDetails) {
        // AR6: the pane starts below the search band (the AT Details node
        // already modeled it that way, AE2) and fills the rest of the window.
        drawDetailsPane(p, view.details, listWidth, searchHeight, paneWidth,
                        height - searchHeight, scale);
    }
    if (view.menu.rows != nullptr) {
        // Menu open: the card takes the former list area, with the command
        // bar (Esc Close) directly below it — search row above stays put.
        const float menuBottom = drawMoreMenu(p, view.menu, listWidth, scale);
        drawCommandBar(p, view.commands, view.status, menuBottom, listWidth, barHeight,
                       scale);
        frameBottom = std::max(frameBottom, menuBottom + barHeight);
    }

    // In acrylic mode DWM owns the border, rounded corners, and shadow. An app-drawn
    // stroke lands on top of DWM's corner clipping and shows up as white dashes along
    // the top edge, so only draw our config-derived border on the solid fallback path.
    if (!acrylic) {
        const D2D1_RECT_F frame = D2D1::RectF(0.5f * scale, 0.5f * scale,
                                               width - 0.5f * scale,
                                               frameBottom - 0.5f * scale);
        // AY13: the frame shares the surface radius (8 DIP) with the card,
        // rows and tile instead of drifting to 10.
        p.target->DrawRoundedRectangle(
            D2D1::RoundedRect(frame, 8.0f * scale, 8.0f * scale), p.border.Get(), scale);
    }
    p.target->EndDraw();
}

void Painter::clearTextCache() noexcept {
    if (impl_) {
        impl_->layoutCache.clear();
        impl_->largeDetailsLayout.layout.Reset();
        impl_->largeDetailsHash = 0;
        impl_->largeDetailsMono = false;
    }
}

} // namespace tapir::render
