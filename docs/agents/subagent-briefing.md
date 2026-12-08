# Subagent briefing template

Copy the **Brief** block, fill it in, and append any repo-specific checks. A coding subagent must not commit or open a PR.

## Brief

````markdown
**Task:** <one bounded change; say what is not in scope>
**User request:** <verbatim request, or "none"; a `<user_request>` block outranks caller interpretation>
**Worktree:** <absolute path>
**Branch:** <branch name>
**Base:** <commit or branch, if known>
**Do not touch:** <paths; always include the main worktree if separate>
**Scope:** <files/modules to read or change>
**Definition of done:** hard bar below plus task-specific checks

**Required reading first:** `AGENTS.md`, then <relevant `docs/`, `docs/adr/`, module docs, existing tests>.
**Build directory:** `<worktree>/build`; do not configure or build in `C:\Windows` or outside approved temp/worktree roots.

**Verification (run from `<worktree>`):**
```powershell
cmake -G "Visual Studio 18 2026" -A x64 -B build .
cmake --build build --config Release -j 2 --target tapir tapir_tests
.\build\Release\tapir_tests.exe
```
````

## Hard definition of done

- State the worktree + branch; verify `git status --short` before editing and never touch another worktree.
- Read `AGENTS.md` and relevant docs/ADRs/source/tests first; match existing style; make only the requested changes.
- Build **both `tapir` and `tapir_tests`** (not only the changed target).
- Run the full test suite; **paste actual `[doctest] test cases: ...` and `[doctest] assertions: ...` counts**, not just "tests passed"; list every failure/skip honestly.
- Paste verification commands **and their output**; a check counts only if it could have failed; rerun anything that failed; report what was not checked.
- Never return a partial patch, stub, "mostly done", or summary without evidence; if blocked, return exactly what is unfinished and why.
- **Do not commit**; leave changes in the working tree; no PR, no `git add`, no `git commit`, no `git push`.
- Return changed files (`file:line`) + `git diff --stat`; include `git status --short`; include diff content when the caller asks.
- Report commands run, output, skips, assumptions, and any obvious issue found but not fixed.

## Checklist (5-10)

- [ ] Worktree + branch + base stated; only allowed paths changed.
- [ ] `AGENTS.md` + relevant docs read; existing conventions reused.
- [ ] `tapir` **and** `tapir_tests` built from a clean configure or correctly refreshed build dir.
- [ ] Full suite run; case + assertion counts pasted verbatim; failures/skips listed.
- [ ] Every claimed check was actually run; output pasted, not inferred.
- [ ] No partial patch / no evidence-free summary; no commit; no unrelated refactor.
- [ ] `git status --short`, `git diff --stat`, changed `file:line`, verification commands + output returned.
- [ ] Blocked or skipped checks named, with reason and what would unblock them.

## Filled example

**Task:** Move AGENTS.md section 4 verbatim to `docs/ui-spec.md`; replace it with a pointer; make no C++ changes.
**User request:** "Move AGENTS.md section 4 ... verbatim ... leave AGENTS.md section 4 as a 2-3 line pointer"; no commit.
**Worktree:** `G:\Temp\tmp\opencode\wt-retrobacklog`
**Branch:** `chore/retro-backlog`
**Base:** `724e29b`
**Do not touch:** `C:\cpp-projects\tapir`
**Scope:** `AGENTS.md`, `docs/ui-spec.md`, heading/content checks only.
**Definition of done:** hard bar above; original section lines match except heading levels; no other section changes.

**Required reading first:** `AGENTS.md`, `docs/agents/workflow.md`, original section 4, `docs/adr/0004-support-surfaces.md`.
**Build directory:** `G:\Temp\tmp\opencode\wt-retrobacklog\build`.

**Verification (run from `G:\Temp\tmp\opencode\wt-retrobacklog`):**
```powershell
cmake -G "Visual Studio 18 2026" -A x64 -B build .
cmake --build build --config Release -j 2 --target tapir tapir_tests
.\build\Release\tapir_tests.exe
```

### Result

Changed `AGENTS.md`, `docs/ui-spec.md`. No C++ changes; C++ suite not required for doc-only changes, but both targets were built and the suite was run.

```text
Verbatim-with-heading-level-adjust match: True
Original lines: 98; output lines: 98
[doctest] test cases:  349 |  349 passed | 0 failed | 0 skipped
[doctest] assertions: 3544 | 3544 passed | 0 failed |
[doctest] Status: SUCCESS!
```

`git status --short` (excerpt):

```text
 M AGENTS.md
?? docs/ui-spec.md
```

`git diff --stat` (tracked diff only; untracked files listed by `git status`; snapshot from current worktree):

```text
 AGENTS.md           | 111 +++++--------------------------------
 tools/capture.ps1   |  23 +-------
 tools/measure.ps1   |  28 ++--------
 tools/probe-uia.ps1 | 155 ++++++++++++----------------------------------------
 tools/send-key.ps1  |  27 +--------
 5 files changed, 61 insertions(+), 283 deletions(-)
```

Failures/skips: none; `git diff --stat` omits untracked files unless staging them, which this task forbids.
