use crossterm::event::KeyCode;
use std::io;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Action {
    Continue,
    Back,
    Select,
    Quit,
    Timeout,
}

pub trait Screen {
    fn draw(&self) -> io::Result<()>;
    fn handle_key(&mut self, code: KeyCode) -> Action;
    fn selected_index(&self) -> Option<usize> {
        None
    }
    /// Update the status line shown at the bottom of the screen.
    /// The default implementation is a no-op for screens that have no status line.
    fn set_status(&mut self, _msg: &str) {}
    /// Persistent line under the header (e.g. the selected kernel).
    fn set_subtitle(&mut self, _msg: Option<String>) {}
    /// Seconds left before an automatic boot; `None` hides the countdown.
    fn set_countdown(&mut self, _secs: Option<u64>) {}
}
