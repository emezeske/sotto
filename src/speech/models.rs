use super::{Config, SAMPLE_RATE};
use crate::dictionary::Dictionary;
use anyhow::{Context, Result, ensure};
use std::{
    ffi::{CStr, CString},
    fs,
    io::Write,
    path::Path,
    time::Instant,
};

// Generated directly from the matching C header. Bindgen's zero-initializers
// and C spellings are outside our control.
#[allow(non_snake_case, dead_code, clippy::undocumented_unsafe_blocks)]
mod ffi {
    include!(concat!(env!("OUT_DIR"), "/sherpa.rs"));
}
use ffi::*;

pub const WINDOW: usize = 512;

fn model_file(path: &Path) -> Result<CString> {
    ensure!(
        path.is_file(),
        "Missing {}. Run uv run scripts/fetch.py",
        path.display()
    );
    Ok(CString::new(path.to_str().context("Invalid model path")?)?)
}

// Each handle is confined to the thread creating it. Never send models or
// streams to another worker. Destroy the result before the enclosing stream.
struct Recognizer(*const SherpaOnnxOfflineRecognizer);
struct Stream(*const SherpaOnnxOfflineStream);
struct Transcript(*const SherpaOnnxOfflineRecognizerResult);
struct Detector(*const SherpaOnnxVoiceActivityDetector);

impl Drop for Recognizer {
    fn drop(&mut self) {
        // SAFETY: Sole owner of a successful CreateOfflineRecognizer call.
        unsafe { SherpaOnnxDestroyOfflineRecognizer(self.0) }
    }
}
impl Drop for Stream {
    fn drop(&mut self) {
        // SAFETY: Sole owner of a stream whose recognizer remains borrowed.
        unsafe { SherpaOnnxDestroyOfflineStream(self.0) }
    }
}
impl Drop for Transcript {
    fn drop(&mut self) {
        // SAFETY: Sole owner of this non-null result.
        unsafe { SherpaOnnxDestroyOfflineRecognizerResult(self.0) }
    }
}
impl Drop for Detector {
    fn drop(&mut self) {
        // SAFETY: Sole owner of a successfully created VAD.
        unsafe { SherpaOnnxDestroyVoiceActivityDetector(self.0) }
    }
}

pub struct Models {
    recognizer: Recognizer,
    vad: Detector,
    pub tokens: String,
    pub context: Option<CString>,
}

impl Models {
    pub fn load(config: &Config, dictionary: &Dictionary) -> Result<Self> {
        let start = Instant::now();
        #[cfg(windows)]
        crate::desktop::load_speech_library()?;
        // SAFETY: sherpa returns a static, null-terminated library version.
        let version = unsafe {
            let version = SherpaOnnxGetVersionStr();
            ensure!(!version.is_null(), "No sherpa-onnx version");
            CStr::from_ptr(version).to_str()?
        };
        ensure!(
            version.trim_start_matches('v') == "2.0.4",
            "Unexpected sherpa-onnx {version}"
        );
        let encoder = model_file(&config.model.join("encoder.int8.onnx"))?;
        let decoder = model_file(&config.model.join("decoder.int8.onnx"))?;
        let joiner = model_file(&config.model.join("joiner.int8.onnx"))?;
        let token_path = config.model.join("tokens.txt");
        let tokens = model_file(&token_path)?;
        let silero = model_file(&config.models.join("silero_vad.onnx"))?;
        let method = if config.greedy {
            c"greedy_search"
        } else {
            c"modified_beam_search"
        };
        let mut settings = SherpaOnnxOfflineRecognizerConfig::default();
        settings.feat_config.sample_rate = SAMPLE_RATE as i32;
        settings.feat_config.feature_dim = 80;
        settings.model_config.transducer.encoder = encoder.as_ptr();
        settings.model_config.transducer.decoder = decoder.as_ptr();
        settings.model_config.transducer.joiner = joiner.as_ptr();
        settings.model_config.tokens = tokens.as_ptr();
        settings.model_config.model_type = c"nemo_transducer".as_ptr();
        settings.model_config.num_threads = config.threads;
        settings.model_config.provider = c"cpu".as_ptr();
        settings.decoding_method = method.as_ptr();
        settings.max_active_paths = 4;
        settings.hotwords_score = config.score;

        let vocabulary = fs::read_to_string(token_path)?;
        let (hotwords, excluded) = if config.greedy {
            Default::default()
        } else {
            dictionary.hotwords(&vocabulary)
        };
        if excluded != 0 {
            crate::log!("Models: omitted {excluded} unspellable dictionary terms");
        }
        // The C API reads pre-tokenized lines once during construction. A
        // private file keeps concurrent tests, evaluation and Sotto isolated.
        let mut file = None;
        let hotword_path;
        if !hotwords.is_empty() {
            let mut temporary = tempfile::NamedTempFile::new()?;
            temporary.write_all(hotwords.as_bytes())?;
            hotword_path = model_file(temporary.path())?;
            settings.hotwords_file = hotword_path.as_ptr();
            file = Some(temporary);
        }
        // SAFETY: Each path and optional hotword file lives through creation.
        let handle = unsafe { SherpaOnnxCreateOfflineRecognizer(&settings) };
        ensure!(!handle.is_null(), "Creating the Parakeet recognizer failed");
        let recognizer = Recognizer(handle);
        if let Some(file) = file {
            file.close()?;
        }

        let mut settings = SherpaOnnxVadModelConfig::default();
        settings.silero_vad.model = silero.as_ptr();
        settings.silero_vad.threshold = 0.5;
        settings.silero_vad.min_silence_duration = config.min_silence;
        settings.silero_vad.min_speech_duration = 0.25;
        settings.silero_vad.window_size = WINDOW as i32;
        settings.silero_vad.max_speech_duration = config.max_speech;
        settings.sample_rate = SAMPLE_RATE as i32;
        settings.num_threads = 1;
        settings.provider = c"cpu".as_ptr();
        // SAFETY: Silero path and settings are valid through this synchronous call.
        let handle = unsafe { SherpaOnnxCreateVoiceActivityDetector(&settings, 120.0) };
        ensure!(!handle.is_null(), "Creating the Silero VAD failed");
        let models = Self {
            recognizer,
            vad: Detector(handle),
            tokens: vocabulary,
            context: None,
        };
        // Pay ONNX Runtime's first-call cost before accepting a gesture.
        let loaded = Instant::now();
        models.decode(&vec![0.; SAMPLE_RATE])?;
        crate::log!(
            "Models: loaded in {} ms, warmed up in {} ms (sherpa-onnx {version}, cpu, {} threads, {}, {} hotwords)",
            (loaded - start).as_millis(),
            loaded.elapsed().as_millis(),
            config.threads,
            method.to_str()?,
            hotwords.lines().count()
        );
        Ok(models)
    }

