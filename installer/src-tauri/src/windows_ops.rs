use std::{
    fs,
    path::{Path, PathBuf},
};

pub const APP_NAME: &str = "Exeki External";
pub const APP_EXE_NAME: &str = "exeki-external.exe";
pub const UNINSTALLER_EXE_NAME: &str = "Uninstall Exeki External.exe";
pub const APP_VERSION: &str = "1.0.0";
pub const APP_PUBLISHER: &str = "FrekiDev";
pub const APP_IDENTIFIER: &str = "app.exeki.external";

#[cfg(windows)]
mod platform {
    use super::*;
    use std::{os::windows::process::CommandExt, process::Command};
    use windows::{
        core::{Interface, HSTRING, PCWSTR, PWSTR},
        Win32::{
            Foundation::RPC_E_CHANGED_MODE,
            System::Com::{
                CoCreateInstance, CoInitializeEx, CoTaskMemFree, CoUninitialize, IPersistFile,
                CLSCTX_INPROC_SERVER, COINIT_APARTMENTTHREADED,
            },
            UI::Shell::{
                FOLDERID_Desktop, FOLDERID_LocalAppData, FOLDERID_Programs, IShellLinkW,
                KNOWN_FOLDER_FLAG, SHGetKnownFolderPath, ShellLink,
            },
        },
    };
    use windows_sys::Win32::{
        Foundation::{CloseHandle, INVALID_HANDLE_VALUE},
        System::{
            Diagnostics::ToolHelp::{
                CreateToolhelp32Snapshot, Process32FirstW, Process32NextW, PROCESSENTRY32W,
                TH32CS_SNAPPROCESS,
            },
            Threading::{
                OpenProcess, TerminateProcess, WaitForSingleObject, PROCESS_SYNCHRONIZE,
                PROCESS_TERMINATE,
            },
        },
    };
    use winreg::{enums::HKEY_CURRENT_USER, RegKey};

    const UNINSTALL_REG_PATH: &str =
        r"Software\Microsoft\Windows\CurrentVersion\Uninstall\app.exeki.external";
    const CREATE_NO_WINDOW: u32 = 0x0800_0000;

    fn known_folder(id: &windows::core::GUID) -> Option<PathBuf> {
        unsafe {
            let pwstr: PWSTR = SHGetKnownFolderPath(id, KNOWN_FOLDER_FLAG(0), None).ok()?;
            let text = pwstr.to_string().ok();
            CoTaskMemFree(Some(pwstr.as_ptr() as *const core::ffi::c_void));
            text.map(PathBuf::from)
        }
    }

    pub fn default_install_dir() -> PathBuf {
        let base = known_folder(&FOLDERID_LocalAppData)
            .or_else(|| std::env::var_os("LOCALAPPDATA").map(PathBuf::from))
            .unwrap_or_else(|| PathBuf::from(r"C:\Users\Public"));
        base.join(APP_NAME)
    }

    pub fn existing_install_dir() -> Option<PathBuf> {
        let hkcu = RegKey::predef(HKEY_CURRENT_USER);
        if let Ok(key) = hkcu.open_subkey(UNINSTALL_REG_PATH) {
            if let Ok(loc) = key.get_value::<String, _>("InstallLocation") {
                let path = PathBuf::from(loc);
                if path.exists() {
                    return Some(path);
                }
            }
        }
        std::env::current_exe()
            .ok()
            .and_then(|p| p.parent().map(Path::to_path_buf))
    }

    pub fn validate_install_dir(path: &Path) -> Result<(), String> {
        if path.as_os_str().is_empty() {
            return Err("Please pick a folder where Exeki External should be installed.".into());
        }
        if path.parent().is_none() {
            return Err("Please choose a subfolder rather than the root of a drive.".into());
        }

        fs::create_dir_all(path).map_err(|e| {
            format!(
                "Setup couldn't create the folder {}. ({})",
                path.display(),
                e
            )
        })?;

        let probe = path.join(".exeki_write_test.tmp");
        fs::write(&probe, b"ok").map_err(|e| {
            format!(
                "Setup doesn't have permission to save files in {}. ({})",
                path.display(),
                e
            )
        })?;
        let _ = fs::remove_file(&probe);
        Ok(())
    }

