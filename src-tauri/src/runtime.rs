use crate::AppState;
use serde::{Deserialize, Serialize};
use std::{
    io::{BufRead, BufReader, Read, Write},
    process::{Child, Command, Stdio},
    sync::{Arc, Mutex, atomic::{AtomicBool, Ordering}, mpsc},
    thread,
    time::{Duration, Instant},
};
use tauri::{AppHandle, Emitter, Manager, State};

const MAX_SOURCE: usize = 1024 * 1024;
const MAX_OUTPUT: usize = 1024 * 1024;
const MAX_EVENTS: usize = 2_000;
const MAX_PROTOCOL_LINE: usize = 6 * MAX_OUTPUT + 4096;
const MAX_DURATION: Duration = Duration::from_secs(5);
const MAX_MEMORY: usize = 256 * 1024 * 1024;

#[derive(Clone, Serialize, Deserialize)]
pub struct RuntimeEvent {
    run_id: String,
    kind: String,
    text: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    line: Option<u32>,
}

#[derive(Serialize)]
struct WorkerRequest<'a> {
    version: u8,
    kind: &'static str,
    run_id: &'a str,
    source: &'a str,
}

pub enum RunControl {
    Local {
        child: Arc<Mutex<Child>>,
        job: Arc<JobHandle>,
        stopped: Arc<AtomicBool>,
    },
    Remote,
}

impl RunControl {
    pub fn remote() -> Self {
        Self::Remote
    }
}

#[tauri::command(rename_all = "camelCase")]
pub fn run_script(source: String, app: AppHandle, state: State<'_, AppState>) -> Result<String, String> {
    if source.len() > MAX_SOURCE { return Err("Script source is limited to 1 MiB.".into()); }
    if crate::executor::has_active_session(state.inner()) {
        return crate::executor::run_remote_script_impl(source, app, state.inner());
    }
    let id = uuid::Uuid::new_v4().to_string();
    let request = serde_json::to_vec(&WorkerRequest { version: 1, kind: "run", run_id: &id, source: &source })
        .map_err(|error| error.to_string())?;
    if request.len() > MAX_SOURCE * 6 + 1024 { return Err("Encoded script request is too large.".into()); }
    let worker = worker_path(&app)?;
    let mut child = Command::new(worker)
        .stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::piped())
        .spawn().map_err(|error| format!("Could not start local Luau worker: {error}"))?;
    let job = Arc::new(JobHandle::for_child(&child, MAX_MEMORY)?);
    let stdin = child.stdin.take().ok_or_else(|| "Worker input pipe is unavailable.".to_string())?;
    let control = Arc::new(RunControl::Local {
        child: Arc::new(Mutex::new(child)),
        job: job.clone(),
        stopped: Arc::new(AtomicBool::new(false)),
    });
    {
        let mut runs = state.runs.lock().map_err(|_| "Run state is unavailable.".to_string())?;
        if !runs.is_empty() {
            return Err("Only one script can run at a time.".into());
        }
        runs.insert(id.clone(), control.clone());
    }

    let mut stdin = stdin;
    if let Err(error) = stdin
        .write_all(&request)
        .and_then(|_| stdin.write_all(b"\n"))
        .and_then(|_| stdin.flush())
    {
        let _ = job.terminate();
        state.runs.lock().ok().map(|mut runs| runs.remove(&id));
        return Err(format!("Could not send source to Luau worker: {error}"));
    }
    drop(stdin);
    monitor_run(app, state.runs.clone(), id.clone(), control);
    Ok(id)
}

#[tauri::command(rename_all = "camelCase")]
pub fn stop_run(run_id: String, state: State<'_, AppState>) -> Result<(), String> {
    let run = {
        let runs = state.runs.lock().map_err(|_| "Run state is unavailable.".to_string())?;
        runs.get(&run_id).cloned()
    };
    match run.as_ref().map(|r| r.as_ref()) {
        Some(RunControl::Local { job, stopped, .. }) => {
            stopped.store(true, Ordering::SeqCst);
            job.terminate().map_err(|error| format!("Could not stop worker: {error}"))
        }
        Some(RunControl::Remote) => crate::executor::stop_remote_run_impl(run_id, state.inner()),
        None => {
            // Remote runs are tracked by the external host; allow stop if a session is active.
            if crate::executor::has_active_session(state.inner()) {
                return crate::executor::stop_remote_run_impl(run_id, state.inner());
            }
            Err("That run is no longer active.".to_string())
        }
    }
}

