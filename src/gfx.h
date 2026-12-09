#pragma once

#include "config.h"
#include "icons.h"
#include "render.h"

#include <d2d1.h>
#include <dcomp.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi1_3.h>
#include <memory>
#include <optional>
#include <windows.h>
#include <wrl/client.h>

namespace tapir::gfx {

struct Context {
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
    Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain;
    Microsoft::WRL::ComPtr<ID2D1Device> d2dDevice;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> context;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> targetBitmap;
    Microsoft::WRL::ComPtr<IDCompositionDevice> compDevice;
    Microsoft::WRL::ComPtr<IDCompositionTarget> compTarget;
    Microsoft::WRL::ComPtr<IDCompositionVisual> compVisual;
    Microsoft::WRL::ComPtr<IDCompositionEffectGroup> compEffect;
    std::optional<render::Painter> painter;
    std::optional<icons::Loader> iconLoader;
    bool acrylic = false;
    unsigned dpi = 96;
    int widthPx = 0;
    int heightPx = 0;
    // True while the swap-chain buffers are shrunk to 1x1 (hidden popup).
    // widthPx/heightPx keep the logical size so restoreBuffers can undo it.
    bool buffersShrunk = false;
};

std::unique_ptr<Context> create(HWND hwnd, unsigned dpi, int widthPx, int heightPx,
                                const Settings& settings);
bool render(Context& context, const render::PaletteView& view, bool waitForVblank);
void resize(Context& context, unsigned dpi, int widthPx, int heightPx);
void applyPalette(Context& context, HWND hwnd, const Settings& settings);
void applySettings(Context& context, HWND hwnd, const Settings& settings);
void setVisualState(Context& context, float opacity, float offsetPx);
void trim(Context& context);
// Shrinks the swap-chain buffers to 1x1 while the popup is hidden (the
// buffers are allocated at max popup height, several MB of GPU memory).
// restoreBuffers, called before the next present, undoes it; resize clears
// the shrunk state as well.
void shrinkBuffers(Context& context);
void restoreBuffers(Context& context);

} // namespace tapir::gfx
