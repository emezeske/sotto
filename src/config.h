#pragma once

#include <windows.h>

#include <filesystem>
#include <string>

namespace sotto {

constexpr auto kSampleRate = 16000;

struct Config {
  std::filesystem::path models_directory;
  // A model to run instead of models_directory's Parakeet, for evaluating
  // others with sotto-transcribe: any NeMo transducer exported by
  // sherpa-onnx in int8 (encoder, decoder and joiner .int8.onnx, and
  // tokens.txt), such as another Parakeet release or a fine-tune.
  std::filesystem::path asr_model_directory;
  // The vocabulary and its mishearings, %LOCALAPPDATA%\Sotto\dictionary.txt;
  // reread when it changes. Without it, Sotto runs without replacements or
  // hotwords.
  std::filesystem::path dictionary_file;
  // %LOCALAPPDATA%\Sotto: the log and the dictation history.
  std::filesystem::path data_directory;

  // Hold to dictate. Any other key pressed while it is held cancels, so
  // chords with it still work.
  UINT hotkey_virtual_key = VK_RCONTROL;
  // The same, but the text selected where the dictation starts is pasted
  // first, as a quote, for replying to it.
  UINT reply_hotkey_virtual_key = VK_RWIN;
  // A shorter press is a tap, which starts a hands-free dictation.
  int minimum_hold_milliseconds = 250;
  // A hands-free dictation ends when speech has stopped for this long,
  // counted from where the VAD decides speech ended, which itself takes
  // vad_minimum_silence_seconds of silence: about 1.5 s in all, chosen by
  // feel.
  int hands_free_pause_milliseconds = 1250;
  // And is cancelled if no speech comes within this long of the tap.
  int hands_free_no_speech_milliseconds = 5000;
  // And always ends after this long: music or a television can keep the VAD
  // hearing speech indefinitely.
  int hands_free_maximum_minutes = 10;
  // A second tap of the same hotkey this soon after the first press makes a
  // hands-free dictation listen until a key ends it, through any pause. The
  // single tap is not delayed to wait for it: the dictation is already
  // running, and the second tap changes how it ends. Windows' default
  // double-click time.
  int double_tap_milliseconds = 500;
  // A double-tap dictation that runs this long was forgotten, left hearing a
  // television or music, so it is cancelled rather than pasted. 30 minutes
  // of audio is about 115 MB held by the recognizer.
  int until_told_maximum_minutes = 30;

  // An open microphone keeps the audio from just before the key press (the
  // pre-roll) and skips the 50 to 150 ms it takes to open the device, but
  // Windows shows the microphone as in use the whole time.
  bool keep_microphone_open = true;
  int preroll_milliseconds = 300;

  std::string asr_provider = "cpu";
  // Dictating is the most important thing the machine is doing, so it gets
  // half of the 16 cores. Decoding Wispr Flow recordings of 12 s or more
  // whole, in two separate runs, 8 threads finished in a median of 250 to
  // 350 ms against 320 to 490 ms with 4; 12 was no better and 16 was worse.
  int asr_threads = 8;
  // "modified_beam_search" keeps max_active_paths hypotheses and is biased
  // toward dictionary_file's terms, each word piece of a term boosted by
  // hotwords_score; "greedy_search" is unbiased. Measured on 600 Wispr Flow
  // recordings, 300 of them with a dictionary term: terms came out right
  // 91.6% of the time against 78.2% greedy, with the dictionary's
  // replacements on in both, for about 25 ms more from key-up to text
  // (median 118 against 92 ms; about 50 to 70 ms at the 90th percentile).
  // Elsewhere the text is about as close to Wispr's as greedy's (3.24%
  // against 3.46% of words differ on those 600; 3.0% against 2.7% on
  // compare-with-wispr's 150), differing mostly in spellings like "up front"
  // for "upfront". A score of 2 starts putting terms where they were not
  // said; 3 and up wreck the text.
  std::string decoding_method = "modified_beam_search";
  int max_active_paths = 4;
  float hotwords_score = 1.5F;
  // The preview decoder's own model copy, which decodes the phrase still
  // being spoken; fewer threads leave room for the final decode at key-up.
  int preview_threads = 4;
  // Shorter stretches of speech since the last pause are not previewed.
  int preview_minimum_milliseconds = 300;

  float vad_threshold = 0.5F;
  // Measured on Wispr Flow recordings: accuracy is flat from 0.4 s down to
  // 0.25 s and worsens below, while shorter pauses close phrases sooner.
  float vad_minimum_silence_seconds = 0.25F;
  // A phrase longer than this ends at the next brief dip in speech (0.1 s
  // below a 0.9 speech probability, sherpa-onnx's rule) rather than waiting
  // for a real pause. What is still undecoded at key-up is at most one
  // phrase, so this bounds the wait for the text. Measured on Wispr Flow
  // recordings of 12 s or more: 6 s against 20 s brought the median from
  // 243 to 290 ms down to 125 to 133 ms (the slowest from about 500 to
  // 290 ms), with no loss of accuracy, even on speech with no pauses.
  float vad_maximum_speech_seconds = 6.0F;
  // Audio kept on each side of a VAD segment, so word onsets and tails are
  // not clipped.
  int segment_padding_milliseconds = 150;

  bool append_trailing_space = true;
};

// The defaults, with the models directory overridable by SOTTO_MODELS_DIR.
// Creates the data directory.
[[nodiscard]] Config LoadConfig();

}  // namespace sotto
