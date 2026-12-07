use crate::AppState;
use serde::Serialize;
use std::{
    io::{BufRead, BufReader, Write},
    path::PathBuf,
    process::{Child, ChildStdin, Command, Stdio},
    sync::{Arc, Mutex},
    thread,
};
#[cfg(windows)]
use std::os::windows::process::CommandExt;
use tauri::{AppHandle, Emitter, Manager, State};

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

#[derive(Clone, Serialize)]
struct RuntimeEvent {
    run_id: String,
    kind: String,
    text: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    line: Option<u32>,
}

pub struct RemoteSession {
    pub pid: u32,
    pub client_version: String,
    pub state: Mutex<String>,
    child: Mutex<Child>,
    stdin: Mutex<ChildStdin>,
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

    fn send_json(&self, line: &str) -> Result<(), String> {
        let mut stdin = self.stdin.lock().map_err(|_| "The external bridge input is unavailable.".to_string())?;
        stdin
            .write_all(line.as_bytes())
            .and_then(|_| stdin.write_all(b"\n"))
            .and_then(|_| stdin.flush())
            .map_err(|e| format!("Could not send a command to the external bridge: {e}"))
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

fn client_version_from_path(path: &str) -> String {
    let normalized = path.replace('/', "\\");
    for segment in normalized.split('\\') {
        if segment.starts_with("version-") {
            return segment.to_string();
        }
    }
    "unknown".to_string()
}

#[cfg(windows)]
fn list_roblox_processes_impl() -> Result<Vec<RobloxProcess>, String> {
    use windows_sys::Win32::{
        Foundation::CloseHandle,
        System::Diagnostics::ToolHelp::{
            CreateToolhelp32Snapshot, Process32FirstW, Process32NextW, PROCESSENTRY32W, TH32CS_SNAPPROCESS,
        },
    };

    unsafe {
        let snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if snapshot == windows_sys::Win32::Foundation::INVALID_HANDLE_VALUE {
            return Err("Could not enumerate processes.".into());
        }

        let mut entry: PROCESSENTRY32W = std::mem::zeroed();
        entry.dwSize = std::mem::size_of::<PROCESSENTRY32W>() as u32;
        let mut result = Vec::new();
        let mut ok = Process32FirstW(snapshot, &mut entry) != 0;
        while ok {
            let len = entry.szExeFile.iter().position(|c| *c == 0).unwrap_or(entry.szExeFile.len());
            let name = String::from_utf16_lossy(&entry.szExeFile[..len]);
            if name.eq_ignore_ascii_case("RobloxPlayerBeta.exe") {
                let path = query_process_path(entry.th32ProcessID).unwrap_or_default();
                let client_version = client_version_from_path(&path);
                result.push(RobloxProcess { pid: entry.th32ProcessID, name, path, client_version });
            }
            ok = Process32NextW(snapshot, &mut entry) != 0;
        }
        CloseHandle(snapshot);
        result.sort_by_key(|item| item.pid);
        Ok(result)
    }
}

#[cfg(not(windows))]
fn list_roblox_processes_impl() -> Result<Vec<RobloxProcess>, String> {
    Err("Roblox attachment is only available on Windows.".into())
}

#[cfg(windows)]
fn query_process_path(pid: u32) -> Option<String> {
    use windows_sys::Win32::{
        Foundation::CloseHandle,
        System::Threading::{OpenProcess, QueryFullProcessImageNameW, PROCESS_NAME_WIN32, PROCESS_QUERY_LIMITED_INFORMATION},
    };

    unsafe {
        let handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, pid);
        if handle.is_null() {
            return None;
        }
        let mut buffer = [0u16; 1024];
        let mut size = buffer.len() as u32;
        let ok = QueryFullProcessImageNameW(handle, PROCESS_NAME_WIN32 as u32, buffer.as_mut_ptr(), &mut size);
        CloseHandle(handle);
        if ok == 0 || size == 0 {
            return None;
        }
        Some(String::from_utf16_lossy(&buffer[..size as usize]))
    }
}

fn status_for(session: &RemoteSession, detail: &str) -> AttachStatus {
    AttachStatus {
        pid: session.pid,
        client_version: session.client_version.clone(),
        pipe_name: String::new(),
        state: session.get_state(),
        detail: detail.to_string(),
    }
}

#[tauri::command(rename_all = "camelCase")]
pub fn list_roblox_processes() -> Result<Vec<RobloxProcess>, String> {
    list_roblox_processes_impl()
}

fn resource_or_dev(app: &AppHandle, rel: &str, dev: &str) -> Result<PathBuf, String> {
    let resource = app.path().resource_dir().map_err(|e| e.to_string())?.join(rel);
    if resource.is_file() {
        return Ok(resource);
    }
    let manifest = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    let p = manifest.join(dev);
    if p.is_file() {
        return Ok(p);
    }
    Err(format!("Missing {rel}. Build the external helper first."))
}

fn profile_expected_version(profile: &PathBuf) -> Option<String> {
    let text = std::fs::read_to_string(profile).ok()?;
    // `client_version` is the version-... directory name. `client` is a display
    // string, so only accept it when it actually carries a version-... token.
    for key in ["client_version", "client"] {
        let needle = format!("\"{key}\"");
        let Some(pos) = text.find(&needle) else { continue };
        let rest = &text[pos + needle.len()..];
        let Some(colon) = rest.find(':') else { continue };
        let after = rest[colon + 1..].trim_start();
        let Some(quoted) = after.strip_prefix('"') else { continue };
        let Some(end) = quoted.find('"') else { continue };
        let value = &quoted[..end];
        if value.starts_with("version-") {
            return Some(value.to_string());
        }
    }
    None
}

fn parse_json_string_field(line: &str, key: &str) -> Option<String> {
    let needle = format!("\"{key}\":\"");
    let start = line.find(&needle)? + needle.len();
    let rest = &line[start..];
    let mut out = String::new();
    let mut chars = rest.chars();
    while let Some(ch) = chars.next() {
        match ch {
            '"' => return Some(out),
            '\\' => {
                let next = chars.next()?;
                match next {
                    '"' => out.push('"'),
                    '\\' => out.push('\\'),
                    'n' => out.push('\n'),
                    'r' => out.push('\r'),
                    't' => out.push('\t'),
                    'u' => {
                        let hex: String = chars.by_ref().take(4).collect();
                        if let Ok(code) = u16::from_str_radix(&hex, 16) {
                            if let Some(c) = char::from_u32(code as u32) { out.push(c); }
                        }
                    }
                    other => out.push(other),
                }
            }
            _ => out.push(ch),
        }
    }
    None
}

fn spawn_reader(app: AppHandle, remote: Arc<Mutex<Option<Arc<RemoteSession>>>>, session: Arc<RemoteSession>, stdout: std::process::ChildStdout) {
    thread::spawn(move || {
        let reader = BufReader::new(stdout);
        let mut last_detail = String::new();
        for line in reader.lines().flatten() {
            let event = parse_json_string_field(&line, "event").unwrap_or_default();
            match event.as_str() {
                "run" => {
                    let run_id = parse_json_string_field(&line, "run_id").unwrap_or_default();
                    let kind = parse_json_string_field(&line, "kind").unwrap_or_default();
                    let text = parse_json_string_field(&line, "text").unwrap_or_default();
                    if !run_id.is_empty() {
                        emit_runtime(&app, runtime_event(&run_id, &kind, &text));
                    }
                }
                "starting" | "ready" | "error" | "detached" => {
                    let detail = parse_json_string_field(&line, "detail").unwrap_or_default();
                    if !detail.is_empty() { last_detail = detail.clone(); }
                    let mapped = if event == "starting" { "attaching" } else { event.as_str() };
                    session.set_state(mapped);
                    emit_status(&app, AttachStatus {
                        pid: session.pid,
                        client_version: session.client_version.clone(),
                        pipe_name: String::new(),
                        state: mapped.to_string(),
                        detail,
                    });
                }
                "pong" => {}
                _ => {}
            }
        }

        let current = session.get_state();
        let detail = if !last_detail.is_empty() && (current == "error" || current == "attaching" || current == "ready") {
            format!("External bridge exited: {}", last_detail)
        } else if current == "ready" || current == "attaching" {
            "The external bridge exited. Detach and reattach after joining a game.".to_string()
        } else {
            "The external bridge exited.".to_string()
        };
        session.set_state("detached");
        emit_status(&app, AttachStatus {
            pid: session.pid,
            client_version: session.client_version.clone(),
            pipe_name: String::new(),
            state: "detached".into(),
            detail,
        });

        if let Ok(mut guard) = remote.lock() {
            let is_same = guard.as_ref().map(|s| Arc::ptr_eq(s, &session)).unwrap_or(false);
            if is_same {
                *guard = None;
            }
        }
    });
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

    let helper = resource_or_dev(&app, "executor/exeki-external-host.exe", "executor/build/Release/exeki-external-host.exe")?;
    let profile = resource_or_dev(&app, "executor/roblox-0.749.json", "executor/profiles/roblox-0.749.json")?;

    if let Some(expected) = profile_expected_version(&profile) {
        if !process.client_version.eq_ignore_ascii_case(&expected) {
            return Err(format!(
                "Roblox client version mismatch. Selected process is {} but this build supports {}. Update the profile/signatures before attaching.",
                if process.client_version.is_empty() || process.client_version == "unknown" { "unknown" } else { &process.client_version },
                expected
            ));
        }
    }

    let mut cmd = Command::new(&helper);
    cmd.arg("--pid")
        .arg(pid.to_string())
        .arg("--profile")
        .arg(&profile)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::null());
    #[cfg(windows)]
    {
        const CREATE_NO_WINDOW: u32 = 0x08000000;
        cmd.creation_flags(CREATE_NO_WINDOW);
    }
    let mut child = cmd
        .spawn()
        .map_err(|e| format!("Could not start the external bridge: {e}"))?;

