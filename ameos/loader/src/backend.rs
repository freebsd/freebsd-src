use crate::kernel;
use std::io;
#[cfg(target_os = "freebsd")]
use std::process::Command;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum BootProfile {
    Default,
    SingleUser,
    SafeMode,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum BootOutcome {
    /// Nothing to restart: the system keeps booting with the running kernel.
    ContinueBoot,
    /// A reboot into a different kernel/profile was requested.
    Rebooted,
}

/// Arguments for `/sbin/reboot` that boot `kernel_path` once with `profile`.
///
/// `reboot(8)`: `-k` takes a directory name relative to `/boot`, `-o` passes
/// boot flags and `-e` sets loader/kernel environment variables.
pub fn build_reboot_args(kernel_path: &str, profile: BootProfile) -> io::Result<Vec<String>> {
    let kname = kernel::kernel_path_to_boot_name(kernel_path).ok_or_else(|| {
        io::Error::new(
            io::ErrorKind::InvalidInput,
            format!("unsupported kernel path: {:?}", kernel_path),
        )
    })?;

    let mut args = vec!["-k".to_owned(), kname.to_owned()];
    match profile {
        BootProfile::Default => {}
        BootProfile::SingleUser => {
            args.extend(["-o".to_owned(), "-s".to_owned()]);
        }
        BootProfile::SafeMode => {
            args.extend([
                "-e".to_owned(),
                "kern.smp.disabled=1".to_owned(),
                "-e".to_owned(),
                "hw.ata.ata_dma=0".to_owned(),
                "-o".to_owned(),
                "-v".to_owned(),
            ]);
        }
    }
    Ok(args)
}

/// Decide what a boot request means. `None` means "continue booting with the
/// running kernel" (selected kernel is already running and no special
/// profile was requested); `Some(args)` are the `reboot` arguments to use.
pub fn plan_boot(
    selected: &str,
    current: &str,
    profile: BootProfile,
) -> io::Result<Option<Vec<String>>> {
    if profile == BootProfile::Default && selected == current {
        return Ok(None);
    }
    build_reboot_args(selected, profile).map(Some)
}

#[cfg_attr(not(target_os = "freebsd"), allow(dead_code))]
const SKIPPED_INTERFACE_PREFIXES: &[&str] = &[
    "lo", "pflog", "pfsync", "enc", "tun", "tap", "gif", "gre", "bridge", "epair", "wg",
];

/// Pick interfaces worth running DHCP on from `ifconfig -l` output.
#[cfg_attr(not(target_os = "freebsd"), allow(dead_code))]
pub fn select_dhcp_interfaces(ifconfig_l_output: &str) -> Vec<String> {
    ifconfig_l_output
        .split_whitespace()
        .filter(|name| {
            !SKIPPED_INTERFACE_PREFIXES
                .iter()
                .any(|prefix| name.starts_with(prefix))
        })
        .map(str::to_owned)
        .collect()
}

pub trait BootBackend {
    fn kernel_path(&self) -> &str;
    fn set_kernel(&mut self, kernel_path: String);
    fn current_kernel(&self) -> String;

    fn boot_default(&self, rc_mode: bool) -> io::Result<BootOutcome>;
    fn boot_single_user(&self) -> io::Result<BootOutcome>;
    fn boot_safe_mode(&self) -> io::Result<BootOutcome>;
    fn reboot_now(&self) -> io::Result<()>;

    fn mount_filesystems(&self) -> io::Result<()>;
    fn configure_network(&self) -> io::Result<()>;
    fn spawn_shell(&self) -> io::Result<()>;
    fn run_memory_test(&self) -> io::Result<()>;
    fn run_disk_test(&self) -> io::Result<()>;
    fn show_cpu_info(&self) -> io::Result<()>;
    fn power_off(&self) -> io::Result<()>;
}

/// Pick the initial selected kernel path from the running kernel reported by
/// the system, falling back to `/boot/kernel/kernel` when unknown or invalid.
pub fn resolve_initial_kernel(current: Option<&str>) -> String {
    match current {
        Some(path) if kernel::kernel_path_to_boot_name(path).is_some() => path.to_owned(),
        _ => "/boot/kernel/kernel".to_owned(),
    }
}

#[cfg_attr(target_os = "freebsd", allow(dead_code))]
pub struct StubBackend {
    kernel_path: String,
    current_kernel: String,
}

#[cfg_attr(target_os = "freebsd", allow(dead_code))]
impl StubBackend {
    pub fn new() -> Self {
        Self::with_current_kernel("/boot/kernel/kernel")
    }

    pub fn with_current_kernel(current: &str) -> Self {
        let resolved = resolve_initial_kernel(Some(current));
        Self {
            kernel_path: resolved.clone(),
            current_kernel: resolved,
        }
    }

    fn boot_with(&self, profile: BootProfile, rc_mode: bool) -> io::Result<BootOutcome> {
        match plan_boot(&self.kernel_path, &self.current_kernel, profile)? {
            None => {
                println!(
                    "Stub: would continue boot with current kernel {}{}",
                    self.current_kernel,
                    if rc_mode { " (rc mode)" } else { "" }
                );
                Ok(BootOutcome::ContinueBoot)
            }
            Some(args) => {
                println!("Stub: would run: /sbin/reboot {}", args.join(" "));
                Ok(BootOutcome::Rebooted)
            }
        }
    }
}

impl Default for StubBackend {
    fn default() -> Self {
        Self::new()
    }
}

impl BootBackend for StubBackend {
    fn kernel_path(&self) -> &str {
        &self.kernel_path
    }

    fn set_kernel(&mut self, kernel_path: String) {
        self.kernel_path = kernel_path;
    }

    fn current_kernel(&self) -> String {
        self.current_kernel.clone()
    }

    fn boot_default(&self, rc_mode: bool) -> io::Result<BootOutcome> {
        self.boot_with(BootProfile::Default, rc_mode)
    }

    fn boot_single_user(&self) -> io::Result<BootOutcome> {
        self.boot_with(BootProfile::SingleUser, false)
    }

    fn boot_safe_mode(&self) -> io::Result<BootOutcome> {
        self.boot_with(BootProfile::SafeMode, false)
    }

    fn reboot_now(&self) -> io::Result<()> {
        println!("Stub: would run: /sbin/reboot");
        Ok(())
    }

    fn mount_filesystems(&self) -> io::Result<()> {
        println!("Stub: would mount filesystems");
        Ok(())
    }

    fn configure_network(&self) -> io::Result<()> {
        println!("Stub: would bring up candidate interfaces and start dhclient -b");
        Ok(())
    }

    fn spawn_shell(&self) -> io::Result<()> {
        println!("Stub: would spawn recovery shell");
        Ok(())
    }

    fn run_memory_test(&self) -> io::Result<()> {
        println!("Stub: would run memory diagnostics");
        Ok(())
    }

    fn run_disk_test(&self) -> io::Result<()> {
        println!("Stub: would run disk diagnostics");
        Ok(())
    }

    fn show_cpu_info(&self) -> io::Result<()> {
        println!("Stub: would show CPU information");
        Ok(())
    }

    fn power_off(&self) -> io::Result<()> {
        println!("Stub: would run: /sbin/halt -p");
        Ok(())
    }
}

#[cfg_attr(not(target_os = "freebsd"), allow(dead_code))]
pub struct FreeBSDBackend {
    kernel_path: String,
}

#[cfg_attr(not(target_os = "freebsd"), allow(dead_code))]
impl FreeBSDBackend {
    pub fn new() -> Self {
        let current = kernel::get_current_kernel().ok();
        Self {
            kernel_path: resolve_initial_kernel(current.as_deref()),
        }
    }

    fn boot_with(&self, profile: BootProfile, rc_mode: bool) -> io::Result<BootOutcome> {
        let current = self.current_kernel();
        match plan_boot(&self.kernel_path, &current, profile)? {
            None => {
                println!(
                    "Continuing boot with current kernel: {}{}",
                    current,
                    if rc_mode { " (rc mode)" } else { "" }
                );
                Ok(BootOutcome::ContinueBoot)
            }
            Some(args) => {
                println!("Rebooting: /sbin/reboot {}", args.join(" "));
                self.run_reboot(&args)?;
                Ok(BootOutcome::Rebooted)
            }
        }
    }

    fn run_reboot(&self, _args: &[String]) -> io::Result<()> {
        #[cfg(target_os = "freebsd")]
        {
            let status = Command::new("/sbin/reboot").args(_args).status()?;
            if !status.success() {
                return Err(io::Error::other("Failed to execute reboot command"));
            }
            Ok(())
        }

        #[cfg(not(target_os = "freebsd"))]
        {
            Err(io::Error::new(
                io::ErrorKind::Unsupported,
                "reboot is only available on FreeBSD systems",
            ))
        }
    }
}

impl Default for FreeBSDBackend {
    fn default() -> Self {
        Self::new()
    }
}

impl BootBackend for FreeBSDBackend {
    fn kernel_path(&self) -> &str {
        &self.kernel_path
    }

    fn set_kernel(&mut self, kernel_path: String) {
        self.kernel_path = kernel_path;
    }

    fn current_kernel(&self) -> String {
        kernel::get_current_kernel().unwrap_or_default()
    }

    fn boot_default(&self, rc_mode: bool) -> io::Result<BootOutcome> {
        self.boot_with(BootProfile::Default, rc_mode)
    }

    fn boot_single_user(&self) -> io::Result<BootOutcome> {
        self.boot_with(BootProfile::SingleUser, false)
    }

    fn boot_safe_mode(&self) -> io::Result<BootOutcome> {
        self.boot_with(BootProfile::SafeMode, false)
    }

    fn reboot_now(&self) -> io::Result<()> {
        println!("Rebooting...");
        self.run_reboot(&[])
    }

    fn mount_filesystems(&self) -> io::Result<()> {
        println!("Mounting root filesystem read-write...");

        #[cfg(target_os = "freebsd")]
        {
            let status = Command::new("/sbin/mount")
                .arg("-u")
                .arg("-w")
                .arg("/")
                .status()?;
            if !status.success() {
                return Err(io::Error::other("Failed to remount root filesystem"));
            }

            println!("Root filesystem mounted read-write");
            println!("Mounting all filesystems from fstab...");

            let status = Command::new("/sbin/mount").arg("-a").status()?;
            if !status.success() {
                return Err(io::Error::other("Failed to mount filesystems"));
            }

            println!("All filesystems mounted");
        }

        #[cfg(not(target_os = "freebsd"))]
        {
            println!("Not on FreeBSD: would execute:");
            println!("  /sbin/mount -u -w /");
            println!("  /sbin/mount -a");
        }

        Ok(())
    }

    fn configure_network(&self) -> io::Result<()> {
        println!("Starting network configuration...");

        #[cfg(target_os = "freebsd")]
        {
            let output = Command::new("/sbin/ifconfig").arg("-l").output()?;
            if !output.status.success() {
                return Err(io::Error::other("Failed to list network interfaces"));
            }

            let interfaces = select_dhcp_interfaces(&String::from_utf8_lossy(&output.stdout));
            if interfaces.is_empty() {
                return Err(io::Error::other("No configurable network interfaces found"));
            }

            // Ensure dhclient's runtime directory exists (matches rc.d/dhclient).
            let _ = std::fs::create_dir_all("/var/run/dhclient");

            let mut started = 0usize;
            let mut failed = 0usize;
            for iface in &interfaces {
                // FreeBSD dhclient checks interface link status before PREINIT,
                // so bring the NIC administratively UP first.
                let up = Command::new("/sbin/ifconfig").arg(iface).arg("up").status();
                if let Err(e) = up {
                    println!("{iface}: failed to bring interface up ({e})");
                }

                match Command::new("/sbin/dhclient").arg("-b").arg(iface).status() {
                    Ok(status) if status.success() => {
                        started += 1;
                        println!("{iface}: DHCP client started in background");
                    }
                    Ok(status) => {
                        failed += 1;
                        println!("{iface}: dhclient exited with {status}");
                    }
                    Err(e) => {
                        failed += 1;
                        println!("{iface}: failed to launch dhclient ({e})");
                    }
                }
            }

            if started == 0 {
                return Err(io::Error::other(format!(
                    "Failed to start DHCP client on all {failed} interface(s)"
                )));
            }
            if failed > 0 {
                println!("DHCP requested on {started} interface(s); {failed} failed.");
            }
        }

        #[cfg(not(target_os = "freebsd"))]
        {
            println!("Not on FreeBSD: would execute:");
            println!("  /sbin/ifconfig -l");
            println!("  /sbin/ifconfig <interface> up");
            println!("  /sbin/dhclient -b <interface>   (for each candidate interface)");
        }

        Ok(())
    }

    fn spawn_shell(&self) -> io::Result<()> {
        println!("Spawning recovery shell...");
        println!("Type 'exit' to return to the loader");

        #[cfg(target_os = "freebsd")]
        {
            // A shell exiting non-zero is normal (last command failed).
            // Only propagate an I/O error from the spawn itself.
            let _ = Command::new("/bin/sh").status()?;
        }

        #[cfg(not(target_os = "freebsd"))]
        {
            println!("Not on FreeBSD: would spawn /bin/sh");
        }

        Ok(())
    }

    fn run_memory_test(&self) -> io::Result<()> {
        println!("Running memory diagnostics...");

        #[cfg(target_os = "freebsd")]
        {
            let output = Command::new("/sbin/sysctl")
                .arg("hw.physmem")
                .arg("hw.usermem")
                .arg("hw.realmem")
                .output()?;

            if output.status.success() {
                println!("{}", String::from_utf8_lossy(&output.stdout));
            } else {
                return Err(io::Error::other("Failed to read memory information"));
            }
        }

        #[cfg(not(target_os = "freebsd"))]
        {
            println!("Not on FreeBSD: would execute:");
            println!("  /sbin/sysctl hw.physmem hw.usermem hw.realmem");
            println!("\nSample output:");
            println!("hw.physmem: 8589934592");
            println!("hw.usermem: 7516192768");
            println!("hw.realmem: 8589934592");
        }

        Ok(())
    }

    fn run_disk_test(&self) -> io::Result<()> {
        println!("Running disk diagnostics...");

        #[cfg(target_os = "freebsd")]
        {
            let output = Command::new("/sbin/geom")
                .arg("disk")
                .arg("list")
                .output()?;

            if output.status.success() {
                println!("{}", String::from_utf8_lossy(&output.stdout));
            } else {
                return Err(io::Error::other("Failed to list disk devices"));
            }
        }

        #[cfg(not(target_os = "freebsd"))]
        {
            println!("Not on FreeBSD: would execute:");
            println!("  /sbin/geom disk list");
            println!("\nSample output:");
            println!("Geom name: ada0");
            println!("Providers:");
            println!("1. Name: ada0");
            println!("   Mediasize: 512110190592 (477G)");
            println!("   Sectorsize: 512");
        }

        Ok(())
    }

    fn show_cpu_info(&self) -> io::Result<()> {
        println!("CPU Information:");

        #[cfg(target_os = "freebsd")]
        {
            let output = Command::new("/sbin/sysctl")
                .arg("hw.model")
                .arg("hw.ncpu")
                .arg("hw.machine")
                .arg("hw.machine_arch")
                .output()?;

            if output.status.success() {
                println!("{}", String::from_utf8_lossy(&output.stdout));
            } else {
                return Err(io::Error::other("Failed to read CPU information"));
            }
        }

        #[cfg(not(target_os = "freebsd"))]
        {
            println!("Not on FreeBSD: would execute:");
            println!("  /sbin/sysctl hw.model hw.ncpu hw.machine hw.machine_arch");
            println!("\nSample output:");
            println!("hw.model: Intel(R) Core(TM) i7-9700K CPU @ 3.60GHz");
            println!("hw.ncpu: 8");
            println!("hw.machine: amd64");
            println!("hw.machine_arch: amd64");
        }

        Ok(())
    }

    fn power_off(&self) -> io::Result<()> {
        println!("Powering off...");

        #[cfg(target_os = "freebsd")]
        {
            // Use `halt -p` rather than `shutdown -p now` so boot-time poweroff
            // signals PID 1 directly without forking wall(1).
            let status = Command::new("/sbin/halt").arg("-p").status()?;
            if !status.success() {
                return Err(io::Error::other("Failed to execute halt -p command"));
            }
            Ok(())
        }

        #[cfg(not(target_os = "freebsd"))]
        {
            println!("Not on FreeBSD: power off command would be:");
            println!("  /sbin/halt -p");
            Err(io::Error::new(
                io::ErrorKind::Unsupported,
                "Power off is only available on FreeBSD systems",
            ))
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn s(v: &[&str]) -> Vec<String> {
        v.iter().map(|x| x.to_string()).collect()
    }

    // ── build_reboot_args ─────────────────────────────────────────────────────

    #[test]
    fn reboot_args_default() {
        let args = build_reboot_args("/boot/kernel.freebsd/kernel", BootProfile::Default).unwrap();
        assert_eq!(args, s(&["-k", "kernel.freebsd"]));
    }

    #[test]
    fn reboot_args_single_user() {
        let args = build_reboot_args("/boot/kernel/kernel", BootProfile::SingleUser).unwrap();
        assert_eq!(args, s(&["-k", "kernel", "-o", "-s"]));
    }

    #[test]
    fn reboot_args_safe_mode() {
        let args = build_reboot_args("/boot/kernel.GENERIC/kernel", BootProfile::SafeMode).unwrap();
        assert_eq!(
            args,
            s(&[
                "-k",
                "kernel.GENERIC",
                "-e",
                "kern.smp.disabled=1",
                "-e",
                "hw.ata.ata_dma=0",
                "-o",
                "-v"
            ])
        );
    }

    #[test]
    fn reboot_args_reject_invalid_kernel_path() {
        for bad in [
            "",
            "/boot/kernel",
            "/boot/../etc/kernel",
            "/boot/a/b/kernel",
        ] {
            let err = build_reboot_args(bad, BootProfile::Default).unwrap_err();
            assert_eq!(err.kind(), io::ErrorKind::InvalidInput, "{bad}");
        }
    }

    // ── plan_boot ─────────────────────────────────────────────────────────────

    #[test]
    fn plan_continues_when_selected_kernel_is_running() {
        let plan = plan_boot(
            "/boot/kernel/kernel",
            "/boot/kernel/kernel",
            BootProfile::Default,
        );
        assert_eq!(plan.unwrap(), None);
    }

    #[test]
    fn plan_reboots_for_different_kernel() {
        let plan = plan_boot(
            "/boot/kernel.old/kernel",
            "/boot/kernel/kernel",
            BootProfile::Default,
        )
        .unwrap();
        assert_eq!(plan, Some(s(&["-k", "kernel.old"])));
    }

    #[test]
    fn plan_reboots_for_special_profiles_even_on_current_kernel() {
        let single = plan_boot(
            "/boot/kernel/kernel",
            "/boot/kernel/kernel",
            BootProfile::SingleUser,
        );
        assert!(single.unwrap().is_some());
        let safe = plan_boot(
            "/boot/kernel/kernel",
            "/boot/kernel/kernel",
            BootProfile::SafeMode,
        );
        assert!(safe.unwrap().is_some());
    }

    // ── select_dhcp_interfaces ────────────────────────────────────────────────

    #[test]
    fn dhcp_interfaces_skip_pseudo_devices() {
        let out =
            "em0 lo0 pflog0 pfsync0 enc0 tun0 tap1 gif0 gre0 bridge0 epair0a wg0 vtnet0 wlan0\n";
        assert_eq!(select_dhcp_interfaces(out), s(&["em0", "vtnet0", "wlan0"]));
    }

    #[test]
    fn dhcp_interfaces_empty_input() {
        assert!(select_dhcp_interfaces("").is_empty());
        assert!(select_dhcp_interfaces("lo0\n").is_empty());
    }

    // ── StubBackend ───────────────────────────────────────────────────────────

    #[test]
    fn stub_defaults_to_ameos_kernel() {
        let b = StubBackend::new();
        assert_eq!(b.kernel_path(), "/boot/kernel/kernel");
        assert_eq!(b.current_kernel(), "/boot/kernel/kernel");
    }

    #[test]
    fn stub_set_kernel_is_remembered() {
        let mut b = StubBackend::new();
        b.set_kernel("/boot/kernel.old/kernel".to_owned());
        assert_eq!(b.kernel_path(), "/boot/kernel.old/kernel");
    }

    #[test]
    fn stub_default_boot_continues_on_current_kernel() {
        let b = StubBackend::new();
        assert_eq!(b.boot_default(true).unwrap(), BootOutcome::ContinueBoot);
        assert_eq!(b.boot_default(false).unwrap(), BootOutcome::ContinueBoot);
    }

    #[test]
    fn stub_default_boot_reboots_for_other_kernel() {
        let mut b = StubBackend::new();
        b.set_kernel("/boot/kernel.freebsd/kernel".to_owned());
        assert_eq!(b.boot_default(true).unwrap(), BootOutcome::Rebooted);
    }

    #[test]
    fn stub_special_profiles_reboot() {
        let b = StubBackend::new();
        assert_eq!(b.boot_single_user().unwrap(), BootOutcome::Rebooted);
        assert_eq!(b.boot_safe_mode().unwrap(), BootOutcome::Rebooted);
    }

    #[test]
    fn resolve_initial_kernel_preserves_valid_alternate_kernel() {
        assert_eq!(
            resolve_initial_kernel(Some("/boot/kernel.freebsd/kernel")),
            "/boot/kernel.freebsd/kernel"
        );
        assert_eq!(
            resolve_initial_kernel(Some("/boot/kernel.old/kernel")),
            "/boot/kernel.old/kernel"
        );
    }

    #[test]
    fn resolve_initial_kernel_falls_back_on_unknown_or_invalid() {
        for bad in [None, Some(""), Some("unknown"), Some("/etc/passwd")] {
            assert_eq!(resolve_initial_kernel(bad), "/boot/kernel/kernel");
        }
    }

    #[test]
    fn stub_on_alternate_kernel_continues_boot_without_rebooting() {
        let b = StubBackend::with_current_kernel("/boot/kernel.freebsd/kernel");
        assert_eq!(b.kernel_path(), "/boot/kernel.freebsd/kernel");
        assert_eq!(b.current_kernel(), "/boot/kernel.freebsd/kernel");
        assert_eq!(b.boot_default(true).unwrap(), BootOutcome::ContinueBoot);
    }
}
