use crate::AppState;
use serde::Serialize;
use std::{fs, io::Write, path::{Path, PathBuf}, sync::MutexGuard};
use tauri::{AppHandle, State};
use tauri_plugin_dialog::DialogExt;

const MAX_FILE_BYTES: u64 = 1024 * 1024;

#[derive(Serialize)]
pub struct FileEntry {
    path: String,
    name: String,
    is_dir: bool,
    depth: usize,
}

#[derive(Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Preferences {
    font_size: u8,
    recent_workspaces: Vec<String>,
}

fn lock<T>(mutex: &std::sync::Mutex<T>) -> Result<MutexGuard<'_, T>, String> {
    mutex.lock().map_err(|_| "Application state is unavailable.".to_string())
}

fn normalize_path(path: &str) -> Result<PathBuf, String> {
    if path.len() > 32_767 { return Err("The selected path is too long.".into()); }
    let candidate = Path::new(path);
    if !candidate.is_absolute() { return Err("A full local file path is required.".into()); }
    candidate.canonicalize().map_err(|error| format!("Could not resolve path: {error}"))
}

fn ensure_under_root(path: &Path, root: &Path) -> Result<(), String> {
    if path.starts_with(root) { Ok(()) } else { Err("This path is outside the selected workspace.".into()) }
}

fn replace_atomically(source: &Path, destination: &Path) -> Result<(), String> {
    #[cfg(windows)] {
        use std::os::windows::ffi::OsStrExt;
        use windows_sys::Win32::Storage::FileSystem::{MoveFileExW, MOVEFILE_REPLACE_EXISTING, MOVEFILE_WRITE_THROUGH};
        let source: Vec<u16> = source.as_os_str().encode_wide().chain(Some(0)).collect();
        let destination: Vec<u16> = destination.as_os_str().encode_wide().chain(Some(0)).collect();
        let result = unsafe { MoveFileExW(source.as_ptr(), destination.as_ptr(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) };
        if result == 0 { return Err(std::io::Error::last_os_error().to_string()); }
        Ok(())
    }
    #[cfg(not(windows))] { fs::rename(source, destination).map_err(|error| error.to_string()) }
}

#[tauri::command]
pub fn pick_workspace(app: AppHandle, state: State<'_, AppState>) -> Result<Option<String>, String> {
    let Some(selected) = app.dialog().file().blocking_pick_folder() else { return Ok(None); };
    let selected = selected.into_path().map_err(|error| format!("Could not resolve selected workspace: {error}"))?;
    let canonical = selected.canonicalize().map_err(|error| format!("Could not open workspace: {error}"))?;
    if !canonical.is_dir() { return Err("The selected workspace is not a folder.".into()); }
    *lock(&state.workspace)? = Some(canonical.clone());
    let connection = lock(&state.database)?;
    connection.execute("INSERT INTO recent_workspaces(path, opened_at) VALUES (?1, strftime('%Y-%m-%d %H:%M:%f', 'now')) ON CONFLICT(path) DO UPDATE SET opened_at=strftime('%Y-%m-%d %H:%M:%f', 'now')", [canonical.to_string_lossy().as_ref()]).map_err(|error| error.to_string())?;
    connection.execute("DELETE FROM recent_workspaces WHERE path NOT IN (SELECT path FROM recent_workspaces ORDER BY opened_at DESC LIMIT 8)", []).map_err(|error| error.to_string())?;
    Ok(Some(canonical.to_string_lossy().into_owned()))
}

#[tauri::command(rename_all = "camelCase")]
pub fn open_recent_workspace(root: String, state: State<'_, AppState>) -> Result<String, String> {
    let canonical = Path::new(&root).canonicalize().map_err(|error| format!("Could not reopen workspace: {error}"))?;
    if !canonical.is_dir() { return Err("The recent workspace is no longer a folder.".into()); }
    let connection = lock(&state.database)?;
    let allowed: bool = connection.query_row(
        "SELECT EXISTS(SELECT 1 FROM recent_workspaces WHERE path=?1)",
        [canonical.to_string_lossy().as_ref()],
        |row| row.get(0),
    ).map_err(|error| error.to_string())?;
    if !allowed { return Err("Choose a workspace using Open workspace first.".into()); }
    connection.execute("UPDATE recent_workspaces SET opened_at = strftime('%Y-%m-%d %H:%M:%f', 'now') WHERE path = ?1", [canonical.to_string_lossy().as_ref()]).map_err(|error| error.to_string())?;
    drop(connection);
    *lock(&state.workspace)? = Some(canonical.clone());
    Ok(canonical.to_string_lossy().into_owned())
}

