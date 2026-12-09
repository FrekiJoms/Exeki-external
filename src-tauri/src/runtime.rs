// Command surface for script execution.
//
// The local Luau worker was replaced by the external host, so every run is
// remote: the executor module owns the attach session and tracks the run id.
//
// These are async + spawn_blocking like attach/detach: sending a script is
// a blocking pipe write (up to 1 MiB) and must never run on the UI thread,
// where a wedged pipe would freeze the window.

use crate::AppState;
use tauri::{AppHandle, State};

const MAX_SOURCE: usize = 1024 * 1024;

#[tauri::command(rename_all = "camelCase")]
pub async fn run_script(source: String, app: AppHandle, state: State<'_, AppState>) -> Result<String, String> {
    if source.len() > MAX_SOURCE {
        return Err("Script source is limited to 1 MiB.".into());
    }
    let remote = state.remote.clone();
    tauri::async_runtime::spawn_blocking(move || crate::executor::run_remote_script_impl(source, app, &remote))
        .await
        .map_err(|e| format!("Run task failed: {e}"))?
}

#[tauri::command(rename_all = "camelCase")]
pub async fn stop_run(run_id: String, state: State<'_, AppState>) -> Result<(), String> {
    let remote = state.remote.clone();
    tauri::async_runtime::spawn_blocking(move || crate::executor::stop_remote_run_impl(run_id, &remote))
        .await
        .map_err(|e| format!("Stop task failed: {e}"))?
}
