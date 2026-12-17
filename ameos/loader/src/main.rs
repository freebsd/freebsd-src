mod backend;
mod kernel;
mod menu;
mod screen;
mod snapshot;
mod theme;
mod zfs;

use backend::{BootBackend, BootOutcome, BootProfile};
use crossterm::{
    cursor::{Hide, Show},
    event::{self, Event, KeyCode, KeyEvent, KeyEventKind, KeyModifiers},
    execute,
    terminal::{self, EnterAlternateScreen, LeaveAlternateScreen},
};
use kernel::KernelInfo;
use menu::Menu;
use screen::{Action, Screen};
use std::io::{self, IsTerminal, Write};
use std::process::ExitCode;
use std::time::{Duration, Instant};
use zfs::BootEnvironment;

#[cfg(target_os = "freebsd")]
use backend::FreeBSDBackend;
#[cfg(not(target_os = "freebsd"))]
use backend::StubBackend;

const MAX_TIMEOUT_SECS: u64 = 86_400;

const HELP: &str = "\
ame-loader — AmeOS interactive boot menu

USAGE:
    ame-loader [OPTIONS]

OPTIONS:
    --timeout <SECS>   Boot the current kernel automatically after SECS seconds
                       unless a key is pressed (0 disables; max 86400)
    --rc-mode          Run as an rc.d service: never fail or block the boot
                       when no terminal is available
    -h, --help         Print this help
    -V, --version      Print version
";

// ── Command line ─────────────────────────────────────────────────────────────

#[derive(Debug, Default, PartialEq, Eq)]
struct Options {
    timeout_secs: Option<u64>,
    rc_mode: bool,
}

#[derive(Debug, PartialEq, Eq)]
enum CliOutcome {
    Run(Options),
    PrintHelp,
    PrintVersion,
}

fn parse_timeout(value: &str) -> Result<Option<u64>, String> {
    let secs: u64 = value
        .parse()
        .map_err(|_| format!("invalid --timeout value: {value:?}"))?;
    if secs > MAX_TIMEOUT_SECS {
        return Err(format!(
            "--timeout value {secs} exceeds maximum of {MAX_TIMEOUT_SECS}s"
        ));
    }
    Ok(if secs == 0 { None } else { Some(secs) })
}

fn parse_args<I, S>(args: I) -> Result<CliOutcome, String>
where
    I: IntoIterator<Item = S>,
    S: AsRef<str>,
{
    let mut options = Options::default();
    let mut iter = args.into_iter();
    while let Some(arg) = iter.next() {
        match arg.as_ref() {
            "-h" | "--help" => return Ok(CliOutcome::PrintHelp),
            "-V" | "--version" => return Ok(CliOutcome::PrintVersion),
            "--rc-mode" => options.rc_mode = true,
            "--timeout" => {
                let value = iter
                    .next()
                    .ok_or_else(|| "missing value for --timeout".to_owned())?;
                options.timeout_secs = parse_timeout(value.as_ref())?;
            }
            other => {
                if let Some(value) = other.strip_prefix("--timeout=") {
                    options.timeout_secs = parse_timeout(value)?;
                } else {
                    return Err(format!("unknown argument: {other}"));
                }
            }
        }
    }
    Ok(CliOutcome::Run(options))
}

// ── Terminal handling ────────────────────────────────────────────────────────

fn restore_terminal() {
    let _ = terminal::disable_raw_mode();
    let _ = execute!(io::stdout(), Show, LeaveAlternateScreen);
}

struct TerminalGuard {
    active: bool,
}

impl TerminalGuard {
    fn enter() -> io::Result<Self> {
        let mut guard = Self { active: false };
        guard.resume()?;
        Ok(guard)
    }

    /// Leave raw mode / the alternate screen so normal output is visible.
    fn suspend(&mut self) -> io::Result<()> {
        if self.active {
            restore_terminal();
            self.active = false;
        }
        Ok(())
    }

    /// Re-enter raw mode and the alternate screen.
    fn resume(&mut self) -> io::Result<()> {
        if self.active {
            return Ok(());
        }
        terminal::enable_raw_mode()?;
        if let Err(e) = execute!(io::stdout(), EnterAlternateScreen, Hide) {
            let _ = terminal::disable_raw_mode();
            return Err(e);
        }
        self.active = true;
        Ok(())
    }
}