fn active_workspace(state: &AppState) -> Result<PathBuf, String> {
    lock(&state.workspace)?.clone().ok_or_else(|| "Choose a workspace first.".to_string())
}

#[tauri::command]
pub fn list_workspace_files(state: State<'_, AppState>) -> Result<Vec<FileEntry>, String> {
    let active = active_workspace(state.inner())?;
    let mut entries = Vec::new();
    collect_workspace_entries(&active, &active, 0, &mut entries)?;
    // No global sort here: the frontend tree builder consumes DFS pre-order
    // (parent immediately before its children). Sorting by relative path
    // interleaves siblings between a directory and its children (e.g.
    // "src", "src.lua", "src/main.luau") and nests files under file nodes
    // (AUD-H03). Siblings are sorted during collection instead.
    Ok(entries)
}

#[tauri::command]
pub fn pick_text_file(app: AppHandle, state: State<'_, AppState>) -> Result<Option<String>, String> {
    let root = active_workspace(state.inner())?;
    let Some(selected) = app.dialog().file().add_filter("Luau", &["luau", "lua"]).blocking_pick_file() else { return Ok(None); };
    let selected = selected.into_path().map_err(|error| format!("Could not resolve selected file: {error}"))?;
    let canonical = selected.canonicalize().map_err(|error| error.to_string())?;
    ensure_under_root(&canonical, &root)?;
    Ok(Some(canonical.to_string_lossy().into_owned()))
}

#[tauri::command]
pub fn pick_save_path(app: AppHandle, state: State<'_, AppState>) -> Result<Option<String>, String> {
    let root = active_workspace(state.inner())?;
    let Some(selected) = app.dialog().file().add_filter("Luau", &["luau"]).blocking_save_file() else { return Ok(None); };
    let selected = selected.into_path().map_err(|error| format!("Could not resolve save path: {error}"))?;
    let parent = selected.parent().ok_or_else(|| "The selected file has no parent folder.".to_string())?.canonicalize().map_err(|error| error.to_string())?;
    ensure_under_root(&parent, &root)?;
    let name = selected.file_name().ok_or_else(|| "A file name is required.".to_string())?;
    Ok(Some(parent.join(name).to_string_lossy().into_owned()))
}

fn collect_workspace_entries(root: &Path, directory: &Path, depth: usize, output: &mut Vec<FileEntry>) -> Result<(), String> {
    if depth > 5 || output.len() >= 2_000 { return Ok(()); }
    let mut items: Vec<_> = fs::read_dir(directory)
        .map_err(|error| format!("Could not read folder: {error}"))?
        .collect::<Result<Vec<_>, _>>()
        .map_err(|error| error.to_string())?;
    items.sort_by_key(|item| item.file_name());
    for item in items {
        let file_type = item.file_type().map_err(|error| error.to_string())?;
        if file_type.is_symlink() { continue; }
        let path = item.path();
        let canonical = path.canonicalize().map_err(|error| format!("Could not resolve workspace entry: {error}"))?;
        ensure_under_root(&canonical, root)?;
        let display_name = canonical.strip_prefix(root).map_err(|error| error.to_string())?.to_string_lossy().replace('\\', "/");
        if file_type.is_dir() {
            output.push(FileEntry { path: canonical.to_string_lossy().into_owned(), name: display_name, is_dir: true, depth });
            collect_workspace_entries(root, &canonical, depth + 1, output)?;
        } else if file_type.is_file() && canonical.extension().is_some_and(|extension| extension.eq_ignore_ascii_case("luau") || extension.eq_ignore_ascii_case("lua")) {
            output.push(FileEntry {
                path: canonical.to_string_lossy().into_owned(),
                name: display_name,
                is_dir: false,
                depth,
            });
        }
        if output.len() >= 2_000 { break; }
    }
    Ok(())
}

