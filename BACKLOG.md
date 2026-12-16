# Backlog

What Sotto should do next, in order: what the user feels first, then what
only matters behind the scenes. Remove an item when it is done; git has the
history.

## Usability

- **Pause the preview at key-up**, if it turns out to compete with the final
  decode for cores.
- **Hotword biasing** toward `dictionary.txt` terms, for mishearings that are
  real words ("juice" for JUCE). Needs `modified_beam_search`; measure the
  latency cost.
- **Unverified:** a web page with no input focused may count as a text field
  (its document offers a text pattern); the Win32 caret of an app that is not
  DPI-aware may map to the wrong place on a scaled display; restoring the
  clipboard may add a duplicate entry to Win+V history.

## Behind the scenes

- **Paste off the UI thread.** Not seen in use so far. Snapshotting the
  clipboard makes an app that copied with delayed rendering (Excel, Remote
  Desktop) produce every format synchronously, which can stall the UI
  thread, and with it every keystroke system-wide through the low-level
  hook, until Windows removes the hook.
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
