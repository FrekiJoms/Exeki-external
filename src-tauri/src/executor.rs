use crate::AppState;
use serde::Serialize;
use std::{
    fs::{File, OpenOptions},
    io::{BufRead, BufReader, Write},
    path::PathBuf,
    process::Command,
    sync::{
        atomic::{AtomicBool, AtomicU64, Ordering},
        Arc, Mutex,
    },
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
    pub pipe_name: String,
    pub state: Mutex<String>,
    /// Set by detach while an attach is still in flight (injector running or
    /// pipe not yet open). The attach worker polls this and aborts instead of
    /// resurrecting a session the user already cancelled.
    pub cancelled: AtomicBool,
    /// Last payload event time (epoch ms, updated by the pipe reader).
    /// The attach watchdog uses it to fail a silently-dead payload
    /// instead of hanging the dialog forever (PID 19172).
    pub last_event_ms: AtomicU64,
    pipe: Mutex<Option<File>>,
}

fn now_ms() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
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
        let mut pipe = self.pipe.lock().map_err(|_| "Executor state is unavailable.".to_string())?;
        let file = pipe.as_mut().ok_or_else(|| "The payload pipe is closed.".to_string())?;
        file.write_all(line.as_bytes())
            .and_then(|_| file.write_all(b"\n"))
            .and_then(|_| file.flush())
            .map_err(|e| format!("Could not send a command to the payload: {e}"))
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
        pipe_name: session.pipe_name.clone(),
        state: session.get_state(),
        detail: detail.to_string(),
    }
}

fn detached_status_for(session: &RemoteSession, detail: &str) -> AttachStatus {
    AttachStatus {
        pid: session.pid,
        client_version: session.client_version.clone(),
        pipe_name: session.pipe_name.clone(),
        state: "detached".into(),
        detail: detail.to_string(),
    }
}

fn cancel_attach(app: &AppHandle, remote: &Arc<Mutex<Option<Arc<RemoteSession>>>>, session: &Arc<RemoteSession>) -> AttachStatus {
    session.set_state("detached");
    clear_remote_if_same(remote, session);
    let status = detached_status_for(session, "Attach cancelled.");
    emit_status(app, status.clone());
    status
}