impl Drop for TerminalGuard {
    fn drop(&mut self) {
        if self.active {
            restore_terminal();
        }
    }
}

fn install_panic_hook() {
    let previous = std::panic::take_hook();
    std::panic::set_hook(Box::new(move |info| {
        restore_terminal();
        previous(info);
    }));
}

fn pause_for_enter() -> io::Result<()> {
    print!("\nPress Enter to continue...");
    io::stdout().flush()?;
    let mut line = String::new();
    io::stdin().read_line(&mut line)?;
    Ok(())
}

// ── Event loop ───────────────────────────────────────────────────────────────

/// Show `menu` until the user acts. With `timeout_secs`, a countdown runs
/// until the first key press (which only cancels it) and ends with
/// `Action::Timeout`.
fn run_screen(menu: &mut Menu, timeout_secs: Option<u64>) -> io::Result<Action> {
    let deadline = timeout_secs.and_then(|s| Instant::now().checked_add(Duration::from_secs(s)));
    let mut counting = deadline.is_some();
    let mut last_shown = if counting { timeout_secs } else { None };
    // Set initial countdown before the first draw so an 80x25 console does not
    // flash the ASCII logo on frame 0 and hide it on frame 1.
    menu.set_countdown(last_shown);

    menu.draw()?;
    loop {
        if let (true, Some(deadline)) = (counting, deadline) {
            let now = Instant::now();
            if now >= deadline {
                menu.set_countdown(None);
                return Ok(Action::Timeout);
            }
            let remaining = (deadline - now).as_millis().div_ceil(1000) as u64;
            if last_shown != Some(remaining) {
                menu.set_countdown(Some(remaining));
                menu.draw()?;
                last_shown = Some(remaining);
            }
            if !event::poll(Duration::from_millis(200))? {
                continue;
            }
        }

        match event::read()? {
            Event::Resize(_, _) => menu.draw()?,
            Event::Key(KeyEvent {
                code,
                modifiers,
                kind: KeyEventKind::Press,
                ..
            }) => {
                if code == KeyCode::Char('c') && modifiers.contains(KeyModifiers::CONTROL) {
                    return Ok(Action::Quit);
                }
                if counting {
                    // The first key only cancels the countdown.
                    counting = false;
                    menu.set_countdown(None);
                    menu.draw()?;
                    continue;
                }
                match menu.handle_key(code) {
                    Action::Continue => menu.draw()?,
                    action => return Ok(action),
                }
            }
            _ => {}
        }
    }
}

// ── Screens ──────────────────────────────────────────────────────────────────

#[derive(Clone)]
enum PendingAction {
    PowerOff,
    RebootNow,
    RebootProfile { profile: BootProfile, label: String },
    ActivateBe { name: String },
}

impl PendingAction {
    fn title(&self) -> String {
        match self {
            PendingAction::PowerOff => "Power off the system?".to_owned(),
            PendingAction::RebootNow => "Reboot now?".to_owned(),
            PendingAction::RebootProfile { label, .. } => format!("{label}?"),
            PendingAction::ActivateBe { name } => {
                format!("Activate boot environment '{name}'?")
            }
        }
    }
}

#[derive(Clone)]
enum ScreenKind {
    Main,
    SelectKernel(Vec<KernelInfo>),
    BootProfiles,
    ZfsEnvironments(Vec<BootEnvironment>),
    Recovery,
    Diagnostics,
    Confirm(PendingAction),
}

struct ScreenEntry {
    kind: ScreenKind,
    menu: Menu,
}

fn items(list: &[&str]) -> Vec<String> {
    list.iter().map(|s| (*s).to_owned()).collect()
}

fn main_menu() -> Menu {
    Menu::new(
        "AmeOS Loader",
        items(&[
            "Boot AmeOS",
            "Select kernel",
            "Boot profiles",
            "Boot environments (ZFS)",
            "Boot recovery environment",
            "Hardware diagnostics",
            "Snapshot info",
            "Reboot",
            "Power off",
        ]),
    )
    .with_logo(true)
}

struct App<B: BootBackend> {
    backend: B,
    rc_mode: bool,
    guard: TerminalGuard,
    stack: Vec<ScreenEntry>,
}

impl<B: BootBackend> App<B> {
    fn new(backend: B, rc_mode: bool, guard: TerminalGuard) -> Self {
        Self {
            backend,
            rc_mode,
            guard,
            stack: vec![ScreenEntry {
                kind: ScreenKind::Main,
                menu: main_menu(),
            }],
        }
    }

