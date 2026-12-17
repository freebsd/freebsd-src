use crate::screen::{Action, Screen};
use crate::theme::{Theme, LOGO};
use crossterm::{
    cursor::MoveTo,
    event::KeyCode,
    queue,
    style::{Print, ResetColor, SetForegroundColor},
    terminal::{self, Clear, ClearType},
};
use std::io::{self, Write};

/// Width of the horizontal border for a boxed title (title plus padding).
/// Counts characters, not bytes, so non-ASCII titles stay aligned.
pub fn title_border_width(title: &str) -> usize {
    title.chars().count() + 2
}

/// Truncate `text` to at most `max_cols` characters (appending `…` if cut) so
/// lines never wrap and corrupt rows below on narrow terminals.
pub fn truncate_to_cols(text: &str, max_cols: usize) -> String {
    if max_cols == 0 {
        return String::new();
    }
    let count = text.chars().count();
    if count <= max_cols {
        return text.to_owned();
    }
    if max_cols == 1 {
        return "…".to_owned();
    }
    let mut out: String = text.chars().take(max_cols - 1).collect();
    out.push('…');
    out
}

/// Compute the inclusive-start, exclusive-end viewport slice `[start, end)`
/// keeping `selected` visible inside `max_visible` rows.
pub fn visible_window(total: usize, selected: usize, max_visible: usize) -> (usize, usize) {
    if total == 0 || max_visible == 0 {
        return (0, 0);
    }
    if total <= max_visible {
        return (0, total);
    }
    let clamped_selected = selected.min(total - 1);
    let half = max_visible / 2;
    let start = clamped_selected
        .saturating_sub(half)
        .min(total - max_visible);
    (start, start + max_visible)
}

/// Return whether the ASCII logo fits without scrolling or clipping on a
/// terminal of `(term_cols, term_rows)`.
pub fn should_render_logo(
    show_logo: bool,
    item_count: usize,
    has_countdown: bool,
    term_cols: u16,
    term_rows: u16,
) -> bool {
    if !show_logo {
        return false;
    }
    let logo_width = LOGO.lines().map(|l| l.chars().count()).max().unwrap_or(0);
    if usize::from(term_cols) < logo_width {
        return false;
    }
    let logo_rows = LOGO.lines().count() + 1;
    let base_rows = 9 + item_count + usize::from(has_countdown);
    logo_rows + base_rows < usize::from(term_rows)
}

pub struct Menu {
    title: String,
    items: Vec<String>,
    selected: usize,
    status: String,
    is_error_status: bool,
    subtitle: Option<String>,
    countdown: Option<u64>,
    theme: Theme,
    show_logo: bool,
}

impl Menu {
    pub fn new(title: &str, items: Vec<String>) -> Self {
        Self {
            title: title.to_owned(),
            items,
            selected: 0,
            status: "Ready".to_owned(),
            is_error_status: false,
            subtitle: None,
            countdown: None,
            theme: Theme::ameos(),
            show_logo: false,
        }
    }

    pub fn with_logo(mut self, show_logo: bool) -> Self {
        self.show_logo = show_logo;
        self
    }

    /// Select an item directly (clamped to the list).
    pub fn with_selected(mut self, index: usize) -> Self {
        self.selected = index.min(self.items.len().saturating_sub(1));
        self
    }

    /// Show `msg` in the error colour until the next navigation key.
    pub fn set_error_status(&mut self, msg: &str) {
        self.status = msg.to_owned();
        self.is_error_status = true;
    }

    fn reset_status(&mut self) {
        self.status = "Ready".to_owned();
        self.is_error_status = false;
    }

    fn move_to(&mut self, index: usize) {
        self.selected = index;
        self.reset_status();
    }

    #[cfg(test)]
    fn title(&self) -> &str {
        &self.title
    }
}

