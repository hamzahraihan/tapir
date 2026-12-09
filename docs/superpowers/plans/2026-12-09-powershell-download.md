# PowerShell Download Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Let a Windows user download and first-run tapir from PowerShell in one paste, without building from source and without admin rights — as a maintained `install.ps1` plus a short README snippet, not as network code inside `tapir.exe`.

**Architecture:** tapir itself stays network-free (AGENTS.md §1, ADR-0004). The download lives entirely outside the app, beside the existing distribution paths: a PowerShell script resolves a GitHub release asset, downloads `tapir.exe` + `update.toml` (or optionally `tapir-setup.exe`) to a staging folder, verifies it, installs it per-user into `%LOCALAPPDATA%\Programs\tapir` (the same directory the Inno Setup installer uses), and launches it (decided 2026-12-09: setup mode, release-pinned script, auto-launch on). Config (`%USERPROFILE%\.config\tapir\`) is never touched by the script; the app creates it on first launch as today.

**Tech Stack:** PowerShell 5.1 (built into Windows 10/11) and PowerShell 7 (`pwsh`); `Invoke-RestMethod`/`Invoke-WebRequest`; GitHub Releases for `hamzahraihan/tapir` as the only download source. No new dependencies, no winget/Chocolatey manifest (own decision, out of scope here).

## Verified facts (2026-12-09)

- Latest stable release: **v0.2.0** (`src/constants.h` `kAppVersion = L"0.2.0"`), assets:
  - `tapir-setup.exe` — 2,704,608 bytes, sha256 `479b0d2e78ec5a90dcaa93774e9d6405aa7d9fa69423761ae5263f373bbf1e5d`
  - `tapir.exe` — 955,904 bytes, sha256 `3dbe6f1a5369f9bbe2b5ea4f6463c8d3e520508a92ccff7c0bb87f6249a29ad4`
  - `update.toml` — 104 bytes; `[update] version / url / notes`, must sit **beside** `tapir.exe` or Settings shows "no update information" (offline check, README §Update information).
- `releases/latest/download/<asset>` redirects to the latest **stable** release only (nightly is a prerelease and is excluded) — no API call and no version parsing needed for the default path. A specific version uses `releases/download/v<version>/<asset>`; nightly uses `releases/download/nightly/<asset>`.
- Installer (`installer/tapir.iss`): per-user (`PrivilegesRequired=lowest`), installs to `{autopf}\tapir` = `%LOCALAPPDATA%\Programs\tapir`, copies `tapir.exe` + `update.toml`, Start-menu shortcut, optional desktop shortcut, **no admin/UAC**.
- Both workflows (`.github/workflows/release.yml`, `nightly.yml`) publish exactly `tapir-setup.exe`, `tapir.exe`, `update.toml` — so the script must not assume any other asset exists until a workflow step is added to publish it.
- App constraints the script must respect: single instance via named mutex (`tapir-single-instance`) — a running tapir locks `tapir.exe`; x64 only (`ArchitecturesAllowed=x64compatible`); Windows 10/11 PowerShell may be 5.1, where TLS 1.2 is not on by default for `Invoke-WebRequest`.

## Global Constraints

- **No network code in `tapir.exe`** (ADR-0004). This plan adds a distribution script only; if it grows into an auto-updater, it needs a new ADR first.
- Per-user only, no elevation, no `HKLM`, no services/drivers. Default install dir `%LOCALAPPDATA%\Programs\tapir` to match the installer.
- Never touch `%USERPROFILE%\.config\tapir` (`config.toml`, `history.dat`, …). Uninstall/reinstall keeps config, exactly as the installer does.
- Windows 10/11, x64. Script runs on PowerShell **5.1 and 7** — no PS7-only syntax, no ternary/`??`, quote paths.
- Must work from any current directory, including `C:\Windows\System32` (AGENTS.md Windows system dirs rule): never write relative to `$PWD` by default.
- Failures (`404`, checksum mismatch, tapir running, file locked, disk full) abort cleanly and leave any previous install intact; no partial overwrite.

## Decisions taken (2026-12-09, by repo owner)

1. **Mode: setup by default.** The script downloads `tapir-setup.exe` and runs it (installer wizard, per-user, Start-menu shortcut, Inno uninstaller). `-Portable` opts into downloading `tapir.exe` + `update.toml` directly; `-Silent` runs setup with `/VERYSILENT /SUPPRESSMSGBOXES /NORESTART`.
2. **Hosting: pinned to releases.** `install.ps1` is published as a release asset (Task 4, required — both workflows). One-liner: `irm https://github.com/hamzahraihan/tapir/releases/latest/download/install.ps1 | iex`; a specific release pins via `releases/download/v<version>/install.ps1`. README also shows the inspect-then-run form. No `tapir.run`/`get.tapir` short domain — none exists.
3. **Launch: auto-launch on by default.** After a successful install the script starts `tapir.exe`; `-NoLaunch` opts out. On setup failure/cancel (non-zero Inno exit) nothing is launched.

## Interim command (works today, no new files)

Until `install.ps1` exists, this is the documented snippet (portable mode):

```powershell
$dir = "$env:LOCALAPPDATA\Programs\tapir"
New-Item -ItemType Directory -Force $dir | Out-Null
Invoke-WebRequest "https://github.com/hamzahraihan/tapir/releases/latest/download/tapir.exe"    -OutFile "$dir\tapir.exe"
Invoke-WebRequest "https://github.com/hamzahraihan/tapir/releases/latest/download/update.toml" -OutFile "$dir\update.toml"
Start-Process "$dir\tapir.exe"
```

Installer variant: replace the two downloads with `.../latest/download/tapir-setup.exe` and run the downloaded `tapir-setup.exe`.

---

### Task 1: `install.ps1` — download, verify, install, optional launch

**Files:**
- Create: `install.ps1` (repo root — user-facing, like the one-liner target; dev-only scripts stay in `tools/`)
- Create: `tools/test-install.ps1` (smoke harness, Task 3; no test framework added)

**Parameters (defaults = decisions taken above):**

| Parameter | Default | Meaning |
|---|---|---|
| `-Version` | `latest` | `latest` (stable), a tag like `v0.2.0`, or `nightly` |
| `-Destination` | `$env:LOCALAPPDATA\Programs\tapir` | Install directory (setup `/DIR=` or portable target) |
| `-Portable` | off | Download `tapir.exe` + `update.toml` directly instead of running `tapir-setup.exe` |
| `-Silent` | off | Run setup `/VERYSILENT /SUPPRESSMSGBOXES /NORESTART` |
| `-NoShortcut` | off | Skip Start-menu shortcut (portable mode; setup's Inno step always creates one) |
| `-NoLaunch` | off | Do **not** start `tapir.exe` after install (auto-launch is on by default) |
| `-WhatIf` | builtin | Print the resolved URLs/destination and download nothing |

**Steps:**
- [ ] **Step 1: Preflight.** `[Environment]::Is64BitOperatingSystem` (fail on x86 with a clear message); on PS 5.1 enable TLS 1.2 (`[Net.ServicePointManager]::SecurityProtocol`); `$ErrorActionPreference = 'Stop'`. If `tapir` process is running and `-Destination` would overwrite its exe, stop with "quit tapir from the tray first" (single-instance mutex makes in-place overwrite fail anyway).
- [ ] **Step 2: Resolve URLs.** `latest` → `releases/latest/download/<asset>`; `vX.Y.Z` / `nightly` → `releases/download/<tag>/<asset>`. Validate `-Version` against `^v?\d+(\.\d+){1,3}$|^latest$|^nightly$` before building a URL (no arbitrary URL injection).
- [ ] **Step 3: Stage download.** Download to a fresh temp dir (`$env:TEMP\tapir-install-<guid>`), never directly over the live exe. `Invoke-WebRequest -UseBasicParsing` (5.1 compat).
- [ ] **Step 4: Verify.** Non-empty + `tapir.exe` size sanity (> 0). SHA256: if the GitHub API call for the tag succeeds, compare `Get-FileHash` against the asset `digest`; mismatch = abort, delete staging, keep old install. API is optional (60 req/hr unauthenticated rate limit) — the `latest/download` redirect path must not *require* it. Publishing a `SHA256SUMS.txt` release asset (Task 4, optional) would remove the API dependency.
- [ ] **Step 5: Install.** Default (setup) mode runs the staged `tapir-setup.exe` (with `/DIR="<Destination>"`, plus silent flags under `-Silent`) and checks its exit code. Portable mode creates `-Destination`, moves staged `tapir.exe` + `update.toml` in, and `Unblock-File`s the exe.
- [ ] **Step 6: Shortcut, report, launch.** Portable mode creates `%APPDATA%\Microsoft\Windows\Start Menu\Programs\tapir.lnk` → `<Destination>\tapir.exe` unless `-NoShortcut` (setup mode's installer creates it). Print installed version (read from `update.toml` beside the exe, not a hardcoded string) and the destination, then start `tapir.exe` unless `-NoLaunch` — auto-launch was decided on (2026-12-09).
- [ ] **Step 7: Cleanup.** Remove staging dir in `finally`; on any failure, previous install in `-Destination` is untouched (staging-first is what guarantees this).

### Task 2: README — PowerShell install section

**Files:**
- Modify: `README.md` §Get started → Install (currently lines 40–44)

- [ ] Add a "PowerShell" subsection **before** the manual-download text: the release-pinned one-liner, the inspect-first alternative (`Invoke-WebRequest` the script, read it, run it), key parameters (`-Version v0.1.1`, `-Portable`, `-Silent`, `-NoLaunch`), and one line noting the script installs per-user with no admin and never touches `%USERPROFILE%\.config\tapir`.
- [ ] Keep the existing manual + installer instructions unchanged; PowerShell is an additional path, and tapir's "no network" claim must stay worded as *the app* makes no network requests (the script is a one-time user-invoked download, same as clicking the release link).

### Task 3: Verification (no Pester — repo has no PS test framework; don't add one)

**Files:**
- Create: `tools/test-install.ps1`

- [ ] **Syntax:** parse under both engines — `pwsh -NoProfile -Command "[System.Management.Automation.PSParser]::Tokenize((Get-Content -Raw ./install.ps1), [ref]$null)"` and the same under `powershell.exe` (5.1). Zero parse errors required.
- [ ] **Dry run:** `pwsh ./install.ps1 -WhatIf` prints resolved URLs for `latest`, `v0.2.0`, `nightly` and writes nothing.
- [ ] **Sandbox install:** run against `-Destination $env:TEMP\tapir-install-test` with `TAPIR_CONFIG_DIR` pointed at a temp dir too, so the test never touches the real install or config. Assert (default setup mode, `-Silent -NoLaunch`): `tapir.exe` + `update.toml` present in the sandbox destination, SHA256 matches the release asset digest, `update.toml` version matches the tag (the exe carries no file-version resource — verified 2026-12-09), re-run is idempotent. Portable mode: same assertions plus shortcut created (and absent with `-NoShortcut`). `-NoLaunch` leaves no tapir process running from the sandbox destination.
- [ ] **Negative cases:** bogus `-Version v9.9.9` → clean 404 message, nothing written; tapir already running → refusal before overwrite; simulated checksum mismatch (corrupt staged file) → abort, previous install byte-identical.
- [ ] **Real-desktop check (manual, per README §Manual checks pattern):** on a clean Windows 10/11 VM/user account, paste the README one-liner in stock `powershell.exe` (5.1, default execution policy) and in `pwsh` 7; confirm popup appears on `Ctrl+Space`, Settings shows the version from `update.toml`, and deleting the install dir fully removes tapir (config dir survives, per installer semantics).

### Task 4: Publish the script with releases (required — pinning decision)

**Files:**
- Modify: `.github/workflows/release.yml`, `.github/workflows/nightly.yml`

- [ ] Stage `install.ps1` into `dist/` alongside the three existing assets and add it to the `gh release upload/create` lines (both workflows publish the same file set today — keep them in lockstep).
- [ ] Optional integrity hardening: generate `SHA256SUMS.txt` in the Stage step and publish it, so Task 1 Step 4 can verify without the GitHub API. Decide before implementing — extra asset, extra docs.
- [ ] README one-liner pins to the release asset (`releases/latest/download/install.ps1`, or `releases/download/v<version>/install.ps1` for a specific release) — never raw `main`.

## Acceptance criteria

- [ ] From a clean shell: `irm … | iex` (or the documented two-step) installs tapir per-user, no admin prompt, no UAC.
- [ ] Installed `tapir.exe` works standalone (hotkey popup, Settings version correct via beside-the-exe `update.toml`) and `%USERPROFILE%\.config\tapir` is created only by the app on first launch.
- [ ] `-Version`, `-Portable`, `-Silent`, `-Destination`, `-NoShortcut`, `-NoLaunch`, `-WhatIf` behave as tabled; tapir auto-launches after install unless `-NoLaunch`; bad version / running instance / checksum mismatch all fail without damaging an existing install.
- [ ] Script parses and runs on PowerShell 5.1 **and** 7; README §Install documents it without weakening the "app has no network code" claim.
- [ ] `tools/test-install.ps1` sandbox run passes; existing build/tests untouched (`tapir_tests` still green — expected no `src/` changes at all).

## Out of scope

- Auto-update / scheduled checks, winget/Chocolatey/Scoop manifests, uninstaller script (delete dir + shortcut suffices for portable; setup mode uses Inno's uninstaller), ARM64 build (releases are x64-only), signing the exe/script (SmartScreen handling stays documentation, not code).
- Any change to `tapir.exe` networking, `update.toml` semantics, or ADR-0004's boundary.

**Estimated effort:** Task 1 ~150–200 lines of PowerShell + Task 3 harness; Tasks 2/4 are docs/workflow edits. No C++ changes.
