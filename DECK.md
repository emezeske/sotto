# Dictating into Deck

The Windows daemon and Deck GUI support the native Claude and Codex draft
composers. [README.md](README.md) covers use and [RUST.md](RUST.md) covers
architecture. The first section describes the current protocol. The rest
is the broader design, including other kinds of fields and platforms.

## Windows protocol v1

The focused composer advertises a nonzero generation on its window as
`Sotto.Composer.v1`, including while the pipe is offline. At hotkey down
Sotto posts the foreground HWND and that scalar together. A mic click
instead supplies the window, token and reply choice in `start`. Sotto
accepts that request only from the foreground window's registered process
while dictation is available. A second request cannot steal a recording.

The GUI finds `SottoWindow` and connects to `\\.\pipe\Sotto.Deck.<pid>`.
The owner-only local pipe rejects remote clients. Each end checks its
peer's process, logon and executable. Sotto accepts the installed Deck
client under `%LOCALAPPDATA%\Deck\bin` and the sibling development checkout's
`deck\target\debug\deck-client.exe`. The Windows-side types are in
[`wire.rs`](src/desktop/deck/wire.rs). Each frame starts with a four-byte
little-endian length and contains up to 256 KiB of UTF-8 JSON.

1. Deck sends `{"op":"register","version":1}`. Sotto replies with
   `{"op":"ready","version":1}`. Each connection has a distinct lifetime.
2. Sotto sends `begin` with an utterance ID, original window, generation
   and reply choice. Recognition starts immediately. Deck captures a
   matching draft, session, revision, selection and optional quote. Sotto
   accepts one `context` with a destination label within 300 ms. At most
   64 terms can bias that utterance if received before the first segment
   closes. A missing binding preserves the final text for Copy.
3. Sotto replaces queued `preview` updates with the newest stable and
   tentative text. The GUI sets `Sotto.Preview.v1` to the recording's
   generation while the preview is visible. Sotto hides its overlay only
   while that preview is on the foreground window and connected.
4. Deck can request `finish` or `cancel`. A cancel processed before the
   final write is dispatched discards that utterance. Sotto sends at most
   one `commit`, with the ID and dictated text. Deck owns quote formatting
   and the conditional draft edit. There is no submit operation.
5. The matching `result` reports `inserted`, `held` or `unknown`. A disconnect
   or three seconds without a receipt after dispatch counts as unknown.
   Check the destination before pasting recovered text. A new dictation
   can begin while the previous receipt is outstanding.

## Design for additional destinations

**The destination is where you started speaking. What you are looking at
can change while you talk.** You can address Claude on the Mac from
Windows, inspect a diff in another window and finish the sentence without
switching back. The destination can even be in a different pane from the
material you are asking about.

## Four everyday interactions

1. **Dictate into the focused field.** Hold Right Ctrl in an agent prompt.
   The live text appears just above the prompt. Release to insert it once.
   No clipboard changes, accessibility focus lookup or synthetic keys are
   needed for this input. The normal Sotto behavior stays available in
   other applications.
2. **Keep talking while looking around.** Start in a Mac session, then open
   Git on Windows. The Mac tab keeps a recording indicator. A compact
   preview names the destination, for example `mac / anukari / Claude`.
   Scrolling through the diff does not change the destination. Finishing
   leaves Git in front.
3. **Ask about a selection.** Select a function in Neovim and choose
   **Reply with selection** on the microphone in a different agent pane.
   Deck captures the selection before the click can clear it. The formatted
   reply includes the project-relative path, line range and fenced source.
   In a conversation, use a Markdown quote instead. Ordinary dictation
   never attaches a selection implicitly.
4. **Recover without guessing.** A tab closes, an agent restarts, another
   client types into the prompt or a network connection drops. Keep the
   dictation available. Show the intended destination, the reason and
   **Copy**. Offer **Insert here** only after the user selects a current,
   valid input. Never redirect text just because a different field now
   has focus.

## Ownership

| Component | Responsibility |
| --- | --- |
| Local Sotto daemon | Global gestures, microphone, audio, speech segmentation, recognition, personal dictionary, final text, history, recovery and ordinary application support |
| Local Deck GUI | Identify the window, pane, selection and target, draw the preview, rank context, handle explicit microphone actions and route the result |
| Deck host owning the session | Validate the actual live input at insertion time, serialize edits with other clients, apply the edit and report the outcome |

Sotto runs on the computer with the microphone. A Windows GUI attached to
a Linux shell needs only the existing Deck connection to Linux. No peer
receives microphone audio, tentative text, the personal dictionary or
dictation history. The final text and any explicitly attached material cross
that connection like user input. A future native Mac or Linux Sotto would
talk to the Deck GUI on that same desktop.