impl Screen for Menu {
    fn draw(&self) -> io::Result<()> {
        let mut stdout = io::stdout();
        queue!(stdout, MoveTo(0, 0), Clear(ClearType::All))?;

        let (term_cols, term_rows) = terminal::size().unwrap_or((80, 24));
        let cols = usize::from(term_cols.max(1));
        let rows = usize::from(term_rows.max(1));
        let mut line: u16 = 0;

        if should_render_logo(
            self.show_logo,
            self.items.len(),
            self.countdown.is_some(),
            term_cols,
            term_rows,
        ) {
            queue!(stdout, SetForegroundColor(self.theme.border))?;
            for logo_line in LOGO.lines() {
                queue!(
                    stdout,
                    MoveTo(0, line),
                    Print(truncate_to_cols(logo_line, cols))
                )?;
                line += 1;
            }
            queue!(stdout, ResetColor)?;
            line += 1;
        }

        // Box header: clamp title so `║ <title> ║` fits within terminal width.
        let shown_title = truncate_to_cols(&self.title, cols.saturating_sub(4).max(1));
        let border = "═".repeat(title_border_width(&shown_title));
        if usize::from(line) < rows {
            queue!(
                stdout,
                MoveTo(0, line),
                SetForegroundColor(self.theme.border),
                Print("╔"),
                Print(&border),
                Print("╗"),
                ResetColor
            )?;
            line += 1;
        }
        if usize::from(line) < rows {
            queue!(
                stdout,
                MoveTo(0, line),
                SetForegroundColor(self.theme.border),
                Print("║ "),
                SetForegroundColor(self.theme.title),
                Print(&shown_title),
                SetForegroundColor(self.theme.border),
                Print(" ║"),
                ResetColor
            )?;
            line += 1;
        }
        if usize::from(line) < rows {
            queue!(
                stdout,
                MoveTo(0, line),
                SetForegroundColor(self.theme.border),
                Print("╚"),
                Print(&border),
                Print("╝"),
                ResetColor
            )?;
            line += 1;
        }

        if let Some(subtitle) = &self.subtitle {
            if usize::from(line) < rows {
                queue!(
                    stdout,
                    MoveTo(0, line),
                    SetForegroundColor(self.theme.accent),
                    Print(truncate_to_cols(subtitle, cols)),
                    ResetColor
                )?;
            }
        }
        line = line.saturating_add(2);

        if usize::from(line) < rows {
            queue!(
                stdout,
                MoveTo(0, line),
                SetForegroundColor(self.theme.muted),
                Print(truncate_to_cols(
                    "↑/↓ or j/k: move, Enter: select, Esc/q: back, Ctrl+C: quit",
                    cols,
                )),
                ResetColor
            )?;
        }
        line = line.saturating_add(2);

        // Reserve space at the bottom for blank line + status (+ countdown).
        let footer_rows = 2 + usize::from(self.countdown.is_some());
        let avail_for_items = rows.saturating_sub(usize::from(line) + footer_rows);
        let needs_scroll = self.items.len() > avail_for_items && avail_for_items > 0;
        let max_visible = if needs_scroll {
            avail_for_items.saturating_sub(1).max(1)
        } else {
            avail_for_items.max(1)
        };
        let (start, end) = visible_window(self.items.len(), self.selected, max_visible);
        let item_max_cols = cols.saturating_sub(2);

        for (index, item) in self.items[start..end].iter().enumerate() {
            let actual_index = start + index;
            if usize::from(line) >= rows {
                break;
            }
            let shown = truncate_to_cols(item, item_max_cols);
            if actual_index == self.selected {
                queue!(
                    stdout,
                    MoveTo(0, line),
                    SetForegroundColor(self.theme.selected),
                    Print("► "),
                    Print(&shown),
                    ResetColor
                )?;
            } else {
                queue!(
                    stdout,
                    MoveTo(0, line),
                    SetForegroundColor(self.theme.normal),
                    Print("  "),
                    Print(&shown),
                    ResetColor
                )?;
            }
            line += 1;
        }

        if needs_scroll && usize::from(line) < rows {
            let indicator = format!("  (items {}-{} of {})", start + 1, end, self.items.len());
            queue!(
                stdout,
                MoveTo(0, line),
                SetForegroundColor(self.theme.muted),
                Print(truncate_to_cols(&indicator, cols)),
                ResetColor
            )?;
            line += 1;
        }

        line = line.saturating_add(1);
        if usize::from(line) < rows {
            let status_color = if self.is_error_status {
                self.theme.error
            } else {
                self.theme.status
            };
            queue!(
                stdout,
                MoveTo(0, line),
                SetForegroundColor(status_color),
                Print(truncate_to_cols(&self.status, cols)),
                ResetColor
            )?;
        }

        if let Some(secs) = self.countdown {
            line = line.saturating_add(1);
            if usize::from(line) < rows {
                let text = format!("Auto-boot in {secs}s (press any key to cancel)");
                queue!(
                    stdout,
                    MoveTo(0, line),
                    SetForegroundColor(self.theme.selected),
                    Print(truncate_to_cols(&text, cols)),
                    ResetColor
                )?;
            }
        }

        stdout.flush()
    }

