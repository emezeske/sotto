#pragma once

#include <windows.h>

#include <atomic>
#include <functional>
#include <thread>
#include <vector>

struct IAudioCaptureClient;
struct IMMDeviceEnumerator;

namespace sotto {

// Captures the default microphone as 16 kHz mono float on its own thread.
// Windows converts from the device's own format. When the default changes
// (a headset plugged in, or chosen in Sound settings), capture moves to the
// new one at once.
class AudioCapture {
 public:
  // Called on the capture thread with each block, about every 20 ms.
  using SamplesCallback = std::function<void(const float* samples, size_t)>;

  explicit AudioCapture(SamplesCallback on_samples);
  ~AudioCapture();

  AudioCapture(const AudioCapture&) = delete;
  AudioCapture& operator=(const AudioCapture&) = delete;
  AudioCapture(AudioCapture&&) = delete;
  AudioCapture& operator=(AudioCapture&&) = delete;

  void Start();
  // Joins the capture thread, which wakes within one block.
  void Stop();
  // False once the capture thread has stopped, including after the device
  // went away or failed to open; Start() again to retry.
  [[nodiscard]] bool IsRunning() const { return running_; }

 private:
  enum class CaptureEnd { kStopped, kDefaultMicrophoneChanged, kFailed };

  void Run();
  CaptureEnd CaptureUntilStopped(IMMDeviceEnumerator* enumerator);
  bool DrainPackets(IAudioCaptureClient* capture_client);

  const SamplesCallback on_samples_;
  HANDLE stop_event_;
  // Set from a Windows thread when the default microphone changes.
  HANDLE default_changed_event_;
  std::atomic<bool> running_ = false;
  std::vector<float> silence_;

  // Declared last: members are destroyed in reverse order, and the capture
  // thread uses every member above until Stop() has joined it.
  std::thread thread_;
};

}  // namespace sotto
