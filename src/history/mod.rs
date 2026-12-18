mod audio;
use crate::{SAMPLE_RATE, edits::EditEntry, speech::Utterance, worker::Worker};
use anyhow::{Context, Result};
use chrono::{DateTime, TimeDelta, Utc};
use crossbeam_channel::{Sender, bounded};
use serde_json::{Value, json};
use std::{
    collections::VecDeque,
    fs::{self, File, OpenOptions},
    io::{Read, Seek, SeekFrom, Write},
    path::{Path, PathBuf},
    time::Duration,
};

const RECENT: usize = 10;

#[derive(Default)]
pub struct Entry {
    pub app: String,
    pub utterance: Utterance,
    pub pasted: bool,
    pub sent: bool,
    pub hold_ms: f64,
    pub release_ms: f64,
}

enum Job {
    Record(DateTime<Utc>, String, Entry),
    Edit(EditEntry),
    Flush(Sender<bool>),
}

pub struct History {
    pub recent: VecDeque<String>,
    previous: Option<DateTime<Utc>>,
    jobs: Sender<Job>,
    // Disconnect the queue first. The writer drains through the last entry.
    _worker: Worker,
}

fn recent(path: &Path) -> Result<VecDeque<String>> {
    if !path.try_exists()? {
        return Ok(VecDeque::new());
    }
    let mut file = File::open(path)?;
    let mut result = VecDeque::new();
    let mut remaining = file.metadata()?.len();
    let mut tail = vec![];
    // Read backwards in blocks. Long dictations can exceed one block.
    while remaining > 0 && result.len() < RECENT {
        let size = remaining.min(65536);
        remaining -= size;
        file.seek(SeekFrom::Start(remaining))?;
        let mut bytes = vec![0; size as usize];
        file.read_exact(&mut bytes)?;
        bytes.append(&mut tail);
        let mut lines = bytes.split(|&b| b == b'\n');
        if remaining > 0 {
            tail = lines.next().unwrap().to_vec();
        }
        for line in lines.rev() {
            if let Ok(value) = serde_json::from_slice::<Value>(line)
                && let Some(text) = value["text"].as_str()
            {
                result.push_back(text.into());
                if result.len() == RECENT {
                    break;
                }
            }
        }
    }
    Ok(result)
}

fn append(path: &Path, value: Value) -> Result<()> {
    let mut file = OpenOptions::new()
        .create(true)
        .append(true)
        .read(true)
        .open(path)?;
    // A crash can leave a torn final line. Never join a new entry to it.
    if file.metadata()?.len() > 0 {
        file.seek(SeekFrom::End(-1))?;
        let mut last = [0];
        file.read_exact(&mut last)?;
        if last[0] != b'\n' {
            file.write_all(b"\n")?;
        }
    }
    let mut line = serde_json::to_vec(&value)?;
    line.push(b'\n');
    file.write_all(&line)?;
    Ok(())
}

fn write_record(directory: &Path, time: DateTime<Utc>, id: String, entry: Entry) -> Result<()> {
    let audio = format!("audio/{id}.opus");
    let result = entry.utterance;
    let encoded = File::create_new(directory.join(&audio))
        .map_err(anyhow::Error::from)
        .and_then(|file| audio::encode(file, &result.audio));
    // Keep the text even if the encoder or audio file failed.
    let seconds = result.audio.len() as f64 / SAMPLE_RATE as f64;
    append(
        &directory.join("history.jsonl"),
        json!({
            "id": id,
            "timestamp": time.to_rfc3339_opts(chrono::SecondsFormat::Millis, true),
            "app": entry.app,
            "text": result.text,
            "asrText": result.raw,
            "pasted": entry.pasted,
            "pressedEnter": entry.sent,
            "audio": audio,
            "durationSeconds": (seconds * 1000.).round() / 1000.,
            "segments": result.segments,
            "holdMs": entry.hold_ms.round() as i64,
            "finishMs": (result.finish_ms * 10.).round() / 10.,
            "releaseToInsertMs": (entry.release_ms * 10.).round() / 10.
        }),
    )?;
    encoded
}

impl History {
    pub fn new(directory: PathBuf) -> Result<Self> {
        fs::create_dir_all(directory.join("audio"))?;
        let recent = recent(&directory.join("history.jsonl"))?;
        let (jobs, queue) = bounded(64);
        let worker = Worker::spawn("History", move || {
            let mut ok = true;
            for job in queue {
                let result = match job {
                    Job::Record(time, id, entry) => write_record(&directory, time, id, entry),
                    Job::Edit(edit) => append(
                        &directory.join("edits.jsonl"),
                        json!({
                            "id": edit.id,
                            "editedText": edit.edited_text,
                            "kind": edit.kind,
                            "endReason": edit.end_reason,
                            "watchedSeconds": (edit.watched_seconds * 10.).round() / 10.
                        }),
                    ),
                    Job::Flush(reply) => {
                        if reply.send(ok).is_err() {
                            crate::log!("History: flush caller timed out");
                        }
                        continue;
                    }
                };
                if let Err(error) = result {
                    ok = false;
                    crate::log!("History: {error:#}");
                }
            }
        })?;
        Ok(Self {
            recent,
            previous: None,
            jobs,
            _worker: worker,
        })
    }