    fn handle_key(&mut self, code: KeyCode) -> Action {
        match code {
            KeyCode::Up | KeyCode::Char('k') => {
                if self.items.is_empty() {
                    return Action::Continue;
                }
                let next = self.selected.checked_sub(1).unwrap_or(self.items.len() - 1);
                self.move_to(next);
                Action::Continue
            }
            KeyCode::Down | KeyCode::Char('j') => {
                if self.items.is_empty() {
                    return Action::Continue;
                }
                let next = (self.selected + 1) % self.items.len();
                self.move_to(next);
                Action::Continue
            }
            KeyCode::Home => {
                if !self.items.is_empty() {
                    self.move_to(0);
                }
                Action::Continue
            }
            KeyCode::End => {
                if !self.items.is_empty() {
                    let last = self.items.len() - 1;
                    self.move_to(last);
                }
                Action::Continue
            }
            KeyCode::Enter => Action::Select,
            KeyCode::Esc | KeyCode::Backspace | KeyCode::Char('q') => Action::Back,
            _ => Action::Continue,
        }
    }

    fn selected_index(&self) -> Option<usize> {
        if self.items.is_empty() {
            None
        } else {
            Some(self.selected)
        }
    }

    fn set_status(&mut self, msg: &str) {
        self.status = msg.to_owned();
        self.is_error_status = false;
    }

    fn set_subtitle(&mut self, msg: Option<String>) {
        self.subtitle = msg;
    }

