use super::{Config, Dictionary, Models, Recognizer, SAMPLE_RATE, Utterance};
use crate::worker::Worker;
use anyhow::{Context, Result};
use crossbeam_channel::{Receiver, Sender, bounded, never, select_biased};
use std::{collections::VecDeque, time::Duration};

const PREROLL: usize = SAMPLE_RATE * 3 / 10;
const MIN_PREVIEW: usize = SAMPLE_RATE * 3 / 10;
const PAUSE: usize = SAMPLE_RATE * 5 / 4;
const NO_SPEECH: usize = SAMPLE_RATE * 5;

pub enum Command {
    Audio(Vec<f32>),
    Begin(u64),
    Context(u64, Vec<String>),
    Cancel,
    End,
    ClearPreroll,
}

#[derive(Debug)]
pub enum Update {
    Ready,
    Failed(String),
    Partial(u64, String, String),
    Silence(u64, bool),
    Final(u64, Utterance),
}

pub struct Transcriber {
    pub commands: Sender<Command>,
    _worker: Worker,
}

impl Transcriber {
    pub fn new(config: Config, report: impl Fn(Update) + Send + 'static) -> Result<Self> {
        // One queue preserves the order of audio with respect to Begin/End.
        // Producers surface overload to the UI instead of dropping samples.
        let (commands, queue) = bounded(4096);
        let worker = Worker::spawn("Transcriber", move || {
            if let Err(error) = run(config, queue, &report) {
                report(Update::Failed(format!("{error:#}")));
            }
        })?;
        Ok(Self {
            commands,
            _worker: worker,
        })
    }
}

#[derive(Default)]
struct Silence {
    heard: bool,
    quiet: usize,
    reported: bool,
}
impl Silence {
    fn push(&mut self, samples: usize, speaking: bool, segments: usize) -> Option<bool> {
        if self.reported {
            return None;
        }
        self.heard |= speaking || segments > 0;
        self.quiet = if speaking { 0 } else { self.quiet + samples };
        self.reported = self.quiet >= if self.heard { PAUSE } else { NO_SPEECH };
        self.reported.then_some(self.heard)
    }
}

struct Preview {
    jobs: Sender<(u64, Vec<f32>)>,
    results: Receiver<(u64, String)>,
    ready: Receiver<()>,
    generation: u64,
    busy: bool,
    last: Option<(u64, usize)>,
    _worker: Worker,
}

impl Preview {
    fn new(config: Config) -> Result<Self> {
        let (jobs, requests) = bounded::<(u64, Vec<f32>)>(1);
        let (done, results) = bounded(1);
        let (loaded, ready) = bounded(1);
        let worker = Worker::spawn("Preview", move || {
            // A quick independent decode. Bias belongs to the final text.
            let config = Config {
                threads: 4,
                greedy: true,
                ..config
            };
            let models = match Models::load(&config, &Dictionary::default()) {
                Ok(models) => models,
                Err(error) => {
                    crate::log!("Preview: model loading failed: {error:#}");
                    return;
                }
            };
            if loaded.send(()).is_err() {
                return;
            }
            for (generation, audio) in requests {
                let text = match models.decode(&audio) {
                    Ok(text) => text,
                    Err(error) => {
                        crate::log!("Preview: {error:#}");
                        return;
                    }
                };
                if done.send((generation, text)).is_err() {
                    break;
                }
            }
        })?;
        Ok(Self {
            jobs,
            results,
            ready,
            generation: 0,
            busy: false,
            last: None,
            _worker: worker,
        })
    }

    fn submit(&mut self, recognizer: &Recognizer) {
        let recording = &recognizer.recording;
        let remaining = &recording.audio[recording.decoded..];
        let key = (self.generation, remaining.len());
        if self.busy
            || remaining.len() < MIN_PREVIEW
            || self.last == Some(key)
            || !recognizer.models.in_speech()
        {
            return;
        }
        self.busy = true;
        self.last = Some(key);
        if let Err(error) = self
            .jobs
            .try_send((self.generation, preview_audio(remaining).to_vec()))
        {
            crate::log!("Preview disabled: {error}");
        }
    }
}