    let stdin = child.stdin.take().ok_or_else(|| "The external bridge stdin is unavailable.".to_string())?;
    let stdout = child.stdout.take().ok_or_else(|| "The external bridge stdout is unavailable.".to_string())?;

    let session = Arc::new(RemoteSession {
        pid,
        client_version: process.client_version.clone(),
        state: Mutex::new("attaching".into()),
        child: Mutex::new(child),
        stdin: Mutex::new(stdin),
    });
    set_remote(state.inner(), Some(session.clone()))?;

    let detail = format!(
        "External mode (no DLL/PE injected). Resolving Roblox ScriptContext/Luau state for {}. Stop is cooperative; Hyperion may kill unstable sessions.",
        process.client_version
    );
    let status = AttachStatus {
        pid,
        client_version: process.client_version,
        pipe_name: String::new(),
        state: "attaching".into(),
        detail: detail.clone(),
    };
    emit_status(&app, status.clone());
    spawn_reader(app.clone(), state.remote.clone(), session, stdout);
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

    let _ = session.send_json("{\"op\":\"detach\"}");
    session.set_state("detached");

    let mut child = session.child.lock().map_err(|_| "Executor state is unavailable.".to_string())?;
    let _ = child.kill();
    let _ = child.wait();

    emit_status(&app, AttachStatus {
        pid: session.pid,
        client_version: session.client_version.clone(),
        pipe_name: String::new(),
        state: "detached".into(),
        detail: "Detached from Roblox. Any in-game script started by the bridge may still be running (cooperative stop only).".into(),
    });
    Ok(())
}

