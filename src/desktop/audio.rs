use super::{Event, Events};
use crate::{SAMPLE_RATE, speech::live::Command, worker::Worker};
use anyhow::{Context, Result, bail};
use crossbeam_channel::{Receiver, Sender, unbounded};
use std::{
    os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle},
    sync::Arc,
};
use windows::{
    Win32::{
        Foundation::*,
        Media::{
            Audio::*,
            KernelStreaming::{SPEAKER_FRONT_CENTER, WAVE_FORMAT_EXTENSIBLE},
            Multimedia::KSDATAFORMAT_SUBTYPE_IEEE_FLOAT,
        },
        System::{Com::*, Threading::*},
    },
    core::{PCWSTR, implement, w},
};

#[derive(Clone)]
struct Signal(Arc<OwnedHandle>);
impl Signal {
    fn new() -> Result<Self> {
        // SAFETY: Take ownership exactly once after successful creation.
        unsafe {
            let event = CreateEventW(None, false, false, None)?;
            Ok(Self(Arc::new(OwnedHandle::from_raw_handle(event.0))))
        }
    }
    fn handle(&self) -> HANDLE {
        HANDLE(self.0.as_raw_handle())
    }
    fn set(&self) -> windows::core::Result<()> {
        // SAFETY: Arc keeps the kernel event open through the call.
        unsafe { SetEvent(self.handle()) }
    }
}

#[implement(IMMNotificationClient)]
struct Changes(Signal);

impl IMMNotificationClient_Impl for Changes_Impl {
    fn OnDefaultDeviceChanged(
        &self,
        flow: EDataFlow,
        role: ERole,
        _: &PCWSTR,
    ) -> windows::core::Result<()> {
        // Windows owns this callback thread. Signal only the endpoint we use.
        if flow == eCapture && role == eConsole {
            self.0.set()?;
        }
        Ok(())
    }
    fn OnDeviceStateChanged(&self, _: &PCWSTR, _: DEVICE_STATE) -> windows::core::Result<()> {
        Ok(())
    }
    fn OnDeviceAdded(&self, _: &PCWSTR) -> windows::core::Result<()> {
        Ok(())
    }
    fn OnDeviceRemoved(&self, _: &PCWSTR) -> windows::core::Result<()> {
        Ok(())
    }
    fn OnPropertyValueChanged(&self, _: &PCWSTR, _: &PROPERTYKEY) -> windows::core::Result<()> {
        Ok(())
    }
}

pub struct Capture {
    request: Sender<bool>,
    wake: Signal,
    _worker: Worker,
}
impl Capture {
    pub fn new(commands: Sender<Command>, events: Events) -> Result<Self> {
        let (request, requests) = unbounded();
        let wake = Signal::new()?;
        let control = wake.clone();
        let worker = Worker::spawn("Capture", move || {
            if let Err(error) = run(requests, control, commands, &events) {
                crate::log!("Audio: {error:#}");
                events.send(Event::Audio(false));
            }
        })?;
        Ok(Self {
            request,
            wake,
            _worker: worker,
        })
    }
    pub fn enable(&self, enabled: bool) -> Result<()> {
        self.request.send(enabled).context("Audio worker stopped")?;
        self.wake.set()?;
        Ok(())
    }
}
impl Drop for Capture {
    fn drop(&mut self) {
        if let Err(error) = self.enable(false) {
            crate::log!("Stopping capture: {error:#}");
        }
    }
}

fn run(
    requests: Receiver<bool>,
    control: Signal,
    commands: Sender<Command>,
    events: &Events,
) -> Result<()> {
    // SAFETY: Dedicated MTA thread. All endpoint objects are released by
    // capture_loop before the matching uninitialization.
    unsafe {
        CoInitializeEx(None, COINIT_MULTITHREADED).ok()?;
        // MMCSS keeps a busy CPU from starving the microphone.
        let priority = AvSetMmThreadCharacteristicsW(w!("Audio"), &mut 0);
        let result = capture_loop(requests, control, commands, events);
        if let Err(error) = priority.and_then(|task| AvRevertMmThreadCharacteristics(task)) {
            crate::log!("Audio thread priority: {error}");
        }
        CoUninitialize();
        result
    }
}