fn preview_audio(remaining: &[f32]) -> &[f32] {
    // Double-tap mode can leave many minutes of silence before a phrase.
    // Bound only speculative work. The final decoder keeps every sample.
    const LIMIT: usize = SAMPLE_RATE * 12;
    &remaining[remaining.len().saturating_sub(LIMIT)..]
}

fn run(config: Config, queue: Receiver<Command>, report: &impl Fn(Update)) -> Result<()> {
    let mut preview = Preview::new(config.clone())?;
    let mut recognizer = Recognizer::load(&config)?;
    // Load both copies in parallel so the first utterance has a live preview.
    if let Err(error) = preview.ready.recv_timeout(Duration::from_secs(30)) {
        crate::log!("Preview not ready: {error}");
    }
    report(Update::Ready);
    let mut preroll = VecDeque::with_capacity(PREROLL);
    let mut active = None;
    // Freeze personal replacements for each utterance. A failed reload
    // keeps the last personal copy and never a previous project's edits.
    let mut personal = std::mem::take(&mut recognizer.dictionary);
    let mut silence = Silence::default();
    loop {
        let command = select_biased! {
            recv(queue) -> command => match command {
                Ok(command) => Some(command),
                Err(_) => return Ok(()),
            },
            recv(preview.results) -> result => {
                let Ok((generation, text)) = result else {
                    preview.results = never();
                    preview.busy = true;
                    continue;
                };
                preview.busy = false;
                if let Some(id) = active && preview.generation == generation {
                    report(Update::Partial(
                        id,
                        recognizer.dictionary.apply(&recognizer.text()),
                        recognizer.dictionary.apply(&text),
                    ));
                }
                None
            }
        };
        match command {
            Some(Command::Begin(id)) => {
                active = Some(id);
                preview.generation += 1;
                silence = Silence::default();
                personal.reload(config.dictionary.as_deref());
                recognizer.dictionary = personal.clone();
                recognizer.models.context = None;
                recognizer.begin(preroll.drain(..).collect())?;
            }
            Some(Command::Context(id, terms)) => {
                if active == Some(id) && recognizer.recording.segments == 0 && !terms.is_empty() {
                    let hints = recognizer
                        .dictionary
                        .context(&terms, &recognizer.models.tokens);
                    if !hints.is_empty() {
                        recognizer.models.context = Some(std::ffi::CString::new(hints)?);
                    }
                }
            }
            Some(Command::End) => {
                if let Some(id) = active.take() {
                    report(Update::Final(
                        id,
                        recognizer.finish().context("Final decode")?,
                    ));
                }
            }
            Some(Command::Cancel) => {
                // No wasted final decode. Begin resets the detector.
                active = None;
                recognizer.recording = Default::default();
            }
            Some(Command::ClearPreroll) => preroll.clear(),
            Some(Command::Audio(samples)) => {
                let Some(id) = active else {
                    preroll.extend(samples);
                    preroll.drain(..preroll.len().saturating_sub(PREROLL));
                    continue;
                };
                let before = recognizer.recording.segments;
                recognizer.append(&samples)?;
                let segments = recognizer.recording.segments;
                if segments != before {
                    // Even an empty decode advances the audio boundary.
                    preview.generation += 1;
                    report(Update::Partial(
                        id,
                        recognizer.dictionary.apply(&recognizer.text()),
                        String::new(),
                    ));
                }
                if let Some(heard) =
                    silence.push(samples.len(), recognizer.models.in_speech(), segments)
                {
                    report(Update::Silence(id, heard));
                }
            }
            None => {}
        }
        // Re-submit immediately on completion, coalescing all audio that
        // arrived during the last decode into one current preview.
        if active.is_some() {
            preview.submit(&recognizer);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::BLOCK;

    #[test]
    fn a_long_pause_stays_out_of_preview_decodes() {
        let mut audio = vec![0.; SAMPLE_RATE * 60];
        audio.push(0.5);
        let preview = preview_audio(&audio);
        assert!(preview.len() <= SAMPLE_RATE * 12);
        assert_eq!(preview.last(), Some(&0.5));
        assert_eq!(preview_audio(&audio[..BLOCK]), &audio[..BLOCK]);
    }

    #[test]
    fn silence_thresholds_report_once() {
        let mut silence = Silence::default();
        assert_eq!(silence.push(NO_SPEECH - 1, false, 0), None);
        assert_eq!(silence.push(1, false, 0), Some(false));
        assert_eq!(silence.push(PAUSE, false, 1), None);
        let mut silence = Silence::default();
        assert_eq!(silence.push(NO_SPEECH - 1, false, 0), None);
        assert_eq!(silence.push(1, true, 0), None);
        assert_eq!(silence.push(PAUSE - 1, false, 1), None);
        assert_eq!(silence.push(1, false, 1), Some(true));
        assert_eq!(silence.push(1, false, 1), None);
    }

    #[test]
    fn live_preview_cancellation_pauses_and_preroll() -> Result<()> {
        let (updates, received) = crossbeam_channel::unbounded();
        let transcriber = Transcriber::new(Config::default(), move |update| {
            updates.send(update).unwrap();
        })?;
        let wait = || received.recv_timeout(Duration::from_secs(30)).unwrap();
        assert!(matches!(wait(), Update::Ready));
        let send = |command| transcriber.commands.try_send(command).unwrap();
        let push = |samples: &[f32]| {
            for block in samples.chunks(BLOCK) {
                send(Command::Audio(block.to_vec()));
            }
        };
        let sentence = super::super::sample();
        send(Command::Begin(1));
        push(&sentence[..2 * SAMPLE_RATE]);
        loop {
            let Update::Partial(1, stable, preview) = wait() else {
                panic!("expected provisional speech");
            };
            assert!(stable.is_empty() && !preview.contains("Mm-hmm"));
            if preview.contains("Well") {
                break;
            }
        }
        send(Command::Cancel);
        for id in 2..10 {
            send(Command::Begin(id));
            push(&sentence[..BLOCK]);
            send(Command::Cancel);
        }
        send(Command::Begin(10));
        send(Command::Context(
            10,
            vec!["Phoebe".into(), "Canvas <- old portrait".into()],
        ));
        let split = 13 * SAMPLE_RATE / 2;
        push(&sentence[..split]);
        let mut finalized = false;
        loop {
            let Update::Partial(10, stable, preview) = wait() else {
                panic!("stale preview or cancelled result");
            };
            if !stable.is_empty() {
                assert!(stable.contains("observed Phoebe") && !stable.contains("Canvas"));
                finalized = true;
            }
            if finalized {
                assert!(!preview.contains("Well"));
            }
            if preview.contains("certainly") {
                break;
            }
        }
        assert!(finalized);
        push(&sentence[split..]);
        send(Command::End);
        loop {
            match wait() {
                Update::Final(10, result) => {
                    assert!(result.raw.contains("observed Phoebe"));
                    assert!(result.raw.contains("the old portrait"));
                    assert!(result.text.contains("the Canvas"));
                    break;
                }
                Update::Partial(10, ..) => {}
                _ => panic!("a short pause must not end the utterance"),
            }
        }
        send(Command::Begin(11));
        push(&vec![0.; NO_SPEECH + SAMPLE_RATE]);
        send(Command::End);
        assert!(matches!(wait(), Update::Silence(11, false)));
        assert!(matches!(wait(), Update::Final(11, _)));
        for (id, split) in [(12, SAMPLE_RATE * 3 / 4), (13, SAMPLE_RATE * 63 / 20)] {
            push(&sentence[..split]);
            if id == 13 {
                push(&vec![0.; SAMPLE_RATE]);
            }
            send(Command::Begin(id));
            push(&sentence[split..]);
            push(&vec![0.; PAUSE + SAMPLE_RATE]);
            send(Command::End);
            let mut pauses = 0;
            loop {
                match wait() {
                    Update::Final(current, result) => {
                        assert_eq!(current, id);
                        assert!(result.text.contains("the old portrait"));
                        assert_eq!(result.text.contains("Well"), id == 12);
                        assert_eq!(result.text.contains("observed Phebe"), id == 12);
                        break;
                    }
                    Update::Partial(current, ..) => assert_eq!(current, id),
                    Update::Silence(current, true) => {
                        assert_eq!(current, id);
                        pauses += 1;
                    }
                    _ => panic!("unexpected event"),
                }
            }
            assert_eq!(pauses, 1);
        }
        Ok(())
    }
}