    fn top_menu(&mut self) -> Option<&mut Menu> {
        self.stack.last_mut().map(|e| &mut e.menu)
    }

    fn set_status(&mut self, msg: &str) {
        if let Some(menu) = self.top_menu() {
            menu.set_status(msg);
        }
    }

    fn set_error(&mut self, msg: &str) {
        if let Some(menu) = self.top_menu() {
            menu.set_error_status(msg);
        }
    }

    fn refresh_main_subtitle(&mut self) {
        let path = self.backend.kernel_path().to_owned();
        let subtitle = match kernel::list_available_kernels()
            .into_iter()
            .find(|k| k.path == path)
        {
            Some(k) => format!("Selected kernel: {} ({})", k.name, path),
            None => format!("Selected kernel: {path}"),
        };
        if let Some(entry) = self.stack.first_mut() {
            entry.menu.set_subtitle(Some(subtitle));
        }
    }

    fn run(&mut self, timeout_secs: Option<u64>) -> io::Result<()> {
        let mut timeout = timeout_secs;
        loop {
            self.refresh_main_subtitle();
            let (action, selected, kind) = {
                let Some(entry) = self.stack.last_mut() else {
                    return Ok(());
                };
                let t = if matches!(entry.kind, ScreenKind::Main) {
                    timeout.take()
                } else {
                    None
                };
                let action = run_screen(&mut entry.menu, t)?;
                (
                    action,
                    entry.menu.selected_index().unwrap_or(0),
                    entry.kind.clone(),
                )
            };

            match action {
                Action::Continue => {}
                Action::Quit => return Ok(()),
                Action::Timeout => {
                    self.guard.suspend()?;
                    println!(
                        "Auto-boot timeout elapsed; continuing boot with current kernel: {}",
                        self.backend.current_kernel()
                    );
                    return Ok(());
                }
                Action::Back => {
                    if self.stack.len() <= 1 {
                        return Ok(());
                    }
                    self.stack.pop();
                }
                Action::Select => {
                    if self.select(kind, selected)? {
                        return Ok(());
                    }
                }
            }
        }
    }

    /// Handle Enter on a screen. Returns `true` when the loader should exit.
    fn select(&mut self, kind: ScreenKind, selected: usize) -> io::Result<bool> {
        match kind {
            ScreenKind::Main => match selected {
                0 => return self.request_boot(BootProfile::Default),
                1 => self.push_kernel_screen(),
                2 => self.stack.push(ScreenEntry {
                    kind: ScreenKind::BootProfiles,
                    menu: Menu::new(
                        "Boot Profiles",
                        items(&["Default", "Single user mode", "Safe mode", "Back"]),
                    ),
                }),
                3 => self.push_be_screen(),
                4 => self.stack.push(ScreenEntry {
                    kind: ScreenKind::Recovery,
                    menu: Menu::new(
                        "Recovery Environment",
                        items(&[
                            "Mount filesystems",
                            "Network configuration",
                            "Shell",
                            "Back",
                        ]),
                    ),
                }),
                5 => self.stack.push(ScreenEntry {
                    kind: ScreenKind::Diagnostics,
                    menu: Menu::new(
                        "Hardware Diagnostics",
                        items(&["Memory test", "Disk test", "CPU information", "Back"]),
                    ),
                }),
                6 => {
                    self.run_and_return(
                        |_| {
                            let info = snapshot::SnapshotInfo::current()?;
                            println!("{}", info.display());
                            Ok(())
                        },
                        "Snapshot information shown",
                        true,
                    )?;
                }
                7 => self.push_confirm(PendingAction::RebootNow),
                8 => self.push_confirm(PendingAction::PowerOff),
                _ => {}
            },
            ScreenKind::SelectKernel(kernels) => {
                if let Some(k) = kernels.get(selected) {
                    let msg = if k.available {
                        self.backend.set_kernel(k.path.clone());
                        match k.get_version() {
                            Some(v) => format!("Kernel set: {} ({})", k.name, v),
                            None => format!("Kernel set: {}", k.name),
                        }
                    } else {
                        format!("Kernel unavailable: {}", k.name)
                    };
                    let ok = k.available;
                    self.stack.pop();
                    if ok {
                        self.set_status(&msg);
                    } else {
                        self.set_error(&msg);
                    }
                } else {
                    self.stack.pop();
                }
            }
            ScreenKind::BootProfiles => match selected {
                0 => return self.request_boot(BootProfile::Default),
                1 => return self.request_boot(BootProfile::SingleUser),
                2 => return self.request_boot(BootProfile::SafeMode),
                _ => {
                    self.stack.pop();
                }
            },
            ScreenKind::ZfsEnvironments(envs) => {
                if let Some(be) = envs.get(selected) {
                    self.push_confirm(PendingAction::ActivateBe {
                        name: be.name.clone(),
                    });
                } else {
                    self.stack.pop();
                }
            }
            ScreenKind::Recovery => match selected {
                0 => {
                    self.run_and_return(|b| b.mount_filesystems(), "Filesystems mounted", true)?;
                }
                1 => {
                    self.run_and_return(
                        |b| b.configure_network(),
                        "DHCP client started (background)",
                        true,
                    )?;
                }
                2 => {
                    self.run_and_return(
                        |b| b.spawn_shell(),
                        "Returned from recovery shell",
                        false,
                    )?;
                }
                _ => {
                    self.stack.pop();
                }
            },
            ScreenKind::Diagnostics => match selected {
                0 => {
                    self.run_and_return(|b| b.run_memory_test(), "Memory test finished", true)?;
                }
                1 => {
                    self.run_and_return(|b| b.run_disk_test(), "Disk test finished", true)?;
                }
                2 => {
                    self.run_and_return(|b| b.show_cpu_info(), "CPU information shown", true)?;
                }
                _ => {
                    self.stack.pop();
                }
            },
            ScreenKind::Confirm(pending) => {
                self.stack.pop();
                if selected == 1 {
                    return self.execute(pending);
                }
            }
        }
        Ok(false)
    }

