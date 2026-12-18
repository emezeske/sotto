use super::{
    Event, Events, TRAY,
    audio::Capture,
    deck::{Address, Bridge, Deck, Notice, Outcome, Server, Sotto},
    focus::{self, Focus},
    keys::{self, Hook},
    paste::{self, Inserter},
    popup::{Overlay, Recovery},
    tray::{self, Action, State, Tray},
};
use crate::{
    SAMPLE_RATE,
    gesture::{Controller, Effect, Input, Key, Mode, Phase, wait_for_paste},
    history::{Entry, History},
    reply,
    speech::{
        Config, Utterance,
        live::{Command, Transcriber, Update},
    },
};
use anyhow::{Result, ensure};
use crossbeam_channel::Receiver;
use std::{
    path::PathBuf,
    time::{Duration, Instant},
};
use windows::Win32::{Foundation::*, UI::WindowsAndMessaging::*};

const WATCHDOG: usize = 2;
const PASTE: usize = 3;
const STOP: usize = 4;
const PREVIEW: usize = 5;
const REPLY_RUN: Duration = Duration::from_secs(30 * 60);

fn report(result: Result<()>) {
    if let Err(error) = result {
        crate::log!("{error:#}");
    }
}

fn foreground() -> HWND {
    // SAFETY: Only compare the current borrowed handle. Never dereference it.
    unsafe { GetForegroundWindow() }
}

fn watch_timer(window: HWND, id: usize, period: u32) -> Result<()> {
    // SAFETY: Window timer, no callback. The owner lives until shutdown.
    let timer = unsafe { SetTimer(Some(window), id, period, None) };
    ensure!(
        timer != 0,
        "Setting timer {id}: {}",
        windows::core::Error::from_thread()
    );
    Ok(())
}
fn cancel_timer(window: HWND, id: usize) {
    // SAFETY: Called only for a timer set on this UI window.
    if let Err(error) = unsafe { KillTimer(Some(window), id) } {
        crate::log!("Stopping timer {id}: {error}");
    }
}

pub struct Application {
    window: HWND,
    directory: PathBuf,
    origin: Instant,
    state: Controller,
    foreground: String,
    last_reply: Option<(HWND, Instant)>,
    waiting: Option<(Instant, Utterance)>,
    paste_timer: bool,
    placing: bool,
    models_ready: bool,
    audio_ready: bool,
    closing: bool,
    // Rust drops fields in declaration order. Stop producers first. The
    // transcriber exits on disconnection once capture drops its sender.
    hook: Option<Hook>,
    server: Server,
    deck: Bridge,
    capture: Capture,
    transcriber: Transcriber,
    focus: Focus,
    overlay: Overlay,
    recovery: Recovery,
    inserter: Inserter,
    tray: Tray,
    history: History,
}

impl Application {
    pub fn new(
        instance: HINSTANCE,
        window: HWND,
        directory: PathBuf,
        events: Events,
    ) -> Result<Self> {
        let config = Config::local(&directory);
        crate::log!("Starting; models in {}", config.models.display());
        let tray = Tray::new(window, TRAY)?;
        let history = History::new(directory.join("history"))?;
        let focus = Focus::new(events.clone())?;
        let notifications = events.clone();
        let transcriber = Transcriber::new(config, move |update| {
            notifications.send(Event::Speech(update))
        })?;
        let capture = Capture::new(transcriber.commands.clone(), events.clone())?;
        let mut application = Self {
            window,
            directory,
            origin: Instant::now(),
            state: Controller::default(),
            foreground: String::new(),
            last_reply: None,
            waiting: None,
            paste_timer: false,
            placing: false,
            models_ready: false,
            audio_ready: false,
            closing: false,
            hook: None,
            server: Server::new(events.clone())?,
            deck: Bridge::default(),
            capture,
            transcriber,
            focus,
            overlay: Overlay::new(instance, window)?,
            recovery: Recovery::new(instance, window)?,
            inserter: Inserter::new(window, events)?,
            tray,
            history,
        };
        watch_timer(window, WATCHDOG, 250)?;
        match Hook::new(instance, window) {
            Ok(hook) => {
                application.hook = Some(hook);
                crate::log!("Keyboard hook and raw input registered");
            }
            Err(error) => application.fail(error),
        }
        Ok(application)
    }