    fn desktop_shortcut_path() -> Option<PathBuf> {
        known_folder(&FOLDERID_Desktop)
            .or_else(|| std::env::var_os("USERPROFILE").map(|p| PathBuf::from(p).join("Desktop")))
            .map(|dir| dir.join(format!("{APP_NAME}.lnk")))
    }

    fn start_menu_shortcut_path() -> Option<PathBuf> {
        known_folder(&FOLDERID_Programs)
            .or_else(|| {
                std::env::var_os("APPDATA")
                    .map(|p| PathBuf::from(p).join(r"Microsoft\Windows\Start Menu\Programs"))
            })
            .map(|dir| dir.join(format!("{APP_NAME}.lnk")))
    }

    fn create_shortcut(
        target: &Path,
        link_path: &Path,
        working_dir: &Path,
        description: &str,
    ) -> Result<(), String> {
        if let Some(parent) = link_path.parent() {
            fs::create_dir_all(parent)
                .map_err(|e| format!("Could not prepare shortcut folder: {e}"))?;
        }

        struct ComGuard(bool);
        impl Drop for ComGuard {
            fn drop(&mut self) {
                if self.0 {
                    unsafe { CoUninitialize() };
                }
            }
        }

        unsafe {
            let hr = CoInitializeEx(None, COINIT_APARTMENTTHREADED);
            let should_uninit = if hr.is_ok() {
                true
            } else if hr == RPC_E_CHANGED_MODE {
                false
            } else {
                hr.ok()
                    .map_err(|e| format!("Could not initialize shortcut helper: {e}"))?;
                false
            };
            let _guard = ComGuard(should_uninit);

            let shell_link: IShellLinkW = CoCreateInstance(&ShellLink, None, CLSCTX_INPROC_SERVER)
                .map_err(|e| format!("Could not create shortcut object: {e}"))?;

            let target_h = HSTRING::from(target.as_os_str());
            let work_h = HSTRING::from(working_dir.as_os_str());
            let desc_h = HSTRING::from(description);
            let link_h = HSTRING::from(link_path.as_os_str());

            shell_link
                .SetPath(PCWSTR(target_h.as_ptr()))
                .map_err(|e| format!("Could not set shortcut target: {e}"))?;
            shell_link
                .SetWorkingDirectory(PCWSTR(work_h.as_ptr()))
                .map_err(|e| format!("Could not set shortcut folder: {e}"))?;
            shell_link
                .SetDescription(PCWSTR(desc_h.as_ptr()))
                .map_err(|e| format!("Could not set shortcut description: {e}"))?;
            shell_link
                .SetIconLocation(PCWSTR(target_h.as_ptr()), 0)
                .map_err(|e| format!("Could not set shortcut icon: {e}"))?;

            let persist: IPersistFile = shell_link
                .cast()
                .map_err(|e| format!("Could not prepare shortcut file writer: {e}"))?;
            persist
                .Save(PCWSTR(link_h.as_ptr()), true)
                .map_err(|e| format!("Could not save shortcut {}: {e}", link_path.display()))?;
        }
        Ok(())
    }

    pub fn create_shortcuts(
        install_dir: &Path,
        desktop: bool,
        start_menu: bool,
    ) -> Result<(), String> {
        let target = install_dir.join(APP_EXE_NAME);
        if desktop {
            if let Some(link) = desktop_shortcut_path() {
                create_shortcut(&target, &link, install_dir, APP_NAME)?;
            }
        }
        if start_menu {
            if let Some(link) = start_menu_shortcut_path() {
                create_shortcut(&target, &link, install_dir, APP_NAME)?;
            }
        }
        Ok(())
    }

    pub fn remove_shortcuts() {
        if let Some(link) = desktop_shortcut_path() {
            let _ = fs::remove_file(link);
        }
        if let Some(link) = start_menu_shortcut_path() {
            let _ = fs::remove_file(link);
        }
    }

