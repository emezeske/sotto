# Backlog

What Sotto should do next, in order: what the user feels first, then what
only matters behind the scenes. Remove an item when it is done; git has the
history.

## Usability

- **Cut long phrases shorter.** What is decoded at key-up is the phrase
  still being spoken, which the VAD lets run to 20 s; with 8 threads a 12 s+
  phrase takes a median of 250 to 350 ms (about 550 ms at worst). Cutting
  phrases at their quietest moment once they pass about 8 s should bring
  that near the 5 to 12 s figure, about 175 ms; measure accuracy on the
  Wispr recordings first, since a cut can split a word. Sotto stays on the
  CPU: the GPU (fp32, with `cudnn_conv1d_pad_to_nc1d=1`) was faster but
  held 7.4 GB of GPU memory.
- **Pause the preview at key-up**, if it turns out to compete with the final
  decode for cores.
- **Follow a change of default microphone** (IMMNotificationClient), instead
  of capturing from the old device until it fails.
- **Notice a removed keyboard hook.** Windows removes it silently after a
  timeout; Sotto then goes deaf with no sign.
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