fn capture_loop(
    requests: Receiver<bool>,
    control: Signal,
    commands: Sender<Command>,
    events: &Events,
) -> Result<()> {
    let changed = Signal::new()?;
    let listener: IMMNotificationClient = Changes(changed.clone()).into();
    // SAFETY: MTA initialized by run. Listener and its signal live through
    // registration, all open clients and unregistration.
    let devices: IMMDeviceEnumerator = unsafe {
        let devices: IMMDeviceEnumerator = CoCreateInstance(&MMDeviceEnumerator, None, CLSCTX_ALL)?;
        devices.RegisterEndpointNotificationCallback(&listener)?;
        devices
    };
    let mut enabled = false;
    let result = (|| -> Result<()> {
        loop {
            if !enabled {
                match requests.recv() {
                    Ok(true) => enabled = true,
                    Ok(false) => continue,
                    Err(_) => return Ok(()),
                }
            }
            // SAFETY: Clear notifications preceding this open. A change
            // during activation must still cause another open.
            unsafe {
                ResetEvent(changed.handle())?;
                ResetEvent(control.handle())?;
            }
            for requested in requests.try_iter() {
                enabled = requested;
            }
            if !enabled {
                continue;
            }
            let waits = [control.handle(), changed.handle()];
            match stream(&devices, waits, &commands, events) {
                Ok(0) => {}
                Ok(_) => crate::log!("Audio: the default microphone changed"),
                Err(error) => {
                    crate::log!("Audio: {error:#}");
                    // The old device may disappear before Windows announces
                    // its replacement. Allow that change a second to arrive.
                    // SAFETY: Both handles live on this thread.
                    match unsafe { WaitForMultipleObjects(&waits, false, 1000) } {
                        WAIT_OBJECT_0 => {}
                        WAIT_EVENT(1) => continue,
                        WAIT_TIMEOUT => {
                            events.send(Event::Audio(false));
                            // Keep listening for reconnection after failure.
                            loop {
                                // SAFETY: Both signal owners remain in scope.
                                match unsafe { WaitForMultipleObjects(&waits, false, 2000) } {
                                    WAIT_OBJECT_0 | WAIT_EVENT(1) => break,
                                    WAIT_TIMEOUT => continue,
                                    _ => return Err(windows::core::Error::from_thread().into()),
                                }
                            }
                        }
                        _ => return Err(windows::core::Error::from_thread().into()),
                    }
                }
            }
            commands
                .try_send(Command::ClearPreroll)
                .map_err(|e| anyhow::anyhow!("Clearing pre-roll: {e}"))?;
        }
    })();
    // SAFETY: Paired with successful registration of this exact listener.
    unsafe {
        devices.UnregisterEndpointNotificationCallback(&listener)?;
    }
    result
}

fn format() -> WAVEFORMATEXTENSIBLE {
    WAVEFORMATEXTENSIBLE {
        Format: WAVEFORMATEX {
            wFormatTag: WAVE_FORMAT_EXTENSIBLE as u16,
            nChannels: 1,
            nSamplesPerSec: SAMPLE_RATE as u32,
            nAvgBytesPerSec: SAMPLE_RATE as u32 * 4,
            nBlockAlign: 4,
            wBitsPerSample: 32,
            cbSize: (size_of::<WAVEFORMATEXTENSIBLE>() - size_of::<WAVEFORMATEX>()) as u16,
        },
        Samples: WAVEFORMATEXTENSIBLE_0 {
            wValidBitsPerSample: 32,
        },
        dwChannelMask: SPEAKER_FRONT_CENTER,
        SubFormat: KSDATAFORMAT_SUBTYPE_IEEE_FLOAT,
    }
}

fn stream(
    devices: &IMMDeviceEnumerator,
    waits: [HANDLE; 2],
    commands: &Sender<Command>,
    events: &Events,
) -> Result<u32> {
    let ready = Signal::new()?;
    let format = format();
    // SAFETY: The complete extended format is valid through Initialize. The
    // event outlives the stream and all COM calls stay on this MTA thread.
    unsafe {
        let device = devices
            .GetDefaultAudioEndpoint(eCapture, eConsole)
            .context("No default microphone")?;
        let client: IAudioClient = device.Activate(CLSCTX_ALL, None)?;
        client
            .Initialize(
                AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_EVENTCALLBACK
                    | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
                    | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                20 * 10000,
                0,
                &raw const format.Format,
                None,
            )
            .context("Opening microphone at 16 kHz mono")?;
        client.SetEventHandle(ready.handle())?;
        let capture: IAudioCaptureClient = client.GetService()?;
        client.Start()?;
        let mut started = false;
        let mut last_packet = std::time::Instant::now();
        let result = loop {
            match WaitForMultipleObjects(&[waits[0], waits[1], ready.handle()], false, 2000) {
                WAIT_EVENT(index @ 0..=1) => break Ok(index),
                WAIT_EVENT(2) => {
                    match drain(&capture, commands) {
                        Err(error) => break Err(error),
                        Ok(false) if last_packet.elapsed().as_millis() < 2000 => continue,
                        Ok(false) => {
                            break Err(anyhow::anyhow!("No microphone samples for 2000 ms"));
                        }
                        Ok(true) => last_packet = std::time::Instant::now(),
                    }
                    if !started {
                        started = true;
                        events.send(Event::Audio(true));
                    }
                }
                WAIT_TIMEOUT => break Err(anyhow::anyhow!("No microphone samples for 2000 ms")),
                _ => break Err(windows::core::Error::from_thread().into()),
            }
        };
        client.Stop()?;
        result
    }
}

