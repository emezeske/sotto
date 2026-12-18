use super::{
    Notice, Peer,
    wire::{self, Deck, Sotto},
};
use crate::{
    desktop::{Event, Events},
    worker::Worker,
};
use anyhow::{Context as _, Result, ensure};
use std::{os::windows::io::AsRawHandle, time::Duration};
use tokio::{
    net::windows::named_pipe::{NamedPipeServer, ServerOptions},
    sync::{mpsc, oneshot, watch},
};
use windows::{
    Win32::{
        Foundation::{HANDLE, HLOCAL, LocalFree},
        Security::{
            Authorization::{
                ConvertStringSecurityDescriptorToSecurityDescriptorW, SDDL_REVISION_1,
            },
            PSECURITY_DESCRIPTOR, SECURITY_ATTRIBUTES,
        },
        System::Pipes::GetNamedPipeClientProcessId,
    },
    core::w,
};

pub(in crate::desktop) struct Server {
    stop: Option<oneshot::Sender<()>>,
    _worker: Worker,
}
impl Drop for Server {
    fn drop(&mut self) {
        if let Some(stop) = self.stop.take() {
            let _ = stop.send(());
        }
    }
}

fn listen(first: bool) -> Result<NamedPipeServer> {
    let mut descriptor = PSECURITY_DESCRIPTOR::default();
    // SAFETY: The descriptor grants access only to the object owner.
    // CreateNamedPipe copies it before the matching LocalFree.
    unsafe {
        ConvertStringSecurityDescriptorToSecurityDescriptorW(
            w!("D:P(A;;GA;;;OW)"),
            SDDL_REVISION_1,
            &mut descriptor,
            None,
        )?;
        let mut attributes = SECURITY_ATTRIBUTES {
            nLength: size_of::<SECURITY_ATTRIBUTES>() as u32,
            lpSecurityDescriptor: descriptor.0,
            bInheritHandle: false.into(),
        };
        let pipe = ServerOptions::new()
            .first_pipe_instance(first)
            .reject_remote_clients(true)
            .create_with_security_attributes_raw(
                wire::name(std::process::id()),
                std::ptr::from_mut(&mut attributes).cast(),
            );
        if !LocalFree(Some(HLOCAL(descriptor.0))).is_invalid() {
            crate::log!("Releasing Deck pipe permissions failed");
        }
        Ok(pipe?)
    }
}

impl Server {
    pub(in crate::desktop) fn new(events: Events) -> Result<Self> {
        let (stop, shutdown) = oneshot::channel();
        let worker = Worker::spawn("Deck", move || {
            let run = || -> Result<()> {
                let runtime = tokio::runtime::Builder::new_current_thread()
                    .enable_all()
                    .build()?;
                runtime.block_on(async {
                    tokio::select! {
                        result = accept(events) => result,
                        _ = shutdown => Ok(()),
                    }
                })
            };
            if let Err(error) = run() {
                crate::log!("Deck listener: {error:#}");
            }
        })?;
        Ok(Self {
            stop: Some(stop),
            _worker: worker,
        })
    }
}

async fn accept(events: Events) -> Result<()> {
    let mut listener = listen(true)?;
    let mut tasks = tokio::task::JoinSet::new();
    let mut serial = 0_u64;
    loop {
        tokio::select! {
            Some(outcome) = tasks.join_next(), if !tasks.is_empty() => {
                if let Err(error) = outcome {
                    crate::log!("Deck connection: {error}");
                }
            }
            result = listener.connect(), if tasks.len() < 8 => {
                result?;
                let pipe = std::mem::replace(&mut listener, listen(false)?);
                serial += 1;
                tasks.spawn(serve(pipe, serial, events.clone()));
            }
        }
    }
}

async fn serve(pipe: NamedPipeServer, serial: u64, sender: Events) {
    if let Err(error) = session(pipe, serial, &sender).await
        && !error.downcast_ref::<std::io::Error>().is_some_and(|e| {
            matches!(
                e.kind(),
                std::io::ErrorKind::BrokenPipe | std::io::ErrorKind::UnexpectedEof
            )
        })
    {
        crate::log!("Deck connection: {error:#}");
    }
    sender.send(Event::Deck(Notice::Lost(serial)));
}