    pub fn pump(mut self, inbox: Receiver<Event>) -> Result<()> {
        let mut message = MSG::default();
        while !self.closing {
            // SAFETY: The thread owns the queue and all addressed windows.
            // TranslateMessage reports whether translation applied.
            unsafe {
                match GetMessageW(&mut message, None, 0, 0).0 {
                    -1 => return Err(windows::core::Error::from_thread().into()),
                    0 => break,
                    _ => {}
                }
                report(self.recovery.handle(&message));
                let _ = TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            while let Ok(event) = inbox.try_recv() {
                if let Err(error) = self.handle(event) {
                    self.fail(error);
                }
                if self.closing {
                    break;
                }
            }
        }
        // No callbacks can start a new dictation after the hook is gone.
        drop(self.hook.take());
        self.expire_deliveries(true);
        drop(self.server);
        drop(self.capture);
        drop(self.transcriber);
        drop(self.focus);
        for event in inbox.try_iter() {
            if let Event::Edit(edit) = event {
                report(self.history.edit(edit));
            }
        }
        if self.inserter.pending() {
            report(self.inserter.restore(false));
        }
        self.history.flush()
    }

    fn fail(&mut self, error: anyhow::Error) {
        crate::log!("Dictation failed: {error:#}");
        if matches!(self.state.phase, Phase::Recording(_)) {
            report(self.command(Command::Cancel));
        }
        self.deck.cancel();
        keys::target(None);
        self.waiting = None;
        self.focus.finish();
        self.stop_paste_timer();
        if matches!(self.state.phase, Phase::Recording(_) | Phase::Finalizing) {
            cancel_timer(self.window, PREVIEW);
        }
        keys::watch(false);
        self.overlay.hide();
        self.state.phase = Phase::Failed;
        report(self.capture.enable(false));
        report(self.tray.set(State::Failed));
        self.closing = self.state.stopping;
    }
    fn command(&self, command: Command) -> Result<()> {
        self.transcriber
            .commands
            .try_send(command)
            .map_err(|error| anyhow::anyhow!("Transcriber: {error}"))
    }

    fn handle(&mut self, event: Event) -> Result<()> {
        match event {
            Event::Close => self.input(Input::Close)?,
            Event::Deck(event) => self.deck_event(event)?,
            Event::Key(input, address) => {
                if matches!(input, Input::Down(_))
                    && matches!(self.state.phase, Phase::Idle | Phase::Finalizing)
                {
                    self.deck.next = address;
                }
                // Release the suppressed key even when paused or loading.
                if input == Input::Up(Key::Reply) {
                    report(paste::release_without_menu(keys::code(Key::Reply)));
                }
                if matches!(input, Input::Down(_))
                    && self.models_ready
                    && !self.audio_ready
                    && !self.state.paused
                    && matches!(
                        self.state.phase,
                        Phase::Idle | Phase::Loading | Phase::Finalizing
                    )
                {
                    self.capture.enable(true)?;
                    return Ok(());
                }
                self.input(input)?;
            }
            Event::Raw(count) => {
                if let Some(hook) = &mut self.hook {
                    hook.check(count)?;
                }
            }
            Event::Taskbar => report(self.tray.add()),
            Event::Clipboard => self.try_paste()?,
            Event::Tray => report(self.menu()),
            Event::Timer(timer) => self.timer(timer)?,
            Event::Speech(update) => self.speech(update)?,
            Event::Audio(ready) => {
                self.audio_ready = ready;
                if self.state.phase == Phase::Failed || self.state.paused {
                    return Ok(());
                }
                if ready {
                    crate::log!("Audio: receiving 16 kHz mono microphone samples");
                    if self.state.phase == Phase::Loading {
                        self.input(Input::Ready)?;
                    } else if self.state.phase == Phase::Idle {
                        report(self.tray.set(State::Idle));
                    }
                    crate::log!("Ready for dictation");
                } else {
                    crate::log!("Dictation failed: microphone unavailable");
                    self.input(Input::AudioLost)?;
                    report(self.tray.set(State::Failed));
                }
            }
            Event::Focus => {
                if self.waiting.is_some() {
                    self.try_paste()?;
                } else if self.placing
                    && let Some(verdict) = self.focus.verdict()
                {
                    self.placing = false;
                    report(self.overlay.place(verdict.anchor));
                }
            }
            Event::Edit(edit) => {
                crate::log!(
                    "Watched the paste for {:.1} s: {} ({})",
                    edit.watched_seconds,
                    edit.kind.unwrap_or("not found"),
                    edit.end_reason
                );
                report(self.history.edit(edit));
            }
        }
        Ok(())
    }

    fn menu(&mut self) -> Result<()> {
        match self.tray.menu(&self.history.recent, self.state.paused)? {
            Action::Copy(index) => {
                if let Some(text) = self.history.recent.get(index) {
                    paste::copy(self.window, text)?;
                }
            }
            Action::OpenFolder => tray::open_folder(&self.directory)?,
            Action::Login => tray::toggle_login()?,
            Action::Pause => self.input(Input::Pause(!self.state.paused))?,
            Action::Quit => self.input(Input::Close)?,
            Action::None => {}
        }
        Ok(())
    }

    fn deck_event(&mut self, event: Notice) -> Result<()> {
        let (serial, message) = match event {
            Notice::Connected(peer) => {
                self.deck.connected(peer);
                return Ok(());
            }
            Notice::Lost(serial) => {
                self.deck.lost(serial);
                return Ok(());
            }
            Notice::Message(serial, message) => (serial, message),
        };
        let owns = |id| {
            self.deck
                .active
                .as_ref()
                .is_some_and(|r| r.matches(serial, id))
        };
        match message {
            Deck::Start {
                window,
                token,
                reply,
            } => {
                let address = Address { window, token };
                if self.state.phase != Phase::Idle
                    || self.state.paused
                    || self.state.stopping
                    || !self.audio_ready
                    || !self.deck.permits(serial, address)
                    || foreground().0 as isize != window
                {
                    self.deck.refuse(serial, token);
                } else {
                    self.deck.next = Some(address);
                    let key = if reply { Key::Reply } else { Key::Dictate };
                    self.input(Input::Down(key))?;
                    self.input(Input::Up(key))?;
                }
            }
            Deck::Finish { id } if owns(id) => self.input(Input::Finish)?,
            Deck::Cancel { id } if owns(id) => self.input(Input::Cancel)?,
            Deck::Context { id, label, terms } if owns(id) => {
                if let Some(route) = &mut self.deck.active
                    && route.accept(label)
                {
                    self.command(Command::Context(id, terms))?;
                }
            }
            Deck::Result { id, outcome } => {
                if let Some(delivery) = self.deck.receipt(serial, id) {
                    report(delivery.record(outcome, &mut self.recovery, &mut self.history));
                }
            }
            _ => {}
        }
        Ok(())
    }

    fn preview_deck(&mut self) -> Result<()> {
        if let Some(route) = &self.deck.active {
            let hidden = route.label.is_some()
                && route.connected()
                && route.address.preview_visible(foreground());
            self.overlay
                .deck(hidden, Some(route.label.as_deref().unwrap_or("Deck")))?;
        }
        Ok(())
    }

    fn expire_deliveries(&mut self, closing: bool) {
        for delivery in self.deck.expired(closing) {
            report(delivery.record(Outcome::Unknown, &mut self.recovery, &mut self.history));
        }
    }

    fn timer(&mut self, timer: usize) -> Result<()> {
        self.expire_deliveries(false);
        match timer {
            paste::RESTORE_TIMER => report(self.inserter.on_timer()),
            WATCHDOG if self.state.phase != Phase::Failed => {
                if let Some(hook) = &self.hook {
                    hook.check_post()?;
                }
                if let Phase::Recording(mode) = self.state.phase {
                    let held = keys::pressed(self.state.key);
                    if mode == Mode::Held && !held {
                        crate::log!(
                            "The hotkey is up but its key-up never arrived; ending the dictation"
                        );
                        keys::forget();
                    }
                    self.input(Input::Check(held))?;
                }
            }
            PASTE => self.try_paste()?,
            STOP => {
                cancel_timer(self.window, STOP);
                self.input(Input::Close)?;
            }
            PREVIEW => {
                report(self.preview_deck());
                report(self.overlay.tick());
            }
            _ => {}
        }
        Ok(())
    }

    fn speech(&mut self, update: Update) -> Result<()> {
        match update {
            Update::Ready if self.state.phase != Phase::Failed => {
                self.models_ready = true;
                if self.state.paused {
                    self.input(Input::Ready)?;
                } else {
                    self.capture.enable(true)?;
                }
            }
            Update::Failed(error) => anyhow::bail!("{error}"),
            Update::Partial(id, text, preview)
                if id == self.state.id
                    && matches!(self.state.phase, Phase::Recording(_) | Phase::Finalizing) =>
            {
                if let Some(route) = &self.deck.active
                    && route.label.is_some()
                    && route.connected()
                    && !route.send(Sotto::Preview {
                        id,
                        stable: text.clone(),
                        tentative: preview.clone(),
                    })
                {
                    crate::log!("Deck preview disconnected");
                }
                report(self.overlay.partial(text, preview));
            }
            Update::Silence(id, heard) => self.input(Input::Silence(id, heard))?,
            Update::Final(id, result)
                if id == self.state.id
                    && self.state.phase == Phase::Finalizing
                    && self.waiting.is_none() =>
            {
                self.overlay.hide();
                cancel_timer(self.window, PREVIEW);
                if self.deck.active.is_some() {
                    let held = self
                        .state
                        .released
                        .saturating_sub(self.state.pressed)
                        .as_secs_f64()
                        * 1000.;
                    if let Some(delivery) =
                        self.deck
                            .deliver(result, held, self.origin + self.state.released)
                    {
                        report(delivery.record(
                            Outcome::Held,
                            &mut self.recovery,
                            &mut self.history,
                        ));
                    }
                    self.input(Input::Delivered)?;
                    return Ok(());
                }
                self.waiting = Some((Instant::now(), result));
                self.try_paste()?;
            }
            _ => {}
        }
        Ok(())
    }

    fn input(&mut self, input: Input) -> Result<()> {
        let phase = self.state.phase;
        let effect = self.state.handle(input, self.origin.elapsed());
        let reply = self.state.key == Key::Reply;
        if matches!(input, Input::Pause(_)) && effect != Effect::None {
            crate::log!(
                "Dictation {}",
                if self.state.paused {
                    "paused"
                } else {
                    "resumed"
                }
            );
        }
        match effect {
            Effect::Begin => {
                self.deck.begin(self.state.id, reply);
                keys::target(self.deck.active.as_ref().map(|route| route.address));
                self.command(Command::Begin(self.state.id))?;
                report(self.tray.set(State::Recording));
                self.recovery.hide();
                self.overlay.start(reply);
                watch_timer(self.window, PREVIEW, 50)?;
                self.placing = self.deck.active.is_none();
                if self.placing {
                    self.foreground = focus::foreground_app();
                    report(self.focus.inspect(self.state.id, reply, false));
                } else {
                    // Let Deck draw before the first preview timer tick.
                    self.last_reply = None;
                }
            }
            Effect::HandsFree => {
                keys::watch(true);
                crate::log!("Hands-free dictation");
            }
            Effect::UntilTold => {
                self.overlay.listen_until_told();
                crate::log!("Double tap: listening until a tap or a key");
            }
            Effect::Finish(reason) => {
                if matches!(phase, Phase::Recording(Mode::UntilPause | Mode::UntilTold)) {
                    crate::log!("Hands-free dictation ended by {reason}");
                }
                keys::watch(false);
                keys::target(None);
                self.command(Command::End)?;
                self.placing = false;
                // Run the focus check alongside the final decode.
                if self.deck.active.is_none() {
                    report(self.focus.inspect(self.state.id, false, reply));
                }
                report(self.tray.set(State::Transcribing));
            }
            Effect::Cancel(reason) => {
                keys::target(None);
                self.deck.cancel();
                keys::watch(false);
                self.focus.finish();
                self.command(Command::Cancel)?;
                self.placing = false;
                self.overlay.hide();
                cancel_timer(self.window, PREVIEW);
                crate::log!("Cancelled: {reason}");
                self.idle()?;
            }
            Effect::Pause => {
                if phase == Phase::Idle || phase == Phase::Loading {
                    self.idle()?;
                }
            }
            Effect::Resume => {
                if self.models_ready && matches!(phase, Phase::Idle | Phase::Loading) {
                    report(self.tray.set(State::Loading));
                    self.capture.enable(true)?;
                }
            }
            Effect::Idle => self.idle()?,
            Effect::DeferClose => {
                crate::log!("Asked to stop during a dictation; stopping once it is pasted")
            }
            Effect::Close => {
                if self.inserter.pending() || self.deck.pending() {
                    self.state.stopping = true;
                    watch_timer(self.window, STOP, 500)?;
                } else {
                    self.closing = true;
                }
            }
            Effect::None => {}
        }
        Ok(())
    }

    fn idle(&mut self) -> Result<()> {
        if self.state.stopping {
            // Restore the clipboard before a requested rebuild closes us.
            watch_timer(self.window, STOP, 500)?;
        } else if self.state.paused {
            self.audio_ready = false;
            self.capture.enable(false)?;
            report(self.tray.set(State::Paused));
        } else {
            report(self.tray.set(if self.audio_ready {
                State::Idle
            } else {
                State::Failed
            }));
        }
        Ok(())
    }

    fn stop_paste_timer(&mut self) {
        if std::mem::take(&mut self.paste_timer) {
            cancel_timer(self.window, PASTE);
        }
    }

    fn retry_paste(&mut self) -> Result<()> {
        if !self.paste_timer {
            watch_timer(self.window, PASTE, 15)?;
            self.paste_timer = true;
        }
        Ok(())
    }

    fn try_paste(&mut self) -> Result<()> {
        let Some((since, result)) = &self.waiting else {
            return Ok(());
        };
        let elapsed = since.elapsed();
        let verdict = self.focus.verdict();
        if wait_for_paste(elapsed, verdict.is_none(), keys::modifier()) {
            return self.retry_paste();
        }
        let snapshot =
            if result.text.is_empty() || verdict.as_ref().is_some_and(|focus| !focus.takes_text) {
                None
            } else {
                let Some(saved) = self.inserter.snapshot(self.state.id).transpose() else {
                    return self.retry_paste();
                };
                Some(saved)
            };
        if elapsed >= Duration::from_millis(15) {
            crate::log!("Held the paste {} ms", elapsed.as_millis());
        }
        let (_, result) = self.waiting.take().unwrap();
        self.stop_paste_timer();
        let enter = self.state.enter;
        if result.text.is_empty() {
            self.focus.finish();
            crate::log!(
                "Heard nothing in {:.1} s of audio",
                result.audio.len() as f64 / SAMPLE_RATE as f64
            );
            if enter {
                self.last_reply = None;
                report(paste::press_enter());
            }
        } else {
            self.deliver(result, verdict, enter, snapshot);
        }
        self.input(Input::Delivered)
    }

    fn deliver(
        &mut self,
        result: Utterance,
        verdict: Option<focus::Verdict>,
        enter: bool,
        snapshot: Option<Result<paste::Saved>>,
    ) {
        let selection = self.focus.finish();
        let replying = self.state.key == Key::Reply;
        let text = if replying {
            if selection.is_empty() {
                crate::log!("Reply: nothing selected, or selection unavailable");
            } else {
                crate::log!("Reply: quoting {} characters", selection.chars().count());
            }
            let follows = self
                .last_reply
                .is_some_and(|(window, time)| window == foreground() && time.elapsed() < REPLY_RUN);
            reply::quoted(&selection, &result.text, follows)
        } else {
            result.text.clone()
        };
        // A stalled inspection counts as unknown after the 200 ms budget.
        let pasted = if let Some(snapshot) = snapshot {
            let separated;
            let insertion = if enter {
                text.as_str()
            } else {
                separated = format!("{text} ");
                &separated
            };
            match snapshot.and_then(|snapshot| self.inserter.insert(insertion, enter, snapshot)) {
                Ok(()) => true,
                Err(error) => {
                    crate::log!("Paste failed: {error:#}");
                    false
                }
            }
        } else {
            false
        };
        let release_ms = self
            .origin
            .elapsed()
            .saturating_sub(self.state.released)
            .as_secs_f64()
            * 1000.;
        if !pasted {
            report(self.recovery.show(text));
        }
        if pasted && replying && !enter {
            self.last_reply = Some((foreground(), Instant::now()));
        } else if enter {
            self.last_reply = None;
        }
        let hold_ms = (self.state.released - self.state.pressed).as_secs_f64() * 1000.;
        let description = verdict
            .as_ref()
            .map_or("still inspecting", |focus| focus.description.as_str());
        let outcome = match (pasted, enter) {
            (true, true) => "Pasted and sent",
            (true, false) => "Pasted",
            _ => "Could not paste",
        };
        crate::log!(
            "{outcome} {} chars into {} ({description}): held {hold_ms:.0} ms, {} segments, final decode {:.0} ms, release to insert {release_ms:.0} ms",
            result.text.chars().count(),
            self.foreground,
            result.segments,
            result.finish_ms
        );
        // Only the dictated span belongs in history. Never include a quoted
        // selection, even for the post-paste edit tracker.
        let dictated = result.text.clone();
        let entry = Entry {
            app: self.foreground.clone(),
            utterance: result,
            pasted,
            sent: pasted && enter,
            hold_ms,
            release_ms,
        };
        match self.history.record(entry) {
            Ok(id) if pasted && !enter => report(self.focus.watch(id, dictated)),
            Err(error) => crate::log!("Recording dictation: {error:#}"),
            _ => {}
        }
    }
}
