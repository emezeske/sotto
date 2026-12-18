use anyhow::{Context, Result};
use crossbeam_channel::{Receiver, bounded};
use std::{thread, time::Duration};

pub struct Worker {
    name: &'static str,
    done: Receiver<()>,
    handle: Option<thread::JoinHandle<()>>,
}

impl Worker {
    pub fn spawn(name: &'static str, run: impl FnOnce() + Send + 'static) -> Result<Self> {
        let (notify, done) = bounded(1);
        let handle = thread::Builder::new().name(name.into()).spawn(move || {
            run();
            // A timed out owner may already be gone.
            let _ = notify.send(());
        })?;
        Ok(Self {
            name,
            done,
            handle: Some(handle),
        })
    }
    pub fn join(&mut self) -> Result<()> {
        if let Some(handle) = self.handle.take() {
            self.done
                .recv_timeout(Duration::from_secs(5))
                .with_context(|| format!("Waiting for {} to finish", self.name))?;
            handle
                .join()
                .map_err(|_| anyhow::anyhow!("{} worker panicked", self.name))?;
        }
        Ok(())
    }
}

impl Drop for Worker {
    fn drop(&mut self) {
        if let Err(error) = self.join() {
            crate::log!("Shutdown: {error:#}");
        }
    }
}
