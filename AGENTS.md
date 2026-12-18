# Sotto agent guide

Sotto is local push-to-talk dictation for Windows: hold Right Ctrl, speak,
release, and the text is pasted into the focused app (the right Windows key
requests a quoted reply). A native Deck composer receives a conditional
draft edit through the [local bridge](DECK.md). Rust 2024 on plain Win32,
with speech recognition through sherpa-onnx. [README.md](README.md) covers
the design, the threads, and evaluation against Wispr Flow.

## Hard rules

- **Sotto is personal software.** Ship for the owner's Windows 11 desktop.
  Keep recognition, dictation logic and storage independent of desktop APIs
  so they can support other platforms later. Avoid speculative platform
  abstractions and options the owner has not asked to vary.
- **Latency is the product.** A change on the dictation path reports its
  effect on the `release to insert` time in `sotto.log`; a recognition change
  reports `scripts/compare-with-wispr.py` before and after.
- **Handle every failure.** Check every return value (HRESULT, BOOL, null
  handle, Rust `Result`). Handle it or report it with `log!`. An unmet precondition (a
  missing model, no microphone) fails loudly: the tray icon turns purple and
  the log says why. No convenience fallback or escape hatch unless asked.
- **Blocking waits take a finite timeout**, then log and propagate failure.
  Dev scripts are exempt: a plain `subprocess.run`, with no timeout and no
  try/except around it. A person at the terminal can press Ctrl-C.
- **The keyboard hook posts a message with scalar values only.** Snapshot
  the foreground HWND and composer generation at the gesture. No IPC or
  logging in the hook and nothing slow on its UI thread. Windows silently
  removes a slow hook. Model work stays on the transcriber thread.
- **A Deck gesture never falls back to clipboard paste or submits a draft.**
  Bind it to the original connection and utterance. Offer Copy on failure
  and never retry a write without a receipt. Keep audio, tentative text and
  recognition context on the microphone machine.
- **Use only sherpa-onnx's C API.** Keep the header in `third_party/` in
  sync with the pinned archive and checksums in `scripts/fetch.py`.
- **Use Windows APIs directly** through windows-rs for Win32, WASAPI and
  COM. Keep desktop integration in `src/desktop/`.
- **Dictation data is personal.** The history, the log, the dictionary and
  the Wispr Flow export live in `%LOCALAPPDATA%\Sotto`, never in the repo,
  and tests never touch that folder.
- **Never weaken production code to make a test pass**; fix the caller.
- **New behavior needs a new test**; a bug fix needs one that fails before
  the fix. Never skip or ignore a test: a test whose models are
  missing fails. Keep a test in proportion to the change.
- **Never delete an existing comment** in a refactor, unless the change made
  it useless.
- **Never drop a problem.** Don't park a known issue and move on. A problem
  noticed along the way is in scope: verify it and fix it, or ask when it
  needs a design decision.
- **Every suppression names its rule and says why**:
  `#[expect(lint, reason = "...")]`, `# noqa: RULE`, `# ty: ignore[rule]`.
- **Line endings are solved** by `.gitattributes` and `.editorconfig`; never
  check or convert them.
- **Edit with the Edit tool**, except a bulk mechanical change across many
  files: script that, then check `git diff`. A Python script that writes
  files on Windows passes `newline=""`.

## Commands

Run Python through uv. Each script's header is its manual and its `--help`.
Use the wrappers for Ruff and ty to get the project's pinned versions.

- Fetch and verify models with `uv run scripts/fetch.py`. Cargo sets up
  the pinned Windows speech runtime at build time.
- Build with `uv run scripts/build.py [sotto|sotto-transcribe]`. With no
  arguments this builds both release binaries under `build/cargo/release`.
- `uv run scripts/run.py` builds, stages, requests normal shutdown, installs
  into `build/` and starts the daemon. `--stop` only stops it. Investigate
  shutdown hangs. Never use `taskkill /F`, which leaves a stale tray icon.
- Test with `uv run scripts/test.py [-- filter]`. Read the saved transcript
  instead of piping the run through grep or tail.
- Check Rust with `cargo fmt --all -- --check` and
  `cargo clippy --locked --all-targets -- -D warnings`.
- Check Python with `uv run scripts/script-format.py --changed` and
  `uv run scripts/script-lint.py --changed`.
- For the Wispr Flow comparison run `uv run scripts/export-wispr-history.py`,
  then `uv run scripts/compare-with-wispr.py`.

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

## Rust style

- Use rustfmt and Clippy. Prefer private modules and narrow interfaces.
- No invented abbreviations. Use `index`, `buffer` and `command`.
  Field-standard terms (`dt`, `rms`, `vad`, `asr`) and one-letter names
  in a two-line scope are fine. Never the word "helper".
- Prefer immutable bindings, early returns and early continues.
- Keep unsafe blocks small and document why each use is safe. Give native
  resources a single owner and release them through Drop.
- Stop workers before releasing resources they can reach. Keep lock scopes
  short and release guards before calling back into Windows.
- Keep text in UTF-8 internally. Convert to UTF-16 at Win32 boundaries
  and call the W APIs.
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

- Keep Rust tests next to their implementation. Put Python tests beside
  their scripts. Use temporary directories for all mutable test data and
  point model tests at the repo's models.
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
