#include "file_transcription.h"

#include <algorithm>
#include <cstdio>

#include "dictionary.h"
#include "speech_models.h"
#include "utterance_recognizer.h"
#include "wav_file.h"

namespace sotto {

namespace {

// WASAPI delivers 20 ms blocks; feeding the same size reproduces live timing
// of the VAD and the segment decodes.
constexpr auto kCaptureBlockSamples = size_t{kSampleRate / 50};

}  // namespace

int TranscribeFiles(const Config& config,
                    const std::vector<std::filesystem::path>& files) {
  const auto models = SpeechModels::Load(config);
  if (models == nullptr) {
    return 1;
  }
  auto recognizer = UtteranceRecognizer{config, *models};
  const auto dictionary = config.dictionary_file.empty()
                              ? Dictionary{}
                              : Dictionary::Load(config.dictionary_file);
  auto failures = 0;
  for (const auto& file : files) {
    const auto samples = ReadWav(file);
    if (!samples.has_value()) {
      ++failures;
      continue;
    }
    recognizer.Begin({});
    for (auto offset = size_t{0}; offset < samples->size();
         offset += kCaptureBlockSamples) {
      recognizer.Append(
          samples->data() + offset,
          std::min(kCaptureBlockSamples, samples->size() - offset));
    }
    const auto result = recognizer.Finish();
    const auto text = dictionary.Apply(result.raw_text);
    printf("%s\t%.2f s\t%d segments\tfinish %.0f ms\t%s\n",
           file.filename().string().c_str(),
           static_cast<double>(samples->size()) / kSampleRate,
           result.segment_count, result.finish_milliseconds, text.c_str());
    fflush(stdout);
  }
  return failures == 0 ? 0 : 1;
}

}  // namespace sotto