Keep Deck usable without Sotto and vice versa. No process starts the other
implicitly. Do not require a network service, a cloud API or a shared Rust
runtime. Keep the protocol specified independently of either application's
private types. Start with small, checked-in example messages and compatibility
tests. Extract a shared crate only if maintaining two implementations warrants it.

## From key-down to insertion

1. The Deck GUI registers its live top-level windows over a persistent local
   connection. Each window has its own registration lifetime even if the OS
   later reuses its handle. Separate everyday and development clients register
   independently. A daemon restart triggers registration again.
2. At the start gesture, Sotto identifies the foreground window and records
   a new utterance ID. For a microphone action, Deck already knows the exact
   target. Capture audio immediately, including pre-roll. Never wait for
   context on the keyboard hook, UI thread or audio path.
3. Deck resolves the target as of that gesture. Keep a short local record
   of focus changes keyed by window and event time, or bind to the latest
   advertised focus generation and reject a race. A delayed request must
   never silently select the newly focused field. Snapshot the selection,
   reply mode, vocabulary and placement before accepting the gesture.
4. Deck returns an opaque, single-use target token. Internally bind it to
   the connection, utterance, window incarnation, input identity and
   revision. A session target also binds the paired machine key, surface
   ID and live session generation. A title, PID, tab index or reused
   surface ID alone is insufficient.
5. Only the current utterance receives preview updates. Replace the pending
   preview with the latest revision. Show the final prefix separately from
   the tentative suffix. Neither belongs in the input buffer yet.
6. Finish freezes recognition and produces one final text. Deck validates
   and inserts it, then reports the result. Cancellation before insertion
   invalidates the target and discards late callbacks. After insertion
   starts, cancellation cannot be presented as undo.
7. End the recording indication and account for delivery in Sotto's history.
   Allow the next gesture without waiting for an old preview, lost receipt
   or edit-tracking timer. A late reply cannot complete a newer utterance.

### What counts as the same input?

| Destination | Evidence required at delivery |
| --- | --- |
| Deck-owned field, such as search or a commit message | Same field instance and text revision, same selection or tracked insertion range, still editable |
| Neovim | Same live editor, buffer, edit revision, valid cursor or tracked range and compatible mode. Validate and apply in one editor operation. Never paste into a different active buffer |
| Claude or Codex | Same PTY generation, verified editable prompt, no intervening input or approval state, safe paste handling |
| Shell | Same PTY generation and known editable prompt with compatible paste mode. A running command, password prompt or uncertain state requires review |
| Read-only views | Context sources only. No implicit routing into the last terminal |

Changing focus, moving a tab or resizing a pane does not invalidate a stable
target. Manual editing, cursor movement in that input, a reconnect without
identity proof or a replacement session does. Distinguish viewing older
scrollback from changing the insertion point. Unrelated rendering activity
must not invalidate a dictation by itself.

Deck's `SurfacePanel::input_generation` already guards delayed file drops.
Use the same local invalidation signals. File drops also require foreground
focus, so their complete policy cannot be reused. A second client can edit
the same remote session, so the host must check its own input revision at
the point of mutation. Add a conditional, acknowledged Deck operation for
that path. A check in the GUI followed by a fire-and-forget `Paste` has
a race. Refuse unsupported peers explicitly.

**A terminal is the hardest target.** An idle agent status, a blinking
cursor or bracketed paste alone cannot establish what program is reading.
An arbitrary PTY offers no atomic compare-and-insert into its prompt. Where
that evidence is missing, retain a draft attached to the original tab.
Offer explicit insertion when the user returns. A Deck-owned draft composer
is an option if this happens frequently. Measure those cases before adding
a second prompt UI. Report a PTY write as delivered to the terminal, never
as proof that an agent accepted a message.

Keep insertion separate from submission. Releasing the hotkey or clicking
Finish only inserts. A deliberate hands-free Enter may submit only to an
unchanged foreground destination that explicitly supports it. Require a
fresh confirmation for an unfocused target. Never replay a held Enter into
another app. Reject unsafe control characters, embedded paste terminators
and unprotected multiline terminal input. Do not translate a dictation
into an approval, a shell command execution or a Deck chat send.

## Interaction and appearance

Use a single microphone control in the appropriate pane chrome. Reveal it
on hover or keyboard focus, keep it visible while active, and reserve its
space to prevent tab movement. It must work on an inactive pane without
taking keyboard focus. Give it an accessible name and a tooltip with the
destination. Hide it on read-only panes and when no integration is available.
Only one utterance records at a time. A second pane cannot steal it.

