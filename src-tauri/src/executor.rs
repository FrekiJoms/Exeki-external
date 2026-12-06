use crate::AppState;
use serde::{Deserialize, Serialize};
use std::{
    collections::HashMap,
    fs::OpenOptions,
    io::{BufRead, BufReader, Write},
    path::PathBuf,
    process::Command,
    sync::{Arc, Mutex, atomic::{AtomicBool, Ordering}},
    thread,
    time::{Duration, Instant},
};
use tauri::{AppHandle, Emitter, Manager, State};

const MAX_SOURCE: usize = 1024 * 1024;
const MAX_PROTOCOL_LINE: usize = 6 * MAX_SOURCE + 4096;

#[derive(Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct RobloxProcess {
    pub pid: u32,
    pub name: String,
    pub path: String,
    pub client_version: String,
}

#[derive(Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct AttachStatus {
    pub pid: u32,
    pub client_version: String,
    pub pipe_name: String,
    pub state: String,
    pub detail: String,
}

#[derive(Clone, Serialize, Deserialize)]
struct RuntimeEvent {
    run_id: String,
    kind: String,
    text: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    line: Option<u32>,
}

#[derive(Deserialize)]
struct PayloadMessage {
    #[serde(default)]
    kind: String,
    #[serde(default)]
    run_id: String,
    #[serde(default)]
    text: String,
    #[serde(default)]
    status: String,
    #[serde(default)]
    #[allow(dead_code)]
    id: u64,
    #[serde(default)]
    line: Option<u32>,
}

pub struct RemoteSession {
    pub pid: u32,
    pub client_version: String,
    pub pipe_name: String,
    pub state: Mutex<String>,
    pub writer: Mutex<std::fs::File>,
    pub stop: AtomicBool,
}

impl RemoteSession {
    fn set_state(&self, value: &str) {
        if let Ok(mut state) = self.state.lock() {
            *state = value.to_string();
        }
    }

    fn get_state(&self) -> String {
        self.state.lock().map(|value| value.clone()).unwrap_or_else(|_| "unknown".into())
    }

    fn write_line(&self, line: &str) -> Result<(), String> {
        let mut writer = self.writer.lock().map_err(|_| "Executor pipe is unavailable.".to_string())?;
        writer
            .write_all(line.as_bytes())
            .and_then(|_| writer.write_all(b"\n"))
            .and_then(|_| writer.flush())
            .map_err(|error| format!("Could not write to executor pipe: {error}"))
    }
}

fn emit_status(app: &AppHandle, status: AttachStatus) {
    let _ = app.emit("attach-status", status);
}

fn emit_runtime(app: &AppHandle, event: RuntimeEvent) {
    let _ = app.emit("run-event", event);
}

fn runtime_event(run_id: &str, kind: &str, text: &str) -> RuntimeEvent {
    RuntimeEvent {
        run_id: run_id.to_string(),
        kind: kind.to_string(),
        text: text.to_string(),
        line: None,
    }
}

fn active_remote(state: &AppState) -> Result<Option<Arc<RemoteSession>>, String> {
    let guard = state.remote.lock().map_err(|_| "Executor state is unavailable.".to_string())?;
    Ok(guard.clone())
}

pub fn has_active_session(state: &AppState) -> bool {
    active_remote(state).ok().flatten().is_some()
}

fn set_remote(state: &AppState, session: Option<Arc<RemoteSession>>) -> Result<(), String> {
    let mut guard = state.remote.lock().map_err(|_| "Executor state is unavailable.".to_string())?;
    *guard = session;
    Ok(())
}

fn pipe_name_for_pid(pid: u32) -> String {
    format!(r"\\.\pipe\exeki-{pid}")
}

fn client_version_from_path(path: &str) -> String {
    let normalized = path.replace('/', "\\");
    for segment in normalized.split('\\') {
        if segment.starts_with("version-") {
            return segment.to_string();
        }
    }
    "unknown".to_string()
}

// (reserved for future process display helpers)