fn worker_path(app: &AppHandle) -> Result<std::path::PathBuf, String> {
    let resource = app.path().resource_dir().map_err(|error| error.to_string())?.join("worker/exeki-luau-worker.exe");
    if resource.is_file() { return Ok(resource); }
    let manifest = std::path::PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    let development = manifest.join("worker/build/Release/exeki-luau-worker.exe");
    if development.is_file() { return Ok(development); }
    Err("The Luau worker has not been built. Run scripts/build-windows.ps1 first.".into())
}

fn monitor_run(app: AppHandle, runs: Arc<Mutex<std::collections::HashMap<String, Arc<RunControl>>>>, id: String, control: Arc<RunControl>) {
    let (child_mutex, job_handle, stopped_flag) = match control.as_ref() {
        RunControl::Local { child, job, stopped } => (child.clone(), job.clone(), stopped.clone()),
        RunControl::Remote => return,
    };
    thread::spawn(move || {
        let stdout = match child_mutex.lock().ok().and_then(|mut child| child.stdout.take()) {
            Some(stdout) => stdout,
            None => {
                emit(&app, RuntimeEvent { run_id: id.clone(), kind: "runtime_error".into(), text: "Worker output pipe is unavailable.".into(), line: None });
                finish_run(&runs, &id);
                return;
            }
        };
        let stderr = child_mutex.lock().ok().and_then(|mut child| child.stderr.take());
        if let Some(stderr) = stderr { thread::spawn(move || { let _ = std::io::copy(&mut stderr.take(16 * 1024), &mut std::io::sink()); }); }

        let (sender, receiver) = mpsc::channel::<Result<String, String>>();
        thread::spawn(move || {
            let mut reader = BufReader::new(stdout);
            loop {
                match read_bounded_line(&mut reader, MAX_PROTOCOL_LINE) {
                    Ok(Some(line)) => if sender.send(Ok(line)).is_err() { break; },
                    Ok(None) => break,
                    Err(error) => { let _ = sender.send(Err(error)); break; }
                }
            }
        });

        let started = Instant::now();
        let mut output_bytes = 0usize;
        let mut event_count = 0usize;
        let mut terminal_seen = false;
        loop {
            if stopped_flag.load(Ordering::SeqCst) {
                emit(&app, event(&id, "stopped", "Run stopped by user."));
                terminal_seen = true;
                break;
            }
            if started.elapsed() >= MAX_DURATION {
                let _ = job_handle.terminate();
                emit(&app, event(&id, "limit_exceeded", "Run stopped after the 5 second time limit."));
                terminal_seen = true;
                break;
            }
            match receiver.recv_timeout(Duration::from_millis(40)) {
                Ok(Ok(line)) => match serde_json::from_str::<RuntimeEvent>(&line) {
                    Ok(incoming) if incoming.run_id == id => {
                        event_count += 1;
                        output_bytes = output_bytes.saturating_add(incoming.text.len());
                        if event_count > MAX_EVENTS || output_bytes > MAX_OUTPUT {
                            let _ = job_handle.terminate();
                            emit(&app, event(&id, "limit_exceeded", "Run stopped after the output limit."));
                            terminal_seen = true;
                            break;
                        }
                        if matches!(incoming.kind.as_str(), "completed" | "stopped" | "limit_exceeded") { terminal_seen = true; }
                        emit(&app, incoming);
                        if terminal_seen { break; }
                    }
                    Ok(_) => continue,
                    Err(_) => {
                        let _ = job_handle.terminate();
                        emit(&app, event(&id, "runtime_error", "Worker sent a malformed protocol event."));
                        emit(&app, event(&id, "completed", "Worker terminated."));
                        terminal_seen = true;
                        break;
                    }
                },
                Ok(Err(message)) => {
                    let _ = job_handle.terminate();
                    emit(&app, event(&id, "runtime_error", &message));
                    break;
                }
                Err(mpsc::RecvTimeoutError::Timeout) => continue,
                Err(mpsc::RecvTimeoutError::Disconnected) => break,
            }
        }
        if let Ok(mut child) = child_mutex.lock() {
            if !terminal_seen {
                let _ = child.kill();
                emit(&app, event(&id, "runtime_error", "Worker exited without a completion event."));
                emit(&app, event(&id, "completed", "Worker terminated."));
            }
            let _ = child.wait();
        }
        finish_run(&runs, &id);
    });
}

