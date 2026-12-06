mod commands;
mod database;
mod executor;
mod runtime;

use std::sync::Mutex;
use tauri::Manager;

pub struct AppState {
    pub database: Mutex<rusqlite::Connection>,
    pub workspace: Mutex<Option<std::path::PathBuf>>,
    pub runs: std::sync::Arc<Mutex<std::collections::HashMap<String, std::sync::Arc<runtime::RunControl>>>>,
    pub remote: std::sync::Arc<Mutex<Option<std::sync::Arc<executor::RemoteSession>>>>,
}

pub fn run() {
    tauri::Builder::default()
        .plugin(tauri_plugin_dialog::init())
        .setup(|app| {
            let data_dir = app.path().app_data_dir()?;
            std::fs::create_dir_all(&data_dir)?;
            let connection = database::open(&data_dir.join("exeki.sqlite3"))
                .map_err(std::io::Error::other)?;
            app.manage(AppState {
                database: Mutex::new(connection),
                workspace: Mutex::new(None),
                runs: std::sync::Arc::new(Mutex::new(std::collections::HashMap::new())),
                remote: std::sync::Arc::new(Mutex::new(None)),
            });
            Ok(())
        })
        .invoke_handler(tauri::generate_handler![
            commands::pick_workspace,
            commands::open_recent_workspace,
            commands::list_workspace_files,
            commands::pick_text_file,
            commands::pick_save_path,
            commands::read_text_file,
            commands::write_text_file,
            commands::get_preferences,
            commands::save_preferences,
            runtime::run_script,
            runtime::stop_run,
            executor::list_roblox_processes,
            executor::attach_process,
            executor::detach_process,
            executor::executor_status,
        ])
        .run(tauri::generate_context!())
        .expect("error while running Exeki");
}
