// Command surface for script execution.
//
// The local Luau worker was replaced by the external host, so every run is
// remote: the executor module owns the attach session and tracks the run id.

use crate::AppState;
use tauri::{AppHandle, State};

const MAX_SOURCE: usize = 1024 * 1024;

#[tauri::command(rename_all = "camelCase")]
pub fn run_script(source: String, app: AppHandle, state: State<'_, AppState>) -> Result<String, String> {
    if source.len() > MAX_SOURCE {
        return Err("Script source is limited to 1 MiB.".into());
    }
    crate::executor::run_remote_script_impl(source, app, state.inner())
}

#[tauri::command(rename_all = "camelCase")]
pub fn stop_run(run_id: String, state: State<'_, AppState>) -> Result<(), String> {
    crate::executor::stop_remote_run_impl(run_id, state.inner())
}
