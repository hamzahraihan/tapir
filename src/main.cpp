#include "app.h"
#include "clipboard.h"
#include "config.h"
#include "constants.h"
#include "diagnostics.h"
#include "util/config_path.h"
#include "util/history_store.h"
#include "util/startup.h"
#include "hotkey.h"
#include "index.h"
#include "tray.h"
#include "window.h"

#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <windows.h>

using tapir::kAppName;

namespace {

constexpr std::wstring_view kDemoQueryPrefix = L"--demo-query=";
constexpr std::wstring_view kDemoModePrefix = L"--demo-mode=";
constexpr std::wstring_view kDemoConfigPrefix = L"--demo-config=";

std::wstring instanceName(std::wstring_view suffix) {
    return std::wstring(kAppName) + L"-" + std::wstring(suffix);
}

struct DemoArgs {
    bool demo = false;
    bool highContrast = false;
    // AI10: force the first-run teaching state (the marker normally decides).
    bool firstRun = false;
    std::wstring demoQuery = L"code";
    bool clipboardMode = false;
    // Compact mode hides the list for an empty Apps query; captures of the
    // empty-query Frequent group need it expanded.
    bool expandedList = false;
    // Empty means "built-in defaults": demo never reads config.toml, so a
    // capture cannot depend on the developer's own settings.
    std::wstring configPath;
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
        } else if (arg == L"--demo-high-contrast") {
            args.demo = true;
            args.highContrast = true;
        } else if (arg == L"--demo-first-run") {
            args.demo = true;
            args.firstRun = true;
        } else if (arg.rfind(kDemoQueryPrefix, 0) == 0) {
            args.demo = true;
            args.demoQuery = arg.substr(kDemoQueryPrefix.size());
        } else if (arg.rfind(kDemoModePrefix, 0) == 0) {
            const std::wstring mode = arg.substr(kDemoModePrefix.size());
            args.clipboardMode = mode == L"clipboard";
            args.expandedList = mode == L"apps-expanded";
        } else if (arg.rfind(kDemoConfigPrefix, 0) == 0) {
            args.demo = true;
            args.configPath = arg.substr(kDemoConfigPrefix.size());
        }
    }
    LocalFree(reinterpret_cast<HLOCAL>(argv));
    return args;
}

