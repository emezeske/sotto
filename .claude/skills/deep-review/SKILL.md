---
name: deep-review
description: Adversarial review of the uncommitted changes or of a given commit or range. Reads the change and the code around it, checks every claim, hunts for crashes, races and tests that prove less than they claim, runs counter cases, fixes what it finds, then runs /polish. In a session that wrote the change it hands the review and fixes to a fresh-context subagent, then checks its diff.
argument-hint: "[commit | a..b] [fresh | here]"
disable-model-invocation: true
---

# Sotto deep review

A slow review that picks a change apart. `/polish` checks the diff against
the rules; this checks whether the change is right. Running it is the
permission to fix; stop only for a genuine design decision.

## Arguments

- **Target**: nothing means the uncommitted changes (staged, unstaged and
  untracked); a commit (`abc123`, `HEAD~2`) means that commit; `a..b` means
  every commit in the range. In a repository with no commits yet, the target
  is every file.
- **Mode**: `fresh` hands the review to a subagent with none of this
  session's context; `here` reviews in this session. Without either: `fresh`
  if this session wrote or discussed the change (its reasoning would anchor
  the review), `here` otherwise.

Fixes land as uncommitted changes; never commit, amend or rewrite history.
If the tree holds unrelated uncommitted work, name it before editing.

## The review

The brief, whether followed here or handed to a subagent. Read AGENTS.md and
README.md first.

1. **Read everything the change touches**, in full rather than the hunks,
   plus the callers and callees of every changed function and sibling code
   that does the same job. Understand it well enough to have written it.
2. **Check every claim.** Each comment, commit message and doc statement: is
   it true, are its numbers measured, does the code do what it says?
3. **Check the code makes sense.**
   - Threads: Sotto has six long-lived threads (UI, audio capture, transcriber,
     preview, focus, history) and a temporary clipboard reader.
     Which one runs each changed line, and does it keep that
     thread's rules? Data shared across threads is locked or atomic;
     callbacks into another thread post rather than call.
   - Check the shutdown order in `src/desktop/`. Drop senders before joining
     workers. Check timers and posted messages that outlive their windows.
     Release COM objects before `CoUninitialize`.
   - Win32 and COM: every HRESULT, BOOL and handle checked; every handle,
     GDI object and clipboard open released on every path, including
     errors; nothing that can stall (UI Automation, the clipboard, a device)
     on the UI thread or without a timeout.
   - Edge inputs: empty audio, a tap, a very long dictation, no microphone,
     a device unplugged mid-dictation, an elevated or hung target app,
     non-ASCII text, a second monitor at another DPI.
4. **Check the tests prove what they claim.** For each new or changed test,
   break the code under test (actually, where it is cheap) and see whether
   the test fails. Look for assertions that cannot fail, fixtures that skip
   the interesting path, and new behavior no test reaches.
5. **Run counter cases.** Probes that try to break the change go in `tmp/`;
   one that exposes a bug becomes the regression test for its fix, failing
   before it.
6. **Latency and accuracy.** Anything on the path from key-up to paste:
   measure `release to insert` or the decode time rather than guess. A
   recognition change: `uv run scripts/compare-with-wispr.py --count 150 --show 0`
   before and after, and give the numbers.
7. **Look for excess**: needless complexity, dead code, leftover
   scaffolding, duplication of something that already exists, abstractions
   with one caller.
8. **Docs** the change made wrong or should have updated (README.md,
   AGENTS.md).
9. **Obvious errors**: typos, copy-paste slips, wrong units, off-by-ones,
   swapped arguments, stale comments.

Size every finding honestly. A mechanism read from source is a hypothesis
until a probe or a test shows it.

## Mode `here`

Follow the review, fixing each problem as found (root cause, with a test that
fails before the fix). Then go to Finish.

## Mode `fresh`

Snapshot the working tree first, untracked files included, so the reviewer's
edits can be told apart from the change:

```bash
cp "$(git rev-parse --git-path index)" tmp/deep-review.index
GIT_INDEX_FILE=tmp/deep-review.index git add -A
GIT_INDEX_FILE=tmp/deep-review.index git write-tree
```

Keep the tree id. Spawn one `general-purpose` subagent whose prompt is the
whole "The review" section, plus:

- the target and the git commands that show it;
- a sentence or two on what the change is meant to do, and nothing about
  why it is right, what was rejected or what this session checked;
- its rules: fix each problem at the root cause with a test that fails
  before the fix; probes in `tmp/`; never commit or touch git history; stop
  and report when a fix needs a design decision;
- its report: findings ranked most severe first, each with `file:line`, the
  scenario that triggers it, the evidence, what it changed and the proving
  test; then what it found but did not fix; what it checked and found fine;
  what it could not check.

Edit nothing while it runs. When it reports, snapshot again and read its
whole diff (`git diff <before> <after>`), not just the report. Verify each
fix against the code and the change's intent; keep, adjust or reverse it (by
editing, never `git checkout`) and say why. Finish what it left unfixed or
put it to the user. If this session changed its work substantially, send
that back to the same subagent with `SendMessage` and check again.

## Finish

Run `/polish`. For a commit or range target, also format, tidy and test the
target's own files, since `--changed` sees only the fixes. Then report:

```
## Deep review: <target>
### Broken (fixed)        [file:line] defect, trigger, fix, proving test
### Broken (not fixed)    [file:line] defect, and the decision it waits on
### Improved              [file:line] complexity, dead code, docs, latency
### Reversed or adjusted  (fresh mode) the reviewer's fix, the change, why
### Checked and fine      claims, invariants, edge cases that held up
### Not checked           what could not be covered (a live dictation, a
                          second monitor), and why
### Validation            polish's block, plus probes and measurements
```

Lead with what is broken. If the change held up, say so plainly.
