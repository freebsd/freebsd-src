use std::io;
#[cfg(target_os = "freebsd")]
use std::path::Path;
#[cfg(target_os = "freebsd")]
use std::process::Command;

#[derive(Debug, Clone)]
pub struct KernelInfo {
    pub name: String,
    pub path: String,
    pub description: String,
    pub available: bool,
}

impl KernelInfo {
    pub fn new(name: &str, path: &str, description: &str) -> Self {
        let available = Self::check_availability(path);
        Self {
            name: name.to_owned(),
            path: path.to_owned(),
            description: description.to_owned(),
            available,
        }
    }

    fn check_availability(_path: &str) -> bool {
        #[cfg(target_os = "freebsd")]
        {
            Path::new(_path).is_file()
        }

        #[cfg(not(target_os = "freebsd"))]
        {
            // На других платформах считаем все доступными для тестирования навигации
            true
        }
    }

    /// Kernel version string, or `None` when it cannot be determined.
    pub fn get_version(&self) -> Option<String> {
        #[cfg(target_os = "freebsd")]
        {
            // `-q` omits the `<path>:` header line so directory names containing
            // "FreeBSD" cannot be mistaken for the kernel ident string.
            let output = Command::new("/usr/bin/what")
                .arg("-q")
                .arg(&self.path)
                .output()
                .ok()?;
            if output.status.success() {
                let text = String::from_utf8_lossy(&output.stdout);
                for line in text.lines() {
                    if line.contains("FreeBSD") {
                        return Some(line.trim().to_owned());
                    }
                }
            }
            None
        }

        #[cfg(not(target_os = "freebsd"))]
        {
            Some(format!("stub version for {}", self.name))
        }
    }
}

/// Convert `/boot/<dir>/kernel` into the `<dir>` name understood by
/// `reboot -k` and `nextboot -k`. Returns `None` for any other shape,
/// including path traversal, whitespace and nested directories.
pub fn kernel_path_to_boot_name(path: &str) -> Option<&str> {
    let dir = path.strip_prefix("/boot/")?.strip_suffix("/kernel")?;
    if dir.is_empty()
        || dir == "."
        || dir == ".."
        || dir.contains("..")
        || dir.contains('/')
        || dir.contains('\\')
        || dir.chars().any(|c| c.is_whitespace() || c.is_control())
    {
        return None;
    }
    Some(dir)
}

fn preset_kernels() -> Vec<KernelInfo> {
    vec![
        KernelInfo::new(
            "AmeOS",
            "/boot/kernel/kernel",
            "AmeOS with customizations and patches",
        ),
        KernelInfo::new(
            "FreeBSD (vanilla)",
            "/boot/kernel.freebsd/kernel",
            "Clean FreeBSD kernel without AmeOS modifications",
        ),
        KernelInfo::new(
            "FreeBSD (old)",
            "/boot/kernel.old/kernel",
            "Previous kernel backup (if available)",
        ),
        KernelInfo::new(
            "GENERIC (safe)",
            "/boot/kernel.GENERIC/kernel",
            "Generic FreeBSD kernel for recovery",
        ),
    ]
}

pub fn list_available_kernels() -> Vec<KernelInfo> {
    #[allow(unused_mut)]
    let mut kernels = preset_kernels();

    #[cfg(target_os = "freebsd")]
    {
        if let Ok(entries) = std::fs::read_dir("/boot") {
            let mut extra: Vec<String> = entries
                .filter_map(|e| e.ok())
                .filter_map(|e| e.file_name().into_string().ok())
                .filter(|n| n.starts_with("kernel."))
                .collect();
            extra.sort();
            for dir in extra {
                let path = format!("/boot/{}/kernel", dir);
                if kernel_path_to_boot_name(&path).is_none()
                    || kernels.iter().any(|k| k.path == path)
                    || !Path::new(&path).is_file()
                {
                    continue;
                }
                kernels.push(KernelInfo::new(
                    &dir,
                    &path,
                    "Additional kernel found in /boot",
                ));
            }
        }

        // If the currently running kernel lives in a custom /boot/<dir>/kernel
        // not matching `kernel.*`, surface it as well.
        if let Ok(current) = get_current_kernel() {
            if let Some(dir) = kernel_path_to_boot_name(&current) {
                if !kernels.iter().any(|k| k.path == current) && Path::new(&current).is_file() {
                    kernels.push(KernelInfo::new(dir, &current, "Currently booted kernel"));
                }
            }
        }
    }

    kernels
}

