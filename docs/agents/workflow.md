# Workflow and definition of done

## 11. How to work

- One milestone at a time. Do not start the next until the current one meets its "done when".
- Small, reviewable commits with clear messages.
- Modern C++: RAII for every handle, COM pointer, and GDI/D2D resource. No raw `new`/`delete`, no manual `CloseHandle` scattered in code. Prefer `std::string_view`, `std::span`, `std::optional`, and `std::expected`-style error returns (or a small `Result` type) over exceptions in hot paths.
- Use wide (UTF-16) APIs at the Win32 boundary and UTF-8 internally if you prefer, with conversion in one place (`util`).
- Compile with `/W4 /WX` and a `/permissive-` conformance mode. Fix warnings, do not suppress them without a comment.
- Run `cmake --build build --target check` and fix what it reports. This MSVC toolchain has no AddressSanitizer runtime libraries, so sanitizer builds are unavailable here. The optional pre-commit hook (`.githooks/pre-commit`) runs the same target when C++ sources are staged; enable it once per clone with `git config core.hooksPath .githooks`.
- A PR with merge conflicts runs no checks: GitHub skips `pull_request` workflows while the PR is `DIRTY`, so `gh pr checks --watch` waits forever. Check `gh pr view <n> --json mergeStateStatus` first; on `DIRTY`, rebase onto `origin/main` (CMakeLists.txt is the usual conflict), rebuild, and force-push with `--force-with-lease`.
- For manual UI checks against a running build, `tools/send-key.ps1 -ProcessId <pid> -Ctrl -Key 0x4B` posts a key chord to the popup and can save a screenshot (`-Screenshot <path>`); `tools/probe-uia.ps1` asserts the popup's UIA tree shape and menu events.
- Add unit tests for fuzzy scoring, text input logic, history dedupe/caps, and config parsing. Win32 behavior (hotkey, focus, paste) gets a short manual test checklist in the PR description.
- When something is ambiguous or needs a decision (new dependency, behavior that changes the spec, anything touching privacy), **ask instead of guessing**.
- Do not refactor unrelated code or add features outside this document.
- Release build: `/O2`, `/GL` with `/LTCG`, static CRT, strip debug info into a separate PDB. Report binary size at the end of each milestone.
- On this machine a fully parallel Release LTCG build can hit MSVC `C1060: compiler is out of heap space`. Build Release with `cmake --build build --config Release -j 2`; do not change compiler flags to work around it.
- At the end of each task report: what changed, what you tested, measured numbers where relevant, what is left, and any assumptions.
- A user-visible failure is never silent. The visible half lives in the command bar as one short sentence (`src/status_format.*`, `CommandBarView`/`PaletteView::status`) and the diagnostic half in `tapir.log` as `tapir: <operation> failed - <reason>`. Both halves describe the same event, so change them together. No dialogs, no error codes, no tray balloons.

## 12. Definition of done (v0.1)

- Runs on Windows 10 and 11 with correct DPI scaling on multiple monitors.
- Hotkey popup with instant response, fuzzy app search, and launching.
- Clipboard history with search, pinning, deleting, and reliable paste into the previous app.
- Sensitive clipboard content from password managers is not stored, and history is encrypted at rest by default.
- No network access, no telemetry, no background services.
- Looks and feels like PowerToys Command Palette (frosted rounded popup, command bar, short smooth animations) with a plain solid fallback on Windows 10 and in high-contrast mode.
- Meets the budgets in section 9.