    fn set_countdown(&mut self, secs: Option<u64>) {
        self.countdown = secs;
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::screen::Action;
    use crossterm::event::KeyCode;

    fn menu(items: &[&str]) -> Menu {
        Menu::new("Test", items.iter().map(|s| s.to_string()).collect())
    }

    fn is_continue(a: Action) -> bool {
        matches!(a, Action::Continue)
    }
    fn is_select(a: Action) -> bool {
        matches!(a, Action::Select)
    }
    fn is_back(a: Action) -> bool {
        matches!(a, Action::Back)
    }

    // ── Enter / Esc ───────────────────────────────────────────────────────────

    #[test]
    fn enter_produces_select() {
        let mut m = menu(&["A", "B"]);
        assert!(is_select(m.handle_key(KeyCode::Enter)));
    }

    #[test]
    fn esc_produces_back() {
        let mut m = menu(&["A", "B"]);
        assert!(is_back(m.handle_key(KeyCode::Esc)));
    }

    #[test]
    fn backspace_and_q_produce_back() {
        let mut m = menu(&["A"]);
        assert!(is_back(m.handle_key(KeyCode::Backspace)));
        assert!(is_back(m.handle_key(KeyCode::Char('q'))));
    }

    #[test]
    fn unrecognised_key_produces_continue() {
        let mut m = menu(&["A"]);
        assert!(is_continue(m.handle_key(KeyCode::Tab)));
        assert!(is_continue(m.handle_key(KeyCode::Char('x'))));
    }

    // ── Down navigation ───────────────────────────────────────────────────────

    #[test]
    fn down_advances_selection() {
        let mut m = menu(&["A", "B", "C"]);
        assert_eq!(m.selected_index(), Some(0));
        m.handle_key(KeyCode::Down);
        assert_eq!(m.selected_index(), Some(1));
        m.handle_key(KeyCode::Down);
        assert_eq!(m.selected_index(), Some(2));
    }

    #[test]
    fn down_wraps_at_end() {
        let mut m = menu(&["A", "B"]);
        m.handle_key(KeyCode::Down); // 0 → 1
        m.handle_key(KeyCode::Down); // 1 → 0 (wrap)
        assert_eq!(m.selected_index(), Some(0));
    }

    // ── Up navigation ─────────────────────────────────────────────────────────

    #[test]
    fn up_moves_selection_back() {
        let mut m = menu(&["A", "B", "C"]);
        m.handle_key(KeyCode::Down); // → 1
        m.handle_key(KeyCode::Up); // → 0
        assert_eq!(m.selected_index(), Some(0));
    }

    #[test]
    fn up_wraps_at_start() {
        let mut m = menu(&["A", "B", "C"]);
        // cursor at 0; Up should jump to last item
        m.handle_key(KeyCode::Up);
        assert_eq!(m.selected_index(), Some(2));
    }

    // ── vi keys, Home / End ───────────────────────────────────────────────────

    #[test]
    fn j_and_k_navigate_like_arrows() {
        let mut m = menu(&["A", "B", "C"]);
        m.handle_key(KeyCode::Char('j'));
        assert_eq!(m.selected_index(), Some(1));
        m.handle_key(KeyCode::Char('k'));
        assert_eq!(m.selected_index(), Some(0));
        m.handle_key(KeyCode::Char('k'));
        assert_eq!(m.selected_index(), Some(2));
    }

    #[test]
    fn home_and_end_jump_to_edges() {
        let mut m = menu(&["A", "B", "C", "D"]);
        m.handle_key(KeyCode::End);
        assert_eq!(m.selected_index(), Some(3));
        m.handle_key(KeyCode::Home);
        assert_eq!(m.selected_index(), Some(0));
    }

    #[test]
    fn home_and_end_on_empty_menu_do_not_panic() {
        let mut m = menu(&[]);
        assert!(is_continue(m.handle_key(KeyCode::Home)));
        assert!(is_continue(m.handle_key(KeyCode::End)));
        assert_eq!(m.selected_index(), None);
    }

    // ── Empty-list guard (no panic on underflow) ──────────────────────────────

    #[test]
    fn up_on_empty_menu_does_not_panic() {
        let mut m = menu(&[]);
        let action = m.handle_key(KeyCode::Up);
        assert!(is_continue(action));
        assert_eq!(m.selected_index(), None);
    }

    #[test]
    fn down_on_empty_menu_does_not_panic() {
        let mut m = menu(&[]);
        let action = m.handle_key(KeyCode::Down);
        assert!(is_continue(action));
        assert_eq!(m.selected_index(), None);
    }

    // ── Single-item menu ──────────────────────────────────────────────────────

    #[test]
    fn single_item_down_stays_at_zero() {
        let mut m = menu(&["Only"]);
        m.handle_key(KeyCode::Down);
        assert_eq!(m.selected_index(), Some(0));
    }

    #[test]
    fn single_item_up_stays_at_zero() {
        let mut m = menu(&["Only"]);
        m.handle_key(KeyCode::Up);
        assert_eq!(m.selected_index(), Some(0));
    }

    // ── Title / logo flag ─────────────────────────────────────────────────────

    #[test]
    fn title_is_stored_correctly() {
        let m = menu(&["A"]);
        assert_eq!(m.title(), "Test");
    }

    #[test]
    fn logo_is_opt_in() {
        let m = Menu::new("AmeOS Loader", vec!["Boot".to_owned()]);
        assert!(!m.show_logo);
        let m = m.with_logo(true);
        assert!(m.show_logo);
    }

    #[test]
    fn with_selected_clamps_to_list() {
        let m = menu(&["A", "B"]).with_selected(10);
        assert_eq!(m.selected_index(), Some(1));
        let m = menu(&[]).with_selected(3);
        assert_eq!(m.selected_index(), None);
    }

    // ── Border width, truncation, viewport ────────────────────────────────────

    #[test]
    fn border_width_ascii() {
        assert_eq!(title_border_width("Test"), 6);
    }

    #[test]
    fn border_width_counts_chars_not_bytes() {
        // 6 Cyrillic chars = 12 bytes
        assert_eq!(title_border_width("Ядро ОС"), 9);
        // em-dash is 3 bytes but 1 char
        assert_eq!(title_border_width("a — b"), 7);
    }

    #[test]
    fn truncate_to_cols_handles_ascii_and_unicode() {
        assert_eq!(truncate_to_cols("hello", 10), "hello");
        assert_eq!(truncate_to_cols("hello", 5), "hello");
        assert_eq!(truncate_to_cols("hello", 4), "hel…");
        assert_eq!(truncate_to_cols("hello", 1), "…");
        assert_eq!(truncate_to_cols("hello", 0), "");
        // Cyrillic + em-dash: must cut on char boundary without panicking
        assert_eq!(truncate_to_cols("Ядро — FreeBSD", 7), "Ядро —…");
    }

    #[test]
    fn visible_window_scrolls_around_selection() {
        assert_eq!(visible_window(0, 0, 5), (0, 0));
        assert_eq!(visible_window(4, 2, 10), (0, 4));
        assert_eq!(visible_window(20, 0, 5), (0, 5));
        assert_eq!(visible_window(20, 10, 5), (8, 13));
        assert_eq!(visible_window(20, 19, 5), (15, 20));
    }

    // ── Subtitle / countdown / status ─────────────────────────────────────────

    #[test]
    fn subtitle_persists_across_navigation() {
        let mut m = menu(&["A", "B"]);
        m.set_subtitle(Some("Selected kernel: AmeOS".to_owned()));
        m.handle_key(KeyCode::Down);
        m.handle_key(KeyCode::Up);
        assert_eq!(m.subtitle.as_deref(), Some("Selected kernel: AmeOS"));
        m.set_subtitle(None);
        assert_eq!(m.subtitle, None);
    }

    #[test]
    fn countdown_can_be_set_and_cleared() {
        let mut m = menu(&["A"]);
        m.set_countdown(Some(5));
        assert_eq!(m.countdown, Some(5));
        m.set_countdown(None);
        assert_eq!(m.countdown, None);
    }

    #[test]
    fn navigation_resets_status_and_error_flag() {
        let mut m = menu(&["A", "B"]);
        m.set_error_status("boom");
        assert!(m.is_error_status);
        m.handle_key(KeyCode::Down);
        assert_eq!(m.status, "Ready");
        assert!(!m.is_error_status);
    }

    #[test]
    fn set_status_clears_error_flag() {
        let mut m = menu(&["A"]);
        m.set_error_status("boom");
        m.set_status("ok");
        assert_eq!(m.status, "ok");
        assert!(!m.is_error_status);
    }

    #[test]
    fn logo_hides_on_short_or_narrow_console_and_renders_when_it_fits() {
        // 9-item main menu: without logo uses 18..19 rows; with 5-line logo + gap = 24..25 rows.
        assert!(!should_render_logo(true, 9, false, 80, 24));
        assert!(!should_render_logo(true, 9, true, 80, 24));
        assert!(should_render_logo(true, 9, false, 80, 25));
        assert!(!should_render_logo(true, 9, true, 80, 25));
        assert!(should_render_logo(true, 9, true, 80, 26));
        assert!(!should_render_logo(true, 9, false, 30, 40)); // narrower than 37-col logo
        assert!(!should_render_logo(false, 9, false, 80, 40));
    }
}