#[cfg(windows)]
pub fn list_roblox_processes_impl() -> Result<Vec<RobloxProcess>, String> {
    use windows_sys::Win32::Foundation::{CloseHandle, INVALID_HANDLE_VALUE};
    use windows_sys::Win32::System::Diagnostics::ToolHelp::{
        CreateToolhelp32Snapshot, PROCESSENTRY32W, Process32FirstW, Process32NextW, TH32CS_SNAPPROCESS,
    };

    unsafe {
        let snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if snapshot == INVALID_HANDLE_VALUE {
            return Err("Could not read the Windows process list.".into());
        }
        let mut entry: PROCESSENTRY32W = std::mem::zeroed();
        entry.dwSize = std::mem::size_of::<PROCESSENTRY32W>() as u32;
        let mut result = Vec::new();
        let mut ok = Process32FirstW(snapshot, &mut entry) != 0;
        while ok {
            let len = entry.szExeFile.iter().position(|value| *value == 0).unwrap_or(entry.szExeFile.len());
            let name = String::from_utf16_lossy(&entry.szExeFile[..len]);
            if name.eq_ignore_ascii_case("RobloxPlayerBeta.exe") {
                let path = query_process_path(entry.th32ProcessID).unwrap_or_default();
                let client_version = client_version_from_path(&path);
                result.push(RobloxProcess {
                    pid: entry.th32ProcessID,
                    name,
                    path,
                    client_version,
                });
            }
            ok = Process32NextW(snapshot, &mut entry) != 0;
        }
        CloseHandle(snapshot);
        result.sort_by_key(|item| item.pid);
        Ok(result)
    }
}

#[cfg(not(windows))]
pub fn list_roblox_processes_impl() -> Result<Vec<RobloxProcess>, String> {
    Err("Roblox attachment is available on Windows only.".into())
}

#[cfg(windows)]
fn query_process_path(pid: u32) -> Option<String> {
    use windows_sys::Win32::Foundation::{CloseHandle, HANDLE};
    use windows_sys::Win32::System::Threading::{
        OpenProcess, PROCESS_NAME_FORMAT, PROCESS_QUERY_LIMITED_INFORMATION, QueryFullProcessImageNameW,
    };

    unsafe {
        let handle: HANDLE = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, pid);
        if handle.is_null() {
            return None;
        }
        let mut buffer = [0u16; 32768];
        let mut size = buffer.len() as u32;
        let ok = QueryFullProcessImageNameW(handle, 0 as PROCESS_NAME_FORMAT, buffer.as_mut_ptr(), &mut size);
        CloseHandle(handle);
        if ok == 0 || size == 0 {
            return None;
        }
        Some(String::from_utf16_lossy(&buffer[..size as usize]))
    }
}

fn executor_path(app: &AppHandle, name: &str) -> Result<PathBuf, String> {
    let resource = app
        .path()
        .resource_dir()
        .map_err(|error| error.to_string())?
        .join("executor")
        .join(name);
    if resource.is_file() {
        return Ok(resource);
    }
    let manifest = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    let development = manifest.join("executor/build/Release").join(name);
    if development.is_file() {
        return Ok(development);
    }
    Err(format!(
        "The executor component '{name}' has not been built. Run the Windows build or the GitHub Actions workflow."
    ))
}

fn profile_path(app: &AppHandle) -> Result<PathBuf, String> {
    let resource = app
        .path()
        .resource_dir()
        .map_err(|error| error.to_string())?
        .join("executor")
        .join("roblox-0.749.json");
    if resource.is_file() {
        return Ok(resource);
    }
    let manifest = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    let development = manifest.join("executor/profiles/roblox-0.749.json");
    if development.is_file() {
        return Ok(development);
    }
    Err("The Roblox runtime profile is missing.".into())
}

fn connect_pipe(name: &str, timeout: Duration) -> Result<std::fs::File, String> {
    let deadline = Instant::now() + timeout;
    loop {
        match OpenOptions::new().read(true).write(true).open(name) {
            Ok(file) => return Ok(file),
            Err(error) => {
                if Instant::now() >= deadline {
                    return Err(format!("Could not connect to executor pipe {name}: {error}"));
                }
                thread::sleep(Duration::from_millis(100));
            }
        }
    }
}

fn read_line_limited(reader: &mut impl BufRead, limit: usize) -> Result<Option<String>, String> {
    let mut bytes = Vec::new();
    loop {
        let buffer = reader.fill_buf().map_err(|error| error.to_string())?;
        if buffer.is_empty() {
            return if bytes.is_empty() {
                Ok(None)
            } else {
                Err("Executor pipe ended mid-message.".into())
            };
        }
        let length = buffer
            .iter()
            .position(|byte| *byte == b'\n')
            .map(|index| index + 1)
            .unwrap_or(buffer.len());
        if bytes.len().saturating_add(length) > limit {
            return Err("Executor protocol frame exceeded the limit.".into());
        }
        let ended = buffer[length - 1] == b'\n';
        bytes.extend_from_slice(&buffer[..length]);
        reader.consume(length);
        if ended {
            bytes.pop();
            if bytes.last() == Some(&b'\r') {
                bytes.pop();
            }
            return String::from_utf8(bytes)
                .map(Some)
                .map_err(|_| "Executor protocol was not UTF-8.".into());
        }
    }
}