    pub fn register_uninstaller(
        install_dir: &Path,
        estimated_size_bytes: u64,
    ) -> Result<(), String> {
        let hkcu = RegKey::predef(HKEY_CURRENT_USER);
        let (key, _) = hkcu
            .create_subkey(UNINSTALL_REG_PATH)
            .map_err(|e| format!("Could not register Exeki External in Windows Settings: {e}"))?;

        let app_exe = install_dir.join(APP_EXE_NAME);
        let uninstaller_exe = install_dir.join(UNINSTALLER_EXE_NAME);
        let estimated_kb = ((estimated_size_bytes / 1024).max(1)).min(u32::MAX as u64) as u32;

        key.set_value("DisplayName", &APP_NAME)
            .and_then(|_| key.set_value("DisplayVersion", &APP_VERSION))
            .and_then(|_| key.set_value("Publisher", &APP_PUBLISHER))
            .and_then(|_| key.set_value("DisplayIcon", &format!("{},0", app_exe.display())))
            .and_then(|_| {
                key.set_value("InstallLocation", &install_dir.display().to_string())
            })
            .and_then(|_| {
                key.set_value(
                    "UninstallString",
                    &format!("\"{}\" --uninstall", uninstaller_exe.display()),
                )
            })
            .and_then(|_| {
                key.set_value(
                    "QuietUninstallString",
                    &format!("\"{}\" --uninstall --quiet", uninstaller_exe.display()),
                )
            })
            .and_then(|_| key.set_value("EstimatedSize", &estimated_kb))
            .and_then(|_| key.set_value("NoModify", &1u32))
            .and_then(|_| key.set_value("NoRepair", &1u32))
            .map_err(|e| format!("Could not finish Windows app registration: {e}"))?;
        Ok(())
    }

    fn find_running_app_pids() -> Vec<u32> {
        let mut pids = Vec::new();
        unsafe {
            let snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
            if snapshot == INVALID_HANDLE_VALUE {
                return pids;
            }
            let mut entry: PROCESSENTRY32W = std::mem::zeroed();
            entry.dwSize = std::mem::size_of::<PROCESSENTRY32W>() as u32;
            let mut ok = Process32FirstW(snapshot, &mut entry) != 0;
            while ok {
                let len = entry
                    .szExeFile
                    .iter()
                    .position(|c| *c == 0)
                    .unwrap_or(entry.szExeFile.len());
                let name = String::from_utf16_lossy(&entry.szExeFile[..len]);
                if name.eq_ignore_ascii_case(APP_EXE_NAME) {
                    pids.push(entry.th32ProcessID);
                }
                ok = Process32NextW(snapshot, &mut entry) != 0;
            }
            CloseHandle(snapshot);
        }
        pids
    }

    pub fn is_app_running() -> bool {
        !find_running_app_pids().is_empty()
    }

    pub fn close_running_app() -> Result<(), String> {
        let pids = find_running_app_pids();
        for pid in pids {
            unsafe {
                let handle = OpenProcess(PROCESS_TERMINATE | PROCESS_SYNCHRONIZE, 0, pid);
                if handle.is_null() {
                    return Err("Couldn't close Exeki External automatically. Please close it manually and try again.".into());
                }
                let terminated = TerminateProcess(handle, 0) != 0;
                if terminated {
                    WaitForSingleObject(handle, 3000);
                }
                CloseHandle(handle);
                if !terminated {
                    return Err("Couldn't close Exeki External automatically. Please close it manually and try again.".into());
                }
            }
        }
        Ok(())
    }

    pub fn launch_app(install_dir: &Path) -> Result<(), String> {
        let exe = install_dir.join(APP_EXE_NAME);
        if !exe.is_file() {
            return Err("Could not find Exeki External to open it.".into());
        }
        Command::new(&exe)
            .current_dir(install_dir)
            .spawn()
            .map_err(|e| format!("Could not open Exeki External: {e}"))?;
        Ok(())
    }

