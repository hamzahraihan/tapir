#include "app.h"
#include "clipboard.h"
#include "constants.h"
#include "diagnostics.h"
#include "util/config_path.h"
#include "util/history_store.h"
#include "util/startup.h"
#include "util/text.h"
#include "hotkey.h"
#include "icons.h"
#include "index.h"
#include "tray.h"
#include "window.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <windows.h>
#include <winrt/base.h>
#include <chrono>
#include <vector>

using tapir::kAppName;

namespace {

constexpr std::wstring_view kDemoQueryPrefix = L"--demo-query=";
constexpr std::wstring_view kDemoModePrefix = L"--demo-mode=";

std::wstring instanceName(std::wstring_view suffix) {
    return std::wstring(kAppName) + L"-" + std::wstring(suffix);
}

struct DemoArgs {
    bool demo = false;
    std::wstring demoQuery = L"code";
    bool clipboardMode = false;
    // Compact mode hides the list for an empty Apps query; captures of the
    // empty-query Recent group need it expanded.
    bool expandedList = false;
    // Icon-prefetch probe: time cold-shell extraction for the first k visible
    // rows before the first frame. k comes from TAPIR_PROBE_KEYS.
    bool probe = false;
};

DemoArgs parseDemoArgs() {
    DemoArgs args;
    int argCount = 0;
    LPWSTR* argv = CommandLineToArgvW(::GetCommandLineW(), &argCount);
    if (argv == nullptr) return args;

    for (int i = 1; i < argCount; ++i) {
        const std::wstring arg(argv[i]);
        if (arg == L"--demo") {
            args.demo = true;
        } else if (arg.rfind(kDemoQueryPrefix, 0) == 0) {
            args.demo = true;
            args.demoQuery = arg.substr(kDemoQueryPrefix.size());
        } else if (arg.rfind(kDemoModePrefix, 0) == 0) {
            const std::wstring mode = arg.substr(kDemoModePrefix.size());
            args.clipboardMode = mode == L"clipboard";
            args.expandedList = mode == L"apps-expanded";
        } else if (arg == L"--probe") {
            args.demo = true;
            args.probe = true;
        }
    }
    LocalFree(reinterpret_cast<HLOCAL>(argv));
    return args;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    const DemoArgs demoArgs = parseDemoArgs();

    HANDLE showEvent = nullptr;
    HANDLE mutex = nullptr;
    if (!demoArgs.demo) {
        showEvent = CreateEventW(nullptr, FALSE, FALSE, instanceName(L"show").c_str());
        mutex = CreateMutexW(nullptr, TRUE, instanceName(L"single-instance").c_str());
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            if (showEvent != nullptr) SetEvent(showEvent);
            if (mutex != nullptr) CloseHandle(mutex);
            if (showEvent != nullptr) CloseHandle(showEvent);
            return 0;
        }
    }

    tapir::AppState app;
    app.demoMode = demoArgs.demo;
    app.demoQuery = demoArgs.demoQuery;

