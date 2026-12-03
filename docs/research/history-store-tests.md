# Can `history_store` (DPAPI, atomic replace, corrupt-file recovery) be tested in CI?

Research for wayfinder ticket [#46](https://github.com/hamzahraihan/tapir/issues/46), 2026-12-03.
Base commit `78361be` (`ci(release): add nightly build channel`).

Short answer: **yes, and without touching `src/`.** Three of the four behaviours are plain
filesystem behaviour that can be forced deterministically from a test process (measured below).
DPAPI is the only environment-dependent part: it is documented as bound to a user logon and a
machine, not to an interactive desktop, but no Microsoft or GitHub document promises it for a
hosted runner, so the encrypted cases must **probe at runtime and self-gate** instead of assuming.
The Debug test target already builds and passes today; CI only lacks the step.

## 1. What the module actually does

| Site | Lines | Observable behaviour | Failure branch |
|---|---|---|---|
| `Load` | `src/util/history_store.cpp:151-188` | Reads `history.dat`, decodes prefix then payload | every branch backs the file up to `history.dat.bak` and returns `{}` |
| `Save` | `src/util/history_store.cpp:190-220` | Encodes payload, writes `history.dat.tmp`, `MoveFileExW(REPLACE_EXISTING\|WRITE_THROUGH)` | returns `false`, deletes `.tmp`, leaves `history.dat` untouched |
| `ReadAll` | `src/util/history_store.cpp:57-87` | `NotFound` only for `ERROR_FILE_NOT_FOUND` | any other `CreateFileW` error is `Error` |
| `WriteAll` | `src/util/history_store.cpp:89-107` | `CreateFileW(CREATE_ALWAYS)`, loop, `FlushFileBuffers` | `false` |
| `BackUpAndLog` | `src/util/history_store.cpp:116-120` | `MoveFileExW(path, history.dat.bak, REPLACE_EXISTING)` then one log line | **the move's return value is ignored** |
| `Protect` / `Unprotect` | `src/util/history_store.cpp:122-147` | `CryptProtectData` / `CryptUnprotectData`, flags `0`, no entropy, no prompt struct | `false` |
| Paths | `src/util/config_path.cpp:26-53` | `directory()` = `TAPIR_CONFIG_DIR` or `%USERPROFILE%\.config\tapir`; `history.dat`, `history.dat.tmp`, `history.dat.bak`, `tapir.log` | `directory()` may be empty |
| Log sink | `src/diagnostics.cpp:20-48` | Appends to `tapir.log`, caps at `kLogMaxBytes` | silent no-op if the folder is missing |

Two consequences worth stating up front:

- **Caps are not here.** `history::Records` goes in and out unchanged. `max_entries` and
  `max_entry_bytes` are enforced in `clipboard::History` (`src/clipboard.cpp:330-350, 375-379`)
  and already covered by `tests/clipboard.test.cpp:144, 156, 224, 282`. A store test must assert
  *pass-through*, not capping, or it will duplicate (and eventually contradict) the existing suite.
- **Debounce, flush-on-exit and the encrypt toggle's `.bak`** live in `window.cpp`
  (`src/window.cpp:578, 942-955`). The toggle's backup is a `CopyFileW` there, not a store
  behaviour — see test C5.

## 2. DPAPI under the hosted runner

### 2.1 What is documented

`CryptProtectData` "typically, only a user with the same logon credential as the user who
encrypted the data can decrypt the data. In addition, the encryption and decryption usually must
be done on the same computer", and the only documented cross-machine exception is a roaming
profile ([Learn](https://learn.microsoft.com/en-us/windows/win32/api/dpapi/nf-dpapi-cryptprotectdata)).
The function adds a MAC "to guard against data tampering".

`CryptUnprotectData` warns that "the specific error code returned when tampering is detected may
vary ... **Applications should not rely on a specific error code** to detect data tampering"
([Learn](https://learn.microsoft.com/en-us/windows/win32/api/dpapi/nf-dpapi-cryptunprotectdata)).
Tests may therefore assert *failure*, never `GetLastError()`.

Neither page mentions sessions, window stations or interactive desktops. The requirement is
**logon credentials + machine**, which a service-session process still has. The prompt-based flow
that *would* need a desktop is deprecated and removed in April 2027; `history_store` already
passes `pPromptStruct = nullptr`, i.e. it is on the non-interactive path
([Learn](https://learn.microsoft.com/en-us/windows/win32/api/dpapi/nf-dpapi-cryptprotectdata)).

### 2.2 What the runner gives us

- `windows-latest` currently resolves to `windows-2025-vs2026`: Windows Server 2025
  (10.0.26100), Visual Studio Enterprise 2026 18.12, Windows SDK 10.0.26100, CMake 4.5.0
  ([image readme](https://github.com/actions/runner-images/blob/main/images/windows/Windows2025-VS2026-Readme.md),
  [label table](https://github.com/actions/runner-images#available-images)). Note this is a
  *toolset change* relative to the VS 2022 image most of this repo was written against.
- The same readme also lists "Microsoft Visual C++ 2022 Debug Runtime x64/x86 14.52.37029",
  which only matters if the CRT were ever switched to `/MDd`; `/MTd` statically links.
- Hosted runners are fresh VMs per job and publish no stored state
  ([hosted runners](https://docs.github.com/en/actions/concepts/runners/github-hosted-runners)),
  so a blob protected in one run, or by one user, is unusable in another.

### 2.3 What I measured (this workstation, Windows 11 Pro 10.0.26200, MSVC 14.51.36231)

A throwaway probe compiled from the same shapes `history_store` uses:

| Call | Result |
|---|---|
| `CryptProtectData` on 4 bytes (an empty history payload) | ok, 230-byte blob |
| `CryptUnprotectData` round-trip | ok, bytes equal |
| one flipped byte inside the blob | fails, `ERROR_INVALID_DATA` (13) |
| blob truncated by 8 bytes | fails, `ERROR_INVALID_DATA` |
| fixed-length garbage (prefix says encrypted) | fails, `ERROR_INVALID_DATA` |
| zero-length payload | ok, 230-byte blob |
| 1 MB + 7 bytes | ok both ways, 1,048,806-byte blob |
| per-user blob un-protected with `CRYPTPROTECT_LOCAL_MACHINE` | **succeeded** (flag ignored on unprotect here) |

Two takeaways: a tampered or truncated encrypted payload is reliably rejected, so C3/C4 below are
sound; and `LOCAL_MACHINE` is *not* a way to synthesise a "wrong owner" failure, so do not build a
test on it.

### 2.4 What this implies for fixtures

1. **No committed encrypted fixture.** The blob is user- and machine-bound; the repo cannot ship
   one that decrypts on a runner.
2. **No cross-run and no cross-user fixture.** Generate the blob in the same process, in the same
   test, or decrypt is meaningless.
3. **Do not make the suite depend on DPAPI being available.** Probe once:

```cpp
bool dpapiUsable() {
  static const bool usable = [] {
    const char one = 'x';
    DATA_BLOB in{1, reinterpret_cast<BYTE*>(const_cast<char*>(&one))};
    DATA_BLOB blob{};
    if (::CryptProtectData(&in, nullptr, nullptr, nullptr, nullptr, 0, &blob) == FALSE) {
      return false;
    }
    DATA_BLOB back{};
    const bool ok =
        ::CryptUnprotectData(&blob, nullptr, nullptr, nullptr, nullptr, 0, &back) != FALSE;
    if (ok) ::LocalFree(back.pbData);
    ::LocalFree(blob.pbData);
    return ok;
  }();
  return usable;
}
```

4. The vendored doctest has no runtime `DOCTEST_SKIP()` (only the compile-time
   `* doctest::skip()` decorator; checked `third_party/doctest/doctest.h`). Gate with
   `MESSAGE("DPAPI unavailable in this environment")` and `return;`, and keep a *separate*
   unconditional test that asserts `dpapiUsable()` is what the build expects:
   set `TAPIR_TEST_REQUIRE_DPAPI=1` in CI once one green run confirms DPAPI works, so a silent
   loss of the encryption path fails the build instead of hiding behind a skip. That env gate is
   the only knob needed to answer the open question in §8.1 with evidence.

## 3. Injecting the config/temp directory

`TAPIR_CONFIG_DIR` is read on *every* call to `util::config::*` (`src/util/config_path.cpp:26-33`,
no caching), so no seam and no `src/` change is required: set the variable, call `Load`/`Save`,
restore it. `AGENTS.md:226` already blesses this override for testing.

Existing precedent: `tests/first_run_hint.test.cpp:12-41` has `EnvOverride` + `testDirectory()`,
and `tests/config_file.test.cpp:58-132` keeps a second copy of the same idea. A store test would be
the third copy, so extract `tests/support/env.h` (quoted include resolves relative to the including
file; no CMake include-path change) with:

```cpp
namespace tapir::test {
class ConfigDir {                      // unique dir + TAPIR_CONFIG_DIR, restored on scope exit
 public:
  ConfigDir();
  ~ConfigDir();
  std::wstring file(const wchar_t* leaf) const;   // history.dat / .tmp / .bak / tapir.log
  std::wstring path() const;
};
std::string readBytes(const std::wstring& path);
void writeBytes(const std::wstring& path, std::string_view bytes);
std::string readLog();               // util::config::logPath(), empty when absent
}
```

Requirements the fixture must meet:

- Directory under `std::filesystem::temp_directory_path() / L"tapir-history-store-<pid>-<n>"`,
  `remove_all` in constructor and destructor.
- Set/restore `TAPIR_CONFIG_DIR` with the process env (`SetEnvironmentVariableW`), as the existing
  tests do. It is process-global, so tests must stay serial — doctest's default.
- Never point it at `%USERPROFILE%\.config\tapir`; a developer machine with real history must not
  be touched.
- Assert on `tapir.log` content only after the directory exists (`diagnostics::append` silently
  no-ops when the folder is missing, `src/diagnostics.cpp:20-48`).

## 4. Forcing the failure branches deterministically (measured)

`Save`'s two failure branches need an injected fault. Measured on this machine, with the same flags
the module uses:

| Injection | Result |
|---|---|
| `history.dat` held open by the test with `FILE_SHARE_READ` | `MoveFileExW(..., REPLACE_EXISTING\|WRITE_THROUGH)` fails, `ERROR_ACCESS_DENIED` (5) |
| `history.dat` is a directory | move fails, `ERROR_ACCESS_DENIED` (5) — documented: "If lpNewFileName names an existing directory, an error is reported" ([Learn](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-movefileexw)) |
| `history.dat` is read-only | move fails, `ERROR_ACCESS_DENIED` (5) |
| `history.dat.tmp` is a directory | `CreateFileW(CREATE_ALWAYS)` fails, `ERROR_ACCESS_DENIED` (5) — the `WriteAll` branch |
| destination folder missing | move fails, `ERROR_PATH_NOT_FOUND` (3) |
| `.bak` already exists | `REPLACE_EXISTING` succeeds |
| happy path | succeeds |

Assign them as: **B3** = hold `history.dat` open with `FILE_SHARE_READ` (most realistic: another
process reading history while we save); **B4** = make `history.dat.tmp` a directory (no handle
lifetime to manage, so it also exercises the `DeleteFileW(temp)` cleanup failure). Truncation needs
no injection: write fewer than 8 bytes.

## 5. Test plan

`tests/history_store.test.cpp`, grouped A (load), B (save), C (DPAPI). Every case starts from a
fresh `ConfigDir`. Expected log strings are the exact ones from `src/util/history_store.cpp:109-119`.
Add `src/util/history_store.cpp` to `tapir_tests` and `crypt32` to its link libraries
(`CMakeLists.txt:115-176`).

### Group A — `Load`, no DPAPI involved

| # | Setup | Assert |
|---|---|---|
| A1 | no `history.dat` | `Load()` empty; no `.bak`; no log line |
| A2 | 4-byte file (`"TPRH"`) | empty; `.bak` holds those 4 bytes; `history.dat` gone; log `tapir: history truncated prefix; backed up` |
| A3 | 0-byte file | same as A2 |
| A4 | 8 bytes with magic `XPRH` | empty; `.bak`; log `invalid prefix; backed up` |
| A5 | valid magic, version 2 / non-zero reserved byte | same as A4 |
| A6 | prefix(plain) + `02 00 00 00` (count says 2, no records) | empty; `.bak`; log `corrupt payload; backed up` |
| A7 | prefix(plain) + valid payload + one extra trailing byte | same as A6 (`DecodePayload` requires exact length) |
| A8 | corrupt → Load; corrupt again → Load | exactly one `.bak`; it holds the *second* corrupt bytes; two log lines |
| A9 | valid `history.dat` + a stale `history.dat.tmp` | records load normally; `.tmp` ignored and left alone |
| A10 | `history.dat` is a directory | empty; log `read failed; backed up`; the directory still exists (documents §8.2) |
| A11 | corrupt payload that contains the literal UTF-16 text `SECRET` | log file does not contain `SECRET` — the `docs/privacy-audit.md:29` claim, as a test |
| A12 | `TAPIR_CONFIG_DIR` points at a folder that does not exist | empty, no crash; documents §8.3 (fresh install takes the "read failed" branch, `ERROR_PATH_NOT_FOUND`, and logs nothing because the folder is missing) |

### Group B — `Save`, no DPAPI involved (`encrypt = false`)

| # | Setup | Assert |
|---|---|---|
| B1 | `Save(false, {L"hello", filetime, pinned=false})` | `true`; `history.dat` exists; `.tmp` gone; `Load()` returns the same record (text, FILETIME, pin) |
| B2 | save twice with different text | second replaces the first; no `.bak`; `Load()` sees only the second |
| B3 | hold `history.dat` open with `FILE_SHARE_READ`, then `Save` | `false`; `.tmp` deleted; `history.dat` byte-identical to before; log `replace failed; not saved` |
| B4 | `history.dat.tmp` is a directory, then `Save` | `false`; `history.dat` untouched; log `write failed; not saved` |
| B5 | config folder deleted between fixture and `Save` | `true`; folder recreated (`CreateDirectoryW`, `src/util/history_store.cpp:202-203`); `Load()` round-trips |
| B6 | one record with 1,048,576 bytes of text | round-trips byte-exactly — proves the store does not cap; the cap is `clipboard::History` (`tests/clipboard.test.cpp:156, 282`) |
| B7 | 600 records | all 600 round-trip in order — locks in that capping is not pushed down into the store |

### Group C — DPAPI (each case begins with `if (!dpapiUsable()) { MESSAGE(...); return; }`)

| # | Setup | Assert |
|---|---|---|
| C1 | `Save(true, ...)` | flag byte (`offset 5`) is `1`; the stored body is longer than the plaintext payload and does not contain the raw UTF-16 bytes of the text; `Load()` round-trips |
| C2 | C1, then flip one byte in `history.dat` after offset 8 | `Load()` empty; `.bak` holds the tampered file; log `decryption failed; backed up`; do **not** assert a Windows error code |
| C3 | `EncodePrefix(true)` + 16 junk bytes | `Load()` empty; `.bak`; log `decryption failed; backed up` |
| C4 | `Save(true)` then `Save(false)` | flag byte becomes `0`; `Load()` still round-trips — the store half of README manual check 4 (the `.bak` there comes from `window.cpp:942-955`) |
| C5 | *(only when DPAPI is NOT usable)* `Save(true, ...)` | `false`; no `history.dat`; log `encryption failed; not saved` — the branch that is otherwise unreachable |

## 6. What cannot be covered here

- **Crash atomicity.** `MoveFileExW` on one volume is a rename, and `MOVEFILE_WRITE_THROUGH` only
  says the call "does not return until the file is actually moved on the disk"
  ([Learn](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-movefileexw));
  Microsoft documents no transactional guarantee, so assert *states before and after*, never
  "no torn write" — the guarantee comes from the rename, which no test can force to fail.
- **Cross-user / roaming keys.** Not constructible.
- **`Protect` failing while DPAPI works.** There is no seam, and adding one to `src/` is not worth
  it; C5 covers the branch on any environment where DPAPI is absent.
- **Debounce, flush-on-exit, tray toggle backup.** `window.cpp`; out of scope for this module.

## 7. A Debug test target in CI

### 7.1 Current state

- `tapir_tests` is configuration-agnostic (`CMakeLists.txt:115-177`), and the README already
  documents `cmake --build build --config Debug --target tapir_tests` (`README.md:181-184`).
  What is missing is not a target but a **Debug step in CI**; both workflows configure once with
  `-A x64` (`release.yml:77-82`, `nightly.yml:48-53`), which with the Visual Studio generator is
  multi-config, so `--config Debug` needs no second configure.
- `CMAKE_MSVC_RUNTIME_LIBRARY` is already `MultiThreaded$<$<CONFIG:Debug>:Debug>`
  (`CMakeLists.txt:19`) → `/MT` in Release, `/MTd` in Debug. No CMake change needed for the CRT.
- CI builds and runs only Release: `release.yml:84-94`.

### 7.2 Changes

`CMakeLists.txt` (inside the `tapir_tests` block):

```cmake
    tests/history_store.test.cpp
    ...
    src/util/history_store.cpp
```
and
```cmake
  target_link_libraries(tapir_tests PRIVATE user32 advapi32 crypt32)
```

`.github/workflows/release.yml`, after the existing `Test` step (line 90-94):

```yaml
      - name: Build Debug tests
        shell: pwsh
        run: |
          cmake --build build --config Debug --target tapir_tests
          if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

      - name: Test Debug
        shell: pwsh
        env:
          TAPIR_TEST_REQUIRE_DPAPI: '1'   # flip on after the first green run, see 2.4
        run: |
          & .\build\Debug\tapir_tests.exe
          if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
```

A separate job would give a named check but pays a second runner start, checkout and configure
(configure measured 43.5 s here with VS 2026); a step in the existing job reuses all three. Mirror
the same two steps in `nightly.yml` if nightlies must stay green too.

### 7.3 Evidence it works today

Verified on this machine (VS 2026 18.11, MSVC 14.51.36231) against base `78361be`:

```
cmake -S . -B build-vs -G "Visual Studio 18 2026" -A x64      # configure ok
cmake --build build-vs --config Debug --target tapir_tests    # builds with /W4 /WX
build-vs\Debug\tapir_tests.exe
[doctest] test cases:  284 |  284 passed | 0 failed | 0 skipped
[doctest] assertions: 1376 | 1376 passed | 0 failed |
```

`dumpbin /dependents` on the Debug binary lists only `USER32.dll`, `ADVAPI32.dll`, `KERNEL32.dll`
— no `VCRUNTIME140D.dll` / `ucrtbased.dll`, i.e. the static Debug CRT is really in use and the
runner needs no Debug redistributable. After adding `history_store.cpp` the import list gains
`CRYPT32.dll` (a system DLL).

Caveats to record, not blockers:

- The runner image is VS 2026 today; the repo's comments and README still say "VS 2022", and image
  rollovers change the toolset under us. If a rollover breaks the build, pin with
  `-G "Visual Studio 17 2022"` and `windows-2022`.
- Debug builds double the compile time of the test target (≈28 test + ≈26 `src/` translation units)
  and nothing else; the app and installer stay Release-only.

## 8. Findings and new questions

1. **DPAPI-on-runner still needs one observation.** The docs only require logon credentials plus a
   machine, and the job runs as one user with a loaded profile, so DPAPI is expected to work —
   but neither Microsoft nor GitHub documents it, and the VM is new each run. Resolution: land the
   suite with the probe gate, run it once, then set `TAPIR_TEST_REQUIRE_DPAPI=1`. If a run ever
   logs `DPAPI unavailable`, the encrypted path is untested and that must be escalated, not ignored.
2. **`BackUpAndLog` ignores the move's result** (`src/util/history_store.cpp:116-120`), so
   `tapir.log` can claim "backed up" when the backup failed (A10). Either check the return value
   and log a different reason, or reword. Behaviour question, one line.
3. **A fresh install takes the corrupt-file path.** With no config folder, `CreateFileW` returns
   `ERROR_PATH_NOT_FOUND` (3), which `ReadAll` classifies as `Error`, not `NotFound`
   (`src/util/history_store.cpp:57-64`), so `Load` runs the backup branch; the log write then
   silently no-ops because the folder is missing. Harmless today, wrong in intent, and it means
   "missing file is normal" in `history_store.h:7-8` is only true once the folder exists. Add
   `ERROR_PATH_NOT_FOUND` to the `NotFound` case.
4. **`Save` writes relative paths when `directory()` is empty.** With `TAPIR_CONFIG_DIR` unset and
   `USERPROFILE` empty (a service/SYSTEM context), `util::config::directory()` returns `{}` and
   `path(L"") / L"history.dat.tmp"` is a relative name, so the temp file and the final file land in
   the process working directory (`src/util/history_store.cpp:202-213`). Not reachable on a runner,
   plausible in a stripped-down launch context; worth a guard and a test.
5. **Caps already have coverage**, so ticket #46's "cap enforcement" item is satisfied by
   `tests/clipboard.test.cpp:144, 156, 224, 282`; the store tests should assert pass-through (B6/B7)
   and the issue's scope can say so.
6. **Test-helper duplication.** `EnvOverride` now exists twice (`tests/first_run_hint.test.cpp:12`,
   `tests/config_file.test.cpp:58`); a third copy makes extraction into `tests/support/env.h` the
   right move, but it is a refactor of passing tests — its own small commit.

## Sources

- `CryptProtectData`: <https://learn.microsoft.com/en-us/windows/win32/api/dpapi/nf-dpapi-cryptprotectdata>
- `CryptUnprotectData`: <https://learn.microsoft.com/en-us/windows/win32/api/dpapi/nf-dpapi-cryptunprotectdata>
- `MoveFileExW`: <https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-movefileexw>
- `CreateFileW`: <https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-createfilew>
- CNG DPAPI overview: <https://learn.microsoft.com/en-us/windows/win32/seccng/cng-dpapi>
- `windows-latest` image contents: <https://github.com/actions/runner-images/blob/main/images/windows/Windows2025-VS2026-Readme.md>
- Runner label table: <https://github.com/actions/runner-images#available-images>
- GitHub-hosted runners: <https://docs.github.com/en/actions/concepts/runners/github-hosted-runners>
- `CMAKE_MSVC_RUNTIME_LIBRARY`: <https://cmake.org/cmake/help/latest/property/CMAKE_MSVC_RUNTIME_LIBRARY.html>
- Settled history format and write/corruption rules: `docs/research/history-format-spec.md`
