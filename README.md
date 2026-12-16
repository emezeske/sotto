# Sotto

Local push-to-talk dictation for Windows. Hold Right Ctrl, speak, release:
the text is pasted into the focused app. Speech recognition runs on this
machine (NVIDIA Parakeet TDT 0.6B v2 through sherpa-onnx), so nothing leaves
it and there is no network round trip.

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
exe) grey when idle, red while listening, amber while transcribing, and
purple if it failed to start. Clicking it lists the last ten dictations; one
more click copies one. Its menu also turns "Start at login" on and off.
`sotto.exe --console` also prints the log to a console window.

Pressing any other key while holding Right Ctrl cancels, so Right Ctrl
shortcuts still work. A tap shorter than 250 ms is ignored. Pressing Right
Ctrl while the last dictation is still being transcribed starts the next
one as soon as that is pasted.

While you speak, a strip just above the text cursor (or at the bottom of the
screen, if the cursor cannot be found) shows the text so far: white for what
is final, grey for the phrase still being spoken, which a second copy of the
model re-decodes from scratch as fast as it can. It never takes focus. If the
focused window does not take text (the desktop, a list, a button), or Windows
blocks the paste, Sotto shows the text with Copy and Close buttons instead;
that window does not take focus either, so Copy then Ctrl+V pastes where you
were.

## Data

Everything personal lives in `%LOCALAPPDATA%\Sotto`, never in the repo:

- `sotto.log`: startup and per-dictation timings.
- `history\history.jsonl` and `history\audio\`: every dictation, with its
  text and audio.
- `wispr\`: everything `scripts/export-wispr-history.py` copies out of Wispr
  Flow (see below).

`dictionary.txt` in the repo is the vocabulary Sotto should get right, with
the ways Parakeet has misheard each term. Those mishearings are replaced in
everything Sotto shows and pastes (on 150 Wispr recordings that cuts word
disagreement from 3.1% to 2.7%), and the file is reread when it changes, so
an edit applies to the next dictation. The history keeps the recognizer's
own text too, as `asrText`.

## How it works

One process, five threads:

- **UI thread**: the low-level keyboard hook, the tray icon, the state
  machine (`controller.cc`), the overlay and pasting.
- **Focus thread**: at key-down, finds the caret through the Win32 caret or
  UI Automation, to place the overlay; at key-up, asks whether the focused
  element takes text, alongside the last decode so it costs no latency. A
  verdict not ready in time counts as "takes text".
- **Preview thread**: its own copy of the model, decoding the phrase still
  being spoken for the overlay, so the transcriber never waits for it.
- **Audio thread**: WASAPI capture at 16 kHz mono. The microphone stays open
  so the 300 ms before the key press is kept, and no time goes on opening the
  device.
- **Transcriber thread**: Silero VAD cuts the audio at each pause, and each
  segment is decoded as soon as it closes. When the key is released only the
  last segment is left, which takes about 90 ms on the CPU (median, against
  Wispr Flow's 520 ms end to end on the same clips).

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

1. Bias recognition toward the `dictionary.txt` terms, for the mishearings
   that are real words ("juice" for JUCE): sherpa-onnx hotwords need
   `modified_beam_search`; measure the latency cost.
2. An LLM cleanup stage through llama.cpp: fillers, self-corrections, lists.
   Cache the system prompt's KV state and use the transcript as the
   speculative draft.
3. Context: per-app prompts from the foreground process, and the text near
   the cursor through UI Automation, with a timeout.
4. Fine-tune a small cleanup model on the Wispr pairs (`asrText` to
   `formattedText`, and to `editedTextUnbounded` where the text was edited
   after pasting).