fn read_bounded_line(reader: &mut impl BufRead, limit: usize) -> Result<Option<String>, String> {
    let mut bytes = Vec::new();
    loop {
        let buffer = reader.fill_buf().map_err(|error| error.to_string())?;
        if buffer.is_empty() { return if bytes.is_empty() { Ok(None) } else { Err("Worker protocol ended mid-message.".into()) }; }
        let length = buffer.iter().position(|byte| *byte == b'\n').map(|index| index + 1).unwrap_or(buffer.len());
        if bytes.len().saturating_add(length) > limit { return Err("Worker protocol frame exceeded the output limit.".into()); }
        let ended = buffer[length - 1] == b'\n';
        bytes.extend_from_slice(&buffer[..length]);
        reader.consume(length);
        if ended {
            bytes.pop();
            if bytes.last() == Some(&b'\r') { bytes.pop(); }
            return String::from_utf8(bytes).map(Some).map_err(|_| "Worker protocol was not UTF-8.".into());
        }
    }
}

fn event(id: &str, kind: &str, text: &str) -> RuntimeEvent {
    RuntimeEvent { run_id: id.into(), kind: kind.into(), text: text.into(), line: None }
}

fn emit(app: &AppHandle, event: RuntimeEvent) { let _ = app.emit("run-event", event); }
fn finish_run(runs: &Mutex<std::collections::HashMap<String, Arc<RunControl>>>, id: &str) { if let Ok(mut runs) = runs.lock() { runs.remove(id); } }

#[cfg(windows)]
pub(crate) struct JobHandle(windows_sys::Win32::Foundation::HANDLE);
#[cfg(windows)]
unsafe impl Send for JobHandle {}
#[cfg(windows)]
unsafe impl Sync for JobHandle {}

#[cfg(windows)]
impl JobHandle {
    fn for_child(child: &Child, memory: usize) -> Result<Self, String> {
        use std::mem::{size_of, zeroed};
        use std::os::windows::io::AsRawHandle;
        use windows_sys::Win32::{
            Foundation::{CloseHandle, GetLastError, HANDLE},
            System::JobObjects::{AssignProcessToJobObject, JobObjectExtendedLimitInformation, JOBOBJECT_EXTENDED_LIMIT_INFORMATION, JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE, JOB_OBJECT_LIMIT_PROCESS_MEMORY, SetInformationJobObject},
        };
        #[link(name = "kernel32")]
        unsafe extern "system" {
            fn CreateJobObjectW(lp_job_attributes: *const core::ffi::c_void, lp_name: *const u16) -> HANDLE;
        }
        unsafe {
            let handle = CreateJobObjectW(std::ptr::null(), std::ptr::null());
            if handle.is_null() { return Err(format!("Could not create worker Job Object ({}).", GetLastError())); }
            let mut limits: JOBOBJECT_EXTENDED_LIMIT_INFORMATION = zeroed();
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_PROCESS_MEMORY;
            limits.ProcessMemoryLimit = memory;
            if SetInformationJobObject(handle, JobObjectExtendedLimitInformation, &limits as *const _ as *const _, size_of::<JOBOBJECT_EXTENDED_LIMIT_INFORMATION>() as u32) == 0 {
                let error = GetLastError(); CloseHandle(handle); return Err(format!("Could not configure worker limits ({error})."));
            }
            if AssignProcessToJobObject(handle, child.as_raw_handle() as HANDLE) == 0 {
                let error = GetLastError(); CloseHandle(handle); return Err(format!("Could not isolate worker process ({error})."));
            }
            Ok(Self(handle))
        }
    }

    fn terminate(&self) -> Result<(), String> {
        use windows_sys::Win32::System::JobObjects::TerminateJobObject;
        unsafe { if TerminateJobObject(self.0, 1) == 0 { Err("Windows could not terminate the worker.".into()) } else { Ok(()) } }
    }
}

#[cfg(windows)]
impl Drop for JobHandle {
    fn drop(&mut self) { unsafe { windows_sys::Win32::Foundation::CloseHandle(self.0); } }
}

#[cfg(not(windows))]
pub(crate) struct JobHandle;
#[cfg(not(windows))]
impl JobHandle {
    fn for_child(_child: &Child, _memory: usize) -> Result<Self, String> { Err("Exeki's local runtime is available on Windows only.".into()) }
    fn terminate(&self) -> Result<(), String> { Ok(()) }
}
