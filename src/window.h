#pragma once

#include "app.h"

namespace tapir::window {

bool create(AppState& app, unsigned dpi);
void destroy(AppState& app);
void show(AppState& app);
// AJ12: continuous tracking of the last non-shell foreground window (the
// tray-open paste target). Install once at startup, uninstall at exit.
void installForegroundTracking(AppState& app);
void uninstallForegroundTracking();
void hide(AppState& app);
void toggle(AppState& app);

} // namespace tapir::window