    pub fn perform_uninstall<F>(
        install_dir: &Path,
        remove_user_data: bool,
        mut on_progress: F,
    ) -> Result<(), String>
    where
        F: FnMut(u8, u8, &str),
    {
        on_progress(15, 0, "Checking open windows...");
        if is_app_running() {
            close_running_app()?;
        }

        on_progress(45, 1, "Removing shortcuts...");
        remove_shortcuts();

        let hkcu = RegKey::predef(HKEY_CURRENT_USER);
        let _ = hkcu.delete_subkey_all(UNINSTALL_REG_PATH);

        on_progress(75, 2, "Removing Exeki External files...");
        let known_files = [
            APP_EXE_NAME,
            r"executor\exeki-injector.exe",
            r"executor\exeki-payload.dll",
            r"executor\roblox-0.749.json",
            r"executor\roblox-0.750.json",
        ];
        for rel in known_files {
            let p = install_dir.join(rel);
            if p.exists() {
                fs::remove_file(&p).map_err(|e| {
                    format!(
                        "Could not remove {}. Please make sure Exeki External is closed. ({})",
                        p.display(),
                        e
                    )
                })?;
            }
        }

        let exec_dir = install_dir.join("executor");
        if exec_dir.is_dir() {
            let _ = fs::remove_dir(&exec_dir);
        }

        if remove_user_data {
            if let Some(roaming) = std::env::var_os("APPDATA").map(PathBuf::from) {
                let data = roaming.join(APP_IDENTIFIER);
                if data.is_dir() {
                    let _ = fs::remove_dir_all(data);
                }
            }
            if let Some(local) = known_folder(&FOLDERID_LocalAppData)
                .or_else(|| std::env::var_os("LOCALAPPDATA").map(PathBuf::from))
            {
                let data = local.join(APP_IDENTIFIER);
                if data.is_dir() {
                    let _ = fs::remove_dir_all(data);
                }
            }
        }

        // Schedule removal of the running uninstaller stub + empty install directory.
        // Using `rmdir` without `/s` guarantees unrelated user files are never deleted.
        let uninstaller_path = install_dir.join(UNINSTALLER_EXE_NAME);
        let current_exe = std::env::current_exe().ok();
        let is_running_from_install_dir = current_exe
            .as_ref()
            .and_then(|p| p.parent())
            .map(|p| p.eq_ignore_ascii_case(install_dir))
            .unwrap_or(false);

        if is_running_from_install_dir {
            let cmd = format!(
                "ping 127.0.0.1 -n 2 > nul & del /f /q \"{}\" & rmdir \"{}\"",
                uninstaller_path.display(),
                install_dir.display()
            );
            let _ = Command::new("cmd.exe")
                .args(["/C", &cmd])
                .creation_flags(CREATE_NO_WINDOW)
                .spawn();
        } else {
            if uninstaller_path.exists() {
                let _ = fs::remove_file(&uninstaller_path);
            }
            let _ = fs::remove_dir(install_dir);
        }

        on_progress(100, 2, "Exeki External was removed.");
        Ok(())
    }

    trait PathExt {
        fn eq_ignore_ascii_case(&self, other: &Path) -> bool;
    }

    impl PathExt for Path {
        fn eq_ignore_ascii_case(&self, other: &Path) -> bool {
            self.to_string_lossy()
                .eq_ignore_ascii_case(&other.to_string_lossy())
        }
    }
}

#[cfg(not(windows))]
mod platform {
    use super::*;

    pub fn default_install_dir() -> PathBuf {
        PathBuf::from("/tmp/Exeki External")
    }

    pub fn existing_install_dir() -> Option<PathBuf> {
        Some(default_install_dir())
    }

    pub fn validate_install_dir(path: &Path) -> Result<(), String> {
        fs::create_dir_all(path).map_err(|e| format!("Could not create folder: {e}"))
    }

    pub fn create_shortcuts(_install_dir: &Path, _desktop: bool, _start_menu: bool) -> Result<(), String> {
        Ok(())
    }

    pub fn register_uninstaller(_install_dir: &Path, _estimated_size_bytes: u64) -> Result<(), String> {
        Ok(())
    }

    pub fn is_app_running() -> bool {
        false
    }

    pub fn close_running_app() -> Result<(), String> {
        Ok(())
    }

    pub fn launch_app(_install_dir: &Path) -> Result<(), String> {
        Err("Launching the Windows app is only supported on Windows.".into())
    }

    pub fn perform_uninstall<F>(
        _install_dir: &Path,
        _remove_user_data: bool,
        mut on_progress: F,
    ) -> Result<(), String>
    where
        F: FnMut(u8, u8, &str),
    {
        on_progress(100, 2, "Removed.");
        Ok(())
    }
}

pub use platform::*;