fn spawn_reader(app: AppHandle, session: Arc<RemoteSession>, reader_file: std::fs::File, runs: Arc<Mutex<HashMap<String, Arc<crate::runtime::RunControl>>>>, remote_state: Arc<Mutex<Option<Arc<RemoteSession>>>>) {
    thread::spawn(move || {
        let mut reader = BufReader::new(reader_file);
        loop {
            if session.stop.load(Ordering::SeqCst) {
                break;
            }
            match read_line_limited(&mut reader, MAX_PROTOCOL_LINE) {
                Ok(Some(line)) => {
                    let Ok(message) = serde_json::from_str::<PayloadMessage>(&line) else {
                        emit_runtime(&app, runtime_event("", "runtime_error", "Executor sent a malformed protocol event."));
                        continue;
                    };
                    match message.kind.as_str() {
                        "hello" => {
                            let status = if message.status.is_empty() { "attached".into() } else { message.status };
                            session.set_state(&status);
                            emit_status(&app, AttachStatus {
                                pid: session.pid,
                                client_version: session.client_version.clone(),
                                pipe_name: session.pipe_name.clone(),
                                state: status,
                                detail: message.text,
                            });
                        }
                        "status" => {
                            let status = if message.status.is_empty() { "attached".into() } else { message.status };
                            session.set_state(&status);
                            emit_status(&app, AttachStatus {
                                pid: session.pid,
                                client_version: session.client_version.clone(),
                                pipe_name: session.pipe_name.clone(),
                                state: status.clone(),
                                detail: message.text.clone(),
                            });
                            if status.starts_with("error") {
                                emit_runtime(&app, runtime_event("", "runtime_error", &format!("Executor status: {status}")));
                            }
                        }
                        "output" | "warning" | "compile_error" | "error" | "runtime_error" => {
                            let kind = if message.kind == "error" { "runtime_error" } else { &message.kind };
                            emit_runtime(&app, RuntimeEvent {
                                run_id: message.run_id,
                                kind: kind.to_string(),
                                text: message.text,
                                line: message.line,
                            });
                        }
                        "completed" | "stopped" => {
                            emit_runtime(&app, runtime_event(&message.run_id, &message.kind, &message.text));
                            if let Ok(mut guard) = runs.lock() {
                                guard.remove(&message.run_id);
                            }
                        }
                        "pong" => {}
                        _ => {}
                    }
                }
                Ok(None) => break,
                Err(error) => {
                    emit_runtime(&app, runtime_event("", "runtime_error", &format!("Executor connection lost: {error}")));
                    break;
                }
            }
        }

        session.stop.store(true, Ordering::SeqCst);
        session.set_state("disconnected");
        emit_status(&app, AttachStatus {
            pid: session.pid,
            client_version: session.client_version.clone(),
            pipe_name: session.pipe_name.clone(),
            state: "disconnected".into(),
            detail: "The executor pipe closed.".into(),
        });
        if let Ok(mut guard) = runs.lock() {
            for run_id in guard.keys().cloned().collect::<Vec<_>>() {
                emit_runtime(&app, runtime_event(&run_id, "runtime_error", "Executor disconnected."));
                emit_runtime(&app, runtime_event(&run_id, "completed", "Executor disconnected."));
            }
            guard.clear();
        }
        if let Ok(mut guard) = remote_state.lock() {
            let should_clear = guard
                .as_ref()
                .map(|current| Arc::ptr_eq(current, &session))
                .unwrap_or(false);
            if should_clear {
                *guard = None;
            }
        }
    });
}

fn launch_injector(app: &AppHandle, pid: u32, client_version: &str, pipe_name: &str) -> Result<(), String> {
    let injector = executor_path(app, "exeki-injector.exe")?;
    let dll = executor_path(app, "exeki-payload.dll")?;
    let profile = profile_path(app)?;

    let output = Command::new(injector)
        .arg("--pid")
        .arg(pid.to_string())
        .arg("--dll")
        .arg(&dll)
        .arg("--pipe")
        .arg(pipe_name)
        .arg("--version")
        .arg(client_version)
        .arg("--profile")
        .arg(&profile)
        .output()
        .map_err(|error| format!("Could not launch the injector: {error}"))?;

    if output.status.success() {
        return Ok(());
    }

    let stdout = String::from_utf8_lossy(&output.stdout).trim().to_string();
    let stderr = String::from_utf8_lossy(&output.stderr).trim().to_string();
    let detail = if !stderr.is_empty() { stderr } else { stdout };
    let code = output.status.code().unwrap_or(-1);
    let message = if detail.is_empty() {
        format!("Injector failed with exit code {code}.")
    } else {
        format!("Injector failed with exit code {code}: {detail}")
    };
    if code == 4 && detail.to_lowercase().contains("already") {
        return Ok(());
    }
    Err(message)
}

#[tauri::command(rename_all = "camelCase")]
pub fn list_roblox_processes() -> Result<Vec<RobloxProcess>, String> {
    list_roblox_processes_impl()
}

