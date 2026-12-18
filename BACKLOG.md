# Backlog

What Sotto should do next, in order: what the user feels first, then what
only matters behind the scenes. Remove an item when it is done; git has the
history.

## Usability

- **Pause the preview at key-up**, if it turns out to compete with the final
  decode for cores.
- **Unverified:** a web page with no input focused may count as a text field
  (its document offers a text pattern); the Win32 caret of an app that is not
  DPI-aware may map to the wrong place on a scaled display; restoring the
  clipboard may add a duplicate entry to Win+V history.

## Ideas

[Deck integration](DECK.md) covers stable destinations, microphone controls,
cross-pane replies, preview placement, project terminology, correction
suggestions and recovery. Native Claude and Codex drafts support dictation.
The items below include the broader use of these ideas in other apps.

- **Attach other context by key.** Like the right Windows key's reply, a key that adds
  the focused file's path, or a screenshot of the active window: Claude
  Code accepts pasted images, so "why does this look wrong?" with a
  screenshot becomes one keystroke.
- **Vocabulary from the project in focus.** When the focused window is VS
  Code on a repo, add its file names, symbols and commands as temporary
  hotwords, so code names come out right instead of being typed by hand.
- **Spoken file paths and code names.** "source slash speech slash
  models dot rs" becomes `src/speech/models.rs`, "camel case on paste wait
  timer" becomes `OnPasteWaitTimer`, matched against the repo's real files
  so nothing is invented.
- **Voice shortcuts.** "slash polish" types `/polish`, "deep review" types
  `/deep-review`; carry over the Wispr snippets in the export
  (`wispr\snippets.json`).
- **Dictionary suggestions from corrections.** Edits captured as
  `corrected` show repeated fixes ("silly row" to "Silero", three
  times); list them now and then for one-click addition to
  `dictionary.txt`.
- **More ground truth.** Now and then, a short review page on Sotto's own
  recordings, like the one behind `%LOCALAPPDATA%\Sotto\eval\reference.jsonl`,
  so evaluations can score against verified text and, in time, a fine-tune
  of Parakeet on this voice and vocabulary becomes possible.
- **"Scratch that".** A voice command or key that removes the last paste in
  one go, since Ctrl+Z does not do that reliably in every app.

## Behind the scenes

- **Check memory growth.** A long-running Sotto reached 1.2 GB against
  740 MB at startup; probably ONNX Runtime's arena, but confirm it levels off.
- **Replay Sotto's own history.** History audio is Opus now, and
  `sotto-transcribe` reads only WAV; give it Opus decoding (libopus is
  already built in) so new models can be measured on real Sotto dictations
  and their captured edits, not only on the Wispr export.
- **Very short Opus recordings** (one 20 ms frame) decode to nothing in
  ffmpeg, though valid; real dictations are always long enough.
- **Native macOS and Linux adapters.** Start with the portable core and
  offline recognition tests. See [Rust architecture](RUST.md) for desktop
  boundaries, rollout order and the compatibility checks.

## Parked until wanted

- **Spoken formatting commands** ("new line", "bullet") as fixed rules.
- **LLM cleanup**, on demand from a second hotkey, through llama.cpp; later
  fine-tuned on the Wispr pairs and on captured edits.
- **A settings file** for hotkeys, gesture timing and speech pauses.