    fn push_confirm(&mut self, pending: PendingAction) {
        let title = format!("Confirm: {}", pending.title());
        self.stack.push(ScreenEntry {
            kind: ScreenKind::Confirm(pending),
            menu: Menu::new(&title, items(&["No, cancel", "Yes, proceed"])),
        });
    }

    fn push_kernel_screen(&mut self) {
        let kernels = kernel::list_available_kernels();
        let running = self.backend.current_kernel();
        let chosen = self.backend.kernel_path().to_owned();
        let mut labels: Vec<String> = kernels
            .iter()
            .map(|k| {
                let mut tags = String::new();
                if !k.available {
                    tags.push_str(" (unavailable)");
                } else {
                    if k.path == running {
                        tags.push_str(" (current)");
                    }
                    if k.path == chosen {
                        tags.push_str(" (selected)");
                    }
                }
                format!("{} — {}{}", k.name, k.description, tags)
            })
            .collect();
        labels.push("Back".to_owned());
        let index = kernels.iter().position(|k| k.path == chosen).unwrap_or(0);
        self.stack.push(ScreenEntry {
            kind: ScreenKind::SelectKernel(kernels),
            menu: Menu::new("Select Kernel", labels).with_selected(index),
        });
    }

    fn build_be_screen(selected: usize) -> (ScreenEntry, bool) {
        let (envs, error) = match zfs::list_boot_environments() {
            Ok(v) => (v, None),
            Err(e) => (Vec::new(), Some(e.to_string())),
        };
        let mut labels: Vec<String> = envs.iter().map(zfs::format_be_menu_item).collect();
        labels.push("Back".to_owned());
        let mut menu = Menu::new("Boot Environments (ZFS)", labels).with_selected(selected);
        let had_error = if let Some(e) = error {
            menu.set_error_status(&e);
            true
        } else {
            false
        };
        (
            ScreenEntry {
                kind: ScreenKind::ZfsEnvironments(envs),
                menu,
            },
            had_error,
        )
    }

    fn push_be_screen(&mut self) {
        let (entry, _) = Self::build_be_screen(0);
        self.stack.push(entry);
    }

    /// Rebuild the boot environment list in place after a change.
    fn rebuild_be_screen(&mut self, status: &str) {
        let is_be = matches!(
            self.stack.last().map(|e| &e.kind),
            Some(ScreenKind::ZfsEnvironments(_))
        );
        if !is_be {
            return;
        }
        let selected = self
            .stack
            .last()
            .and_then(|e| e.menu.selected_index())
            .unwrap_or(0);
        let (mut entry, had_error) = Self::build_be_screen(selected);
        if !had_error {
            entry.menu.set_status(status);
        }
        if let Some(top) = self.stack.last_mut() {
            *top = entry;
        }
    }

