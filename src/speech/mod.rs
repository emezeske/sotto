pub mod live;
mod models;
use super::{SAMPLE_RATE, dictionary::Dictionary};
use anyhow::Result;
use models::{Models, WINDOW};
use std::{path::PathBuf, time::Instant};

const PARAKEET: &str = "sherpa-onnx-nemo-parakeet-tdt-0.6b-v2-int8";
const PADDING: i64 = 2400; // 150 ms on both sides of speech.

#[derive(Clone)]
pub struct Config {
    pub model: PathBuf,
    pub models: PathBuf,
    pub dictionary: Option<PathBuf>,
    pub greedy: bool,
    pub min_silence: f32,
    pub max_speech: f32,
    pub score: f32,
    pub threads: i32,
}

impl Default for Config {
    fn default() -> Self {
        let models = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("models");
        // On this CPU eight threads beat four, and twelve do no better.
        // A short pause closes a phrase. After six seconds even a brief dip
        // may close it, limiting how much must decode after key-up.
        Self {
            model: models.join(PARAKEET),
            models,
            dictionary: None,
            greedy: false,
            min_silence: 0.25,
            max_speech: 6.,
            score: 1.5,
            threads: 8,
        }
    }
}
impl Config {
    pub fn local(directory: &std::path::Path) -> Self {
        let mut config = Self {
            dictionary: Some(directory.join("dictionary.txt")),
            ..Self::default()
        };
        if let Some(path) = std::env::var_os("SOTTO_MODELS_DIR").filter(|path| !path.is_empty()) {
            config.models = path.into();
            config.model = config.models.join(PARAKEET);
        }
        config
    }
}

#[derive(Debug, Default)]
pub struct Utterance {
    pub audio: Vec<f32>,
    pub raw: String,
    pub text: String,
    pub segments: usize,
    pub finish_ms: f64,
}

#[derive(Default)]
struct Recording {
    audio: Vec<f32>,
    fed: usize,
    decoded: usize,
    phrases: Vec<(String, f64)>,
    segments: usize,
}

pub struct Recognizer {
    models: Models,
    pub dictionary: Dictionary,
    recording: Recording,
}

impl Recognizer {
    pub fn load(config: &Config) -> Result<Self> {
        let mut dictionary = Dictionary::default();
        dictionary.reload(config.dictionary.as_deref());
        Ok(Self {
            models: Models::load(config, &dictionary)?,
            dictionary,
            recording: Recording::default(),
        })
    }
    pub fn begin(&mut self, preroll: Vec<f32>) -> Result<()> {
        self.models.reset();
        self.recording = Recording {
            audio: preroll,
            ..Default::default()
        };
        self.append(&[])
    }
    pub fn append(&mut self, audio: &[f32]) -> Result<()> {
        self.recording.audio.extend_from_slice(audio);
        while let Some(block) = self.recording.audio[self.recording.fed..].first_chunk::<WINDOW>() {
            self.models.accept(block);
            self.recording.fed += WINDOW;
            self.decode_ready()?;
        }
        Ok(())
    }

    fn decode_ready(&mut self) -> Result<()> {
        let recording = &mut self.recording;
        while let Some((start, length)) = self.models.segment()? {
            recording.segments += 1;
            // Silero clips soft onsets and tails. Slice the source audio
            // with padding, never decoding any samples twice.
            let begin = (start - PADDING).max(recording.decoded as i64) as usize;
            let end = (start + length + PADDING).clamp(0, recording.audio.len() as i64) as usize;
            if end <= begin {
                continue;
            }
            recording.decoded = end;
            let text = self.models.decode(&recording.audio[begin..end])?;
            if !text.is_empty() {
                recording
                    .phrases
                    .push((text, length as f64 / SAMPLE_RATE as f64));
            }
        }
        Ok(())
    }
    fn text(&self) -> String {
        self.recording
            .phrases
            .iter()
            .map(|(text, _)| text.as_str())
            .collect::<Vec<_>>()
            .join(" ")
    }