    if (demoArgs.demo) {
        app.settings.window.compact = !demoArgs.expandedList;
        app.appIndex = std::make_unique<tapir::index::Index>();
        // A demo run that points TAPIR_CONFIG_DIR at a directory holding a
        // valid index.cache loads it instead of the ten curated demo apps:
        // the icon-timing probe needs a realistic apps index.
        (void)app.appIndex->LoadCachedOrDemo();
        app.clipboard = std::make_unique<tapir::clipboard::History>(app.settings.history);
        app.clipboard->Push(L"curl https://example.com -o data.bin");
        app.clipboard->Push(L"git rebase -i HEAD~3");
        app.clipboard->Push(L"#include <vector>");
        app.clipboard->Push(L"SELECT * FROM users WHERE active = 1");
        app.clipboard->Push(L"const auto x = std::make_optional(42);");
        app.clipboard->Push(L"https://github.com/hamzahraihan/tapir");
        app.clipboardRevision = app.clipboard->revision();
    } else {
        app.configWatcher.start(app.settings);
        app.settings = app.configWatcher.settings();
        tapir::util::startup::applyFromSettings(app.settings.general.startWithWindows);
        app.appIndex = std::make_unique<tapir::index::Index>();
        app.appIndex->LoadCached();
        app.clipboard = std::make_unique<tapir::clipboard::History>(app.settings.history);
        app.clipboard->Load(tapir::history_store::Load());
        app.clipboardRevision = app.clipboard->revision();
    }
    app.rankedQuery.reserve(256);
    const DWORD initialDpi = GetDpiForSystem();
    if (!tapir::window::create(app, initialDpi)) {
        if (mutex != nullptr) CloseHandle(mutex);
        if (showEvent != nullptr) CloseHandle(showEvent);
        return 1;
    }
    if (demoArgs.demo) {
        app.appsMode = !demoArgs.clipboardMode;
        app.text.replace(app.demoQuery);
        // Icon-prefetch probe: when --probe is passed, set the env vars the
        // show path and the icon worker read so a cold-shell run over a
        // realistic index (TAPIR_CONFIG_DIR -> index.cache) times every
        // extraction. The probe keys come from TAPIR_PROBE_KEYS, read by the
        // window show path, so they are configurable per run without a build.
        if (demoArgs.probe) {
          const std::wstring keys =
              tapir::util::config::environmentValue(L"TAPIR_PROBE_KEYS");
          const std::wstring count = keys.empty() ? L"5" : keys;
          SetEnvironmentVariableW(L"TAPIR_PROBE_KEYS", count.c_str());
          SetEnvironmentVariableW(L"TAPIR_ICON_PROBE", L"1");
        }
        tapir::window::show(app);
    } else {
        app.appIndex->Start(app.settings, app.popup, tapir::kIndexReadyMessage);
        app.startMenuWatcher = std::make_unique<tapir::util::StartMenuWatcher>();
        if (!app.startMenuWatcher->start(tapir::index::StartMenuDirectories())) {
            tapir::diagnostics::append(tapir::util::config::logPath(),
                                       "warning: start menu change watcher unavailable\n");
        }
        const std::wstring& hotkeyText = app.settings.general.hotkey;
        const auto combo = tapir::hotkey::parse(hotkeyText);
        if (!combo.has_value() ||
            !tapir::hotkey::registerHotkey(app.popup, app.hotkeyId, *combo)) {
            const std::wstring message =
                std::wstring(kAppName) + L": the hotkey " + hotkeyText +
                L" is already in use by another application. " +
                L"Close that application or change the hotkey in config.toml.";
            MessageBoxW(nullptr, message.c_str(), kAppName.data(), MB_OK | MB_ICONWARNING);
        } else if (!tapir::util::config::firstRunHintMarkerExists()) {
            // Only consume the one-time hint once the tray actually showed it;
            // a failed tray call leaves the marker absent so the next launch retries.
            if (tapir::tray::showFirstRunHint(hotkeyText)) {
                if (!tapir::util::config::writeFirstRunHintMarker()) {
                    tapir::diagnostics::append(
                        tapir::util::config::logPath(),
                        "warning: first-run hint marker could not be written\n");
                }
            }
        }
    }

    bool running = true;
    while (running) {
        HANDLE waits[4] = {nullptr, nullptr, nullptr, nullptr};
        DWORD count = 0;
        if (showEvent != nullptr) waits[count++] = showEvent;
        if (app.configWatcher.handle() != nullptr) waits[count++] = app.configWatcher.handle();
        if (app.startMenuWatcher != nullptr) {
            for (HANDLE handle : app.startMenuWatcher->waitHandles()) {
                if (count < 4) waits[count++] = handle;
            }
        }
        const DWORD result = MsgWaitForMultipleObjects(count, waits, FALSE, INFINITE, QS_ALLINPUT);

        if (result >= WAIT_OBJECT_0 && result < WAIT_OBJECT_0 + count) {
            HANDLE signalled = waits[result - WAIT_OBJECT_0];
            if (signalled == app.configWatcher.handle()) {
                app.configWatcher.acknowledge();
                PostMessageW(app.popup, tapir::kSettingsChangedMessage, 0, 0);
            } else if (app.startMenuWatcher != nullptr &&
                       app.startMenuWatcher->ownsHandle(signalled)) {
                if (app.startMenuWatcher->acknowledge(signalled)) {
                    PostMessageW(app.popup, tapir::kStartMenuChangedMessage, 0, 0);
                }
            } else {
                app.previous = GetForegroundWindow();
                tapir::window::show(app);
            }
            continue;
        }

        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                running = false;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (!demoArgs.demo) tapir::hotkey::unregisterHotkey(app.popup, app.hotkeyId);
    tapir::window::destroy(app);
    if (mutex != nullptr) CloseHandle(mutex);
    if (showEvent != nullptr) CloseHandle(showEvent);

    if (app.restartRequested) {
        wchar_t executable[MAX_PATH]{};
        const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
        if (length != 0 && length < MAX_PATH) {
            STARTUPINFOW startup{};
            startup.cb = sizeof(startup);
            PROCESS_INFORMATION process{};
            if (CreateProcessW(executable, nullptr, nullptr, nullptr, FALSE, 0,
                               nullptr, nullptr, &startup, &process)) {
                CloseHandle(process.hThread);
                CloseHandle(process.hProcess);
            } else {
                const std::wstring message =
                    std::wstring(kAppName) + L" could not restart itself.";
                MessageBoxW(nullptr, message.c_str(), kAppName.data(),
                            MB_OK | MB_ICONERROR);
            }
        }
    }
    return 0;
}