| Gesture | Proposed behavior |
| --- | --- |
| Hold and release | Record through release |
| Tap | Hands-free until pause, tap again to finish |
| Double tap | Listen through pauses until explicitly finished |
| Escape | Cancel without inserting |
| Right Windows key | Use Sotto's existing quoted reply behavior with Deck's captured selection |
| Microphone menu | Reply with selection, finish or cancel as appropriate |

Reuse Sotto's timing rules and gesture state machine. The second tap
changes an existing recording. Do not delay the first tap. Verify that
clicking an adjacent pane's mic preserves its original selection source.
Keep shortcuts in the newly focused app usable while dictating elsewhere.
In particular, after leaving the target, an unrelated Enter must neither
submit the background draft nor disappear from the foreground app.

Draw the in-pane preview using Deck's typography and terminal palette.
Use normal text for stable words and subdued text for tentative words.
Anchor above the caret where possible. Flip below it or pin to the pane
edge if needed. Bound the height and show a scrollbar on overflow. Avoid
changing the terminal grid, scrolling the underlying editor or obscuring
the selected code. Show a small recording mark on the original tab.

One renderer owns the preview at a time. Deck draws inside a visible target,
then in a compact local popover when another Deck pane is active. Outside
Deck, Sotto draws its non-activating overlay with the destination label.
Send screen coordinates in physical pixels along with an anchor revision.
Recalculate after monitor, DPI, pane and scroll changes. If geometry is
stale, place the overlay within the current display's work area. Losing
preview geometry never changes delivery. No transcript goes in a window
title, system notification or log.

## Local protocol sketch

On Windows use a local named pipe scoped to the current login. Restrict
access to the user, reject remote clients, validate the peer process and
verify ownership of each registered window. Only the local GUI can register
its own window. A peer's self-reported executable name is not proof. Treat
other applications running as the same user as a trust boundary to review
before opening registration beyond Deck. A future Unix adapter can use a
private local socket and OS peer credentials.

Use length-prefixed UTF-8 JSON initially. Limit frames before allocation,
validate sizes and enums, keep queues bounded and expire inactive tokens.
Negotiate the major version and optional capabilities. Unknown optional
fields are safe to ignore. Refuse unknown delivery semantics or incompatible
versions explicitly. Never send raw OS pointers across the boundary.

| Message | Direction | Important fields or effect |
| --- | --- | --- |
| Register, unregister | GUI to Sotto | Instance, window lifetime, integration version, capabilities |
| Start | GUI to Sotto | User gesture, exact destination, optional explicit selection source |
| Begin | Sotto to GUI | Utterance, registered window, focus generation, mode |
| Context | GUI to Sotto | Accepted token or refusal, short display label, placement, ranked terms, reply mode |
| Preview | Sotto to GUI | Utterance, monotonically increasing revision, stable and tentative text |
| Placement | GUI to Sotto | Preview owner, anchor and revision |
| Finish, cancel | Either | Utterance and reason. Only Sotto finalizes audio |
| Commit | Sotto to GUI | Utterance, token, final text, explicit submit intent |
| Result | GUI to Sotto | Inserted, held for review, refused or delivery unknown |
| Correction | GUI to Sotto | Optional bounded edit of the dictated span only |

Keep source selections local to Deck. For a quoted reply, Deck adds the
captured quote to the final text at delivery. Do not send it to the
recognizer or store it in dictation history. Scope successive reply spacing
to the same input and draft, resetting on submit. A normal click does not
attach source code. A cross-project reply must show both source and
destination before sending.

Proposed initial budgets are 100 ms for target capture, 1 s for local
delivery and 3 s for a remote acknowledgement. Tune from measured tails.
Recognize immediately using available context. A late vocabulary response
can be ignored. A missing target cannot. Once a registered window has been
chosen, a failed negotiation or timeout preserves a draft. An unregistered
ordinary application continues to use Sotto's normal path.

Deduplicate by utterance and destination at the component performing the
write. Repeat a known outcome for a duplicate request. A disconnected
acknowledgement after a possible write is **delivery unknown**. Do not retry
blindly, even across a daemon or host restart. Let the user check the
original destination and recover the text. Avoid promises of exactly-once
effects across a crash.

## Vocabulary

Freeze a small ranked list for each utterance. Keep the personal dictionary
as the baseline. Add project-specific knowledge without editing it.

| Source | Examples and scope |
| --- | --- |
| Personal dictionary | Persistent names, explicit unambiguous corrections |
| Project | Optional `.deck/dictionary.txt` in Sotto's existing format, checked into the project only when desired |
| Project index | Files, symbols, packages, build targets and commands from that checkout |
| Session | Recent relevant identifiers, active directory, open files and task names |
| Immediate context | Current buffer and symbols, visible diff, selected identifiers or compiler diagnostic |

