# Backlog

What Sotto should do next, in order: what the user feels first, then what
only matters behind the scenes. Remove an item when it is done; git has the
history.

## Usability

- **Long dictations' final latency.** A 15 s unbroken dictation takes 250 to
  400 ms from release to paste on the CPU. Measured on 60 Wispr recordings,
  the fp16 model on the GPU (sherpa-onnx's CUDA 13 build) finishes 12 s+
  dictations in about 130 ms against 400 ms, with the same text (10 words
  of 1,613 differ). Two problems stop it: each new input length pays about
  75 ms of one-time setup (padding to whole seconds and warming those
  lengths up fixes that), and the fp16 model crashes the process on some
  inputs (faint noise at some lengths; one real 60 s recording that the CPU
  decodes fine), probably fp16 overflow. Next: an fp32 export of the model
  on the GPU, or cutting long phrases at their quietest moment on the CPU.
  The experiment is in `tmp/gpu/` (`experiment.patch`, `bench/`).
- **Follow a change of default microphone** (IMMNotificationClient), instead
  of capturing from the old device until it fails.
- **Notice a removed keyboard hook.** Windows removes it silently after a
  timeout; Sotto then goes deaf with no sign.
- **Hotword biasing** toward `dictionary.txt` terms, for mishearings that are
  real words ("juice" for JUCE). Needs `modified_beam_search`; measure the
  latency cost.
- **Paste off the UI thread.** Snapshotting the clipboard makes an app that
  copied with delayed rendering (Excel) produce every format synchronously,
  which can stall the UI thread, and with it every keystroke system-wide
  through the low-level hook, until Windows removes the hook.
- **Unverified:** a web page with no input focused may count as a text field
  (its document offers a text pattern); the Win32 caret of an app that is not
  DPI-aware may map to the wrong place on a scaled display; restoring the
  clipboard may add a duplicate entry to Win+V history.

## Behind the scenes

- **Check memory growth.** A long-running Sotto reached 1.2 GB against
  740 MB at startup; probably ONNX Runtime's arena, but confirm it levels off.
- **Replay Sotto's own history.** History audio is Opus now, and
  `sotto-transcribe` reads only WAV; give it Opus decoding (libopus is
  already built in) so new models can be measured on real Sotto dictations
  and their captured edits, not only on the Wispr export.
- **Very short Opus recordings** (one 20 ms frame) decode to nothing in
  ffmpeg, though valid; real dictations are always long enough.
- **Test the controller.** Low priority: daily use finds what breaks. Hold,
  tap, hands-free, pause and their interactions have no tests, because the
  controller drives the microphone, clipboard and windows directly.
  Interfaces for those parts would let a test drive the state machine.

## Parked until wanted

- **Spoken formatting commands** ("new line", "bullet") as fixed rules.
- **LLM cleanup**, on demand from a second hotkey, through llama.cpp; later
  fine-tuned on the Wispr pairs and on captured edits.
- **A settings file** for the hotkey and the timings in `config.h`.