fn client(pipe: &NamedPipeServer) -> Result<u32> {
    let mut pid = 0;
    // SAFETY: Borrow this connected instance and a writable scalar.
    unsafe {
        GetNamedPipeClientProcessId(HANDLE(pipe.as_raw_handle()), &mut pid)?;
    }
    let path = wire::executable(pid)?;
    let installed =
        std::path::PathBuf::from(std::env::var_os("LOCALAPPDATA").context("Missing LocalAppData")?)
            .join("Deck/bin/deck-client.exe");
    let dev = std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
        .parent()
        .context("Missing development directory")?
        .join("deck/target/debug/deck-client.exe");
    ensure!(
        path == installed || path == dev,
        "Unrecognized Deck executable"
    );
    Ok(pid)
}

async fn session(pipe: NamedPipeServer, serial: u64, events: &Events) -> Result<()> {
    let pid = client(&pipe)?;
    exchange(pipe, serial, pid, events).await
}

async fn exchange(mut pipe: NamedPipeServer, serial: u64, pid: u32, events: &Events) -> Result<()> {
    let first =
        tokio::time::timeout(Duration::from_secs(2), wire::read::<Deck>(&mut pipe)).await??;
    ensure!(
        matches!(
            first,
            Deck::Register {
                version: wire::VERSION
            }
        ),
        "Unsupported Deck protocol"
    );
    let (out, mut receive) = mpsc::channel(16);
    let (preview, mut latest) = watch::channel(None);
    events.send(Event::Deck(Notice::Connected(Peer {
        serial,
        pid,
        out,
        preview,
    })));
    wire::write(
        &mut pipe,
        &Sotto::Ready {
            version: wire::VERSION,
        },
    )
    .await?;
    let (mut reader, mut writer) = tokio::io::split(pipe);
    let incoming = async {
        loop {
            let message = wire::read::<Deck>(&mut reader).await?;
            ensure!(events.queue.len() < 64, "Deck UI backlog");
            events.send(Event::Deck(Notice::Message(serial, message)));
        }
    };
    let outgoing = async {
        loop {
            tokio::select! {
                biased;
                message = receive.recv() => {
                    let Some(message) = message else { return Ok(()); };
                    wire::write(&mut writer, &message).await?;
                }
                changed = latest.changed() => {
                    changed?;
                    let preview = latest.borrow_and_update().clone();
                    if let Some(preview) = preview {
                        wire::write(&mut writer, preview.as_ref()).await?;
                    }
                }
            }
        }
    };
    tokio::select! {
        result = incoming => result,
        result = outgoing => result,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use tokio::net::windows::named_pipe::ClientOptions;

    #[test]
    fn named_pipe_checks_the_client_and_routes_unicode_messages() -> Result<()> {
        tokio::runtime::Builder::new_current_thread()
            .enable_all()
            .build()?
            .block_on(async { tokio::time::timeout(Duration::from_secs(3), probe()).await? })
    }

    async fn probe() -> Result<()> {
        let pid = std::process::id();
        let server = listen(true)?;
        let mut peer = ClientOptions::new()
            .security_qos_flags(0)
            .open(wire::name(pid))?;
        server.connect().await?;
        assert_eq!(
            client(&server).unwrap_err().to_string(),
            "Unrecognized Deck executable"
        );
        let (queue, inbox) = crossbeam_channel::unbounded();
        let events = Events { window: 0, queue };
        let drive = async {
            wire::write(
                &mut peer,
                &Deck::Register {
                    version: wire::VERSION,
                },
            )
            .await?;
            assert!(matches!(
                wire::read::<Sotto>(&mut peer).await?,
                Sotto::Ready {
                    version: wire::VERSION
                }
            ));
            let Event::Deck(Notice::Connected(connection)) = inbox.try_recv()? else {
                panic!("missing connection");
            };
            assert_eq!((connection.serial, connection.pid), (4, pid));
            connection.out.try_send(Sotto::Commit {
                id: 1,
                text: "音".into(),
            })?;
            assert!(
                matches!(wire::read::<Sotto>(&mut peer).await?, Sotto::Commit { id: 1, text } if text == "音")
            );
            wire::write(&mut peer, &Deck::Finish { id: 2 }).await?;
            while inbox.is_empty() {
                tokio::task::yield_now().await;
            }
            assert!(matches!(
                inbox.try_recv()?,
                Event::Deck(Notice::Message(4, Deck::Finish { id: 2 }))
            ));
            Ok(())
        };
        tokio::select! {
            result = drive => result,
            result = exchange(server, 4, pid, &events) => panic!("premature disconnect: {result:?}"),
        }
    }
}
