use crate::{
    BLOCK, SAMPLE_RATE,
    speech::{Config, Recognizer},
    wav,
};
use anyhow::Result;
use std::{
    ffi::OsString,
    io::{self, Write},
    path::PathBuf,
    process::ExitCode,
};

const USAGE: &str = "usage: sotto-transcribe [--vad-min-silence SECONDS] [--vad-max-speech SECONDS] [--no-dictionary] [--threads N] [--greedy] [--hotwords-score SCORE] [--model DIRECTORY] <file.wav>...";

fn positive(value: OsString) -> Option<f32> {
    value
        .to_str()?
        .parse::<f32>()
        .ok()
        .filter(|x| x.is_finite() && *x > 0.)
}

fn parse(
    mut config: Config,
    mut arguments: impl Iterator<Item = OsString>,
) -> Option<(Config, Vec<PathBuf>)> {
    let mut files = vec![];
    while let Some(argument) = arguments.next() {
        match argument.to_str()? {
            "--vad-min-silence" => config.min_silence = positive(arguments.next()?)?,
            "--vad-max-speech" => config.max_speech = positive(arguments.next()?)?,
            "--hotwords-score" => config.score = positive(arguments.next()?)?,
            "--threads" => {
                config.threads = arguments
                    .next()?
                    .to_str()?
                    .parse()
                    .ok()
                    .filter(|n| *n > 0)?
            }
            "--model" => config.model = arguments.next()?.into(),
            "--greedy" => config.greedy = true,
            "--no-dictionary" => config.dictionary = None,
            flag if flag.starts_with("--") => return None,
            _ => files.push(argument.into()),
        }
    }
    (!files.is_empty()).then_some((config, files))
}

pub fn run() -> Result<ExitCode> {
    let directory = crate::data_directory()?;
    let Some((config, files)) = parse(Config::local(&directory), std::env::args_os().skip(1))
    else {
        eprintln!("{USAGE}");
        return Ok(2.into());
    };
    crate::open_log(directory.join("sotto-transcribe.log"), true)?;
    transcribe(&config, files, io::stdout().lock())
}

fn transcribe(config: &Config, files: Vec<PathBuf>, mut output: impl Write) -> Result<ExitCode> {
    let mut recognizer = Recognizer::load(config)?;
    let mut status = ExitCode::SUCCESS;
    for file in files {
        let samples = match wav::read(&file) {
            Ok(samples) => samples,
            Err(error) => {
                crate::log!("WAV: {}: {error:#}", file.display());
                status = ExitCode::FAILURE;
                continue;
            }
        };
        recognizer.begin(vec![])?;
        // Match the 20 ms WASAPI input blocks and segment boundaries.
        for block in samples.chunks(BLOCK) {
            recognizer.append(block)?;
        }
        let result = recognizer.finish()?;
        writeln!(
            output,
            "{}\t{:.2} s\t{} segments\tfinish {:.0} ms\t{}",
            file.file_name().unwrap_or_default().to_string_lossy(),
            samples.len() as f64 / SAMPLE_RATE as f64,
            result.segments,
            result.finish_ms,
            result.text
        )?;
        output.flush()?;
    }
    Ok(status)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn command_line() {
        let parse_flags = |text: &str| {
            parse(
                Config::default(),
                text.split_ascii_whitespace().map(OsString::from),
            )
        };
        for bad in [
            "",
            "--greedy",
            "--wat x",
            "--threads 0 x",
            "--threads 1.5 x",
            "--model",
            "--vad-max-speech NaN x",
            "--hotwords-score -1 x",
            "--vad-min-silence 0 x",
        ] {
            assert!(parse_flags(bad).is_none());
        }
        let (config,files)=parse_flags("--greedy --model test --threads 5 --hotwords-score 2 --vad-max-speech 5 --vad-min-silence 0.2 --no-dictionary é.wav two.wav").unwrap();
        assert_eq!(
            (
                config.threads,
                config.score,
                config.max_speech,
                config.min_silence
            ),
            (5, 2., 5., 0.2)
        );
        assert!(config.greedy && config.dictionary.is_none());
        assert_eq!(config.model, PathBuf::from("test"));
        assert_eq!(files, [PathBuf::from("é.wav"), PathBuf::from("two.wav")]);
    }

    #[test]
    fn unreadable_files_do_not_stop_the_batch() -> Result<()> {
        let directory = tempfile::tempdir()?;
        let file = directory.path().join("試.wav");
        let config = Config::default();
        std::fs::copy(config.model.join("test_wavs/0.wav"), &file)?;
        let mut output = vec![];
        let status = transcribe(
            &config,
            vec![directory.path().join("missing.wav"), file],
            &mut output,
        )?;
        assert_eq!(status, ExitCode::FAILURE);
        let text = String::from_utf8(output)?;
        assert!(text.starts_with("試.wav\t"));
        assert!(text.contains(" segments\tfinish ") && text.contains("observed Phebe"));
        assert_eq!(text.lines().count(), 1);
        Ok(())
    }
}