fn drain(capture: &IAudioCaptureClient, commands: &Sender<Command>) -> Result<bool> {
    let mut received = false;
    // SAFETY: WASAPI delivers aligned mono floats in the requested format.
    // Copy while the buffer is held, release before sending, and never
    // dereference silent packets, which may have null data.
    unsafe {
        while capture.GetNextPacketSize()? != 0 {
            let (mut data, mut frames, mut flags) = (std::ptr::null_mut(), 0, 0);
            capture.GetBuffer(&mut data, &mut frames, &mut flags, None, None)?;
            if frames == 0 {
                break;
            }
            let block = if flags & AUDCLNT_BUFFERFLAGS_SILENT.0 as u32 != 0 {
                vec![0.; frames as usize]
            } else if data.is_null() {
                capture.ReleaseBuffer(frames)?;
                bail!("Empty microphone buffer");
            } else {
                std::slice::from_raw_parts(data.cast::<f32>(), frames as usize).to_vec()
            };
            capture.ReleaseBuffer(frames)?;
            commands
                .try_send(Command::Audio(block))
                .map_err(|e| anyhow::anyhow!("Delivering microphone samples: {e}"))?;
            received = true;
        }
    }
    Ok(received)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[implement(IAudioCaptureClient)]
    struct Microphone(std::sync::atomic::AtomicU32);

    impl IAudioCaptureClient_Impl for Microphone_Impl {
        fn GetBuffer(
            &self,
            _: *mut *mut u8,
            frames: *mut u32,
            flags: *mut u32,
            _: *mut u64,
            _: *mut u64,
        ) -> windows::core::Result<()> {
            // SAFETY: drain supplies initialized out-pointers for this silent packet.
            unsafe {
                *frames = self.GetNextPacketSize()?;
                *flags = AUDCLNT_BUFFERFLAGS_SILENT.0 as u32;
            }
            Ok(())
        }
        fn ReleaseBuffer(&self, _: u32) -> windows::core::Result<()> {
            self.0.store(0, std::sync::atomic::Ordering::Relaxed);
            Ok(())
        }
        fn GetNextPacketSize(&self) -> windows::core::Result<u32> {
            Ok(self.0.load(std::sync::atomic::Ordering::Relaxed))
        }
    }

    #[test]
    fn only_delivered_samples_count_as_capture_readiness() -> Result<()> {
        let client: IAudioCaptureClient = Microphone(160.into()).into();
        let (send, queue) = unbounded();
        assert!(drain(&client, &send)?);
        assert!(matches!(queue.try_recv()?, Command::Audio(block) if block == vec![0.; 160]));
        assert!(!drain(&client, &send)?);
        assert!(queue.is_empty());
        Ok(())
    }

    #[test]
    fn only_capture_console_changes_reopen() -> Result<()> {
        let signal = Signal::new()?;
        let listener: IMMNotificationClient = Changes(signal.clone()).into();
        // SAFETY: Local synthetic callback, no device or COM registration.
        unsafe {
            listener.OnDefaultDeviceChanged(eRender, eConsole, PCWSTR::null())?;
            listener.OnDefaultDeviceChanged(eCapture, eCommunications, PCWSTR::null())?;
            assert_eq!(WaitForSingleObject(signal.handle(), 0), WAIT_TIMEOUT);
            listener.OnDefaultDeviceChanged(eCapture, eConsole, PCWSTR::null())?;
            assert_eq!(WaitForSingleObject(signal.handle(), 0), WAIT_OBJECT_0);
        }
        Ok(())
    }
}
