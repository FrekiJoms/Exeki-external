mod payload;
pub mod windows_ops;

use serde::Serialize;
use std::path::PathBuf;
use tauri::{AppHandle, Emitter, Manager, State};
use tauri_plugin_dialog::DialogExt;

pub struct InstallerModeState {
    pub uninstall: bool,
}

#[derive(Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct InstallerInfo {
    pub mode: String,
    pub version: String,
    pub publisher: String,
    pub default_install_dir: String,
    pub existing_install_dir: Option<String>,
    pub estimated_size_bytes: u64,
    pub has_payload: bool,
}

#[derive(Clone, Serialize)]
#[serde(rename_all = "camelCase")]
struct ProgressEvent {
    percent: u8,
    stage_index: u8,
    message: String,
}

fn emit_progress(app: &AppHandle, event_name: &str, percent: u8, stage_index: u8, message: &str) {
    let _ = app.emit(
        event_name,
        ProgressEvent {
            percent,
            stage_index,
            message: message.to_string(),
        },
    );
}

#[tauri::command(rename_all = "camelCase")]
fn get_installer_info(state: State<'_, InstallerModeState>) -> InstallerInfo {
    let info = payload::inspect_self_payload();
    let default_dir = windows_ops::default_install_dir();
    let existing = windows_ops::existing_install_dir().map(|p| p.display().to_string());

    InstallerInfo {
        mode: if state.uninstall { "uninstall" } else { "install" }.to_string(),
        version: windows_ops::APP_VERSION.to_string(),
        publisher: windows_ops::APP_PUBLISHER.to_string(),
        default_install_dir: default_dir.display().to_string(),
        existing_install_dir: existing,
        estimated_size_bytes: info.total_uncompressed_bytes,
        has_payload: info.has_payload,
    }
}

#[tauri::command(rename_all = "camelCase")]
async fn pick_install_folder(
    current_dir: Option<String>,
    app: AppHandle,
) -> Result<Option<String>, String> {
    let start_dir = current_dir
        .map(PathBuf::from)
        .filter(|p| p.is_dir())
        .or_else(|| windows_ops::default_install_dir().parent().map(PathBuf::from));

    let picked = tauri::async_runtime::spawn_blocking(move || {
        let mut builder = app
            .dialog()
            .file()
            .set_title("Choose where to install Exeki External");
        if let Some(dir) = start_dir {
            builder = builder.set_directory(dir);
        }
        builder.blocking_pick_folder()
    })
    .await
    .map_err(|e| format!("Could not open the folder picker: {e}"))?;

    Ok(picked.and_then(|folder| folder.into_path().ok()).map(|chosen| {
        // Keep the folder clean: if user selected e.g. D:\Apps, install into D:\Apps\Exeki External
        // unless the folder is already named Exeki External.
        let ends_with_app_name = chosen
            .file_name()
            .map(|n| n.to_string_lossy().eq_ignore_ascii_case(windows_ops::APP_NAME))
            .unwrap_or(false);
        if ends_with_app_name {
            chosen.display().to_string()
        } else {
            chosen.join(windows_ops::APP_NAME).display().to_string()
        }
    }))
}

#[tauri::command(rename_all = "camelCase")]
fn check_app_running() -> bool {
    windows_ops::is_app_running()
}

#[tauri::command(rename_all = "camelCase")]
fn close_running_app() -> Result<(), String> {
    windows_ops::close_running_app()
}

#[tauri::command(rename_all = "camelCase")]
async fn start_install(
    install_dir: String,
    desktop_shortcut: bool,
    start_menu: bool,
    app: AppHandle,
) -> Result<(), String> {
    tauri::async_runtime::spawn_blocking(move || {
        let dest = PathBuf::from(install_dir.trim());
        emit_progress(&app, "install-progress", 8, 0, "Preparing files...");
        windows_ops::validate_install_dir(&dest)?;

        let info = payload::inspect_self_payload();
        if !info.has_payload {
            return Err(
                "This installer file is missing its packaged app files. Please run the packaged setup executable."
                    .into(),
            );
        }

        emit_progress(
            &app,
            "install-progress",
            15,
            1,
            "Copying Exeki External to your PC...",
        );
        let pe_len = payload::extract_payload(&dest, |pct, msg| {
            emit_progress(&app, "install-progress", pct, 1, msg);
        })?;

        emit_progress(&app, "install-progress", 85, 2, "Setting up shortcuts...");
        payload::write_uninstaller_stub(&dest, pe_len, windows_ops::UNINSTALLER_EXE_NAME)?;
        windows_ops::create_shortcuts(&dest, desktop_shortcut, start_menu)?;
        windows_ops::register_uninstaller(&dest, info.total_uncompressed_bytes)?;

        emit_progress(&app, "install-progress", 95, 3, "Finishing up...");
        let main_exe = dest.join(windows_ops::APP_EXE_NAME);
        if !main_exe.is_file() {
            return Err(
                "Setup finished copying files, but Exeki External could not be found in the folder."
                    .into(),
            );
        }

        emit_progress(&app, "install-progress", 100, 3, "Done!");
        Ok(())
    })
    .await
    .map_err(|e| format!("Installation task stopped unexpectedly: {e}"))?
}

#[tauri::command(rename_all = "camelCase")]
fn launch_installed_app(install_dir: String) -> Result<(), String> {
    windows_ops::launch_app(&PathBuf::from(install_dir.trim()))
}

#[tauri::command(rename_all = "camelCase")]
async fn start_uninstall(remove_user_data: bool, app: AppHandle) -> Result<(), String> {
    tauri::async_runtime::spawn_blocking(move || {
        let target_dir = windows_ops::existing_install_dir()
            .unwrap_or_else(windows_ops::default_install_dir);
        windows_ops::perform_uninstall(&target_dir, remove_user_data, |pct, stage, msg| {
            emit_progress(&app, "uninstall-progress", pct, stage, msg);
        })
    })
    .await
    .map_err(|e| format!("Uninstall task stopped unexpectedly: {e}"))?
}

pub fn run(uninstall: bool) {
    let title = if uninstall {
        "Uninstall Exeki External"
    } else {
        "Exeki External Setup"
    };

    tauri::Builder::default()
        .plugin(tauri_plugin_dialog::init())
        .manage(InstallerModeState { uninstall })
        .setup(move |app| {
            if let Some(window) = app.get_webview_window("main") {
                let _ = window.set_title(title);
            }
            Ok(())
        })
        .invoke_handler(tauri::generate_handler![
            get_installer_info,
            pick_install_folder,
            check_app_running,
            close_running_app,
            start_install,
            launch_installed_app,
            start_uninstall,
        ])
        .run(tauri::generate_context!())
        .expect("error while running Exeki External Setup");
}