fn clear_remote_if_same(remote: &Arc<Mutex<Option<Arc<RemoteSession>>>>, session: &Arc<RemoteSession>) {
    if let Ok(mut guard) = remote.lock() {
        let is_same = guard.as_ref().map(|s| Arc::ptr_eq(s, session)).unwrap_or(false);
        if is_same {
            *guard = None;
        }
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
    // Dev fallback only in debug builds: a packaged release missing a
    // bundled resource must fail loudly, not silently inject a stale
    // cargo-tree payload.
    if cfg!(debug_assertions) {
        let manifest = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
        let p = manifest.join(dev);
        if p.is_file() {
            return Ok(p);
        }
    }
    Err(format!("Missing {rel}. Build the executor helpers first."))
}

// Bundled profiles, newest first. Attach selects the profile whose pinned
// client_version matches the selected process; an unknown future client
// version fails with guidance instead of silently using stale RVAs.
const PROFILE_FILES: &[&str] = &["roblox-0.750.json", "roblox-0.749.json"];

fn profile_candidates(app: &AppHandle) -> Vec<PathBuf> {
    let mut out = Vec::new();
    for name in PROFILE_FILES {
        let rel = format!("executor/{name}");
        let dev = format!("executor/profiles/{name}");
        if let Ok(path) = resource_or_dev(app, &rel, &dev) {
            out.push(path);
        }
    }
    out
}

fn select_profile_for_version(app: &AppHandle, client_version: &str) -> Result<PathBuf, String> {
    let candidates = profile_candidates(app);
    if candidates.is_empty() {
        return Err("No bundled Roblox profile was found. Rebuild the executor helpers.".to_string());
    }
    let mut supported: Vec<String> = Vec::new();
    for profile in &candidates {
        let expected = profile_expected_version(profile);
        if let Some(expected) = &expected {
            supported.push(expected.clone());
            if client_version.eq_ignore_ascii_case(expected) {
                return Ok(profile.clone());
            }
        }
    }
    // No exact match: if there is exactly one bundled profile, keep the old
    // mismatch error naming it; otherwise list every supported version.
    Err(format!(
        "Roblox client version mismatch. Selected process is {} but this build supports {}. Update the profile/signatures before attaching.",
        if client_version.is_empty() || client_version == "unknown" { "unknown" } else { client_version },
        supported.join(", ")
    ))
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
                    'b' => out.push('\u{8}'),
                    'f' => out.push('\u{c}'),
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

fn spawn_pipe_reader(app: AppHandle, remote: Arc<Mutex<Option<Arc<RemoteSession>>>>, session: Arc<RemoteSession>, file: File) {
    // Attach watchdog: while state is "attaching", ping every 2s and fail
    // the attach after 45s without any payload event (hello/status/pong).
    // A payload whose service thread was terminated mid-handshake
    // (PID 19172) otherwise hangs the dialog forever; legitimate warmup
    // emits at least every 2s, so 45s of silence is a dead payload.
    {
        let wd_app = app.clone();
        let wd_remote = remote.clone();
        let wd_session = session.clone();
        thread::spawn(move || {
            let mut ping_id: u64 = 0;
            loop {
                thread::sleep(std::time::Duration::from_secs(2));
                if wd_session.cancelled.load(Ordering::SeqCst) {
                    return;
                }
                if wd_session.get_state() != "attaching" {
                    return;
                }
                ping_id += 1;
                let _ = wd_session.send_json(&format!("{{\"command\":\"ping\",\"id\":{ping_id}}}"));
                let last = wd_session.last_event_ms.load(Ordering::SeqCst);
                if last != 0 && now_ms().saturating_sub(last) > 45_000 {
                    wd_session.set_state("error");
                    emit_status(
                        &wd_app,
                        AttachStatus {
                            pid: wd_session.pid,
                            client_version: wd_session.client_version.clone(),
                            pipe_name: wd_session.pipe_name.clone(),
                            state: "error".into(),
                            detail: "Payload stopped responding during attach (no hello/status for 45s; its service thread may have been terminated). Detach and restart Roblox, then attach again.".into(),
                        },
                    );
                    if let Ok(mut guard) = wd_remote.lock() {
                        let is_same = guard.as_ref().map(|s| Arc::ptr_eq(s, &wd_session)).unwrap_or(false);
                        if is_same {
                            *guard = None;
                        }
                    }
                    return;
                }
            }
        });
    }
    thread::spawn(move || {
        session.last_event_ms.store(now_ms(), Ordering::SeqCst);
        let reader = BufReader::new(file);
        let mut last_detail = String::new();
        for line in reader.lines().flatten() {
            let kind = parse_json_string_field(&line, "kind").unwrap_or_default();
            // Pongs prove only that the service loop is alive; the
            // watchdog must measure warmup *progress* (hello/status),
            // otherwise a dead warmup thread with a live service loop
            // would refresh the timestamp forever.
            if kind != "pong" {
                session.last_event_ms.store(now_ms(), Ordering::SeqCst);
            }
            match kind.as_str() {
                "hello" | "status" => {
                    let status = parse_json_string_field(&line, "status").unwrap_or_default();
                    let text = parse_json_string_field(&line, "text").unwrap_or_default();
                    if !text.is_empty() {
                        last_detail = text.clone();
                    }
                    let (state, detail) = if status == "ready" {
                        ("ready", if text.is_empty() { "Payload ready.".to_string() } else { text })
                    } else if status.starts_with("initializing") || status.starts_with("attaching") {
                        // Payload status events carry the stage text in the
                        // status field itself ("initializing: locating Lua
                        // state..."), not just the bare "initializing" token
                        // used by hello. Prefix-match and surface the text,
                        // otherwise every warmup update was dropped here and
                        // the dialog looked frozen for the whole 60s scan.
                        ("attaching", if text.is_empty() { status.clone() } else { text })
                    } else if status == "detached" {
                        ("detached", if text.is_empty() { "Detached.".to_string() } else { text })
                    } else if status.starts_with("error") {
                        let detail = if text.is_empty() { status.clone() } else { text };
                        last_detail = detail.clone();
                        ("error", detail)
                    } else {
                        continue;
                    };
                    // The user detached mid-attach: drop any late warmup
                    // progress so the UI does not flip back to "attaching".
                    if session.cancelled.load(Ordering::SeqCst) && state != "detached" {
                        continue;
                    }
                    session.set_state(state);
                    emit_status(&app, AttachStatus {
                        pid: session.pid,
                        client_version: session.client_version.clone(),
                        pipe_name: session.pipe_name.clone(),
                        state: state.to_string(),
                        detail,
                    });
                }
                "pong" => {}
                "output" | "warning" | "error" | "compile_error" | "completed" | "stopped" => {
                    let run_id = parse_json_string_field(&line, "run_id").unwrap_or_default();
                    let text = parse_json_string_field(&line, "text").unwrap_or_default();
                    if !run_id.is_empty() {
                        let mapped = if kind == "error" || kind == "compile_error" { "runtime_error" } else { kind.as_str() };
                        emit_runtime(&app, runtime_event(&run_id, mapped, &text));
                    }
                }
                _ => {}
            }
        }

        let current = session.get_state();
        let detail = if !last_detail.is_empty() && (current == "error" || current == "attaching" || current == "ready") {
            format!("Payload pipe closed: {}", last_detail)
        } else if current == "ready" || current == "attaching" {
            "The payload pipe closed. Detach and reattach after joining a game.".to_string()
        } else {
            "The payload pipe closed.".to_string()
        };
        session.set_state("detached");
        emit_status(&app, AttachStatus {
            pid: session.pid,
            client_version: session.client_version.clone(),
            pipe_name: session.pipe_name.clone(),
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

/// Tauri runs synchronous commands on the main thread, and attach blocks for
/// seconds (injector process, pipe-appear poll). Running that inline froze
/// the window for the whole injection and made Detach unreachable. The
/// blocking work now runs on a spawn_blocking worker; the command itself
/// returns as soon as the worker finishes, without ever touching the UI
/// thread. Detach can therefore run concurrently and cancel the attach.
#[tauri::command(rename_all = "camelCase")]
pub async fn attach_process(
    pid: u32,
    app: AppHandle,
    state: State<'_, AppState>,
) -> Result<AttachStatus, String> {
    let remote = state.remote.clone();
    tauri::async_runtime::spawn_blocking(move || attach_process_blocking(pid, app, remote))
        .await
        .map_err(|e| format!("Attach task failed: {e}"))?
}

fn attach_process_blocking(
    pid: u32,
    app: AppHandle,
    remote: Arc<Mutex<Option<Arc<RemoteSession>>>>,
) -> Result<AttachStatus, String> {
    if pid == 0 {
        return Err("Select a Roblox process.".into());
    }
    {
        let guard = remote.lock().map_err(|_| "Executor state is unavailable.".to_string())?;
        if guard.is_some() {
            return Err("Exeki is already attached. Detach before attaching again.".into());
        }
    }

    let processes = list_roblox_processes_impl()?;
    let process = processes
        .into_iter()
        .find(|item| item.pid == pid)
        .ok_or_else(|| "The selected Roblox process is no longer running.".to_string())?;

    let injector = resource_or_dev(&app, "executor/exeki-injector.exe", "executor/build/Release/exeki-injector.exe")?;
    let payload = resource_or_dev(&app, "executor/exeki-payload.dll", "executor/build/Release/exeki-payload.dll")?;
    let profile = select_profile_for_version(&app, &process.client_version)?;

    // Deterministic per-PID pipe name: lets the injector's re-injection
    // guard probe for an already-resident payload (the old per-attach
    // timestamp suffix defeated it).
    let pipe_short = format!("exeki-{pid}");
    let pipe_full = format!(r"\\.\pipe\{pipe_short}");

    // Register the session BEFORE any blocking work. Detach during injection
    // or the pipe wait then finds a session to cancel instead of hitting an
    // empty slot and letting this attach resurrect itself afterwards.
    let session = Arc::new(RemoteSession {
        pid,
        client_version: process.client_version.clone(),
        pipe_name: pipe_full.clone(),
        state: Mutex::new("attaching".into()),
        cancelled: AtomicBool::new(false),
        last_event_ms: AtomicU64::new(0),
        pipe: Mutex::new(None),
    });
    {
        let mut guard = remote.lock().map_err(|_| "Executor state is unavailable.".to_string())?;
        if guard.is_some() {
            return Err("Exeki is already attached. Detach before attaching again.".into());
        }
        *guard = Some(session.clone());
    }
    emit_status(
        &app,
        AttachStatus {
            pid,
            client_version: process.client_version.clone(),
            pipe_name: pipe_full.clone(),
            state: "attaching".into(),
            detail: format!("Launching injector into Roblox PID {} ({})...", pid, process.client_version),
        },
    );

    let mut cmd = Command::new(&injector);
    cmd.arg("--pid")
        .arg(pid.to_string())
        .arg("--dll")
        .arg(&payload)
        .arg("--pipe")
        .arg(&pipe_short)
        .arg("--profile")
        .arg(&profile)
        .arg("--version")
        .arg(&process.client_version);
    #[cfg(windows)]
    {
        const CREATE_NO_WINDOW: u32 = 0x08000000;
        cmd.creation_flags(CREATE_NO_WINDOW);
    }
    let output = match cmd.output() {
        Ok(output) => output,
        Err(error) => {
            clear_remote_if_same(&remote, &session);
            return Err(format!("Could not start the injector: {error}"));
        }
    };
    if session.cancelled.load(Ordering::SeqCst) {
        return Ok(cancel_attach(&app, &remote, &session));
    }
    if !output.status.success() {
        let stdout = String::from_utf8_lossy(&output.stdout).trim().to_string();
        let stderr = String::from_utf8_lossy(&output.stderr).trim().to_string();
        let detail = format!("{} {}", stdout, stderr).trim().to_string();
        clear_remote_if_same(&remote, &session);
        return Err(format!("Injection failed ({}). {}", output.status, detail));
    }

    let deadline = std::time::Instant::now() + std::time::Duration::from_secs(30);
    let file = loop {
        match OpenOptions::new().read(true).write(true).open(&pipe_full) {
            Ok(file) => break file,
            Err(error) => {
                if session.cancelled.load(Ordering::SeqCst) {
                    return Ok(cancel_attach(&app, &remote, &session));
                }
                if std::time::Instant::now() >= deadline {
                    clear_remote_if_same(&remote, &session);
                    return Err(format!("Payload pipe did not appear: {error}"));
                }
                thread::sleep(std::time::Duration::from_millis(250));
            }
        }
    };
    if session.cancelled.load(Ordering::SeqCst) {
        return Ok(cancel_attach(&app, &remote, &session));
    }
    let reader_file = match file.try_clone() {
        Ok(reader_file) => reader_file,
        Err(error) => {
            clear_remote_if_same(&remote, &session);
            return Err(format!("Could not clone the payload pipe: {error}"));
        }
    };
    if let Ok(mut pipe) = session.pipe.lock() {
        *pipe = Some(file);
    }

    let detail = format!(
        "Internal mode: payload mapped into Roblox PID {} ({}). Waiting for the Luau pump to become ready...",
        pid, process.client_version
    );
    let status = AttachStatus {
        pid,
        client_version: process.client_version,
        pipe_name: pipe_full,
        state: "attaching".into(),
        detail: detail.clone(),
    };
    emit_status(&app, status.clone());
    spawn_pipe_reader(app.clone(), remote.clone(), session, reader_file);
    Ok(status)
}

/// Detach must stay instant even mid-attach: flag cancellation, clear the
/// session and tell the UI immediately, then notify the payload from a
/// blocking worker (its pipe write must never stall the UI thread while the
/// payload is still warming up).
#[tauri::command(rename_all = "camelCase")]
pub async fn detach_process(app: AppHandle, state: State<'_, AppState>) -> Result<(), String> {
    let session = {
        let mut guard = state.remote.lock().map_err(|_| "Executor state is unavailable.".to_string())?;
        guard.take()
    };
    let Some(session) = session else {
        return Ok(());
    };

    session.cancelled.store(true, Ordering::SeqCst);
    session.set_state("detached");
    emit_status(
        &app,
        detached_status_for(
            &session,
            "Detached from Roblox. The in-game payload remains mapped until Roblox exits; scripts it scheduled may still be running (cooperative stop only).",
        ),
    );

    let notify_session = session.clone();
    let _ = tauri::async_runtime::spawn_blocking(move || {
        let _ = notify_session.send_json("{\"command\":\"detach\"}");
    });
    Ok(())
}

#[tauri::command(rename_all = "camelCase")]
pub fn executor_status(state: State<'_, AppState>) -> Result<Option<AttachStatus>, String> {
    let Some(session) = active_remote(state.inner())? else {
        return Ok(None);
    };
    Ok(Some(status_for(&session, "Payload attach session active.")))
}

pub fn run_remote_script_impl(source: String, _app: AppHandle, remote: &Arc<Mutex<Option<Arc<RemoteSession>>>>) -> Result<String, String> {
    if source.len() > 1024 * 1024 {
        return Err("Script exceeds the 1 MB source limit.".into());
    }
    let session = {
        let guard = remote.lock().map_err(|_| "Executor state is unavailable.".to_string())?;
        guard.clone()
    }
    .ok_or_else(|| "Exeki is not attached to a Roblox client.".to_string())?;
    let session_state = session.get_state();
    if session_state != "ready" {
        return Err(format!("Executor is not ready ({session_state}). Join a Roblox game and wait for the payload bridge to finish attaching."));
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

    let command = format!("{{\"command\":\"execute\",\"run_id\":\"{}\",\"source\":\"{}\"}}", run_id, escaped);
    // The payload frame limit is 2 MiB + 4 KiB; escaped control-heavy
    // source can expand well past the raw 1 MiB check above. Fail here
    // with a clear error instead of wedging the payload service loop.
    if command.len() > 2 * 1024 * 1024 {
        return Err("Script exceeds the payload frame limit after escaping (2 MiB).".into());
    }
    session.send_json(&command)?;
    Ok(run_id)
}

pub fn stop_remote_run_impl(run_id: String, remote: &Arc<Mutex<Option<Arc<RemoteSession>>>>) -> Result<(), String> {
    let session = {
        let guard = remote.lock().map_err(|_| "Executor state is unavailable.".to_string())?;
        guard.clone()
    }
    .ok_or_else(|| "Exeki is not attached to a Roblox client.".to_string())?;
    let command = format!("{{\"command\":\"cancel\",\"run_id\":\"{}\"}}", run_id);
    session.send_json(&command)
}