#[tauri::command(rename_all = "camelCase")]
pub fn attach_process(pid: u32, app: AppHandle, state: State<'_, AppState>) -> Result<AttachStatus, String> {
    if pid == 0 {
        return Err("Select a Roblox process.".into());
    }
    if active_remote(state.inner())?.is_some() {
        return Err("Exeki is already attached. Detach before attaching again.".into());
    }

    let processes = list_roblox_processes_impl()?;
    let process = processes
        .into_iter()
        .find(|item| item.pid == pid)
        .ok_or_else(|| "The selected Roblox process is no longer running.".to_string())?;
    let pipe_name = pipe_name_for_pid(pid);

    let mut pipe_file = connect_pipe(&pipe_name, Duration::from_millis(350)).ok();
    if pipe_file.is_none() {
        launch_injector(&app, pid, &process.client_version, &pipe_name)?;
        pipe_file = Some(connect_pipe(&pipe_name, Duration::from_secs(15))?);
    }
    let pipe_file = pipe_file.ok_or_else(|| "Could not open the executor pipe.".to_string())?;
    let reader_file = pipe_file
        .try_clone()
        .map_err(|error| format!("Could not clone executor pipe handle: {error}"))?;

    let session = Arc::new(RemoteSession {
        pid,
        client_version: process.client_version.clone(),
        pipe_name: pipe_name.clone(),
        state: Mutex::new("attached".into()),
        writer: Mutex::new(pipe_file),
        stop: AtomicBool::new(false),
    });

    set_remote(state.inner(), Some(session.clone()))?;
    spawn_reader(app.clone(), session.clone(), reader_file, state.runs.clone(), state.remote.clone());

    let status = AttachStatus {
        pid,
        client_version: process.client_version,
        pipe_name,
        state: "attached".into(),
        detail: "Waiting for executor status.".into(),
    };
    emit_status(&app, status.clone());
    Ok(status)
}

#[tauri::command(rename_all = "camelCase")]
pub fn detach_process(app: AppHandle, state: State<'_, AppState>) -> Result<(), String> {
    let session = {
        let mut guard = state.remote.lock().map_err(|_| "Executor state is unavailable.".to_string())?;
        guard.take()
    };
    let Some(session) = session else {
        return Ok(());
    };
    session.stop.store(true, Ordering::SeqCst);
    let _ = session.write_line("{\"command\":\"detach\"}");
    session.set_state("detached");
    emit_status(&app, AttachStatus {
        pid: session.pid,
        client_version: session.client_version.clone(),
        pipe_name: session.pipe_name.clone(),
        state: "detached".into(),
        detail: "Detached from the executor pipe. The mapped payload remains idle inside the client.".into(),
    });
    Ok(())
}

#[tauri::command(rename_all = "camelCase")]
pub fn executor_status(state: State<'_, AppState>) -> Result<Option<AttachStatus>, String> {
    let Some(session) = active_remote(state.inner())? else {
        return Ok(None);
    };
    Ok(Some(AttachStatus {
        pid: session.pid,
        client_version: session.client_version.clone(),
        pipe_name: session.pipe_name.clone(),
        state: session.get_state(),
        detail: String::new(),
    }))
}

pub fn run_remote_script_impl(source: String, app: AppHandle, state: &AppState) -> Result<String, String> {
    if source.len() > MAX_SOURCE {
        return Err("Script source is limited to 1 MiB.".into());
    }
    let Some(session) = active_remote(state)? else {
        return Err("Attach Exeki to a Roblox client first.".into());
    };
    let session_state = session.get_state();
    if session_state != "ready" {
        return Err(format!("Executor is not ready ({session_state})."));
    }

    let id = uuid::Uuid::new_v4().to_string();
    {
        let mut runs = state.runs.lock().map_err(|_| "Run state is unavailable.".to_string())?;
        if !runs.is_empty() {
            return Err("Only one script can run at a time.".into());
        }
        runs.insert(id.clone(), Arc::new(crate::runtime::RunControl::remote()));
    }

    let command = serde_json::json!({
        "command": "execute",
        "run_id": id,
        "source": source,
    })
    .to_string();
    if let Err(error) = session.write_line(&command) {
        if let Ok(mut runs) = state.runs.lock() {
            runs.remove(&id);
        }
        return Err(error);
    }
    emit_runtime(&app, runtime_event(&id, "system", "Sent script to the attached Roblox client…"));
    Ok(id)
}

pub fn stop_remote_run_impl(run_id: String, state: &AppState) -> Result<(), String> {
    let Some(session) = active_remote(state)? else {
        return Err("Exeki is not attached to a Roblox client.".into());
    };
    let command = serde_json::json!({
        "command": "cancel",
        "run_id": run_id,
    })
    .to_string();
    session.write_line(&command)
}