#[tauri::command(rename_all = "camelCase")]
pub fn read_text_file(path: String, state: State<'_, AppState>) -> Result<String, String> {
    let canonical = normalize_path(&path)?;
    ensure_under_root(&canonical, &active_workspace(state.inner())?)?;
    let metadata = fs::metadata(&canonical).map_err(|error| error.to_string())?;
    if !metadata.is_file() { return Err("The selected path is not a file.".into()); }
    if metadata.len() > MAX_FILE_BYTES { return Err("Files must be 1 MiB or smaller in the MVP.".into()); }
    fs::read_to_string(canonical).map_err(|error| format!("Could not read UTF-8 text: {error}"))
}

#[tauri::command(rename_all = "camelCase")]
pub fn write_text_file(path: String, content: String, state: State<'_, AppState>) -> Result<(), String> {
    if content.len() as u64 > MAX_FILE_BYTES { return Err("Files must be 1 MiB or smaller in the MVP.".into()); }
    if path.len() > 32_767 { return Err("The selected path is too long.".into()); }
    let destination = PathBuf::from(path);
    if !destination.is_absolute() { return Err("A full local file path is required.".into()); }
    let parent = destination.parent().ok_or_else(|| "The selected file has no parent folder.".to_string())?;
    let canonical_parent = parent.canonicalize().map_err(|error| format!("Could not resolve destination folder: {error}"))?;
    ensure_under_root(&canonical_parent, &active_workspace(state.inner())?)?;
    let file_name = destination.file_name().ok_or_else(|| "A file name is required.".to_string())?;
    let resolved = canonical_parent.join(file_name);
    if resolved.exists() && resolved.is_dir() { return Err("The destination is a folder.".into()); }
    let temp = canonical_parent.join(format!(".exeki-{}.tmp", uuid::Uuid::new_v4()));
    let result = (|| {
        let mut file = fs::OpenOptions::new().write(true).create_new(true).open(&temp).map_err(|error| error.to_string())?;
        file.write_all(content.as_bytes()).map_err(|error| error.to_string())?;
        file.sync_all().map_err(|error| error.to_string())?;
        replace_atomically(&temp, &resolved)?;
        Ok(())
    })();
    if result.is_err() { let _ = fs::remove_file(temp); }
    result
}

#[tauri::command]
pub fn get_preferences(state: State<'_, AppState>) -> Result<Preferences, String> {
    let connection = lock(&state.database)?;
    let value = connection.query_row("SELECT value FROM app_preferences WHERE key='font_size'", [], |row| row.get::<_, String>(0)).optional().map_err(|error| error.to_string())?;
    let font_size = value.and_then(|value| value.parse::<u8>().ok()).filter(|size| (11..=22).contains(size)).unwrap_or(14);
    let mut statement = connection.prepare("SELECT path FROM recent_workspaces ORDER BY opened_at DESC LIMIT 8").map_err(|error| error.to_string())?;
    let recent_workspaces = statement.query_map([], |row| row.get::<_, String>(0)).map_err(|error| error.to_string())?
        .collect::<Result<Vec<_>, _>>().map_err(|error| error.to_string())?;
    Ok(Preferences { font_size, recent_workspaces })
}

#[tauri::command(rename_all = "camelCase")]
pub fn save_preferences(font_size: u8, state: State<'_, AppState>) -> Result<(), String> {
    if !(11..=22).contains(&font_size) { return Err("Editor font size must be between 11 and 22.".into()); }
    let connection = lock(&state.database)?;
    connection.execute("INSERT INTO app_preferences(key, value) VALUES ('font_size', ?1) ON CONFLICT(key) DO UPDATE SET value=excluded.value", [font_size.to_string()]).map_err(|error| error.to_string())?;
    Ok(())
}

use rusqlite::OptionalExtension;