// The demo path skips config.toml so screenshots do not depend on the machine.
// --demo-config=<path> opts in to exactly one file through the same pure parser
// the app uses. An unreadable or invalid file fails the run: silently capturing
// the built-in defaults would make the harness prove the wrong thing.
bool loadDemoConfig(const std::wstring& path, tapir::Settings& settings) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    const std::string text{std::istreambuf_iterator<char>(input),
                           std::istreambuf_iterator<char>()};
    const tapir::config::ParseResult parsed = tapir::config::parse(text);
    if (!parsed.valid) return false;
    settings = parsed.settings;
    return true;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    // The UI thread keeps a single-threaded apartment: LresultFromObject marshals
    // the MSAA client object for screen readers, and the shell helpers expect one.
    // C++/WinRT used to initialize this via winrt::init_apartment; the app no
    // longer links anything from Windows.UI.Composition, so plain COM does it.
    ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const DemoArgs demoArgs = parseDemoArgs();

    HANDLE showEvent = nullptr;
    HANDLE mutex = nullptr;
    if (!demoArgs.demo) {
        showEvent = CreateEventW(nullptr, FALSE, FALSE, instanceName(L"show").c_str());
        mutex = CreateMutexW(nullptr, TRUE, instanceName(L"single-instance").c_str());
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            // AG7: foreground rights do not travel through the show event.
            // The click/launch that started THIS process gave it the
            // activation, not the already-running instance, so that
            // instance's SetForegroundWindow would be refused and the
            // popup would open behind the user's window. Hand our
            // foreground rights to the running instance first
            // (AllowSetForegroundWindow is the documented mechanism; the
            // attach-input fallback lives in the paste path). Resolve its
            // PID through the popup window's class; on a startup race
            // (window not created yet) ASFW_ANY covers it - the call is a
            // harmless no-op when we hold no rights ourselves.
            HWND running = FindWindowW(kAppName.data(), nullptr);
            DWORD runningPid = 0;
            if (running != nullptr) GetWindowThreadProcessId(running, &runningPid);
            AllowSetForegroundWindow(runningPid != 0 ? runningPid : ASFW_ANY);
            if (showEvent != nullptr) SetEvent(showEvent);
            if (mutex != nullptr) CloseHandle(mutex);
            if (showEvent != nullptr) CloseHandle(showEvent);
            return 0;
        }
    }

    tapir::AppState app;
    app.demoMode = demoArgs.demo;
    app.demoHighContrast = demoArgs.highContrast;
    app.demoQuery = demoArgs.demoQuery;

    if (demoArgs.demo) {
        if (!demoArgs.configPath.empty() &&
            !loadDemoConfig(demoArgs.configPath, app.settings)) {
            return 2;
        }
        // --demo-mode=apps-expanded still wins over the fixture's compact key:
        // the mode is what the capture is asking for.
        app.settings.window.compact = !demoArgs.expandedList;
        app.appIndex = std::make_unique<tapir::index::Index>();
        app.appIndex->LoadDemo();
        app.clipboard = std::make_unique<tapir::clipboard::History>(app.settings.history);
        // AV8: real ages (oldest pushed first; the list shows newest first)
        // so captures exercise the word-scale timestamp and the details
        // footer's copied-time column instead of every row reading
        // "just now" from the zero default: 5 min, 45 min, 2 h, 3 d, 12 d
        // and 2 months.
        FILETIME demoNow{};
        ::GetSystemTimeAsFileTime(&demoNow);
        const std::uint64_t demoNowTicks =
            (static_cast<std::uint64_t>(demoNow.dwHighDateTime) << 32) |
            static_cast<std::uint64_t>(demoNow.dwLowDateTime);
        constexpr std::uint64_t kMinuteTicks = 60ull * 10'000'000ull;
        constexpr std::uint64_t kHourTicks = 60ull * kMinuteTicks;
        constexpr std::uint64_t kDayTicks = 24ull * kHourTicks;
        app.clipboard->Push(L"curl https://example.com -o data.bin",
                            demoNowTicks - 60 * kDayTicks);
        app.clipboard->Push(L"git rebase -i HEAD~3",
                            demoNowTicks - 12 * kDayTicks);
        app.clipboard->Push(L"#include <vector>", demoNowTicks - 3 * kDayTicks);
        app.clipboard->Push(L"SELECT * FROM users WHERE active = 1",
                            demoNowTicks - 2 * kHourTicks);
        app.clipboard->Push(L"const auto x = std::make_optional(42);",
                            demoNowTicks - 45 * kMinuteTicks);
        app.clipboard->Push(L"https://github.com/hamzahraihan/tapir",
                            demoNowTicks - 5 * kMinuteTicks);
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
        app.firstRunHint = demoArgs.firstRun;
        tapir::window::show(app);
    } else {
        // AJ12: track the last non-shell foreground from launch, so the
        // first tray-open pastes toward the app the user came from instead
        // of the taskbar.
        tapir::window::installForegroundTracking(app);
        app.appIndex->Start(app.settings, app.popup, tapir::kIndexReadyMessage);
        app.startMenuWatcher = std::make_unique<tapir::util::StartMenuWatcher>();
        if (!app.startMenuWatcher->start(tapir::index::StartMenuDirectories())) {
            tapir::diagnostics::append(tapir::util::config::logPath(),
                                       "warning: start menu change watcher unavailable\n");
        }
        const std::wstring& hotkeyText = app.settings.general.hotkey;
        const auto combo = tapir::hotkey::parse(hotkeyText);
        bool hotkeyReady = combo.has_value() &&
                           tapir::hotkey::registerHotkey(app.popup, app.hotkeyId, *combo);
        if (!hotkeyReady) {
            // AG5: the old modal was a dead end - OK left the app with no
            // hotkey until a manual config edit + restart. Offer a retry
            // (after closing whatever holds the key) and name the in-app
            // recovery paths: the tray's Settings window edits general.hotkey,
            // the tray's Open config edits the file, and the tray icon opens
            // the popup even without a hotkey.
            std::wstring message = std::wstring(kAppName) + L": the hotkey " + hotkeyText;
            if (!combo.has_value()) {
                message += L" is not a valid hotkey. Change it in Settings "
                           L"(tray icon) or config.toml.";
                MessageBoxW(nullptr, message.c_str(), kAppName.data(),
                            MB_OK | MB_ICONWARNING);
            } else {
                message += L" is already in use by another application. Close that "
                           L"application and choose Retry, or pick another hotkey in "
                           L"Settings (tray icon) / config.toml.";
                while (!hotkeyReady) {
                    if (MessageBoxW(nullptr, message.c_str(), kAppName.data(),
                                    MB_RETRYCANCEL | MB_ICONWARNING) != IDRETRY) {
                        break;
                    }
                    hotkeyReady = tapir::hotkey::registerHotkey(
                        app.popup, app.hotkeyId, *combo);
                    if (!hotkeyReady) {
                        message = std::wstring(kAppName) + L": the hotkey " + hotkeyText +
                                  L" is still unavailable. Close the other application "
                                  L"and Retry, or change it in Settings (tray icon).";
                    }
                }
            }
        }
        if (hotkeyReady) app.activeHotkey = hotkeyText;
        // AI10: in-popup first-run teaching runs off the same marker as the
        // tray balloon, but does not depend on the balloon being visible.
        app.firstRunHint = !tapir::util::config::firstRunHintMarkerExists();
        if (hotkeyReady && !tapir::util::config::firstRunHintMarkerExists()) {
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

    tapir::window::uninstallForegroundTracking();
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