    pub fn finish(&mut self) -> Result<Utterance> {
        let start = Instant::now();
        let remaining = &self.recording.audio[self.recording.fed..];
        if !remaining.is_empty() {
            let mut block = [0.; WINDOW];
            block[..remaining.len()].copy_from_slice(remaining);
            self.models.accept(&block);
        }
        self.models.flush();
        self.decode_ready()?;
        // Do not decode room noise when Silero found no speech. Parakeet
        // invents words from it. A lone filler after a real phrase can
        // likewise be the sound of a breath or the key.
        let phrases = &mut self.recording.phrases;
        if phrases.len() > 1
            && let Some((text, seconds)) = phrases.last()
            && likely_noise(text, *seconds)
        {
            crate::log!("Dropped a trailing filler ({seconds:.2} s of sound)");
            phrases.pop();
        }
        let raw = self.text();
        let recording = std::mem::take(&mut self.recording);
        Ok(Utterance {
            finish_ms: start.elapsed().as_secs_f64() * 1000.,
            text: self.dictionary.apply(&raw),
            raw,
            audio: recording.audio,
            segments: recording.segments,
        })
    }
}

fn likely_noise(text: &str, seconds: f64) -> bool {
    seconds < 0.8
        && matches!(
            text.replace(['.', ',', '?', '!', ' '], "")
                .to_ascii_lowercase()
                .as_str(),
            "okay"
                | "yeah"
                | "mm"
                | "mm-hmm"
                | "hmm"
                | "uh"
                | "um"
                | "uh-huh"
                | "oh"
                | "ah"
                | "huh"
                | "you"
        )
}

#[cfg(test)]
pub(crate) fn sample() -> Vec<f32> {
    crate::wav::read(&Config::default().model.join("test_wavs/0.wav"))
        .expect("Run uv run scripts/fetch.py")
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::BLOCK;
    #[test]
    fn fillers_only_when_short_and_alone() {
        for text in ["Okay.", "Mm.", "Uh", "Mm-hmm."] {
            assert!(likely_noise(text, 0.4));
            assert!(!likely_noise(text, 0.8));
        }
        for text in ["Okay, sounds good.", "Yes.", "Thank you."] {
            assert!(!likely_noise(text, 0.3));
        }
    }

    #[test]
    fn segmented_speech_and_model_reset() -> Result<()> {
        let mut recognizer = Recognizer::load(&Config::default())?;
        let mut transcribe = |samples: &[f32], split: usize| -> Result<Utterance> {
            recognizer.begin(samples[..split].to_vec())?;
            for block in samples[split..].chunks(BLOCK) {
                recognizer.append(block)?;
            }
            recognizer.finish()
        };
        let sentence = sample();
        let first = transcribe(&sentence, 0)?;
        assert!(first.text.contains("observed Phebe") && first.text.contains("the old portrait"));
        assert!(first.segments >= 2);
        assert_eq!(first.audio, sentence);
        for split in [0, 0, SAMPLE_RATE] {
            assert_eq!(transcribe(&sentence, split)?.text, first.text);
        }
        let silence = vec![0.; SAMPLE_RATE * 2];
        let twice = transcribe(&[sentence.as_slice(), &silence, &sentence].concat(), 0)?;
        assert_eq!(twice.segments, first.segments * 2);
        assert_eq!(twice.text.matches("the old portrait").count(), 2);
        let empty = transcribe(&silence, 0)?;
        assert!(empty.text.is_empty() && empty.segments == 0);
        let opening = sentence[..SAMPLE_RATE / 2].repeat(3);
        assert!(transcribe(&opening, 0)?.text.is_empty());
        Ok(())
    }

    #[test]
    fn hotwords_reach_the_decoder() -> Result<()> {
        let samples = sample();
        let config = Config::default();
        assert!(
            Recognizer::load(&config)?
                .models
                .decode(&samples)?
                .contains("Phebe")
        );
        let directory = tempfile::tempdir()?;
        let file = directory.path().join("dictionary.txt");
        std::fs::write(&file, "Phoebe\n")?;
        let biased = Recognizer::load(&Config {
            dictionary: Some(file),
            ..config
        })?;
        let text = biased.models.decode(&samples)?;
        assert!(text.contains("Phoebe") && !text.contains("Phebe"));
        Ok(())
    }
}
