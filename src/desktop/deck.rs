//! Only a hotkey captured over a registered editor or a local microphone
//! click can bind an utterance. Losing that binding can never select Paste.
mod pipe;
mod wire;

use super::popup::Recovery;
use crate::{
    history::{Entry, History},
    speech::Utterance,
};
use anyhow::Result;
pub(super) use pipe::Server;
use std::{
    sync::Arc,
    time::{Duration, Instant},
};
use tokio::sync::{mpsc, watch};
use windows::{
    Win32::{
        Foundation::HWND,
        UI::WindowsAndMessaging::{GetForegroundWindow, GetPropW, GetWindowThreadProcessId},
    },
    core::w,
};
pub(super) use wire::{Deck, Outcome, Sotto};

#[derive(Clone)]
pub(super) struct Peer {
    serial: u64,
    pid: u32,
    out: mpsc::Sender<Sotto>,
    preview: watch::Sender<Option<Arc<Sotto>>>,
}

pub(super) enum Notice {
    Connected(Peer),
    Lost(u64),
    Message(u64, Deck),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) struct Address {
    pub window: isize,
    pub token: isize,
}

impl Address {
    pub fn current() -> Option<Self> {
        // SAFETY: Two scalar values for the posted gesture. The property
        // is an opaque generation counter, never dereferenced as a pointer.
        unsafe {
            let window = GetForegroundWindow();
            if window.is_invalid() {
                return None;
            }
            let token = GetPropW(window, w!("Sotto.Composer.v1")).0 as isize;
            (token != 0).then_some(Self {
                window: window.0 as isize,
                token,
            })
        }
    }
    pub fn preview_visible(self, foreground: HWND) -> bool {
        // Focus can remain on another control while the recording is visible.
        // SAFETY: Read a scalar property only from the original live window.
        self.window == foreground.0 as isize
            && self.token != 0
            && unsafe { GetPropW(foreground, w!("Sotto.Preview.v1")).0 as isize == self.token }
    }

    fn pid(self) -> Option<u32> {
        if self.window == 0 || self.token == 0 {
            return None;
        }
        let mut pid = 0;
        // SAFETY: Windows checks this borrowed handle and writes a PID.
        let thread = unsafe { GetWindowThreadProcessId(HWND(self.window as _), Some(&mut pid)) };
        (thread != 0).then_some(pid)
    }
}

pub(super) struct Route {
    peer: Option<Peer>,
    pub address: Address,
    pub id: u64,
    pub label: Option<String>,
    started: Instant,
}

impl Route {
    pub fn send(&self, message: Sotto) -> bool {
        let Some(peer) = &self.peer else {
            return false;
        };
        // Keep only the latest preview. It must never take a queue slot
        // needed to commit or cancel a dictation.
        if matches!(message, Sotto::Preview { .. }) {
            return peer.preview.send(Some(Arc::new(message))).is_ok();
        }
        peer.preview.send_replace(None);
        peer.out.try_send(message).is_ok()
    }
    pub fn connected(&self) -> bool {
        self.peer.as_ref().is_some_and(|p| !p.out.is_closed())
    }
    fn cancel(&self) {
        if self.connected() && !self.send(Sotto::Cancel { id: self.id }) {
            crate::log!("Deck cancellation could not be queued");
        }
    }
    pub fn matches(&self, serial: u64, id: u64) -> bool {
        self.id == id && self.peer.as_ref().is_some_and(|peer| peer.serial == serial)
    }
    pub fn accept(&mut self, label: String) -> bool {
        if self.label.is_some()
            || self.started.elapsed() > Duration::from_millis(300)
            || label.is_empty()
            || label.len() > 240
            || label.chars().any(char::is_control)
        {
            return false;
        }
        self.label = Some(label);
        true
    }
}

#[derive(Default)]
pub(super) struct Bridge {
    peers: Vec<Peer>,
    pub next: Option<Address>,
    pub active: Option<Route>,
    deliveries: Vec<Delivery>,
}

pub(super) struct Delivery {
    route: Route,
    utterance: Utterance,
    hold_ms: f64,
    released: Instant,
    sent: Instant,
}

impl Bridge {
    pub fn pending(&self) -> bool {
        !self.deliveries.is_empty()
    }