    /// Boot request from the main menu or boot profiles. Dangerous or
    /// disruptive requests ask for confirmation first.
    fn request_boot(&mut self, profile: BootProfile) -> io::Result<bool> {
        let label = match profile {
            BootProfile::Default => {
                let chosen = self.backend.kernel_path().to_owned();
                if chosen == self.backend.current_kernel() {
                    return self.run_final(|b, rc| b.boot_default(rc));
                }
                let name = kernel::kernel_path_to_boot_name(&chosen)
                    .unwrap_or(&chosen)
                    .to_owned();
                format!("Reboot into kernel '{name}'")
            }
            BootProfile::SingleUser => "Reboot in single user mode".to_owned(),
            BootProfile::SafeMode => "Reboot in safe mode".to_owned(),
        };
        self.push_confirm(PendingAction::RebootProfile { profile, label });
        Ok(false)
    }

    fn execute(&mut self, pending: PendingAction) -> io::Result<bool> {
        match pending {
            PendingAction::PowerOff => {
                self.run_final(|b, _| b.power_off().map(|()| BootOutcome::Rebooted))
            }
            PendingAction::RebootNow => {
                self.run_final(|b, _| b.reboot_now().map(|()| BootOutcome::Rebooted))
            }
            PendingAction::RebootProfile { profile, .. } => {
                self.run_final(move |b, rc| match profile {
                    BootProfile::Default => b.boot_default(rc),
                    BootProfile::SingleUser => b.boot_single_user(),
                    BootProfile::SafeMode => b.boot_safe_mode(),
                })
            }
            PendingAction::ActivateBe { name } => {
                let status = format!("BE '{name}' activated (reboot to apply)");
                let ok =
                    self.run_and_return(|_| zfs::activate_boot_environment(&name), &status, true)?;
                if ok {
                    self.rebuild_be_screen(&status);
                }
                Ok(false)
            }
        }
    }

    /// Run an action that normally ends the loader (boot, reboot, power off).
    /// Returns `true` on success; on failure shows the error and returns to
    /// the menu.
    fn run_final(
        &mut self,
        action: impl FnOnce(&B, bool) -> io::Result<BootOutcome>,
    ) -> io::Result<bool> {
        self.guard.suspend()?;
        match action(&self.backend, self.rc_mode) {
            Ok(outcome) => {
                // On FreeBSD, `/sbin/reboot` and `/sbin/halt -p` signal PID 1
                // asynchronously and exit 0 immediately. When running under
                // `/etc/rc`, hold briefly so `init` stops `/etc/rc` instead of
                // letting subsequent rc scripts launch during shutdown.
                #[cfg(target_os = "freebsd")]
                if self.rc_mode && outcome == BootOutcome::Rebooted {
                    println!("Waiting for system reboot/poweroff...");
                    std::thread::sleep(Duration::from_secs(60));
                }
                #[cfg(not(target_os = "freebsd"))]
                let _ = outcome;
                Ok(true)
            }
            Err(e) => {
                eprintln!("Error: {e}");
                pause_for_enter()?;
                self.guard.resume()?;
                self.set_error(&format!("Failed: {e}"));
                Ok(false)
            }
        }
    }

    /// Run a non-final action outside the TUI, then return to the menu.
    /// Returns whether the action succeeded.
    fn run_and_return(
        &mut self,
        action: impl FnOnce(&B) -> io::Result<()>,
        ok_status: &str,
        pause_on_ok: bool,
    ) -> io::Result<bool> {
        self.guard.suspend()?;
        let result = action(&self.backend);
        match &result {
            Ok(()) => {
                if pause_on_ok {
                    pause_for_enter()?;
                }
            }
            Err(e) => {
                eprintln!("Error: {e}");
                pause_for_enter()?;
            }
        }
        self.guard.resume()?;
        match result {
            Ok(()) => {
                self.set_status(ok_status);
                Ok(true)
            }
            Err(e) => {
                self.set_error(&format!("Failed: {e}"));
                Ok(false)
            }
        }
    }
}