pub fn get_current_kernel() -> io::Result<String> {
    #[cfg(target_os = "freebsd")]
    {
        let output = Command::new("/sbin/sysctl")
            .arg("-n")
            .arg("kern.bootfile")
            .output()?;

        if output.status.success() {
            Ok(String::from_utf8_lossy(&output.stdout).trim().to_owned())
        } else {
            Ok("unknown".to_owned())
        }
    }

    #[cfg(not(target_os = "freebsd"))]
    {
        Ok("/boot/kernel/kernel".to_owned())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn boot_name_for_presets() {
        assert_eq!(
            kernel_path_to_boot_name("/boot/kernel/kernel"),
            Some("kernel")
        );
        assert_eq!(
            kernel_path_to_boot_name("/boot/kernel.freebsd/kernel"),
            Some("kernel.freebsd")
        );
        assert_eq!(
            kernel_path_to_boot_name("/boot/kernel.GENERIC/kernel"),
            Some("kernel.GENERIC")
        );
        assert_eq!(
            kernel_path_to_boot_name("/boot/kernel.old/kernel"),
            Some("kernel.old")
        );
    }

    #[test]
    fn boot_name_for_custom_dir() {
        assert_eq!(
            kernel_path_to_boot_name("/boot/my-kern_1/kernel"),
            Some("my-kern_1")
        );
    }

    #[test]
    fn boot_name_rejects_invalid_paths() {
        assert_eq!(kernel_path_to_boot_name(""), None);
        assert_eq!(kernel_path_to_boot_name("/boot/kernel"), None);
        assert_eq!(kernel_path_to_boot_name("/boot//kernel"), None);
        assert_eq!(kernel_path_to_boot_name("/boot/../etc/kernel"), None);
        assert_eq!(kernel_path_to_boot_name("/boot/./kernel"), None);
        assert_eq!(kernel_path_to_boot_name("/boot/a/b/kernel"), None);
        assert_eq!(kernel_path_to_boot_name("/boot/a b/kernel"), None);
        assert_eq!(kernel_path_to_boot_name("/boot/a\\b/kernel"), None);
        assert_eq!(kernel_path_to_boot_name("/etc/kernel/kernel"), None);
        assert_eq!(kernel_path_to_boot_name("/boot/kernel/kernel.old"), None);
    }

    #[test]
    fn preset_order_is_stable() {
        let kernels = list_available_kernels();
        assert!(kernels.len() >= 4);
        assert_eq!(kernels[0].name, "AmeOS");
        assert_eq!(kernels[1].name, "FreeBSD (vanilla)");
        assert_eq!(kernels[2].name, "FreeBSD (old)");
        assert_eq!(kernels[3].name, "GENERIC (safe)");
    }

    #[test]
    fn all_listed_kernels_have_valid_boot_names() {
        for k in list_available_kernels() {
            assert!(
                kernel_path_to_boot_name(&k.path).is_some(),
                "invalid kernel path: {}",
                k.path
            );
        }
    }

    #[test]
    fn version_is_available_for_stub() {
        let k = KernelInfo::new("AmeOS", "/boot/kernel/kernel", "x");
        #[cfg(not(target_os = "freebsd"))]
        assert!(k.get_version().is_some());
        #[cfg(target_os = "freebsd")]
        let _ = k;
    }
}