    pub fn decode(&self, audio: &[f32]) -> Result<String> {
        let count = audio.len().try_into()?;
        // SAFETY: All handles are checked before use. Audio is borrowed for
        // the call and the owned UTF-8 text is copied before releasing it.
        unsafe {
            let handle = if let Some(hints) = &self.context {
                SherpaOnnxCreateOfflineStreamWithHotwords(self.recognizer.0, hints.as_ptr())
            } else {
                SherpaOnnxCreateOfflineStream(self.recognizer.0)
            };
            ensure!(!handle.is_null(), "Creating an offline stream failed");
            let stream = Stream(handle);
            SherpaOnnxAcceptWaveformOffline(stream.0, SAMPLE_RATE as i32, audio.as_ptr(), count);
            SherpaOnnxDecodeOfflineStream(self.recognizer.0, stream.0);
            let handle = SherpaOnnxGetOfflineStreamResult(stream.0);
            ensure!(!handle.is_null(), "No offline result");
            let transcript = Transcript(handle);
            let text = (*transcript.0).text;
            ensure!(!text.is_null(), "No transcript");
            Ok(CStr::from_ptr(text).to_str()?.trim_ascii().to_owned())
        }
    }
    pub fn reset(&mut self) {
        // SAFETY: Exclusive access. Clear queued segments as well as the
        // sample clock, including leftovers from cancelled recordings.
        unsafe {
            SherpaOnnxVoiceActivityDetectorReset(self.vad.0);
            SherpaOnnxVoiceActivityDetectorClear(self.vad.0);
        }
    }
    pub fn accept(&mut self, audio: &[f32; WINDOW]) {
        // SAFETY: Borrowed for the full call with an exact window length.
        unsafe {
            SherpaOnnxVoiceActivityDetectorAcceptWaveform(
                self.vad.0,
                audio.as_ptr(),
                WINDOW as i32,
            );
        }
    }
    pub fn flush(&mut self) {
        // SAFETY: Exclusive access to this model's live detector.
        unsafe {
            SherpaOnnxVoiceActivityDetectorFlush(self.vad.0);
        }
    }
    pub fn in_speech(&self) -> bool {
        // SAFETY: Read from the detector on its owning thread.
        unsafe { SherpaOnnxVoiceActivityDetectorDetected(self.vad.0) != 0 }
    }
    pub fn segment(&mut self) -> Result<Option<(i64, i64)>> {
        // SAFETY: Front returns an owned copy, released after copying its
        // bounds and before removing the corresponding detector entry.
        unsafe {
            if SherpaOnnxVoiceActivityDetectorEmpty(self.vad.0) != 0 {
                return Ok(None);
            }
            let segment = SherpaOnnxVoiceActivityDetectorFront(self.vad.0);
            ensure!(!segment.is_null(), "Missing VAD segment");
            let bounds = ((*segment).start, (*segment).n.into());
            SherpaOnnxDestroySpeechSegment(segment);
            SherpaOnnxVoiceActivityDetectorPop(self.vad.0);
            Ok(Some(bounds))
        }
    }
}
