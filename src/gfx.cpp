#include "gfx.h"

#include <d2d1.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <dxgi1_3.h>

#include <optional>

namespace tapir::gfx {
namespace {

using Microsoft::WRL::ComPtr;

constexpr int kCornerPreferenceAttribute = 33;
constexpr int kCornerRound = 2;
constexpr int kDarkModeAttribute = 20; // DWMWA_USE_IMMERSIVE_DARK_MODE
constexpr int kBackdropTypeAttribute = 38;
constexpr int kBackdropNone = 1;         // DWMSBT_NONE
constexpr int kBackdropMica = 2;         // DWMSBT_MAINWINDOW
constexpr int kBackdropTransient = 3;    // DWMSBT_TRANSIENTWINDOW

bool highContrastActive() noexcept {
    return render::highContrastActive();
}

ComPtr<ID3D11Device> makeDevice() {
    ComPtr<ID3D11Device> device;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
    if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                    D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 1,
                                    D3D11_SDK_VERSION, &device, nullptr, nullptr))) {
        return device;
    }
    ComPtr<ID3D11Device> warp;
    if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
                                    D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 1,
                                    D3D11_SDK_VERSION, &warp, nullptr, nullptr))) {
        return warp;
    }
    return {};
}

void applyBackdrop(HWND hwnd, const Settings& settings, bool& acrylic) {
    const bool highContrast = highContrastActive();
    const bool wantsBackdrop = settings.theme.backdrop != Backdrop::None && !highContrast;

    // Both acrylic and mica map to a DWM-drawn system material: acrylic asks for
    // the transient (flyout) backdrop and mica for the main-window one. Nothing
    // in our process blurs or tints the desktop any more; the renderer draws a
    // tint over whatever DWM puts behind the popup. Always send a value so
    // switching modes or entering high contrast clears a previously applied
    // backdrop.
    int backdrop = kBackdropNone;
    if (wantsBackdrop) {
        backdrop = settings.theme.backdrop == Backdrop::Mica ? kBackdropMica
                                                            : kBackdropTransient;
    }

    // DWM renders the dark variant of the material only when the window is
    // marked dark; without this the light material reads as a flat grey fill.
    const BOOL darkMode = settings.theme.mode == ThemeMode::Dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, kDarkModeAttribute, &darkMode, sizeof(darkMode));

    const bool systemBackdropSupported =
        SUCCEEDED(DwmSetWindowAttribute(hwnd, kBackdropTypeAttribute, &backdrop, sizeof(backdrop)));

    // The popup is transparent whenever a real backdrop draws behind it, so the
    // D2D surface contributes only UI pixels. On Windows 10 (where this DWM
    // attribute is unsupported) or in high contrast, the solid fallback stays.
    acrylic = wantsBackdrop && systemBackdropSupported;

    const int corner = kCornerRound;
    DwmSetWindowAttribute(hwnd, kCornerPreferenceAttribute, &corner, sizeof(corner));
}

bool makeTargetBitmap(ID2D1DeviceContext* context, IDXGISwapChain* swapChain,
                      ComPtr<ID2D1Bitmap1>& out) {
    ComPtr<IDXGISurface> surface;
    if (FAILED(swapChain->GetBuffer(0, IID_PPV_ARGS(&surface)))) return false;
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    return SUCCEEDED(context->CreateBitmapFromDxgiSurface(surface.Get(), &props, &out));
}

} // namespace

std::unique_ptr<Context> create(HWND hwnd, unsigned dpi, int widthPx, int heightPx,
                                const Settings& settings) {
    if (hwnd == nullptr || widthPx <= 0 || heightPx <= 0) return {};

    auto ctx = std::make_unique<Context>();
    ctx->dpi = dpi;
    ctx->widthPx = widthPx;
    ctx->heightPx = heightPx;

    ctx->device = makeDevice();
    if (!ctx->device ||
        FAILED(ctx->device.As(&ctx->dxgiDevice))) return {};

    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(ctx->dxgiDevice->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&ctx->factory)))) return {};

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = static_cast<UINT>(widthPx);
    desc.Height = static_cast<UINT>(heightPx);
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    desc.Flags = 0;
    if (FAILED(ctx->factory->CreateSwapChainForComposition(
            ctx->device.Get(), &desc, nullptr, &ctx->swapChain))) return {};

    if (FAILED(D2D1CreateDevice(ctx->dxgiDevice.Get(), nullptr, &ctx->d2dDevice)) ||
        FAILED(ctx->d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE,
                                                   &ctx->context)) ||
        !makeTargetBitmap(ctx->context.Get(), ctx->swapChain.Get(), ctx->targetBitmap)) {
        return {};
    }
    ctx->context->SetTarget(ctx->targetBitmap.Get());
    // The render target's DPI does the physical scaling: renderer geometry
    // is in DIPs, so glyphs and layout grow together at 150%/200%.
    ctx->context->SetDpi(static_cast<float>(dpi), static_cast<float>(dpi));

    ComPtr<ID2D1RenderTarget> renderTarget;
    if (FAILED(ctx->context.As(&renderTarget))) return {};
    ctx->painter = render::Painter::create(renderTarget, settings);
    if (!ctx->painter) return {};
    ctx->iconLoader.emplace(renderTarget, hwnd);

    if (FAILED(DCompositionCreateDevice(nullptr, IID_PPV_ARGS(&ctx->compDevice))) ||
        FAILED(ctx->compDevice->CreateTargetForHwnd(hwnd, TRUE, &ctx->compTarget)) ||
        FAILED(ctx->compDevice->CreateVisual(&ctx->compVisual)) ||
        FAILED(ctx->compDevice->CreateEffectGroup(&ctx->compEffect)) ||
        FAILED(ctx->compEffect->SetOpacity(1.0f)) ||
        FAILED(ctx->compVisual->SetEffect(ctx->compEffect.Get())) ||
        FAILED(ctx->compVisual->SetContent(ctx->swapChain.Get())) ||
        FAILED(ctx->compTarget->SetRoot(ctx->compVisual.Get()))) {
        return {};
    }
    ctx->compDevice->Commit();

    applyBackdrop(hwnd, settings, ctx->acrylic);
    return ctx;
}