fn run_loader(options: &Options) -> io::Result<()> {
    #[cfg(target_os = "freebsd")]
    let backend = FreeBSDBackend::new();
    #[cfg(not(target_os = "freebsd"))]
    let backend = StubBackend::new();

    install_panic_hook();
    let guard = TerminalGuard::enter()?;
    let mut app = App::new(backend, options.rc_mode, guard);
    app.run(options.timeout_secs)
}

fn main() -> ExitCode {
    let options = match parse_args(std::env::args().skip(1)) {
        Ok(CliOutcome::PrintHelp) => {
            print!("{HELP}");
            return ExitCode::SUCCESS;
        }
        Ok(CliOutcome::PrintVersion) => {
            println!("ame-loader {}", env!("CARGO_PKG_VERSION"));
            return ExitCode::SUCCESS;
        }
        Ok(CliOutcome::Run(options)) => options,
        Err(message) => {
            eprintln!("ame-loader: {message}");
            eprintln!("Try 'ame-loader --help'.");
            return ExitCode::from(2);
        }
    };

    if !(io::stdin().is_terminal() && io::stdout().is_terminal()) {
        if options.rc_mode {
            eprintln!("ame-loader: no terminal available, continuing boot");
            return ExitCode::SUCCESS;
        }
        eprintln!("ame-loader: an interactive terminal is required");
        return ExitCode::FAILURE;
    }

    match run_loader(&options) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("ame-loader: {e}");
            // Never block the boot sequence because the menu failed.
            if options.rc_mode {
                ExitCode::SUCCESS
            } else {
                ExitCode::FAILURE
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn parse(args: &[&str]) -> Result<CliOutcome, String> {
        parse_args(args.iter().copied())
    }

    #[test]
    fn defaults() {
        assert_eq!(parse(&[]), Ok(CliOutcome::Run(Options::default())));
    }

    #[test]
    fn help_and_version() {
        assert_eq!(parse(&["--help"]), Ok(CliOutcome::PrintHelp));
        assert_eq!(parse(&["-h"]), Ok(CliOutcome::PrintHelp));
        assert_eq!(parse(&["--version"]), Ok(CliOutcome::PrintVersion));
        assert_eq!(parse(&["-V"]), Ok(CliOutcome::PrintVersion));
    }

    #[test]
    fn timeout_values() {
        assert_eq!(
            parse(&["--timeout", "5"]),
            Ok(CliOutcome::Run(Options {
                timeout_secs: Some(5),
                rc_mode: false
            }))
        );
        assert_eq!(
            parse(&["--timeout=7"]),
            Ok(CliOutcome::Run(Options {
                timeout_secs: Some(7),
                rc_mode: false
            }))
        );
        assert_eq!(
            parse(&["--timeout", "86400"]),
            Ok(CliOutcome::Run(Options {
                timeout_secs: Some(86_400),
                rc_mode: false
            }))
        );
        // 0 disables the countdown.
        assert_eq!(
            parse(&["--timeout", "0"]),
            Ok(CliOutcome::Run(Options::default()))
        );
    }

    #[test]
    fn invalid_timeout_is_rejected() {
        assert!(parse(&["--timeout", "abc"]).is_err());
        assert!(parse(&["--timeout", "-3"]).is_err());
        assert!(parse(&["--timeout", "86401"]).is_err());
        assert!(parse(&["--timeout", "9999999999999999999"]).is_err());
        assert!(parse(&["--timeout"]).is_err());
        assert!(parse(&["--timeout="]).is_err());
    }

    #[test]
    fn rc_mode_flag() {
        assert_eq!(
            parse(&["--rc-mode", "--timeout", "5"]),
            Ok(CliOutcome::Run(Options {
                timeout_secs: Some(5),
                rc_mode: true
            }))
        );
    }

    #[test]
    fn unknown_flag_is_rejected() {
        let err = parse(&["--bogus"]).unwrap_err();
        assert!(err.contains("--bogus"));
    }

    #[test]
    fn pending_action_titles() {
        assert_eq!(PendingAction::PowerOff.title(), "Power off the system?");
        assert_eq!(PendingAction::RebootNow.title(), "Reboot now?");
        assert_eq!(
            PendingAction::ActivateBe { name: "x".into() }.title(),
            "Activate boot environment 'x'?"
        );
        assert_eq!(
            PendingAction::RebootProfile {
                profile: BootProfile::SafeMode,
                label: "Reboot in safe mode".into()
            }
            .title(),
            "Reboot in safe mode?"
        );
    }
}