    pub fn connected(&mut self, peer: Peer) {
        self.peers.retain(|p| p.pid != peer.pid);
        self.peers.push(peer);
    }
    pub fn lost(&mut self, serial: u64) {
        self.peers.retain(|p| p.serial != serial);
    }
    pub fn permits(&self, serial: u64, address: Address) -> bool {
        let pid = address.pid();
        self.peers
            .iter()
            .any(|p| p.serial == serial && Some(p.pid) == pid)
    }
    pub fn refuse(&self, serial: u64, token: isize) {
        if let Some(peer) = self.peers.iter().find(|p| p.serial == serial)
            && peer.out.try_send(Sotto::Refused { token }).is_err()
        {
            crate::log!("Deck microphone disconnected");
        }
    }
    pub fn begin(&mut self, id: u64, reply: bool) {
        self.active = self.next.take().map(|address| {
            let pid = address.pid();
            let peer = self.peers.iter().find(|p| Some(p.pid) == pid).cloned();
            let route = Route {
                peer,
                address,
                id,
                label: None,
                started: Instant::now(),
            };
            if !route.send(Sotto::Begin {
                id,
                window: address.window,
                token: address.token,
                reply,
            }) {
                crate::log!("Deck target unavailable, holding dictation for recovery");
            }
            route
        });
    }
    pub fn cancel(&mut self) {
        if let Some(route) = self.active.take() {
            route.cancel();
        }
    }

    pub fn deliver(
        &mut self,
        utterance: Utterance,
        hold_ms: f64,
        released: Instant,
    ) -> Option<Delivery> {
        let route = self.active.take()?;
        let id = route.id;
        if utterance.text.is_empty() {
            route.cancel();
            return None;
        }
        let sent = route.label.is_some()
            && self.deliveries.len() < 8
            && utterance.text.len() <= 128 * 1024
            && route.send(Sotto::Commit {
                id,
                text: utterance.text.clone(),
            });
        let delivery = Delivery {
            route,
            utterance,
            hold_ms,
            released,
            sent: Instant::now(),
        };
        if sent {
            self.deliveries.push(delivery);
            None
        } else {
            delivery.route.cancel();
            Some(delivery)
        }
    }

    pub fn receipt(&mut self, serial: u64, id: u64) -> Option<Delivery> {
        let index = self
            .deliveries
            .iter()
            .position(|d| d.route.matches(serial, id))?;
        Some(self.deliveries.swap_remove(index))
    }

    pub fn expired(&mut self, closing: bool) -> impl Iterator<Item = Delivery> {
        // Observe Lost in UI queue order. A closed sender alone can still
        // have a final receipt waiting in the queue.
        let peers = &self.peers;
        self.deliveries.extract_if(.., move |delivery| {
            closing
                || delivery.sent.elapsed() > Duration::from_secs(3)
                || !peers
                    .iter()
                    .any(|peer| delivery.route.matches(peer.serial, delivery.route.id))
        })
    }
}