// The swap chain feeds a DirectComposition visual, so DWM samples whatever
// frame was committed last: there is no HWND client area to tear and nothing to
// gain from waiting for a vblank. Presenting with SyncInterval 1 blocks the UI
// thread for a whole frame (16.5-16.8 ms measured in #58); posted keystrokes
// queue behind that block, which by itself pushed the keystroke budget over
// 16 ms. Animation frames still wait, because a frame drawn faster than the
// compositor can show it is wasted work and the frame timer already paces them.
bool render(Context& context, const render::PaletteView& view, bool waitForVblank) {
    if (!context.painter) return false;
    render::PaletteView v = view;
    v.acrylic = context.acrylic;
    context.painter->draw(v);
    return SUCCEEDED(context.swapChain->Present(waitForVblank ? 1u : 0u, 0));
}

namespace {

// Releases the D2D target bound to the swap-chain back buffer, resizes the
// buffers, and recreates the target. The bitmap and the device context both
// keep the old buffer alive; without the release ResizeBuffers fails with
// DXGI_ERROR_INVALID_CALL and new rows are never presented.
bool resizeBuffers(Context& context, int widthPx, int heightPx) {
    if (context.context != nullptr) context.context->SetTarget(nullptr);
    context.targetBitmap.Reset();
    if (FAILED(context.swapChain->ResizeBuffers(0, static_cast<UINT>(widthPx),
                                                 static_cast<UINT>(heightPx),
                                                 DXGI_FORMAT_UNKNOWN, 0))) {
        return false;
    }
    if (!makeTargetBitmap(context.context.Get(), context.swapChain.Get(),
                          context.targetBitmap)) {
        return false;
    }
    context.context->SetTarget(context.targetBitmap.Get());
    ComPtr<ID2D1RenderTarget> renderTarget;
    if (SUCCEEDED(context.context.As(&renderTarget)) && context.painter) {
        context.painter->setTarget(renderTarget);
    }
    return true;
}

} // namespace

void resize(Context& context, unsigned dpi, int widthPx, int heightPx) {
    if (widthPx <= 0 || heightPx <= 0) return;
    const unsigned previousDpi = context.dpi;
    if (previousDpi != dpi && context.painter) {
        context.painter->clearTextCache();
    }
    context.dpi = dpi;
    context.widthPx = widthPx;
    context.heightPx = heightPx;
    if (resizeBuffers(context, widthPx, heightPx)) {
        context.buffersShrunk = false;
    }
    if (previousDpi != dpi) {
        context.context->SetDpi(static_cast<float>(dpi), static_cast<float>(dpi));
    }
}

void applyPalette(Context& context, HWND hwnd, const Settings& settings) {
    applyBackdrop(hwnd, settings, context.acrylic);
    if (context.painter) context.painter->applySettings(settings);
}

void applySettings(Context& context, HWND hwnd, const Settings& settings) {
    applyPalette(context, hwnd, settings);
}

void setVisualState(Context& context, float opacity, float offsetPx) {
    if (!context.compVisual || !context.compEffect) return;
    context.compEffect->SetOpacity(opacity);
    context.compVisual->SetOffsetY(offsetPx);
    context.compDevice->Commit();
}

void trim(Context& context) {
    ComPtr<IDXGIDevice3> dxgi3;
    if (SUCCEEDED(context.device.As(&dxgi3))) {
        dxgi3->Trim();
    }
}

void shrinkBuffers(Context& context) {
    if (context.buffersShrunk || !context.swapChain || !context.context) return;
    if (resizeBuffers(context, 1, 1)) {
        context.buffersShrunk = true;
    }
}

void restoreBuffers(Context& context) {
    if (!context.buffersShrunk) return;
    // No logical size yet: stay shrunk; the next resize() restores real
    // buffers and clears the flag.
    if (context.widthPx <= 0 || context.heightPx <= 0) return;
    if (resizeBuffers(context, context.widthPx, context.heightPx)) {
        context.buffersShrunk = false;
    }
}

} // namespace tapir::gfx
