# Sotto agent guide

Sotto is local push-to-talk dictation for Windows: hold Right Ctrl, speak,
release, and the text is pasted into the focused app (the right Windows key
does the same, quoting the selected text first). C++20 on plain Win32,
with speech recognition through sherpa-onnx. [README.md](README.md) covers
the design, the threads, and evaluation against Wispr Flow.

## Hard rules

- **Sotto is for one person on one machine: this Windows 11 PC.** It is
  not general software. No code paths for older Windows versions, other
  hardware or other users, and no options for what the owner has not asked
  to vary. The simplest thing that is exactly right for this machine wins;
  ordinary error handling still applies.
- **Latency is the product.** A change on the dictation path reports its
  effect on the `release to insert` time in `sotto.log`; a recognition change
  reports `scripts/compare-with-wispr.py` before and after.
- **Handle every failure.** Check every return value (HRESULT, BOOL, null
  handle, `std::error_code`); handle it or `Log` it. An unmet precondition (a
  missing model, no microphone) fails loudly: the tray icon turns purple and
  the log says why. No convenience fallback or escape hatch unless asked.
- **Blocking waits take a finite timeout**, then log and propagate failure.
  Dev scripts are exempt: a plain `subprocess.run`, with no timeout and no
  try/except around it. A person at the terminal can press Ctrl-C.
- **The keyboard hook callback only posts a message, and nothing slow runs
  on the UI thread**, which runs the hook: Windows silently removes a
  low-level hook whose callback is slow. Model work stays on the transcriber
  thread.
- **Use only sherpa-onnx's C API.** Its C++ wrapper passes `std::string`
  across the DLL boundary, which breaks a Debug build against the prebuilt
  Release DLLs. The header vendored in `third_party/` matches
  `SHERPA_ONNX_VERSION` in `CMakeLists.txt`; bump them together.
- **Windows only, no frameworks**: no JUCE, Qt or similar. Win32, WASAPI and
  COM directly.
- **Dictation data is personal.** The history, the log, the dictionary and
  the Wispr Flow export live in `%LOCALAPPDATA%\Sotto`, never in the repo,
  and tests never touch that folder.
- **Never weaken production code to make a test pass**; fix the caller.
- **New behavior needs a new test**; a bug fix needs one that fails before
  the fix. Never `GTEST_SKIP()` or `DISABLED_`: a test whose models are
  missing fails. Keep a test in proportion to the change.
- **Never delete an existing comment** in a refactor, unless the change made
  it useless.
- **Never drop a problem.** Don't park a known issue and move on. A problem
  noticed along the way is in scope: verify it and fix it, or ask when it
  needs a design decision.
- **Every suppression names its rule and says why**:
  `NOLINTNEXTLINE(check)`, `# noqa: RULE`, `# ty: ignore[rule]`.
- **Line endings are solved** by `.gitattributes` and `.editorconfig`; never
  check or convert them.
- **Edit with the Edit tool**, except a bulk mechanical change across many
  files: script that, then check `git diff`. A Python script that writes
  files on Windows passes `newline=""`.

## Commands

Every script is Python and runs through uv: `uv run scripts/<name>.py`. A
script's header is its manual and its `--help`. Never run cmake, ninja,
clang-tidy, clang-format, ruff or ty directly; the wrappers pin versions and
set up the environment.

- Models, once: `cmake -P scripts/fetch-models.cmake`.
- Build: `uv run scripts/build.py [target...]`. It sets up MSVC; the targets
  are `sotto`, `sotto-transcribe` and `sotto_tests`. A running Sotto locks
  `sotto.exe`, so linking it fails.
- Run: `uv run scripts/run.py` stops the running Sotto through its normal
  shutdown, builds everything and starts the new build; `--stop` only stops
  it. It reports when shutdown hangs, which is a bug. Never kill Sotto with
  `taskkill /F`: that leaves its tray icon behind.
- Test: `uv run scripts/test.py [-- -R Filter]`. Never pipe it into grep or
  tail: it prints the path of its transcript, so read that.
- Diagnostics: `uv run scripts/clang-tidy.py <files>|--changed|--all`, the
  IDE's own clangd checks.
- Format: `uv run scripts/clang-format.py <files>|--changed|--all`.
- Python: `uv run scripts/script-format.py` and
  `uv run scripts/script-lint.py`, with the same flags.