#[tauri::command(rename_all = "camelCase")]
pub fn executor_status(state: State<'_, AppState>) -> Result<Option<AttachStatus>, String> {
    let Some(session) = active_remote(state.inner())? else {
        return Ok(None);
    };
    Ok(Some(status_for(&session, "External attach session active.")))
}

pub fn run_remote_script_impl(source: String, _app: AppHandle, state: &AppState) -> Result<String, String> {
    if source.len() > 1024 * 1024 {
        return Err("Script exceeds the 1 MB source limit.".into());
    }
    let session = active_remote(state)?.ok_or_else(|| "Exeki is not attached to a Roblox client.".to_string())?;
    let session_state = session.get_state();
    if session_state != "ready" {
        return Err(format!("Executor is not ready ({session_state}). Join a Roblox game and wait for the external bridge to finish attaching."));
    }

    let run_id = format!(
        "run-{}-{}",
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap_or_default()
            .as_millis(),
        std::process::id()
    );

    let mut escaped = String::with_capacity(source.len() + 16);
    for ch in source.chars() {
        match ch {
            '"' => escaped.push_str("\\\""),
            '\\' => escaped.push_str("\\\\"),
            '\n' => escaped.push_str("\\n"),
            '\r' => escaped.push_str("\\r"),
            '\t' => escaped.push_str("\\t"),
            c if c.is_control() => {
                use std::fmt::Write as _;
                let _ = write!(&mut escaped, "\\u{:04x}", c as u32);
            }
            c => escaped.push(c),
        }
    }

    let command = format!("{{\"op\":\"run\",\"id\":\"{}\",\"source\":\"{}\"}}", run_id, escaped);
    session.send_json(&command)?;
    Ok(run_id)
}

pub fn stop_remote_run_impl(run_id: String, state: &AppState) -> Result<(), String> {
    let session = active_remote(state)?.ok_or_else(|| "Exeki is not attached to a Roblox client.".to_string())?;
    let command = format!("{{\"op\":\"stop\",\"id\":\"{}\"}}", run_id);
    session.send_json(&command)
}