impl Delivery {
    pub fn record(
        self,
        outcome: Outcome,
        recovery: &mut Recovery,
        history: &mut History,
    ) -> Result<()> {
        let release_ms = self.released.elapsed().as_secs_f64() * 1000.;
        let pasted = outcome == Outcome::Inserted;
        if !pasted {
            let reason = if outcome == Outcome::Held {
                "Draft unavailable"
            } else {
                "Check draft before pasting"
            };
            let label = self.route.label.as_deref().unwrap_or("Deck");
            if let Err(error) =
                recovery.hold(self.utterance.text.clone(), format!("{reason}: {label}"))
            {
                crate::log!("Opening recovery: {error:#}");
            }
        }
        let action = if pasted { "insert" } else { "recovery" };
        crate::log!(
            "Deck {outcome:?} {} chars, final decode {:.0} ms, release to {action} {release_ms:.0} ms",
            self.utterance.text.chars().count(),
            self.utterance.finish_ms
        );
        let entry = Entry {
            app: "deck-client".into(),
            utterance: self.utterance,
            pasted,
            sent: false,
            hold_ms: self.hold_ms,
            release_ms,
        };
        history.record(entry)?;
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn route() -> (Route, mpsc::Receiver<Sotto>) {
        let (out, queue) = mpsc::channel(2);
        let route = Route {
            peer: Some(Peer {
                serial: 9,
                pid: 8,
                out,
                preview: watch::channel(None).0,
            }),
            address: Address {
                window: 1,
                token: 2,
            },
            id: 4,
            label: None,
            started: Instant::now(),
        };
        (route, queue)
    }

    #[test]
    fn only_the_matching_visible_preview_can_hide_the_overlay() -> Result<()> {
        use windows::Win32::{Foundation::HANDLE, UI::WindowsAndMessaging::*};
        // SAFETY: A hidden test window owned and destroyed by this thread.
        // Neither property refers to storage.
        unsafe {
            let window = crate::desktop::Window(CreateWindowExW(
                Default::default(),
                w!("STATIC"),
                w!("test"),
                WS_POPUP,
                0,
                0,
                1,
                1,
                None,
                None,
                None,
                None,
            )?);
            let target = Address {
                window: window.0.0 as isize,
                token: 9,
            };
            let value = Some(HANDLE(target.token as _));
            SetPropW(window.0, w!("Sotto.Composer.v1"), value)?;
            assert!(!target.preview_visible(window.0));
            RemovePropW(window.0, w!("Sotto.Composer.v1"))?;
            let (out, mut queue) = mpsc::channel(1);
            let mut bridge = Bridge::default();
            bridge.connected(Peer {
                serial: 9,
                pid: std::process::id(),
                out,
                preview: watch::channel(None).0,
            });
            assert!(bridge.permits(9, target));
            assert!(!bridge.permits(7, target));
            // The composer can blur between key-down and Begin.
            bridge.next = Some(target);
            bridge.begin(42, true);
            assert!(matches!(
                queue.try_recv(),
                Ok(Sotto::Begin { id: 42, window, token: 9, reply: true }) if window == target.window
            ));
            SetPropW(window.0, w!("Sotto.Preview.v1"), value)?;
            assert!(target.preview_visible(window.0));
            assert!(!target.preview_visible(HWND::default()));
            assert!(
                !Address {
                    token: 10,
                    ..target
                }
                .preview_visible(window.0)
            );
            RemovePropW(window.0, w!("Sotto.Preview.v1"))?;
            assert!(!target.preview_visible(window.0));
        }
        Ok(())
    }

    #[test]
    fn receipt_timeout_disconnect_and_replay_cannot_deliver_twice() {
        for outcome in ["received", "timeout", "disconnect", "shutdown"] {
            let (mut route, mut queue) = route();
            assert!(route.accept("machine / Claude".into()));
            let mut bridge = Bridge::default();
            bridge.connected(route.peer.clone().unwrap());
            bridge.active = Some(route);
            let speech = Utterance {
                text: "draft".into(),
                ..Default::default()
            };
            assert!(bridge.deliver(speech, 100., Instant::now()).is_none());
            assert!(bridge.pending());
            assert!(
                matches!(queue.try_recv(), Ok(Sotto::Commit { id: 4, text }) if text == "draft")
            );
            assert!(bridge.receipt(8, 4).is_none());
            assert!(bridge.receipt(9, 5).is_none());
            assert_eq!(bridge.expired(false).count(), 0);
            match outcome {
                "timeout" => bridge.deliveries[0].sent -= Duration::from_secs(4),
                "disconnect" => bridge.lost(9),
                "received" => {
                    assert!(bridge.receipt(9, 4).is_some());
                }
                _ => {}
            }
            assert_eq!(
                bridge.expired(outcome == "shutdown").count(),
                usize::from(outcome != "received")
            );
            assert!(!bridge.pending());
            assert!(bridge.receipt(9, 4).is_none());
            assert!(queue.is_empty());
        }
    }

    #[test]
    fn late_context_keeps_text_for_recovery() {
        let (mut route, mut queue) = route();
        route.started -= Duration::from_millis(301);
        assert!(!route.accept("machine / Claude".into()));
        let mut bridge = Bridge {
            active: Some(route),
            ..Default::default()
        };
        let speech = Utterance {
            text: "keep this".into(),
            ..Default::default()
        };
        let held = bridge.deliver(speech, 100., Instant::now()).unwrap();
        assert_eq!(held.utterance.text, "keep this");
        assert!(matches!(queue.try_recv(), Ok(Sotto::Cancel { id: 4 })));
        assert!(!bridge.pending());
    }

    #[test]
    fn stalled_previews_cannot_block_commit() {
        let (mut route, mut queue) = route();
        let (preview, latest) = watch::channel(None);
        route.peer.as_mut().unwrap().preview = preview;
        for index in 0..10 {
            route.send(Sotto::Preview {
                id: 4,
                stable: String::new(),
                tentative: index.to_string(),
            });
        }
        assert!(
            matches!(latest.borrow().as_deref(), Some(Sotto::Preview { tentative, .. }) if tentative == "9")
        );
        assert!(route.send(Sotto::Commit {
            id: 4,
            text: "final".into()
        }));
        assert!(latest.borrow().is_none());
        assert!(matches!(queue.try_recv(), Ok(Sotto::Commit { id: 4, .. })));
    }

    #[test]
    fn context_is_single_use_and_bound_to_the_connection() {
        let (mut route, _queue) = route();
        assert!(!route.matches(8, 4));
        assert!(!route.matches(9, 5));
        assert!(route.matches(9, 4));
        assert!(!route.accept("invalid\n".into()));
        assert!(route.accept("Linux / Claude".into()));
        assert!(!route.accept("Mac / Claude".into()));
    }
}