    fn enqueue(&self, job: Job) -> Result<()> {
        self.jobs
            .try_send(job)
            .map_err(|error| anyhow::anyhow!("History: {error}"))
    }

    pub fn record(&mut self, entry: Entry) -> Result<String> {
        let mut time = Utc::now();
        if let Some(previous) = self.previous {
            time = time.max(previous + TimeDelta::milliseconds(1));
        }
        self.previous = Some(time);
        let id = time.format("%Y%m%dT%H%M%S%.3fZ").to_string();
        self.recent.push_front(entry.utterance.text.clone());
        self.recent.truncate(RECENT);
        self.enqueue(Job::Record(time, id.clone(), entry))?;
        Ok(id)
    }
    pub fn edit(&self, edit: EditEntry) -> Result<()> {
        self.enqueue(Job::Edit(edit))
    }
    pub fn flush(&self) -> Result<()> {
        let (reply, result) = bounded(1);
        self.enqueue(Job::Flush(reply))?;
        anyhow::ensure!(
            result
                .recv_timeout(Duration::from_secs(10))
                .context("Flushing history")?,
            "History write failed"
        );
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn malformed_history_and_interrupted_write() -> Result<()> {
        let directory = tempfile::tempdir()?;
        let path = directory.path().join("history.jsonl");
        fs::write(
            &path,
            concat!(
                r#"{"text":"caf\u00e9 \ud83c\udfb5"}"#,
                "\n",
                r#"{"other":"x"}"#,
                "\n",
                r#"{"text":"bad \q"}"#,
                "\n",
                r#"{"text":"unterminated"#
            ),
        )?;
        let mut history = History::new(directory.path().into())?;
        assert_eq!(history.recent, ["café 🎵"]);
        for text in [
            "plain",
            "say \"hi\"\\now",
            "a\nb\tc\rd",
            "\u{1}",
            "café",
            "",
            "x".repeat(70000).as_str(),
        ] {
            history.record(Entry {
                utterance: Utterance {
                    text: text.into(),
                    ..Default::default()
                },
                ..Default::default()
            })?;
        }
        history.flush()?;
        assert_eq!(recent(&path)?, history.recent);
        Ok(())
    }

    #[test]
    fn ten_recent_survive_shutdown() -> Result<()> {
        let directory = tempfile::tempdir()?;
        let mut history = History::new(directory.path().into())?;
        assert!(history.recent.is_empty());
        for i in 0..12 {
            history.record(Entry {
                utterance: Utterance {
                    text: format!("dictation {i}"),
                    ..Default::default()
                },
                ..Default::default()
            })?;
        }
        let expected = history.recent.clone();
        assert_eq!(expected.len(), 10);
        assert_eq!(expected[0], "dictation 11");
        assert_eq!(expected[9], "dictation 2");
        drop(history);
        assert_eq!(History::new(directory.path().into())?.recent, expected);
        Ok(())
    }

    #[test]
    fn audio_metadata_and_edits() -> Result<()> {
        let directory = tempfile::tempdir()?;
        let mut history = History::new(directory.path().into())?;
        let id = history.record(Entry {
            app: "Code".into(),
            utterance: Utterance {
                text: "say \"hi\"".into(),
                raw: "say high".into(),
                audio: vec![0.25; 1600],
                segments: 1,
                finish_ms: 80.,
            },
            pasted: true,
            sent: false,
            hold_ms: 900.,
            release_ms: 95.,
        })?;
        for kind in [Some("corrected"), None] {
            history.edit(EditEntry {
                id: id.clone(),
                kind,
                edited_text: "fixed text".into(),
                end_reason: if kind.is_some() {
                    "emptied"
                } else {
                    "paste not found"
                }
                .into(),
                watched_seconds: 3.5,
            })?;
        }
        history.flush()?;
        drop(history);
        let record: Value =
            serde_json::from_slice(&fs::read(directory.path().join("history.jsonl"))?)?;
        assert_eq!(record["id"], id);
        assert_eq!(record["audio"], format!("audio/{id}.opus"));
        assert!(directory.path().join(format!("audio/{id}.opus")).is_file());
        assert_eq!(record["text"], "say \"hi\"");
        assert_eq!(record["asrText"], "say high");
        assert_eq!(record["app"], "Code");
        assert_eq!(record["durationSeconds"], 0.1);
        assert_eq!(record["releaseToInsertMs"], 95.);
        assert_eq!(record["pasted"], true);
        assert_eq!(record["pressedEnter"], false);
        let edits = fs::read_to_string(directory.path().join("edits.jsonl"))?
            .lines()
            .map(serde_json::from_str::<Value>)
            .collect::<std::result::Result<Vec<_>, _>>()?;
        assert_eq!(
            edits[0],
            json!({"id":id,"editedText":"fixed text","kind":"corrected","endReason":"emptied","watchedSeconds":3.5})
        );
        assert_eq!(edits[1]["kind"], Value::Null);
        Ok(())
    }
}
