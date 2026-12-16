#include "audio_capture.h"

#include <audioclient.h>
#include <avrt.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <array>

#include "config.h"
#include "log.h"

using Microsoft::WRL::ComPtr;

namespace sotto {

namespace {

// 20 ms, in REFERENCE_TIME's 100 ns units.
constexpr auto kBufferDuration = REFERENCE_TIME{20} * 10000;
constexpr auto kStalledDeviceTimeoutMilliseconds = DWORD{2000};

WAVEFORMATEXTENSIBLE MakeCaptureFormat() {
  auto format = WAVEFORMATEXTENSIBLE{};
  format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
  format.Format.nChannels = 1;
  format.Format.nSamplesPerSec = kSampleRate;
  format.Format.wBitsPerSample = 32;
  format.Format.nBlockAlign = sizeof(float);
  format.Format.nAvgBytesPerSec = kSampleRate * sizeof(float);
  format.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
  format.Samples.wValidBitsPerSample = 32;
  format.dwChannelMask = SPEAKER_FRONT_CENTER;
  format.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
  return format;
}

}  // namespace

AudioCapture::AudioCapture(SamplesCallback on_samples)
    : on_samples_(std::move(on_samples)),
      stop_event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {
  if (stop_event_ == nullptr) {
    Log("Audio: creating the stop event failed (error {})", GetLastError());
  }
}

AudioCapture::~AudioCapture() {
  Stop();
  if (stop_event_ != nullptr) {
    CloseHandle(stop_event_);
  }
}

void AudioCapture::Start() {
  if (running_ || stop_event_ == nullptr) {
    return;
  }
  if (thread_.joinable()) {
    thread_.join();
  }
  ResetEvent(stop_event_);
  running_ = true;
  thread_ = std::thread([this] { Run(); });
}

void AudioCapture::Stop() {
  if (!thread_.joinable()) {
    return;
  }
  SetEvent(stop_event_);
  thread_.join();
}

void AudioCapture::Run() {
  const auto com_result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  auto task_index = DWORD{0};
  // MMCSS keeps a busy CPU from starving the capture thread into dropouts.
  const auto mmcss_task = AvSetMmThreadCharacteristicsW(L"Audio", &task_index);
  CaptureUntilStopped();
  if (mmcss_task != nullptr) {
    AvRevertMmThreadCharacteristics(mmcss_task);
  }
  if (SUCCEEDED(com_result)) {
    CoUninitialize();
  }
  running_ = false;
}

void AudioCapture::CaptureUntilStopped() {
  auto enumerator = ComPtr<IMMDeviceEnumerator>{};
  auto result = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
                                 CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
  if (FAILED(result)) {
    Log("Audio: creating the device enumerator failed ({})",
        HresultString(result));
    return;
  }
  auto device = ComPtr<IMMDevice>{};
  result = enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, &device);
  if (FAILED(result)) {
    Log("Audio: there is no default microphone ({})", HresultString(result));
    return;
  }
  auto client = ComPtr<IAudioClient>{};
  result = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                            reinterpret_cast<void**>(client.GetAddressOf()));
  if (FAILED(result)) {
    Log("Audio: activating the microphone failed ({})", HresultString(result));
    return;
  }

  auto format = MakeCaptureFormat();
  result = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                              AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                  AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                  AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                              kBufferDuration, 0, &format.Format, nullptr);
  if (FAILED(result)) {
    Log("Audio: opening the microphone at 16 kHz mono failed ({})",
        HresultString(result));
    return;
  }

  const auto audio_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (audio_event == nullptr) {
    Log("Audio: creating the audio event failed (error {})", GetLastError());
    return;
  }
  auto capture_client = ComPtr<IAudioCaptureClient>{};
  result = client->SetEventHandle(audio_event);
  if (SUCCEEDED(result)) {
    result = client->GetService(IID_PPV_ARGS(&capture_client));
  }
  if (SUCCEEDED(result)) {
    result = client->Start();
  }
  if (FAILED(result)) {
    Log("Audio: starting the capture stream failed ({})",
        HresultString(result));
    CloseHandle(audio_event);
    return;
  }
  Log("Audio: capturing from the default microphone");

  const auto wait_handles = std::array<HANDLE, 2>{stop_event_, audio_event};
  for (;;) {
    const auto wait = WaitForMultipleObjects(
        static_cast<DWORD>(wait_handles.size()), wait_handles.data(), FALSE,
        kStalledDeviceTimeoutMilliseconds);
    if (wait == WAIT_OBJECT_0) {
      break;
    }
    if (wait == WAIT_TIMEOUT) {
      Log("Audio: the microphone has sent nothing for {} ms",
          kStalledDeviceTimeoutMilliseconds);
      continue;
    }
    if (wait != WAIT_OBJECT_0 + 1) {
      Log("Audio: waiting for the microphone failed (error {})",
          GetLastError());
      break;
    }
    if (!DrainPackets(capture_client.Get())) {
      break;
    }
  }
  client->Stop();
  CloseHandle(audio_event);
}

bool AudioCapture::DrainPackets(IAudioCaptureClient* capture_client) {
  for (;;) {
    auto packet_frames = UINT32{0};
    auto result = capture_client->GetNextPacketSize(&packet_frames);
    if (FAILED(result)) {
      Log("Audio: lost the microphone ({})", HresultString(result));
      return false;
    }
    if (packet_frames == 0) {
      return true;
    }
    BYTE* data = nullptr;
    auto frames = UINT32{0};
    auto flags = DWORD{0};
    result =
        capture_client->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
    if (FAILED(result)) {
      Log("Audio: reading the microphone failed ({})", HresultString(result));
      return false;
    }
    if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0) {
      silence_.assign(frames, 0.0F);
      on_samples_(silence_.data(), frames);
    } else {
      on_samples_(reinterpret_cast<const float*>(data), frames);
    }
    result = capture_client->ReleaseBuffer(frames);
    if (FAILED(result)) {
      Log("Audio: releasing a capture buffer failed ({})",
          HresultString(result));
      return false;
    }
  }
}

}  // namespace sotto
