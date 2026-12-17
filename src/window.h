#pragma once

#include "app.h"

namespace tapir::window {

bool create(AppState& app, unsigned dpi);
void destroy(AppState& app);
// AN9: `animate=false` re-shows in place at full opacity (the paste-
// failure return) instead of replaying the slide/fade; the verified
// foreground claim inside is identical either way.
void show(AppState& app, bool animate = true);
// AJ12: continuous tracking of the last non-shell foreground window (the
// tray-open paste target). Install once at startup, uninstall at exit.
void installForegroundTracking(AppState& app);
void uninstallForegroundTracking();
void hide(AppState& app);
void toggle(AppState& app);

} // namespace tapir::window
