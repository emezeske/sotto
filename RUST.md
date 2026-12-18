# Sotto architecture and behavior checks

One Cargo package builds the Windows tray daemon `sotto` and the offline
CLI `sotto-transcribe`. Both use the same speech engine. The Windows
daemon remains useful to any foreground application. The
[Deck integration](DECK.md) adds a direct route to a native agent draft.

## Architecture

| Module | Responsibility |
| --- | --- |
| `gesture`, `reply` | Turn key events, silence and elapsed time into decisions. Format quoted replies. |
| `speech` | Segment and decode mono samples. Own the sherpa-onnx handles in `models`. The live transcriber and preview worker have independent recognizers. |
| `dictionary`, `edits` | Parse vocabulary, apply replacements and track changes to the dictated span. |
| `history`, `wav`, `cli` | Write Opus and JSONL on a bounded queue, load recent entries and transcribe WAV files offline. |
| `desktop` | Run the Windows message pump. Coordinate hotkeys, capture, focus, paste, preview, recovery, tray and login. |
| `desktop::deck` | Pin each gesture to a composer and exchange messages over a local named pipe. Keep preview and delivery queues separate. |
| `worker` | Own threads and enforce shutdown deadlines. |

The UI owns the state transitions. The hook handles only the immediate key
decision and posts events. Avoid synchronous UI Automation, file access,
speech work or cross-process waits in it. Keep the audio path independent
of logging, history, clipboard and rendering. Block only when waiting for
new work. Bound waits on another party, log failures, cancel stale work
and surface a missing microphone or model visibly. Keep audio ordered.
Under pressure, coalesce obsolete previews. Never discard audio silently.
A late callback or stale silence event cannot finish a different utterance.

Treat every FFI boundary as an ownership contract. Check the vendored
sherpa-onnx header against the packaged DLL. Use its C API, release results
before streams and streams before models. Keep pointers valid across calls.
Keep COM initialization and apartment-bound handles on the proper thread.
Document safety at each unsafe operation. No unwinding across callbacks.
Stop producers before dropping callback targets. Flush history before
releasing the single-instance guard. Review shutdown during capture,
initialization, finalization, insertion and queued writes.

## Builds and updates

See [README.md](README.md#build-and-run) for dependencies and commands.
Build into a separate artifact directory. At install time, stage all five
files, save the previous versions, then ask the running daemon to close.
Allow an active dictation to finish before replacing the binaries. Start
one instance and check for its window, model readiness and capture. If
installation or startup fails, restore the previous binaries and restart
the previous daemon if it was running. Preserve the data and login paths.

## Acceptance checklist

### 1. Establish the reference

- The C++ baseline is Git revision `ebf4174`. All 84 original tests passed
  on Windows. Preserve the behaviors they protect, including negative and
  timing cases. Exercise gestures with deterministic event sequences.
- Compare with `uv run scripts/compare-with-wispr.py --count 100 --seed 1 --show 0`.
  Use the same recordings, models, dictionary and seed for each build.
  Keep recordings, examples and logs outside Git. Unit tests never open
  the personal folder. Also compare transcripts and segment boundaries
  directly. Two engines can have the same error rate on different words.
- The last 100 logged dictations sampled before the port had a median
  109.5 ms and p95 191 ms from release to insert. Final decode took
  97.5 ms and 186 ms respectively. Measure both separately. Replay of
  WAV files measures decoding only.

### 2. Match offline speech first

- Support `SOTTO_MODELS_DIR`. Keep Parakeet TDT v2
  int8, Silero VAD, 16 kHz mono, 20 ms input blocks, 300 ms pre-roll,
  150 ms segment padding, 0.25 s silence and 6 s maximum speech. Reproduce
  segmentation, non-overlap, reset, padding and final filler suppression.
- Match final modified beam search with four active paths, eight CPU
  threads and score 1.5. Use a separate four-thread greedy preview. Keep
  personal dictionary parsing, case and word boundaries, token merging,
  exclusions, reload on the next utterance and original raw text. Keep
  the startup hotword contract. Change vocabulary policy only in the later
  integration work.
- Preserve every CLI flag, multi-file handling, exit codes, tab-separated
  output, Unicode paths, malformed WAV handling and diagnostic separation.
  Compare raw text, rendered text, segment counts and finish times. Review
  each changed result on the same input. A lower aggregate error rate
  alone does not prove equivalence.

### 3. Match interactive behavior

- Right Ctrl and Right Windows both support hold, tap under 250 ms and a
  second tap of the same key within 500 ms. Preserve shortcuts, cancellation,
  key repeat, injected-event filtering, masking of the Start menu, lost
  key-up recovery and raw-input hook watchdog. Test boundary values.
- Preserve hands-free Enter, Escape, other-key behavior, timeout after 5 s
  without speech and pause timing. Single-tap mode finishes at 10 minutes.
  Double-tap mode ignores silence and cancels at 30 minutes. Test the
  pending press while a previous result is finalizing.
- Keep the reply selection from key-down, same-window text field recovery,
  Markdown quote and spacing rules. Preserve focus and modifier deadlines,
  trailing space, empty-transcript Enter, clipboard snapshot, exclusion from
  clipboard history, conditional restore after 300 ms, and Copy/Close when
  insertion fails. Protect passwords. Never send global input in automated
  tests on the owner's desktop.
- Verify default microphone changes, pause releasing capture, resume,
  startup error indication, live overlay placement and scrolling, preview
  invalidation, non-activating recovery window, all tray states and actions,
  ten recent entries, `--console` and existing login registration. Preserve
  the app identity, `SottoWindow` shutdown contract and single-instance
  lock across versions.
- Preserve `%LOCALAPPDATA%\Sotto` including dictionary, logs, history,
  Ogg Opus audio, IDs, timestamps, JSONL schema and edit tracking. Load
  synthetic historical fixtures, append and read back, handle interrupted
  writes and malformed entries. Preserve just the dictated edit span,
  stop conditions and edit classifications. No permanent second data tree.

### 4. Validate and cut over

- Run format checks, warnings-as-errors lint, tests, release builds, the
  evaluation and the supported uv wrappers. Compare startup, final decode,
  release-to-insert, preview responsiveness, memory growth and shutdown.
  Exercise repeated start/cancel/finish and device changes. Verify that a
  clean build has no dependency on stale C++ artifacts.
- Confirm a graceful switch leaves one responsive daemon and the login
  entry still points to the installed app. Do not enable login if it was
  disabled. A live check of dictation, reply and clipboard behavior needs
  the owner's voice and an intentionally selected text field. Report
  unexercised behavior separately from automated results.
- Keep the vendored C header, license and runtime versions in sync.

## Future platforms and Deck

The local integration protocol uses the same core gestures and recognition
model. Keep ordinary insertion and registered-destination delivery separate.
For other desktop platforms, first run the portable core and offline CLI
tests on macOS and Linux. Then implement the native microphone, hotkeys,
permissions, tray, clipboard, text access and presentation independently.
Document desktop-specific capability gaps before promising equivalent
behavior. A user operating a remote Deck host from Windows need not wait
for those ports.
