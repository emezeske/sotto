# Sotto

Local push-to-talk dictation for Windows. Hold Right Ctrl, speak, release:
the text is pasted into the focused app. Speech recognition runs on this
machine (NVIDIA Parakeet TDT 0.6B v2 through sherpa-onnx), so nothing leaves
it and there is no network round trip.

## A personal tool

Sotto is me building exactly the dictation tool I want, for my own Windows
machine, my own voice and my own vocabulary. It is not a product: it makes
no attempt to work on other setups, and its defaults, dictionary and design
choices are tuned for one user.

It is here so the code is not lost, and in case it is useful to someone
building their own. You are welcome to take it and make it yours under the
MIT license (see [LICENSE](LICENSE)). Pull requests, issues and feature
requests are not accepted.

## Build and run

Needs Visual Studio 2026 with the C++ workload, CMake 3.28 or newer, LLVM
(for clangd and clang-format), and [uv](https://docs.astral.sh/uv/).

```
cmake -P scripts/fetch-models.cmake
uv run scripts/test.py
uv run scripts/run.py
```

The first build downloads the prebuilt sherpa-onnx libraries and GoogleTest.
`run.py` stops a running Sotto cleanly, builds, and starts the new build.
Sotto runs in the tray, its icon (`assets/tray-icon.png`, built into the
exe) grey when idle, red while listening, amber while transcribing, faded
while paused, and purple if it failed to start. Clicking it lists the last
ten dictations; one more click copies one. Its menu also has "Pause
dictation", which releases the microphone and ignores Right Ctrl until
unchecked (a restart always comes back unpaused), and "Start at login".
`sotto.exe --console` also prints the log to a console window.

Pressing any other key while holding Right Ctrl cancels, so Right Ctrl
shortcuts still work. Pressing Right Ctrl while the last dictation is still
being transcribed starts the next one as soon as that is pasted.

A tap of Right Ctrl (under 250 ms) starts a hands-free dictation instead. It
ends and pastes when you stop speaking for about 1.5 s (0.25 s for the
voice detector plus `hands_free_pause_milliseconds` in `config.h`), or at
another tap. Enter ends it by pasting and then pressing Enter, which sends a
chat message; Esc cancels it. Sotto keeps both keys from the app while a
hands-free dictation runs, so the app never sees your Enter before the
paste. Any other key reaches the app and then pastes what you have said so
far. Saying nothing within 5 s cancels quietly, and a hands-free dictation
always ends after 10 minutes.

A double tap (the second within 500 ms of the first) listens through any
pause, for long dictation away from the screen: only a tap, Enter, Esc or
another key ends it, as above. The overlay says "Listening until you tap"
until the first words arrive. One left running for 30 minutes was
forgotten, so it is cancelled rather than pasted. The log says what ended
each hands-free dictation.

The right Windows key works the same way, held, tapped or double-tapped, but
replies: the text selected where it went down (an LLM's answer, say) is
pasted first as a Markdown quote, then a blank line, then what you said.
Select with the
mouse, press it, speak, and release or pause: selecting took focus from the
box you are replying in, so if what has focus at the end does not take text,
the reply goes to the text box that last had focus in the same window (never
another window, which would be confusing). Further replies in the same box
start with a blank line, so a reply to several points reads as quote,
answer, quote, answer; sending the message starts afresh. The selection is
read through UI Automation, so nothing is copied and nothing happens in a
terminal with no selection; an app that does not show its selection that way
gets the dictation alone, and the log says so. When the Windows key is let
go, Sotto holds its key-up back and sends it again just after an unassigned
key, so the Start menu does not open, however long the key was held.

While you speak, a strip just above the text cursor (or at the bottom of the
screen, if the cursor cannot be found) shows the text so far: white for what
is final, grey for the phrase still being spoken, which a second copy of the
model re-decodes from scratch as fast as it can. It grows as tall as the
room above the cursor allows (or below it, where there is more room), then
scrolls. It never takes focus. If the
focused window does not take text (the desktop, a list, a button), or Windows
blocks the paste, Sotto shows the text with Copy and Close buttons instead;
that window does not take focus either, so Copy then Ctrl+V pastes where you
were.

## Data

Everything personal lives in `%LOCALAPPDATA%\Sotto`, never in the repo:

- `sotto.log`: startup and per-dictation timings.
- `dictionary.txt`: the vocabulary (see below).
- `history\history.jsonl` and `history\audio\`: every dictation, kept
  forever, with its text and its audio as Opus at 32 kbps (about 14 MB per
  hour of speech).
- `history\edits.jsonl`: what you did to each pasted dictation. After a
  paste Sotto reads the text box every 300 ms until your next dictation, the
  box empties or loses focus, or a minute passes, and records the dictation
  as you left it. Only that span is kept, never the rest of the box, and
  password fields are never read. Each edit's `kind` is `unchanged`,
  `restyled` (punctuation or capitals), `added` (typing around the
  dictation, none of its words changed), `corrected` (some words removed or
  replaced, at least half kept) or `rewritten`; only `corrected` is a sign
  of a recognition mistake.
- `wispr\`: everything `scripts/export-wispr-history.py` copies out of Wispr
  Flow (see below).

`%LOCALAPPDATA%\Sotto\dictionary.txt` is the vocabulary Sotto should get
right (personal, so not in the repo; Sotto runs without one), with the ways
Parakeet has misheard each term. Those mishearings are replaced in
everything Sotto shows and pastes (on 150 Wispr recordings, decoded
greedily, that cuts word disagreement from 3.1% to 2.7%), and the file is
reread when it changes, so an edit applies to the next dictation. Every term
is also a hotword: the final decode is a beam search that leans toward the
terms, which on 600 Wispr recordings got terms right 91.6% of the time
against 78.2% without, for about 25 ms more. Hotwords are read when Sotto
starts, so a new term reaches them after a restart. The history keeps the
recognizer's own text too, as `asrText`.

## How it works

One process, six threads:

- **UI thread**: the low-level keyboard hook, the tray icon, the state
  machine (`controller.cc`), the overlay and pasting. Windows silently
  removes a hook it judges slow, so raw keyboard input is watched too: key
  presses the hook stops seeing get it reinstalled, with a line in the log.
- **Focus thread**: at key-down, finds the caret through the Win32 caret or
  UI Automation, to place the overlay; at key-up, asks whether the focused
  element takes text, alongside the last decode so it costs no latency (a
  verdict not ready in time counts as "takes text"); after a paste, watches
  the text box for edits. For a reply, it also reads the selection at
  key-down and, at key-up, returns focus to the last text box, which it
  knows from UI Automation's focus events.
- **History thread**: encodes the audio and appends the history files, so a
  slow disk never holds up the UI thread.
- **Preview thread**: its own copy of the model, decoding the phrase still
  being spoken for the overlay, so the transcriber never waits for it.
- **Audio thread**: WASAPI capture at 16 kHz mono. The microphone stays open
  so the 300 ms before the key press is kept, and no time goes on opening the
  device. When the default microphone changes, capture moves to it at once.
- **Transcriber thread**: Silero VAD cuts the audio at each pause, or at the
  next brief dip once a phrase passes 6 s, and each segment is decoded as
  soon as it closes. When the key is released only the last segment is left,
  which takes about 120 ms on the CPU (median, against Wispr Flow's 520 ms
  end to end on the same clips). A short last phrase that decodes to a lone
  filler ("Okay.", "Mm.") after real speech is dropped: it is a breath or a
  key, picked up while a hands-free dictation waits for the pause or Enter,
  and the log says so.

Text goes in through the clipboard and Ctrl+V. The previous clipboard is put
back 300 ms later, unless something else was copied meanwhile, and
dictations are kept out of Win+V history.

## Wispr Flow data

```
uv run scripts/export-wispr-history.py
uv run scripts/compare-with-wispr.py --count 100
```

The export copies everything Wispr Flow keeps locally: every dictation with
its raw ASR text, formatted text, the text as later edited, the context Wispr
sent its LLM (the text around the cursor, open file names), and its
latencies; the audio of the last two weeks, which Wispr then deletes (so run
it regularly); the dictionary, snippets and settings. The comparison runs
`sotto-transcribe.exe` on a sample of those recordings and reports word
disagreement with Wispr's raw ASR and the decode latency.

## Next steps

1. An LLM cleanup stage through llama.cpp: fillers, self-corrections, lists.
   Cache the system prompt's KV state and use the transcript as the
   speculative draft.
2. Context: per-app prompts from the foreground process, and the text near
   the cursor through UI Automation, with a timeout.
3. Fine-tune a small cleanup model on the Wispr pairs (`asrText` to
   `formattedText`, and to `editedTextUnbounded` where the text was edited
   after pasting).

## Third-party licenses

The only third-party code in this repo is sherpa-onnx's C API header, under
the Apache License 2.0 ([third_party/sherpa-onnx/LICENSE](third_party/sherpa-onnx/LICENSE)).
Everything else is downloaded at build time or by `fetch-models.cmake`, and
comes with its own license:

- [sherpa-onnx](https://github.com/k2-fsa/sherpa-onnx) prebuilt libraries
  (Apache 2.0), which include [ONNX Runtime](https://github.com/microsoft/onnxruntime)
  (MIT).
- [Opus](https://opus-codec.org/) (BSD 3-clause).
- [GoogleTest](https://github.com/google/googletest) (BSD 3-clause), for
  tests only.
- [NVIDIA Parakeet TDT 0.6B v2](https://huggingface.co/nvidia/parakeet-tdt-0.6b-v2)
  (CC BY 4.0), in sherpa-onnx's int8 ONNX conversion.
- [Silero VAD](https://github.com/snakers4/silero-vad) (MIT).