- Wispr Flow data: `uv run scripts/export-wispr-history.py`, then
  `uv run scripts/compare-with-wispr.py`.

## Before calling a change done

- Run [`/polish`](.claude/skills/polish/SKILL.md) before every commit.
  If the slash commands are unavailable, follow the skill files by hand.
- For complex or risky changes, run
  [`/deep-review`](.claude/skills/deep-review/SKILL.md) first. Examples
  include threading, native resource lifetimes, keyboard hooks, clipboard
  handling, personal data, history formats and daemon updates. Skip it for
  routine changes. Say whether it ran and why in the summary.
- `/deep-review [commit | a..b] [fresh | here]` checks assumptions, looks
  for counterexamples and fixes what it finds. If this session wrote the
  change, delegate the review to a fresh-context subagent and check its
  diff. The review ends with `/polish`, which counts for that commit if
  nothing changes afterward.

## C++ style

Google C++ style, plus the following.

- Enforced by clang-tidy: `kConstant` names (every constexpr, namespace or
  static const, and enumerator); braces on every `if`; `1.0F` and `1U`
  suffixes; `[[nodiscard]]` on non-void non-mutators.
- No invented abbreviations: `index` not `idx`, `buffer` not `buf`,
  `command` not `cmd`. Field-standard terms (`dt`, `rms`, `vad`, `asr`) and
  one-letter names in a two-line scope are fine. Never the word "helper".
  Acronyms inside a name are words: `kVadWindowSamples`.
- Locals are `auto`, brace-constructed: `auto config = Config{};`. When the
  initializer doesn't state the type, name it on the left:
  `void* bits = nullptr;`.
- `const` wherever possible. Test a `std::optional` with `.has_value()`.
- Early return and early continue over nesting.
- Expose as little as possible in headers: an anonymous namespace in the
  `.cc`, and nothing implemented in a `.h` beyond trivial accessors and
  templates.
- Delete copy and move unless you implement them.
- Locks are `std::scoped_lock`, or `std::unique_lock` for a condition
  variable.
- A member that owns a thread is declared after everything the thread
  touches, with a comment saying why: members are destroyed in reverse order,
  and the thread runs until it is joined.
- Text is UTF-8 in `std::string` inside Sotto and UTF-16 at the Win32
  boundary (`text_encoding.h`); call the `W` APIs.
- Logging is `Log("... {}", value)` from `log.h`, in `std::format` syntax.
- Use current, non-deprecated APIs. American spelling. No copyright headers.
- Comments explain reasoning a competent reader could not infer, beside the
  decision: ordering requirements, ownership and lifetime, odd platform
  behavior, and guards against tempting but wrong simplifications. Ask of
  each new implementation what a maintainer without this conversation could
  simplify that would break a requirement, and whether the code says why.
  Otherwise comments are few and terse, describe the code as it is (never
  how it got there), and are ASCII, with no section dividers.

## Python style

Google's Python style with a 2-space indent and 80 columns (`.ruff.toml`);
`ruff format` decides layout. Annotate types where it helps, and fix every
ty diagnostic. A script with third-party dependencies declares them in a
`# /// script` header. The lint and format wrappers get their file lists
from `scripts/script_common.py`.

## Tests

- GoogleTest. A test sits beside its code as `foo_test.cc` and builds into
  the one `sotto_tests` binary; shared fixtures are in `src/testing/`.
- A test's files go in a `testing::ScopedTempDirectory`, and its config comes
  from `testing::TestConfig()`, which points at the repo's models and nowhere
  in the user's data.
- Test time is paid on every run: measure an added or changed test's runtime
  and keep its coverage worth the cost.

## Working with the user

- **Agents may commit and push to GitHub on `main` without asking** from
  any of the owner's machines. Follow the review rules above. Run
  `git pull --rebase` before pushing. Never create merge commits or force-push.
- No `Co-Authored-By` or other AI attribution in commit messages.
- Never undo a bad edit with `git checkout <file>` or `git reset --hard`
  when the file has uncommitted work; reverse the edit.
- When asked to plan, show the plan and wait for a yes before editing.
- For an open design question, lay out the options with their tradeoffs and
  data. Recommend when asked, as a lean rather than a decision.
- Status reports lead with what is broken, sized honestly.
- No em or en dashes in prose, comments or commit messages.
