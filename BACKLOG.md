# Backlog

What Sotto should do next, roughly in order. Remove an item when it is done;
git has the history.

## Robustness (from the deep reviews)

- **Test the controller.** Hold, tap, hands-free, pause and their
  interactions have no tests, because the controller drives the microphone,
  clipboard and windows directly. Interfaces for those parts would let a
  test drive the state machine.
- **Paste off the UI thread.** Snapshotting the clipboard makes an app that
  copied with delayed rendering (Excel) produce every format synchronously,
  which can stall the UI thread, and with it every keystroke system-wide
  through the low-level hook, until Windows removes the hook.
- **Notice a removed keyboard hook.** Windows removes it silently after a
  timeout; Sotto then goes deaf with no sign.
- **Follow a change of default microphone** (IMMNotificationClient), instead
  of capturing from the old device until it fails.
- **Late focus verdict.** When the user pauses before releasing, the text is
  ready at once and the focus check is not, so the "Couldn't paste" window
  cannot appear. A hands-free dictation that ends at a pause always hits
  this: its last phrase is decoded before the pause is over, and every such
  paste so far logged "still inspecting". Consider waiting a few tens of
  milliseconds for it.
- **Unverified:** a web page with no input focused may count as a text field
  (its document offers a text pattern); the Win32 caret of an app that is not
  DPI-aware may map to the wrong place on a scaled display; restoring the
  clipboard may add a duplicate entry to Win+V history.
- **Typing to end a hands-free dictation can paste with Shift held.** The
  paste follows the typed key by up to about 100 ms, so Ctrl+V can arrive as
  Ctrl+Shift+V (Markdown preview in the VS Code editor). Wait for modifiers
  to be released before pasting.
- **Typing after a dictation at the end of a text box counts as editing
  it**, since nothing marks where the dictation ends.
- **Very short Opus recordings** (one 20 ms frame) decode to nothing in
  ffmpeg, though valid; real dictations are always long enough.

## Recognition

- **Replay Sotto's own history.** History audio is Opus now, and
  `sotto-transcribe` reads only WAV; give it Opus decoding (libopus is
  already built in) so new models can be measured on real Sotto dictations
  and their captured edits, not only on the Wispr export.
- **Long dictations' final latency.** A 15 s unbroken dictation takes 250 to
  320 ms from release to paste. Options: cut long phrases at their quietest
  moment (measure accuracy), or decode on the GPU with sherpa-onnx's CUDA
  build (contends with other apps for the GPU).
- **Hotword biasing** toward `dictionary.txt` terms, for mishearings that are
  real words ("juice" for JUCE). Needs `modified_beam_search`; measure the
  latency cost.
- **Check memory growth.** A long-running Sotto reached 1.2 GB against
  740 MB at startup; probably ONNX Runtime's arena, but confirm it levels off.

## Parked until wanted

- **Spoken formatting commands** ("new line", "bullet") as fixed rules.
- **LLM cleanup**, on demand from a second hotkey, through llama.cpp; later
  fine-tuned on the Wispr pairs and on captured edits.
- **A settings file** for the hotkey and the timings in `config.h`.
