#include "audio_capture.h"

#include <audioclient.h>
#include <avrt.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <array>
#include <string>

#include "config.h"
#include "log.h"
#include "text_encoding.h"

using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;

namespace sotto {

namespace {

// 20 ms, in REFERENCE_TIME's 100 ns units.
constexpr auto kBufferDuration = REFERENCE_TIME{20} * 10000;
constexpr auto kStalledDeviceTimeoutMilliseconds = DWORD{2000};
// A microphone that is unplugged or switched off fails before Windows
// announces the new default; this long is waited for that announcement.
constexpr auto kNewDefaultWaitMilliseconds = DWORD{1000};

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

// PKEY_Device_FriendlyName, from functiondiscoverykeys_devpkey.h, which
// needs headers that WIN32_LEAN_AND_MEAN leaves out.
constexpr auto kFriendlyNameKey =
    PROPERTYKEY{{0xa45c254e,
                 0xdf1c,
                 0x4efd,
                 {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}},
                14};

std::string FriendlyName(IMMDevice* device) {
  auto properties = ComPtr<IPropertyStore>{};
  if (FAILED(device->OpenPropertyStore(STGM_READ, &properties))) {
    return "unnamed";
  }
  auto value = PROPVARIANT{};
  PropVariantInit(&value);
  auto name = std::string{"unnamed"};
  if (SUCCEEDED(properties->GetValue(kFriendlyNameKey, &value)) &&
      value.vt == VT_LPWSTR && value.pwszVal != nullptr) {
    name = Narrow(value.pwszVal);
  }
  PropVariantClear(&value);
  return name;
}

// Called on a Windows thread, so it only signals the capture thread.
class DefaultMicrophoneListener
    : public RuntimeClass<RuntimeClassFlags<ClassicCom>,
                          IMMNotificationClient> {
 public:
  explicit DefaultMicrophoneListener(HANDLE changed) : changed_(changed) {}

  STDMETHODIMP OnDefaultDeviceChanged(EDataFlow flow,
                                      ERole role,
                                      LPCWSTR /*device_id*/) override {
    // The console role is the one opened below.
    if (flow == eCapture && role == eConsole) {
      SetEvent(changed_);
    }
    return S_OK;
  }
  STDMETHODIMP OnDeviceStateChanged(LPCWSTR /*device_id*/,
                                    DWORD /*state*/) override {
    return S_OK;
  }
  STDMETHODIMP OnDeviceAdded(LPCWSTR /*device_id*/) override { return S_OK; }
  STDMETHODIMP OnDeviceRemoved(LPCWSTR /*device_id*/) override { return S_OK; }
  STDMETHODIMP OnPropertyValueChanged(LPCWSTR /*device_id*/,
                                      const PROPERTYKEY /*key*/) override {
    return S_OK;
  }

 private:
  HANDLE changed_;
};

}  // namespace

AudioCapture::AudioCapture(SamplesCallback on_samples)
    : on_samples_(std::move(on_samples)),
      stop_event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
      default_changed_event_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
  if (stop_event_ == nullptr || default_changed_event_ == nullptr) {
    Log("Audio: creating an event failed (error {})", GetLastError());
  }
}

AudioCapture::~AudioCapture() {
  Stop();
  if (stop_event_ != nullptr) {
    CloseHandle(stop_event_);
  }
  if (default_changed_event_ != nullptr) {
    CloseHandle(default_changed_event_);
  }
}

void AudioCapture::Start() {
  if (running_ || stop_event_ == nullptr || default_changed_event_ == nullptr) {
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
  // Scoped so every COM object is released before CoUninitialize.
  {
    auto enumerator = ComPtr<IMMDeviceEnumerator>{};
    const auto result = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
                                         CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
    if (FAILED(result)) {
      Log("Audio: creating the device enumerator failed ({})",
          HresultString(result));
    } else {
      const auto listener = Microsoft::WRL::Make<DefaultMicrophoneListener>(
          default_changed_event_);
      const auto registered =
          listener != nullptr &&
          SUCCEEDED(
              enumerator->RegisterEndpointNotificationCallback(listener.Get()));
      if (!registered) {
        Log("Audio: watching for a new default microphone failed");
      }
      for (;;) {
        const auto end = CaptureUntilStopped(enumerator.Get());
        if (end == CaptureEnd::kDefaultMicrophoneChanged) {
          Log("Audio: the default microphone changed");
          continue;
        }
        if (end == CaptureEnd::kFailed && registered) {
          const auto waits =
              std::array<HANDLE, 2>{stop_event_, default_changed_event_};
          const auto wait = WaitForMultipleObjects(
              static_cast<DWORD>(waits.size()), waits.data(), FALSE,
              kNewDefaultWaitMilliseconds);
          if (wait == WAIT_OBJECT_0 + 1) {
            Log("Audio: the microphone went away; moving to the new default");
            continue;
          }
        }
        break;
      }
      if (registered) {
        enumerator->UnregisterEndpointNotificationCallback(listener.Get());
      }
    }
  }
  if (mmcss_task != nullptr) {
    AvRevertMmThreadCharacteristics(mmcss_task);
  }
  if (SUCCEEDED(com_result)) {
    CoUninitialize();
  }
  running_ = false;
}

AudioCapture::CaptureEnd AudioCapture::CaptureUntilStopped(
    IMMDeviceEnumerator* enumerator) {
  // A change from here on reopens; any before is about to be opened.
  ResetEvent(default_changed_event_);
  auto device = ComPtr<IMMDevice>{};
  auto result =
      enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, &device);
  if (FAILED(result)) {
    Log("Audio: there is no default microphone ({})", HresultString(result));
    return CaptureEnd::kFailed;
  }
  auto client = ComPtr<IAudioClient>{};
  result = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                            reinterpret_cast<void**>(client.GetAddressOf()));
  if (FAILED(result)) {
    Log("Audio: activating the microphone failed ({})", HresultString(result));
    return CaptureEnd::kFailed;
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
    return CaptureEnd::kFailed;
  }

  const auto audio_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (audio_event == nullptr) {
    Log("Audio: creating the audio event failed (error {})", GetLastError());
    return CaptureEnd::kFailed;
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
    return CaptureEnd::kFailed;
  }
  Log("Audio: capturing from {}", FriendlyName(device.Get()));

  const auto wait_handles =
      std::array<HANDLE, 3>{stop_event_, audio_event, default_changed_event_};
  auto end = CaptureEnd::kFailed;
  for (;;) {
    const auto wait = WaitForMultipleObjects(
        static_cast<DWORD>(wait_handles.size()), wait_handles.data(), FALSE,
        kStalledDeviceTimeoutMilliseconds);
    if (wait == WAIT_OBJECT_0) {
      end = CaptureEnd::kStopped;
      break;
    }
    if (wait == WAIT_OBJECT_0 + 2) {
      end = CaptureEnd::kDefaultMicrophoneChanged;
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
  return end;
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
