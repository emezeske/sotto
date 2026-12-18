---
name: polish
description: Review and polish uncommitted changes against AGENTS.md. Fixes issues, formats, lints, builds, runs the tests, and reports a summary with a suggested commit message.
---

# Sotto polish

Review the uncommitted changes and fix problems in place: running `/polish`
is the permission, so don't ask before each fix. Stop only for a genuine
design decision, a change that looks deliberately incomplete, or a failing
test that reveals a bug outside the change.

1. **Scope**: `git status`, `git diff`, `git log -5 --oneline`. Classify each
   changed file (code, tests, docs, build, scripts). Ask before deleting
   untracked files that look like scratch output.
2. **Review** every changed file against every rule in AGENTS.md, read
   fresh; this is the core of the pass, not a skim. Look hardest at which
   thread the code runs on and whether it obeys that thread's rules (the
   hook callback only posts; nothing slow on the UI thread), unchecked
   failures, unbounded waits, simplicity, and the comments a maintainer would
   need.
3. **Dead code**: grep for leftovers after removing or renaming a symbol.
   Remove stale imports, declarations, branches and members.
4. **Docs**: update README.md or AGENTS.md where the change made them wrong.
   Never add a new document to record the review.
5. **Format, lint, build, test**:

   ```
   cargo fmt --all -- --check
   cargo clippy --locked --all-targets -- -D warnings
   uv run scripts/script-format.py --changed   # if a .py changed
   uv run scripts/script-lint.py --changed     # if a .py changed
   uv run scripts/build.py
   uv run scripts/test.py
   ```

   Apply `cargo fmt` to changed Rust files as needed. Release binaries go
   under build/cargo/release. Building leaves the running daemon alone.
   Fix every diagnostic, including pre-existing ones in touched files.
6. **Latency and accuracy**: a recognition change runs
   `uv run scripts/compare-with-wispr.py --count 100 --show 0` before and after. A
   change to capture, the hotkey, the overlay or pasting needs a live check
   only the user can do: say exactly what to try.
7. **Summary**:

   ```
   ## Polish summary
   ### Fixes applied        [file:line] what and why
   ### Dead code removed    [file:line] what
   ### Docs updated         [file] what
   ### Validation           format, Clippy (fixed / suppressed with reasons),
                            build, tests (count, new tests' cost), compare
   ### Flagged              noticed but not fixed, and why; anything that
                            looks unfinished; a rule AGENTS.md seems to lack
   ### Suggested commit message
   ```

   The commit message is one line in the style of `git log --oneline`,
   describing the user's change, not the polish pass. If the diff was
   already clean, say so: that is a useful outcome.

## Anti-patterns

- Reformatting or renaming files outside the diff.
- Deleting existing comments in a refactor.
- Comments that narrate what the fix did; the diff shows that.
- Loosening an assertion or a tolerance to get a test green.
