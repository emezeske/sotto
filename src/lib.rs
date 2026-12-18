pub mod cli;
#[cfg(windows)]
pub mod desktop;
mod dictionary;
mod edits;
mod gesture;
mod history;
mod reply;
mod speech;
mod wav;
mod worker;

use anyhow::{Context, Result};
use std::{
    fs::{File, OpenOptions},
    io::Write,
    path::PathBuf,
    sync::{Mutex, OnceLock},
};

pub const SAMPLE_RATE: usize = 16000;
const BLOCK: usize = SAMPLE_RATE / 50;

fn data_directory() -> Result<PathBuf> {
    let directory =
        PathBuf::from(std::env::var_os("LOCALAPPDATA").context("No LOCALAPPDATA")?).join("Sotto");
    std::fs::create_dir_all(&directory)?;
    Ok(directory)
}

static LOG: OnceLock<(Mutex<File>, bool)> = OnceLock::new();

fn open_log(path: PathBuf, console: bool) -> Result<()> {
    let file = OpenOptions::new().create(true).append(true).open(path)?;
    LOG.set((Mutex::new(file), console))
        .map_err(|_| anyhow::anyhow!("Log already initialized"))
}

#[doc(hidden)]
pub fn log_line(message: std::fmt::Arguments<'_>) {
    let now = chrono::Local::now();
    let line = format!("{} {message}", now.format("%Y-%m-%d %H:%M:%S%.3f"));
    if let Some((file, console)) = LOG.get() {
        let mut stream = file.lock().unwrap_or_else(|poison| poison.into_inner());
        if let Err(error) = writeln!(stream, "{line}") {
            eprintln!("Writing log: {error}");
        }
        if !console {
            return;
        }
    }
    eprintln!("{line}");
}

#[macro_export]
macro_rules! log {
    ($($arg:tt)*) => { $crate::log_line(format_args!($($arg)*)) };
}