The project belongs to the destination machine and checkout. Generate or
refresh the index off the input path. Reuse Deck's project and file data.
Exclude generated trees, secrets, password fields and unrelated worktrees.
Do not scan a repository, wait for a peer, or send entire transcripts at
key-down. Keep a bounded local cache keyed by machine, checkout and revision.
Retire entries when a project changes or is removed.

Start with 64 additional distinct terms. Rank exact selected or visible
identifiers ahead of recent session terms and generic project candidates.
Deduplicate against personal terms to avoid double boosting. Treat project
files as data. Parse only bounded plain text, ignore malformed entries with
a diagnostic, never execute anything and never let them redefine personal
corrections globally. If two plausible spellings compete, leave ordinary
prose intact. Use selection-derived vocabulary across panes only for an
explicit context action.

### Recognize and render separately

The installed sherpa-onnx 2.0.4 C API exposes
[SherpaOnnxCreateOfflineStreamWithHotwords](https://github.com/k2-fsa/sherpa-onnx/blob/v2.0.4/sherpa-onnx/c-api/c-api.cc#L727-L733).
Its [NeMo implementation](https://github.com/k2-fsa/sherpa-onnx/blob/v2.0.4/sherpa-onnx/csrc/offline-recognizer-transducer-nemo-impl.h#L107-L143)
combines per-stream terms with the recognizer defaults. Reuse Sotto's
token splitting and validate the encoded terms. Slash is a separator in
this API. Passing a raw path such as `src/audio/Processor.cpp` would split
it. Recognize the constituent words, then resolve the path against known
files. Never pass a repository string through as raw scoring syntax.

Use the same frozen vocabulary on every final-decode segment. Keep the
inexpensive greedy preview initially. Test whether seeing a spelling change
at finalization is distracting before spending more CPU on previews.

For `input_generation`, generate spoken candidates such as “input generation”
and “input underscore generation”. Resolve against real symbols, honoring
explicit formatting words. Match “processor dot CPP” to `Processor.cpp`
only when the file is unambiguous. Prefer literal prose when uncertain.
A search box wants plain text. Markdown backticks may suit an agent reply
but would be inappropriate in a filename or a shell. Never infer a command
from the words being dictated.

### Evidence and evaluation

A local Windows probe using Parakeet TDT v2, 130 baseline terms and 200
timed samples per size measured the following stream creation and destruction
times. The probe used pre-tokenized identifiers, without decoding audio.

| Extra terms | Median | p95 |
| ---: | ---: | ---: |
| 0 | 0.04 ms | 0.05 ms |
| 16 | 0.23 ms | 0.27 ms |
| 64 | 0.35 ms | 0.51 ms |
| 128 | 0.56 ms | 0.74 ms |
| 256 | 1.05 ms | 1.25 ms |

These numbers justify a trial. They say nothing about recognition accuracy.
Compare the same recordings with no extra terms, correct context, wrong
context and progressively larger lists. Score exact identifier and path
matches, unwanted substitutions in prose, ordinary word disagreement and
latency. Include ambiguous pairs such as Deck and deck. Tune on one set
and report a separate held-out set. Keep recordings and corrections private.

## Rollout and tests

1. Establish Rust parity first. Build a simulated GUI and daemon using
   synthetic text. Test framing, registration, version skew, target races,
   deadlines, cancellation, stale messages and duplicate receipts.
2. Exercise a real Deck-owned field first. Then cover Neovim and local
   and remote agent and shell sessions, including the held-draft path.
   Change focus, move tabs, edit from a second machine, close and restart
   sessions, interrupt the transport before and after a write, and crash
   each endpoint. The wrong destination must receive zero characters.
3. Add preview handoff and microphone controls. Inspect screenshots of
   small panes, multi-monitor DPI changes, long text, keyboard focus,
   hover and background recording. Measure gesture to first feedback,
   release to visible insertion and remote acknowledgement separately.
   Compare p50 and p95 with ordinary dictation. Avoid extra work per frame
   when there is no active recording.
4. Evaluate project dictionaries before generating symbols automatically.
   Add quoted cross-pane replies after proving capture and destination
   independently. Exercise a Windows GUI with Windows, Mac and Linux
   hosts and a separate development instance.
5. Fuzz event orderings and remember failing seeds. Assert at most one
   recording, no stale preview, no redirected delivery, no accidental
   submission and no duplicate insertion after a lost receipt.

Later candidates include an explicit pane screenshot with a visible
destination, a recent-dictation picker backed by Sotto's existing history,
and suggested corrections based on confirmed edits. Capture only an
editable field's dictated span. Never mine terminal output as if it were
the user's corrections. Automatic screenshots, arbitrary agent-initiated
recording and a separate prompt composer require a design decision first.
