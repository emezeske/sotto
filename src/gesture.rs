use std::time::Duration;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Key {
    Dictate,
    Reply,
}
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Mode {
    Held,
    UntilPause,
    UntilTold,
}
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Phase {
    Loading,
    Idle,
    Recording(Mode),
    Finalizing,
    Failed,
}
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Input {
    Down(Key),
    Up(Key),
    Escape,
    Cancel,
    Finish,
    Enter,
    Other,
    Silence(u64, bool),
    Check(bool),
    AudioLost,
    Ready,
    Pause(bool),
    Delivered,
    Close,
}
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Effect {
    Begin,
    HandsFree,
    UntilTold,
    Finish(&'static str),
    Cancel(&'static str),
    Idle,
    Pause,
    Resume,
    Close,
    DeferClose,
    None,
}

pub struct Controller {
    pub phase: Phase,
    pub paused: bool,
    pub stopping: bool,
    pub id: u64,
    pub key: Key,
    pub pressed: Duration,
    pub released: Duration,
    pub enter: bool,
    pending: Option<(Key, Duration)>,
}

impl Default for Controller {
    fn default() -> Self {
        Self {
            phase: Phase::Loading,
            paused: false,
            stopping: false,
            id: 0,
            key: Key::Dictate,
            pressed: Duration::ZERO,
            released: Duration::ZERO,
            enter: false,
            pending: None,
        }
    }
}

impl Controller {
    fn begin(&mut self, key: Key, now: Duration) -> Effect {
        self.id += 1;
        self.key = key;
        self.enter = false;
        self.pressed = now;
        self.phase = Phase::Recording(Mode::Held);
        Effect::Begin
    }
    fn cancel(&mut self, reason: &'static str) -> Effect {
        self.phase = Phase::Idle;
        Effect::Cancel(reason)
    }
    fn finish(&mut self, now: Duration, reason: &'static str) -> Effect {
        self.released = now;
        self.phase = Phase::Finalizing;
        Effect::Finish(reason)
    }
    pub fn handle(&mut self, input: Input, now: Duration) -> Effect {
        use Mode::*;
        use Phase::*;
        let elapsed = now.saturating_sub(self.pressed);
        match input {
            Input::AudioLost => {
                self.pending = None;
                if matches!(self.phase, Recording(_)) {
                    return self.cancel("microphone unavailable");
                }
            }
            Input::Cancel if matches!(self.phase, Recording(_) | Finalizing) => {
                self.pending = None;
                return self.cancel("microphone cancel");
            }
            Input::Ready if self.phase == Loading => {
                self.phase = Idle;
                return Effect::Idle;
            }
            Input::Close if !matches!(self.phase, Recording(_) | Finalizing) => {
                return Effect::Close;
            }
            Input::Close => {
                self.pending = None;
                self.stopping = true;
                return Effect::DeferClose;
            }
            Input::Pause(value) if self.paused != value => {
                self.paused = value;
                self.pending = None;
                if value && matches!(self.phase, Recording(_)) {
                    return self.cancel("paused");
                }
                return if value { Effect::Pause } else { Effect::Resume };
            }
            Input::Delivered if self.phase == Finalizing => {
                self.phase = Idle;
                if let Some((key, pressed)) = self.pending.take()
                    && !self.paused
                    && !self.stopping
                {
                    // Time held starts at the actual press, including any
                    // delay while the previous result was being pasted.
                    return self.begin(key, pressed);
                }
                return Effect::Idle;
            }
            Input::Down(key) if !self.paused => match self.phase {
                Recording(UntilPause)
                    if self.key == key && elapsed < Duration::from_millis(500) =>
                {
                    self.phase = Recording(UntilTold);
                    return Effect::UntilTold;
                }
                Recording(UntilPause | UntilTold) => return self.finish(now, "a tap"),
                Idle if !self.stopping => return self.begin(key, now),
                Finalizing if !self.stopping => self.pending = Some((key, now)),
                _ => {}
            },
            Input::Up(key) => {
                if self.pending.is_some_and(|(held, _)| held == key) {
                    self.pending = None;
                }
            }
            Input::Other | Input::Escape | Input::Enter => self.pending = None,
            _ => {}
        }
        let Recording(mode) = self.phase else {
            return Effect::None;
        };
        match input {
            Input::Finish => self.finish(now, "microphone"),
            Input::Up(key) if key == self.key && mode == Held => {
                if elapsed < Duration::from_millis(250) {
                    self.phase = Recording(UntilPause);
                    return Effect::HandsFree;
                }
                self.finish(now, "release")
            }
            Input::Other | Input::Escape | Input::Enter if mode == Held => {
                self.cancel("another key was pressed with the hotkey")
            }
            Input::Escape => self.cancel("Esc during a hands-free dictation"),
            Input::Enter => {
                self.enter = true;
                self.finish(now, "Enter")
            }
            Input::Other => self.finish(now, "another key"),
            Input::Silence(id, heard) if self.id == id && mode == UntilPause => {
                if heard {
                    self.finish(now, "a pause")
                } else {
                    self.cancel("no speech after the tap")
                }
            }
            Input::Check(false) if mode == Held => self.handle(Input::Up(self.key), now),
            // A television or music can keep the VAD hearing speech
            // indefinitely. A 30-minute double tap was likely forgotten.
            Input::Check(_) if mode == UntilPause && elapsed >= Duration::from_secs(600) => {
                self.finish(now, "its 10 minute limit")
            }
            Input::Check(_) if mode == UntilTold && elapsed >= Duration::from_secs(1800) => {
                self.cancel("a double-tap dictation reached its 30 minute limit")
            }
            _ => Effect::None,
        }
    }
}

pub fn wait_for_paste(elapsed: Duration, focus_pending: bool, modifier: bool) -> bool {
    (focus_pending && elapsed < Duration::from_millis(200))
        || (modifier && elapsed < Duration::from_millis(1500))
}

#[cfg(test)]
mod tests {
    use super::*;
    use Input::*;
    use Key::*;
    fn event(state: &mut Controller, input: Input, ms: u64) -> Effect {
        state.handle(input, Duration::from_millis(ms))
    }
    fn recording() -> Controller {
        let mut state = Controller::default();
        assert_eq!(event(&mut state, Down(Dictate), 0), Effect::None);
        assert_eq!(event(&mut state, Ready, 0), Effect::Idle);
        assert_eq!(event(&mut state, Down(Dictate), 0), Effect::Begin);
        state
    }
    fn tapped() -> Controller {
        let mut state = recording();
        assert_eq!(event(&mut state, Up(Dictate), 249), Effect::HandsFree);
        state
    }
    #[test]
    fn hold_release_chords_and_lost_up() {
        for input in [Up(Dictate), Check(false)] {
            assert_eq!(
                event(&mut recording(), input, 250),
                Effect::Finish("release")
            );
        }
        for input in [Escape, Enter, Other] {
            assert!(matches!(
                event(&mut recording(), input, 50),
                Effect::Cancel(_)
            ));
        }
        let mut state = recording();
        for input in [Up(Reply), Down(Dictate), Silence(1, true), Check(true)] {
            assert_eq!(event(&mut state, input, 3600000), Effect::None);
        }
    }
    #[test]
    fn tap_double_and_third() {
        for (key, ms) in [(Reply, 300), (Dictate, 500)] {
            assert_eq!(event(&mut tapped(), Down(key), ms), Effect::Finish("a tap"));
        }
        let mut state = tapped();
        assert_eq!(event(&mut state, Down(Dictate), 499), Effect::UntilTold);
        for input in [Up(Dictate), Silence(1, true), Silence(1, false)] {
            assert_eq!(event(&mut state, input, 500), Effect::None);
        }
        assert_eq!(
            event(&mut state, Down(Dictate), 501),
            Effect::Finish("a tap")
        );
    }
    #[test]
    fn silence_and_command_keys() {
        assert_eq!(event(&mut tapped(), Silence(0, true), 500), Effect::None);
        assert_eq!(
            event(&mut tapped(), Silence(1, true), 500),
            Effect::Finish("a pause")
        );
        for input in [Escape, Silence(1, false)] {
            assert!(matches!(
                event(&mut tapped(), input, 500),
                Effect::Cancel(_)
            ));
        }
        for input in [Enter, Other] {
            let mut state = tapped();
            assert!(matches!(event(&mut state, input, 500), Effect::Finish(_)));
            assert_eq!(state.enter, input == Enter);
        }
    }
    #[test]
    fn microphone_can_cancel_until_dispatch_and_finish_without_sending() {
        for mut state in [recording(), tapped()] {
            assert_eq!(event(&mut state, Finish, 300), Effect::Finish("microphone"));
            assert!(!state.enter);
            assert!(matches!(event(&mut state, Cancel, 301), Effect::Cancel(_)));
            assert_eq!(state.phase, Phase::Idle);
            assert_eq!(event(&mut state, Delivered, 302), Effect::None);
        }
    }

    #[test]
    fn time_limits() {
        let mut state = tapped();
        assert_eq!(event(&mut state, Check(false), 599999), Effect::None);
        assert!(matches!(
            event(&mut state, Check(false), 600000),
            Effect::Finish(_)
        ));
        let mut state = tapped();
        event(&mut state, Down(Dictate), 300);
        for ms in [600000, 1799999] {
            assert_eq!(event(&mut state, Check(false), ms), Effect::None);
        }
        assert!(matches!(
            event(&mut state, Check(false), 1800000),
            Effect::Cancel(_)
        ));
    }
    #[test]
    fn pending_press_and_deferred_close() {
        let mut state = tapped();
        event(&mut state, Enter, 300);
        event(&mut state, Down(Reply), 400);
        assert_eq!(event(&mut state, Delivered, 700), Effect::Begin);
        assert!(!state.enter);
        assert_eq!(state.id, 2);
        assert_eq!(event(&mut state, Up(Reply), 720), Effect::Finish("release"));
        event(&mut state, Down(Reply), 730);
        assert_eq!(event(&mut state, Close, 740), Effect::DeferClose);
        assert_eq!(event(&mut state, Delivered, 750), Effect::Idle);
        assert_eq!(event(&mut state, Down(Reply), 760), Effect::None);
        assert_eq!(event(&mut state, Close, 800), Effect::Close);
    }
    #[test]
    fn pending_release_pause_and_resume() {
        for input in [Other, Up(Reply), Pause(true)] {
            let mut state = recording();
            event(&mut state, Up(Dictate), 300);
            event(&mut state, Down(Reply), 320);
            event(&mut state, input, 340);
            assert_eq!(event(&mut state, Delivered, 380), Effect::Idle);
        }
        let mut state = tapped();
        assert!(matches!(
            event(&mut state, Pause(true), 300),
            Effect::Cancel(_)
        ));
        assert_eq!(event(&mut state, Down(Dictate), 400), Effect::None);
        assert_eq!(event(&mut state, Pause(false), 450), Effect::Resume);
        assert_eq!(event(&mut state, Down(Reply), 500), Effect::Begin);
    }
    #[test]
    fn microphone_loss_cancels_capture_but_preserves_a_final_decode() {
        assert!(matches!(
            event(&mut tapped(), AudioLost, 300),
            Effect::Cancel(_)
        ));
        let mut state = recording();
        event(&mut state, Up(Dictate), 300);
        event(&mut state, Down(Reply), 320);
        assert_eq!(event(&mut state, AudioLost, 330), Effect::None);
        assert_eq!(state.phase, Phase::Finalizing);
        assert_eq!(event(&mut state, Delivered, 380), Effect::Idle);
    }
    #[test]
    fn focus_and_modifier_deadlines() {
        for (focus, modifier, limit) in
            [(true, false, 200), (false, true, 1500), (true, true, 1500)]
        {
            assert!(wait_for_paste(
                Duration::from_millis(limit - 1),
                focus,
                modifier
            ));
            assert!(!wait_for_paste(
                Duration::from_millis(limit),
                focus,
                modifier
            ));
        }
    }
}
