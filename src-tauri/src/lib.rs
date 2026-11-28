#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

use parking_lot::Mutex;
use rand::RngCore;
use serde::{Deserialize, Serialize};
use serde_json::{json, Map, Value};
use sha2::{Digest, Sha256};
use std::collections::{HashMap, HashSet};
use std::fs;
use std::path::PathBuf;
use std::sync::{
    atomic::{AtomicBool, Ordering},
    Arc,
};
use tauri::{Emitter, Manager};
use thiserror::Error;
use uuid::Uuid;
use zip::ZipArchive;
use aes_gcm::{Aes256Gcm, Nonce, aead::{Aead, KeyInit, Payload}};

#[cfg(windows)]
mod hotkey_edges;
#[cfg(windows)]
mod keyboard_events;
mod api_transport;
mod coding_sdk;
mod market_transport;
mod plugin_secrets;
mod plugin_host;
mod development_plugins;
mod coding_preset;
#[cfg(test)]
mod market_fixture_tests;


const PIPE_NAME: &str = r"\\.\pipe\SEMOD_Free";
const BUILD_ID: &str = "SEMODFREE-20261127-5.23";
const MAX_REQUEST_FRAME: usize = 8 * 1024 * 1024;
// Requests are capped by PipeServer at 8 MiB, while dynamic catalogs and
// OpenClaw snapshots can legitimately be larger on the response side.
const MAX_RESPONSE_FRAME: usize = 64 * 1024 * 1024;
const PIPE_TIMEOUT_MS: u32 = 4000;

#[derive(Debug, Error)]
enum IpcError {
    #[cfg(not(windows))]
    #[error("Windows named pipe is only available on Windows")]
    UnsupportedPlatform,
    #[error("named pipe error: {0}")]
    Transport(String),
    #[error("DLL response error: {0}")]
    Remote(String),
    #[error("invalid DLL response: {0}")]
    Protocol(String),
}

#[derive(Clone, Serialize)]
struct ConnectionState {
    connected: bool,
    pipe_name: String,
    build_id: String,
    edition: &'static str,
}
impl Default for ConnectionState {
    fn default() -> Self { Self { connected: false, pipe_name: PIPE_NAME.into(), build_id: BUILD_ID.into(), edition: "free" } }
}

#[derive(Clone, Serialize, Deserialize)]
struct UserConfig {
    #[serde(default = "default_language")]
    language: String,
    #[serde(default = "default_theme")]
    theme: String,
    #[serde(default = "default_poll")]
    poll_seconds: f64,
    #[serde(default = "default_true")]
    always_on_top: bool,
    #[serde(default)]
    auto_inject: bool,
    #[serde(default)]
    hidden_sections: Vec<String>,
    #[serde(default)]
    section_order: Map<String, Value>,
    #[serde(default)]
    toggle_cache: Map<String, Value>,
    #[serde(default)]
    collapsed_sections: Map<String, Value>,
    #[serde(default = "default_pinned_items")]
    pinned_items: Vec<Value>,
    #[serde(default)]
    map_order: Vec<String>,
    #[serde(default)]
    hotkey_open: String,
    #[serde(default)]
    hotkey_fly: String,
    #[serde(default)]
    hotkey_destroy_actor: String,
    #[serde(default)]
    hotkey_destroy_all_entities: String,
    #[serde(default = "default_accent_color")]
    accent_color: String,
    #[serde(default)]
    music_enabled: bool,
    #[serde(default)]
    control_values: Map<String, Value>,
    #[serde(default)]
    combo_state: Map<String, Value>,
    #[serde(default)]
    custom_hotkeys: Vec<Value>,
    #[serde(default)]
    server_browser: Value,
    #[serde(flatten)]
    extra: Map<String, Value>,
}

fn default_language() -> String {
    "system".into()
}
fn default_theme() -> String {
    "system".into()
}
fn default_poll() -> f64 {
    1.0
}
fn default_true() -> bool {
    true
}
fn default_accent_color() -> String {
    "#009faa".into()
}
fn default_pinned_items() -> Vec<Value> {
    vec![
        json!({"type": "category", "id": "WBP_PlayerOPT"}),
        json!({"type": "category", "id": "WBP_MAPSELECTION"}),
        json!({"type": "feature", "id": "WBP_SEMOD_OtherMenu:Button_4"}),
    ]
}

impl Default for UserConfig {
    fn default() -> Self {
        Self {
            language: default_language(),
            theme: default_theme(),
            poll_seconds: default_poll(),
            always_on_top: true,
            auto_inject: false,
            hidden_sections: Vec::new(),
            section_order: Map::new(),
            toggle_cache: Map::new(),
            collapsed_sections: Map::new(),
            pinned_items: default_pinned_items(),
            map_order: Vec::new(),
            hotkey_open: "F4".into(),
            hotkey_fly: String::new(),
            hotkey_destroy_actor: String::new(),
            hotkey_destroy_all_entities: String::new(),
            accent_color: default_accent_color(),
            music_enabled: false,
            control_values: Map::new(),
            combo_state: Map::new(),
            custom_hotkeys: Vec::new(),
            server_browser: json!({"filters": {"steam": {}, "eos": {}}}),
            extra: Map::new(),
        }
    }
}

#[derive(Clone, Default, Deserialize, PartialEq)]
struct HotkeyConfig {
    #[serde(default)]
    open_menu: String,
    #[serde(default)]
    destroy_actor: String,
    #[serde(default)]
    fly: String,
    #[serde(default)]
    destroy_all_entities: String,
    #[serde(default)]
    custom: Vec<CustomHotkey>,
}

#[derive(Clone, Default, Deserialize, PartialEq)]
struct CustomHotkey {
    #[serde(default)]
    feature_id: String,
    #[serde(default)]
    key: String,
}

struct AppState {
    ipc: Arc<Mutex<IpcClient>>,
    plugin_host: Arc<plugin_host::Host>,
    development_plugins: Arc<development_plugins::Host>,
    hotkeys: Arc<Mutex<HotkeyConfig>>,
    hotkey_capture: Arc<AtomicBool>,
    keyboard_forwarding: Arc<AtomicBool>,
    main_always_on_top: AtomicBool,
    auxiliary: Mutex<HashMap<String, Value>>,
    // Reflection belongs to this application process, never to user config or disk.
    reflection: Mutex<ReflectionSession>,
    market: Arc<Mutex<market_transport::MarketSession>>,
}

impl AppState {
    fn new() -> Self {
        Self {
            ipc: Arc::new(Mutex::new(IpcClient::new(PIPE_NAME))),
            plugin_host: Arc::new(plugin_host::Host::default()),
            development_plugins: Arc::new(development_plugins::Host::default()),
            hotkeys: Arc::new(Mutex::new(HotkeyConfig {
                open_menu: "F4".into(),
                ..HotkeyConfig::default()
            })),
            hotkey_capture: Arc::new(AtomicBool::new(false)),
            keyboard_forwarding: Arc::new(AtomicBool::new(false)),
            main_always_on_top: AtomicBool::new(true),
            auxiliary: Mutex::new(HashMap::new()),
            reflection: Mutex::new(ReflectionSession::default()),
            market: Arc::new(Mutex::new(market_transport::MarketSession::default())),
        }
    }
}

fn require_connection(ipc: &Arc<Mutex<IpcClient>>) -> Result<(), String> {
    ipc.lock().connect().map(|_| ()).map_err(|error| error.to_string())
}

#[tauri::command]
async fn require_runtime_connection(state: tauri::State<'_, AppState>) -> Result<Value, String> {
    let ipc = state.ipc.clone();
    tauri::async_runtime::spawn_blocking(move || require_connection(&ipc))
        .await.map_err(|error| error.to_string())??;
    Ok(json!({"connected": true}))
}

// Process memory only: complete catalogs are shared by every window and are
// discarded when SEMOD exits. A single host-owned token serializes ALL scans.
#[derive(Default)]
struct ReflectionSession { snapshot: Option<Value>, writer: Option<(String,String)> }
fn reflection_is_complete(value: &Value) -> bool {
    value.get("scan_format").and_then(Value::as_u64)==Some(2)
        && value.get("asset_discovery_complete").and_then(Value::as_bool)==Some(true)
        && value.get("symbolsComplete").and_then(Value::as_bool)==Some(true)
        && value.get("complete").and_then(Value::as_bool)==Some(true)
        && value.get("classes").is_some_and(Value::is_array)
        && value.get("functions").is_some_and(Value::is_array)
}
#[tauri::command]
async fn reflection_scan_control(window: tauri::WebviewWindow, state: tauri::State<'_,AppState>, action: String, token: Option<String>, force: Option<bool>) -> Result<Value,String> {
    if action!="end" {
        let ipc=Arc::clone(&state.ipc);
        tauri::async_runtime::spawn_blocking(move || require_connection(&ipc)).await.map_err(|e|e.to_string())??;
    }
    let mut session=state.reflection.lock();
    match action.as_str() {
        "begin" => {
            // Automatic callers reuse an already published FULL catalog even
            // while a user-requested transactional replacement is in progress.
            if !force.unwrap_or(false) {
                if let Some(snapshot)=session.snapshot.as_ref().filter(|v|reflection_is_complete(v)) {
                    return Ok(json!({"status":"cached","snapshot":snapshot}));
                }
            }
            if session.writer.is_some(){return Ok(json!({"status":"busy"}));}
            let id=Uuid::new_v4().to_string();session.writer=Some((id.clone(),window.label().into()));
            Ok(json!({"status":"acquired","token":id}))
        },
        "end" => {
            if !session.writer.as_ref().is_some_and(|(id,label)|Some(id)==token.as_ref()&&label==window.label()) {
                return Err("扫描任务标识或窗口不匹配".into());
            }
            session.writer=None;Ok(json!({"status":"released"}))
        },
        _ => Err("未知扫描控制操作".into())
    }
}
#[tauri::command]
async fn reflection_snapshot(window: tauri::WebviewWindow, state: tauri::State<'_, AppState>, snapshot: Option<Value>, scan_token: Option<String>) -> Result<Option<Value>, String> {
    let ipc=Arc::clone(&state.ipc);
    tauri::async_runtime::spawn_blocking(move || require_connection(&ipc)).await.map_err(|e|e.to_string())??;
    let mut current = state.reflection.lock();
    if let Some(snapshot) = snapshot {
        if !current.writer.as_ref().is_some_and(|(id,label)|Some(id)==scan_token.as_ref()&&label==window.label()) {
            return Err("只有当前扫描任务可以提交游戏类目录".into());
        }
        current.snapshot=Some(snapshot);
        Ok(None)
    } else { Ok(current.snapshot.clone()) }
}

struct IpcClient {
    pipe_name: String,
    handle: Option<RawHandle>,
}
impl IpcClient {
    fn new(pipe_name: &str) -> Self { Self { pipe_name: pipe_name.into(), handle: None } }
    fn state(&self) -> ConnectionState {
        ConnectionState { connected: self.handle.is_some(), pipe_name: self.pipe_name.clone(), build_id: BUILD_ID.into(), edition: "free" }
    }
    fn connect(&mut self) -> Result<ConnectionState, IpcError> {
        if self.handle.is_none() {
            let (handle, _) = open_pipe(&self.pipe_name)?;
            self.handle = Some(handle);
            let result = self.send_raw("system.ping", &json!({}), None).and_then(response_value);
            match result {
                Ok(data) if data.get("edition").and_then(Value::as_str)==Some("free") && data.get("protocol").and_then(Value::as_u64)==Some(3) => (),
                Ok(_) => { self.clear_transport(); return Err(IpcError::Protocol("Incompatible SEMOD edition or protocol".into())); },
                Err(error) => { self.clear_transport(); return Err(error); }
            }
        }
        Ok(self.state())
    }
    fn request(&mut self, command: &str, params: Value) -> Result<Value, IpcError> {
        let params = if params.is_null() { json!({}) } else { params };
        if !params.is_object() { return Err(IpcError::Protocol("IPC parameters must be an object".into())); }
        self.connect()?;
        match self.send_raw(command, &params, None).and_then(response_value) {
            Ok(value) => Ok(value),
            Err(IpcError::Transport(_)) if is_retry_safe(command) => {
                self.clear_transport(); self.connect()?;
                self.send_raw(command, &params, None).and_then(response_value)
            },
            Err(IpcError::Transport(error)) => {
                self.clear_transport();
                Err(IpcError::Transport(format!("{error}; request was not replayed automatically")))
            },
            Err(error) => Err(error)
        }
    }
    fn send_raw(
        &mut self,
        command: &str,
        params: &Value,
        _unused: Option<()>,
    ) -> Result<Value, IpcError> {
        let request_id = Uuid::new_v4().simple().to_string();
        let envelope = json!({
            "request_id": request_id,
            "command": command,
            "params": params,
        });
        let bytes = serde_json::to_vec(&envelope).map_err(|e| IpcError::Protocol(e.to_string()))?;
        self.exchange(&bytes, Some(&request_id))
    }
    fn exchange(
        &mut self,
        payload: &[u8],
        expected_request_id: Option<&str>,
    ) -> Result<Value, IpcError> {
        if payload.is_empty() || payload.len() > MAX_REQUEST_FRAME {
            return Err(IpcError::Protocol("IPC request exceeds frame limit".into()));
        }
        let handle = self
            .handle
            .ok_or_else(|| IpcError::Transport("pipe not connected".into()))?;
        let size = (payload.len() as u32).to_le_bytes();
        write_all(handle, &size)?;
        write_all(handle, payload)?;
        let header = read_exact(handle, 4)?;
        let response_size = u32::from_le_bytes(header.try_into().unwrap()) as usize;
        if response_size == 0 || response_size > MAX_RESPONSE_FRAME {
            return Err(IpcError::Protocol("invalid DLL response frame size".into()));
        }
        let body = read_exact(handle, response_size)?;
        let response: Value =
            serde_json::from_slice(&body).map_err(|e| IpcError::Protocol(e.to_string()))?;
        if let Some(expected) = expected_request_id {
            let received = response
                .get("request_id")
                .and_then(Value::as_str)
                .unwrap_or("");
            if received != expected {
                return Err(IpcError::Protocol(
                    "DLL response request_id mismatch".into(),
                ));
            }
        }
        Ok(response)
    }
    fn clear_transport(&mut self) {
        #[cfg(windows)]
        if let Some(handle) = self.handle.take() {
            unsafe {
                windows_sys::Win32::Foundation::CloseHandle(handle as _);
            }
        }
        #[cfg(not(windows))]
        {
            self.handle = None;
        }
    }
}

fn response_value(response: Value) -> Result<Value, IpcError> {
    if response.get("ok").and_then(Value::as_bool) != Some(true) {
        return Err(IpcError::Remote(
            response
                .get("error")
                .and_then(Value::as_str)
                .unwrap_or("DLL request failed")
                .into(),
        ));
    }
    Ok(response.get("data").cloned().unwrap_or_else(|| json!({})))
}

fn is_retry_safe(command: &str) -> bool {
    matches!(
        command,
        "system.get_status"
            | "system.get_player_list"
            | "native.player.get_selected_state"
            | "native.get_runtime_state"
            | "system.get_runtime_options"
            | "system.get_resource_catalog"
            | "system.get_costume_catalog"
            | "map.get_runtime_state"
            | "actor.get_runtime_state"
            | "openclaw.get_dynamic_context"
            | "openclaw.get_player_transform"
            | "openclaw.get_crosshair_trace"
            | "actor.get_spawned_entities"
            | "actor.get_spawned_objects"
            | "actor.get_custom_actor_classes"
            | "actor.get_amse_selection_entries"
            | "actor.get_amse_autoload_entries"
            | "server.get_state"
            | "music.get_state"
            | "vehicle.drive.get_state"
    )
}

#[cfg(windows)]
type RawHandle = isize;

#[cfg(not(windows))]
type RawHandle = isize;

#[cfg(windows)]
fn wide(value: &str) -> Vec<u16> {
    value.encode_utf16().chain(std::iter::once(0)).collect()
}

#[cfg(windows)]
fn open_pipe(name: &str) -> Result<(RawHandle, String), IpcError> {
    use std::ptr::null_mut;
    use std::time::{Duration, Instant};
    use windows_sys::Win32::Foundation::INVALID_HANDLE_VALUE;
    use windows_sys::Win32::Storage::FileSystem::CreateFileW;
    use windows_sys::Win32::System::Pipes::WaitNamedPipeW;
    let name = wide(name);
    let deadline = Instant::now() + Duration::from_millis(PIPE_TIMEOUT_MS as u64);
    unsafe {
        loop {
            let remaining = deadline
                .saturating_duration_since(Instant::now())
                .as_millis()
                .max(1) as u32;
            if WaitNamedPipeW(name.as_ptr(), remaining.min(250)) != 0 {
                let handle = CreateFileW(
                    name.as_ptr(),
                    0x8000_0000 | 0x4000_0000,
                    0,
                    null_mut(),
                    3,
                    0,
                    null_mut(),
                );
                if (handle as isize) != (INVALID_HANDLE_VALUE as isize) {
                    match verify_pipe_server(handle as isize) {
                        Ok(hash) => return Ok((handle as isize, hash)),
                        Err(error) => {
                            windows_sys::Win32::Foundation::CloseHandle(handle);
                            return Err(error);
                        }
                    }
                }
            }
            if Instant::now() >= deadline {
                break;
            }
            std::thread::sleep(Duration::from_millis(40));
        }
        Err(IpcError::Transport(format!(
            "named pipe unavailable: {}",
            std::io::Error::last_os_error()
        )))
    }
}

#[cfg(windows)]
fn verify_pipe_server(handle: RawHandle) -> Result<String, IpcError> {
    use windows_sys::Win32::System::Pipes::GetNamedPipeServerProcessId;
    let mut pid = 0;
    if unsafe { GetNamedPipeServerProcessId(handle as _, &mut pid) } == 0 || pid == 0 {
        return Err(IpcError::Protocol("cannot verify IPC server process".into()));
    }
    let modules = process_modules(pid).map_err(IpcError::Protocol)?;
    if !modules.first().is_some_and(|module|
        module.name.eq_ignore_ascii_case(&default_game_process_name())) {
        return Err(IpcError::Protocol("IPC server is not the supported game process".into()));
    }
    let dll = modules.iter().find(|module| module.name.eq_ignore_ascii_case("SEMOD4.dll"))
        .ok_or_else(|| IpcError::Protocol("IPC server has no SEMOD release DLL".into()))?;
    verify_release_dll(&dll.path).map_err(IpcError::Protocol)
}

fn verify_release_dll(path: &std::path::Path) -> Result<String, String> {
    let metadata = fs::metadata(path).map_err(|_| "cannot inspect release DLL".to_string())?;
    if !metadata.is_file() || metadata.len() < 256 || metadata.len() > 128 * 1024 * 1024 {
        return Err("release DLL size invalid".into());
    }
    let bytes = fs::read(path).map_err(|_| "cannot read release DLL".to_string())?;
    // Reject invalid/non-x64 DLLs before injection; authorization remains in
    let pe = bytes.get(0x3c..0x40).map(|b| u32::from_le_bytes(b.try_into().unwrap()) as usize)
        .ok_or("release DLL PE header missing")?;
    let header = pe.checked_add(26).and_then(|end| bytes.get(pe..end))
        .ok_or("release DLL PE header invalid")?;
    if bytes.get(..2) != Some(b"MZ") || header.get(..4) != Some(b"PE\0\0")
        || u16::from_le_bytes([header[4], header[5]]) != 0x8664
        || u16::from_le_bytes([header[22], header[23]]) & 0x2000 == 0
        || u16::from_le_bytes([header[24], header[25]]) != 0x20b {
        return Err("release DLL must be a valid x64 PE DLL".into());
    }
    Ok(hex::encode(Sha256::digest(bytes)))
}

#[cfg(not(windows))]
fn open_pipe(_name: &str) -> Result<(RawHandle, String), IpcError> {
    Err(IpcError::UnsupportedPlatform)
}

#[cfg(windows)]
fn write_all(handle: RawHandle, bytes: &[u8]) -> Result<(), IpcError> {
    use std::ptr::null_mut;
    use windows_sys::Win32::Storage::FileSystem::WriteFile;
    let mut offset = 0usize;
    while offset < bytes.len() {
        let mut written = 0u32;
        let ok = unsafe {
            WriteFile(
                handle as _,
                bytes[offset..].as_ptr() as _,
                (bytes.len() - offset) as u32,
                &mut written,
                null_mut(),
            )
        };
        if ok == 0 || written == 0 {
            return Err(IpcError::Transport(format!(
                "WriteFile failed: {}",
                std::io::Error::last_os_error()
            )));
        }
        offset += written as usize;
    }
    Ok(())
}

#[cfg(not(windows))]
fn write_all(_handle: RawHandle, _bytes: &[u8]) -> Result<(), IpcError> {
    Err(IpcError::UnsupportedPlatform)
}

#[cfg(windows)]
fn read_exact(handle: RawHandle, size: usize) -> Result<Vec<u8>, IpcError> {
    use std::ptr::null_mut;
    use std::time::{Duration, Instant};
    use windows_sys::Win32::Storage::FileSystem::ReadFile;
    use windows_sys::Win32::System::Pipes::PeekNamedPipe;
    let mut output = vec![0u8; size];
    let mut offset = 0usize;
    let deadline = Instant::now() + Duration::from_millis(PIPE_TIMEOUT_MS as u64);
    while offset < size {
        let mut available = 0u32;
        let peek_ok = unsafe {
            PeekNamedPipe(
                handle as _,
                null_mut(),
                0,
                null_mut(),
                &mut available,
                null_mut(),
            )
        };
        if peek_ok == 0 {
            return Err(IpcError::Transport(format!(
                "PeekNamedPipe failed: {}",
                std::io::Error::last_os_error()
            )));
        }
        if available == 0 {
            if Instant::now() >= deadline {
                return Err(IpcError::Transport("ReadFile timed out".into()));
            }
            std::thread::sleep(Duration::from_millis(5));
            continue;
        }
        let mut read = 0u32;
        let request_size = (size - offset).min(available as usize) as u32;
        let ok = unsafe {
            ReadFile(
                handle as _,
                output[offset..].as_mut_ptr() as _,
                request_size,
                &mut read,
                null_mut(),
            )
        };
        if ok == 0 || read == 0 {
            return Err(IpcError::Transport(format!(
                "ReadFile failed: {}",
                std::io::Error::last_os_error()
            )));
        }
        offset += read as usize;
    }
    Ok(output)
}

#[cfg(not(windows))]
fn read_exact(_handle: RawHandle, _size: usize) -> Result<Vec<u8>, IpcError> {
    Err(IpcError::UnsupportedPlatform)
}

impl Drop for IpcClient {
    fn drop(&mut self) {
        self.clear_transport();
    }
}

#[derive(Deserialize)]
struct NativeRequest {
    command: String,
    #[serde(default)]
    params: Value,
}

#[tauri::command]
fn connect_dll(state: tauri::State<'_, AppState>) -> Result<ConnectionState, String> {
    state.ipc.lock().connect().map_err(|e| e.to_string())
}

#[tauri::command]
async fn native_request(
    request: NativeRequest,
    state: tauri::State<'_, AppState>,
) -> Result<Value, String> {
    let ipc = Arc::clone(&state.ipc);
    // Pipe waits and its serialization mutex belong on the blocking pool.
    // Never hold the lock across an async await or block the WebView event thread.
    tauri::async_runtime::spawn_blocking(move || {

        ipc.lock().request(&request.command, request.params).map_err(|e| e.to_string())
    }).await.map_err(|e| format!("native_request_worker_failed: {e}"))?
}

#[tauri::command]
async fn connection_state(state: tauri::State<'_, AppState>) -> Result<ConnectionState,String> {
    let ipc=Arc::clone(&state.ipc);
    tauri::async_runtime::spawn_blocking(move || ipc.lock().state()).await.map_err(|e|e.to_string())
}

#[tauri::command]
fn load_user_config(app: tauri::AppHandle) -> Result<UserConfig, String> {
    let path = config_path(&app)?;
    match fs::read_to_string(path) {
        Ok(text) => {
            let mut raw: Value = serde_json::from_str(&text).map_err(|e| e.to_string())?;
            // SEMOD V4 stored several settings in nested objects. Normalize
            // those keys before deserializing the V5 flat model so an upgrade
            // does not silently reset the user's layout and shortcuts.
            if let Some(object) = raw.as_object_mut() {
                if !object.contains_key("theme") {
                    if let Some(value) = object.get("theme_mode").cloned() {
                        object.insert("theme".into(), value);
                    }
                }
                if !object.contains_key("hidden_sections") {
                    if let Some(value) = object.get("hidden_categories").cloned() {
                        object.insert("hidden_sections".into(), value);
                    }
                }
                if !object.contains_key("collapsed_sections") {
                    if let Some(value) = object.get("collapsed_categories").cloned() {
                        object.insert("collapsed_sections".into(), value);
                    }
                }
                if !object.contains_key("always_on_top") {
                    if let Some(value) = object
                        .get("window")
                        .and_then(Value::as_object)
                        .and_then(|window| window.get("always_on_top"))
                        .cloned()
                    {
                        object.insert("always_on_top".into(), value);
                    }
                }
                if !object.contains_key("poll_seconds") {
                    if let Some(value) = object
                        .get("runtime_sync")
                        .and_then(Value::as_object)
                        .and_then(|sync| sync.get("interval_seconds"))
                        .cloned()
                    {
                        object.insert("poll_seconds".into(), value);
                    }
                }
                if let Some(hotkeys) = object.get("hotkeys").and_then(Value::as_object).cloned() {
                    let aliases = [
                        ("hotkey_open", "open_menu"),
                        ("hotkey_fly", "fly"),
                        ("hotkey_destroy_actor", "destroy_actor"),
                        ("hotkey_destroy_all_entities", "destroy_all_entities"),
                    ];
                    for (flat, nested) in aliases {
                        if !object.contains_key(flat) {
                            if let Some(value) = hotkeys.get(nested).cloned() {
                                object.insert(flat.into(), value);
                            }
                        }
                    }
                    if !object.contains_key("custom_hotkeys") {
                        if let Some(value) = hotkeys.get("custom").cloned() {
                            object.insert("custom_hotkeys".into(), value);
                        }
                    }
                }
                if !object.contains_key("music_enabled") {
                    if let Some(value) = object
                        .get("music")
                        .and_then(Value::as_object)
                        .and_then(|music| music.get("enabled"))
                        .cloned()
                    {
                        object.insert("music_enabled".into(), value);
                    }
                }
            }
            serde_json::from_value(raw).map_err(|e| e.to_string())
        }
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => Ok(UserConfig::default()),
        Err(error) => Err(error.to_string()),
    }
}

#[tauri::command]
fn save_user_config(app: tauri::AppHandle, config: UserConfig) -> Result<(), String> {
    let path = config_path(&app)?;
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent).map_err(|e| e.to_string())?;
    }
    let temp = path.with_extension("tmp");
    fs::write(
        &temp,
        serde_json::to_vec_pretty(&config).map_err(|e| e.to_string())?,
    )
    .map_err(|e| e.to_string())?;
    let result = match fs::rename(&temp, &path) {
        Ok(()) => Ok(()),
        // Windows rename does not replace an existing destination. The copy
        // fallback keeps repeated settings saves working on the same install.
        Err(rename_error) if cfg!(windows) => {
            fs::copy(&temp, &path).map_err(|_| rename_error.to_string())?;
            fs::remove_file(&temp).map_err(|e| e.to_string())
        }
        Err(error) => Err(error.to_string()),
    };
    if result.is_ok() { localize_window_titles(&app, &config.language); let _ = app.emit("config-updated", ()); }
    result
}

fn config_path(app: &tauri::AppHandle) -> Result<PathBuf, String> {
    Ok(app
        .path()
        .app_config_dir()
        .map_err(|e| e.to_string())?
        .join("config.json"))
}

fn ui_language_is_english(language: &str, system_language: u16) -> bool {
    match language { "en-US" => true, "zh-CN" => false, _ => system_language & 0x3ff != 0x04 }
}

fn system_ui_language() -> u16 {
    #[cfg(windows)] {
        #[link(name="kernel32")]
        extern "system" { fn GetUserDefaultUILanguage() -> u16; }
        unsafe { GetUserDefaultUILanguage() }
    }
    #[cfg(not(windows))] { 0x0409 }
}

fn english_ui(app: &tauri::AppHandle) -> bool {
    let language = load_user_config(app.clone()).map(|c| c.language).unwrap_or_else(|_| "system".into());
    ui_language_is_english(&language, system_ui_language())
}

fn localize_window_titles(app: &tauri::AppHandle, language: &str) {
    let en = ui_language_is_english(language, system_ui_language());
    for (label, cn, english) in [
        ("secommand", "SECOMMAND 编辑器", "SECOMMAND Editor"),
        ("secmd-docs", "SECOMMAND 文档", "SECOMMAND Documentation"),
        ("plugin-preview", "SEPLUG 模拟加载", "SEPLUG Simulated Preview"),
    ] { if let Some(window)=app.get_webview_window(label) { let _=window.set_title(if en {english} else {cn}); } }
}

fn apply_window_top(window: &tauri::Window, enabled: bool) -> Result<(), String> {
    window.set_always_on_top(enabled).map_err(|e| e.to_string())?;
    #[cfg(windows)]
    {
        use windows_sys::Win32::UI::WindowsAndMessaging::{
            SetWindowPos, HWND_TOPMOST, HWND_NOTOPMOST, SWP_NOMOVE, SWP_NOSIZE, SWP_NOACTIVATE,
        };
        // Tao skips an unchanged value in its cached window flags. Explicitly
        // restore the OS z-order too, including true -> true at startup/show.
        let hwnd = tauri_window_handle(window)?;
        if unsafe { SetWindowPos(hwnd, if enabled { HWND_TOPMOST } else { HWND_NOTOPMOST },
            0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE) } == 0 {
            return Err(format!("恢复窗口置顶状态失败：{}", std::io::Error::last_os_error()));
        }
    }
    Ok(())
}

#[tauri::command]
fn set_window_top(window: tauri::Window, enabled: bool, state: tauri::State<'_, AppState>) -> Result<(), String> {
    apply_window_top(&window, enabled)?;
    if window.label() == "main" { state.main_always_on_top.store(enabled, Ordering::Relaxed); }
    Ok(())
}

#[tauri::command]
fn hide_window(window: tauri::Window) -> Result<(), String> {
    window.hide().map_err(|e| e.to_string())
}

#[tauri::command]
fn show_window(window: tauri::Window, state: tauri::State<'_, AppState>) -> Result<(), String> {
    if matches!(window.label(), "secommand" | "secmd-docs" | "plugin-preview") { require_connection(&state.ipc)?; }
    window.show().map_err(|e| e.to_string())?;
    if window.label() == "main" {
        apply_window_top(&window, state.main_always_on_top.load(Ordering::Relaxed))?;
    }
    Ok(())
}

// The keyboard worker queues one native transition per physical release. No
// WebView visibility query or JS event handler participates in showing/hiding.
#[cfg(windows)]
fn request_menu_toggle(app: &tauri::AppHandle) {
    let handle = app.clone();
    let _ = app.run_on_main_thread(move || {
        let Some(main) = handle.get_webview_window("main") else { return; };
        let state = handle.state::<AppState>();
        let result = (|| -> Result<(), String> {
            if main.is_visible().map_err(|e| e.to_string())? {
                main.hide().map_err(|e| e.to_string())?;
            } else {
                main.show().map_err(|e| e.to_string())?;
                apply_window_top(&main.as_ref().window(), state.main_always_on_top.load(Ordering::Relaxed))?;
                if !state.keyboard_forwarding.load(Ordering::Relaxed) {
                    main.set_focus().map_err(|e| e.to_string())?;
                }
                let _ = main.emit("keyboard-overlay-show", ());
            }
            Ok(())
        })();
        if let Err(error) = result { let _ = handle.emit("native-hotkey-error", error); }
    });
}

#[tauri::command]
fn configure_hotkeys(config: HotkeyConfig, state: tauri::State<'_, AppState>) {
    *state.hotkeys.lock() = config;
}

#[tauri::command]
fn set_hotkey_capture(active: bool, state: tauri::State<'_, AppState>) {
    state.hotkey_capture.store(active, Ordering::Relaxed);
}

#[tauri::command]
fn open_secommand_window(app: tauri::AppHandle, state: tauri::State<'_, AppState>) -> Result<(), String> {
    require_connection(&state.ipc)?;
    let window = app
        .get_webview_window("secommand")
        .ok_or("SECOMMAND 窗口未初始化")?;
    window.show().map_err(|e| e.to_string())?;
    window.set_focus().map_err(|e| e.to_string())?;
    window
        .emit("secommand-opened", ())
        .map_err(|e| e.to_string())
}

#[tauri::command]
fn open_aux_window(app: tauri::AppHandle, state: tauri::State<'_, AppState>, kind: String, payload: Value) -> Result<(), String> {
    require_connection(&state.ipc)?;
    let label = match kind.as_str() { "docs" => "secmd-docs", "preview" => "plugin-preview", _ => return Err("unknown_aux_window".into()) };
    if kind != "preview" && serde_json::to_vec(&payload).map_err(|e| e.to_string())?.len() > 20 * 1024 * 1024 { return Err("aux_payload_too_large".into()); }
    state.auxiliary.lock().insert(label.into(), payload);
    let window=app.get_webview_window(label).ok_or("aux_window_unavailable")?;
    window.show().map_err(|e|e.to_string())?;
    window.set_focus().map_err(|e|e.to_string())?;
    window.emit("aux-payload-updated", ()).map_err(|e|e.to_string())
}

#[tauri::command]
fn get_aux_payload(window: tauri::Window, state: tauri::State<'_, AppState>) -> Result<Value, String> {
    require_connection(&state.ipc)?;
    if !matches!(window.label(), "secmd-docs" | "plugin-preview") { return Err("aux_window_only".into()); }
    Ok(state.auxiliary.lock().get(window.label()).cloned().unwrap_or(json!({})))
}

fn plugin_cipher() -> Aes256Gcm {
    let key=Sha256::digest(b"SEMOD-V5-SEPLUG-AUTHENTICATED-SOURCE-20261009");
    Aes256Gcm::new_from_slice(&key).expect("SHA256 is 32 bytes")
}

fn seal_plugin_source(source: &[u8]) -> Result<Vec<u8>, String> {
    let mut nonce=[0u8;12];rand::thread_rng().fill_bytes(&mut nonce);
    let encrypted=plugin_cipher().encrypt(Nonce::from_slice(&nonce),Payload{msg:source,aad:b"SEPLUG-SOURCE-V1"}).map_err(|_|"source_encryption_failed")?;
    let mut bytes=b"SEPLUG-AESGCM1\0".to_vec();bytes.extend(nonce);bytes.extend(encrypted);Ok(bytes)
}

fn unseal_plugin_source(bytes: &[u8]) -> Result<Vec<u8>, String> {
    let header=b"SEPLUG-AESGCM1\0";
    if !bytes.starts_with(header) || bytes.len()<header.len()+12+16 {return Err("protected_source_invalid".into());}
    let start=header.len();
    plugin_cipher().decrypt(Nonce::from_slice(&bytes[start..start+12]),Payload{msg:&bytes[start+12..],aad:b"SEPLUG-SOURCE-V1"}).map_err(|_|"protected_source_authentication_failed".into())
}

#[tauri::command]
fn plugin_execution_source(protected_source: String, state: tauri::State<'_, AppState>) -> Result<String, String> {
    require_connection(&state.ipc)?;
    plugin_execution_source_impl(protected_source)
}

fn plugin_execution_source_impl(protected_source: String) -> Result<String, String> {
    let bytes=hex::decode(protected_source).map_err(|_|"protected_source_invalid")?;
    String::from_utf8(unseal_plugin_source(&bytes)?).map_err(|_|"protected_source_utf8_invalid".into())
}

#[derive(Deserialize)]
struct GameKeyboardModeRequest {
    enabled: bool,
    #[serde(default)]
    input_mode: bool,
    #[serde(default)]
    focus_game: bool,
    #[serde(default = "default_game_window_title")]
    window_title: String,
    #[serde(default = "default_game_process_name")]
    process_name: String,
}

#[derive(Deserialize)]
struct ForwardGameKeyRequest {
    key: String,
    #[serde(default)]
    key_up: bool,
    #[serde(default)]
    repeated: bool,
    #[serde(default = "default_game_window_title")]
    window_title: String,
    #[serde(default = "default_game_process_name")]
    process_name: String,
}

fn default_game_window_title() -> String {
    "EscapeTheBackrooms".into()
}

fn default_game_process_name() -> String {
    "Backrooms-Win64-Shipping.exe".into()
}

#[cfg(windows)]
fn tauri_window_handle(
    window: &tauri::Window,
) -> Result<windows_sys::Win32::Foundation::HWND, String> {
    window
        .hwnd()
        .map(|handle| handle.0 as windows_sys::Win32::Foundation::HWND)
        .map_err(|error| error.to_string())
}

#[cfg(windows)]
fn exact_game_window(
    window_title: &str,
    process_name: &str,
) -> Option<windows_sys::Win32::Foundation::HWND> {
    use std::ptr::null;
    use windows_sys::Win32::UI::WindowsAndMessaging::{
        FindWindowW, GetWindowThreadProcessId, IsWindow,
    };

    let expected_pid = find_game_process(process_name).ok()?;
    let title = window_title
        .encode_utf16()
        .chain(std::iter::once(0))
        .collect::<Vec<u16>>();
    let hwnd = unsafe { FindWindowW(null(), title.as_ptr()) };
    if hwnd.is_null() || unsafe { IsWindow(hwnd) } == 0 {
        return None;
    }
    let mut window_pid = 0u32;
    unsafe { GetWindowThreadProcessId(hwnd, &mut window_pid) };
    (window_pid == expected_pid).then_some(hwnd)
}

#[cfg(windows)]
fn set_window_no_activate(window: &tauri::Window, enabled: bool) -> Result<(), String> {
    use std::ptr::null_mut;
    use windows_sys::Win32::UI::WindowsAndMessaging::{
        GetWindowLongPtrW, SetWindowLongPtrW, SetWindowPos, GWL_EXSTYLE, SWP_NOACTIVATE,
        SWP_NOMOVE, SWP_NOSIZE, SWP_NOZORDER, WS_EX_NOACTIVATE,
    };

    let hwnd = tauri_window_handle(window)?;
    unsafe {
        let style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        let updated = if enabled {
            style | WS_EX_NOACTIVATE as isize
        } else {
            style & !(WS_EX_NOACTIVATE as isize)
        };
        if updated != style {
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, updated);
            if SetWindowPos(
                hwnd,
                null_mut(),
                0,
                0,
                0,
                0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE,
            ) == 0
            {
                return Err(format!(
                    "无法切换游戏键盘焦点模式: {}",
                    std::io::Error::last_os_error()
                ));
            }
        }
    }
    Ok(())
}

#[cfg(windows)]
fn activate_game_window(hwnd: windows_sys::Win32::Foundation::HWND) -> bool {
    use windows_sys::Win32::UI::Input::KeyboardAndMouse::SetFocus;
    use windows_sys::Win32::UI::WindowsAndMessaging::{
        BringWindowToTop, SetForegroundWindow, ShowWindow, SW_RESTORE,
    };

    unsafe {
        ShowWindow(hwnd, SW_RESTORE);
        BringWindowToTop(hwnd);
        let foreground = SetForegroundWindow(hwnd) != 0;
        SetFocus(hwnd);
        foreground
    }
}

#[tauri::command]
fn set_game_keyboard_forwarding(
    request: GameKeyboardModeRequest,
    window: tauri::Window,
    state: tauri::State<'_, AppState>,
) -> Result<Value, String> {
    state
        .keyboard_forwarding
        .store(request.enabled, Ordering::Relaxed);
    #[cfg(windows)]
    {
        let target = if request.enabled {
            exact_game_window(&request.window_title, &request.process_name)
        } else {
            None
        };
        let game_mode = request.enabled && !request.input_mode && target.is_some();
        set_window_no_activate(&window, game_mode)?;
        let focused = if game_mode && request.focus_game {
            activate_game_window(target.expect("target checked above"))
        } else {
            false
        };
        return Ok(
            json!({"target_available": target.is_some(), "game_mode": game_mode, "focused": focused}),
        );
    }
    #[cfg(not(windows))]
    {
        let _ = (request, window);
        Ok(json!({"target_available": false, "game_mode": false, "focused": false}))
    }
}

#[tauri::command]
fn forward_game_key(
    request: ForwardGameKeyRequest,
    window: tauri::Window,
    state: tauri::State<'_, AppState>,
) -> Result<bool, String> {
    if !state.keyboard_forwarding.load(Ordering::Relaxed) {
        return Ok(false);
    }
    #[cfg(windows)]
    {
        use std::mem::size_of;
        use windows_sys::Win32::UI::Input::KeyboardAndMouse::{
            MapVirtualKeyW, SendInput, INPUT, INPUT_0, INPUT_KEYBOARD, KEYBDINPUT,
            KEYEVENTF_EXTENDEDKEY, KEYEVENTF_KEYUP, KEYEVENTF_SCANCODE, MAPVK_VK_TO_VSC_EX,
        };

        let Some(vk) = virtual_key_code(&request.key) else {
            return Ok(false);
        };
        // This physical key belongs to the native menu toggle. Forwarding a
        // synthetic copy can change focus/key state before its release arrives.
        if virtual_key_code(&state.hotkeys.lock().open_menu) == Some(vk) { return Ok(true); }
        let Some(game) = exact_game_window(&request.window_title, &request.process_name) else {
            let _ = set_window_no_activate(&window, false);
            return Ok(false);
        };
        set_window_no_activate(&window, true)?;
        if !activate_game_window(game) {
            return Ok(false);
        }
        let mapped = unsafe { MapVirtualKeyW(vk as u32, MAPVK_VK_TO_VSC_EX) };
        let mut flags = KEYEVENTF_SCANCODE;
        if mapped & 0xff00 != 0 {
            flags |= KEYEVENTF_EXTENDEDKEY;
        }
        if request.key_up {
            flags |= KEYEVENTF_KEYUP;
        }
        let input = INPUT {
            r#type: INPUT_KEYBOARD,
            Anonymous: INPUT_0 {
                ki: KEYBDINPUT {
                    wVk: 0,
                    wScan: (mapped & 0xff) as u16,
                    dwFlags: flags,
                    time: 0,
                    dwExtraInfo: 0x53454d4f4435,
                },
            },
        };
        let sent = unsafe { SendInput(1, &input, size_of::<INPUT>() as i32) } == 1;
        let _ = request.repeated;
        return Ok(sent);
    }
    #[cfg(not(windows))]
    {
        let _ = (request, window);
        Ok(false)
    }
}

#[cfg(windows)]
fn game_client_origin(window_title: &str, process_name: &str) -> Option<(i32, i32)> {
    use windows_sys::Win32::Foundation::{POINT, RECT};
    use windows_sys::Win32::Graphics::Gdi::ClientToScreen;
    use windows_sys::Win32::UI::WindowsAndMessaging::GetClientRect;

    let hwnd = exact_game_window(window_title, process_name)?;
    let mut rect: RECT = unsafe { std::mem::zeroed() };
    let mut origin: POINT = unsafe { std::mem::zeroed() };
    unsafe {
        if GetClientRect(hwnd, &mut rect) == 0 || ClientToScreen(hwnd, &mut origin) == 0 {
            return None;
        }
    }
    Some((origin.x, origin.y))
}

#[tauri::command]
fn update_actor_card_window(
    app: tauri::AppHandle,
    visible: bool,
    data: Value,
) -> Result<(), String> {
    let window = app
        .get_webview_window("actor-card")
        .ok_or("Actor 卡片窗口未初始化")?;
    if !visible {
        return window.hide().map_err(|error| error.to_string());
    }
    #[cfg(windows)]
    if let Some((left, top)) =
        game_client_origin(&default_game_window_title(), &default_game_process_name())
    {
        window
            .set_position(tauri::PhysicalPosition::new(left + 24, top + 72))
            .map_err(|error| error.to_string())?;
    }
    window
        .emit("actor-card-update", data)
        .map_err(|error| error.to_string())?;
    window.show().map_err(|error| error.to_string())
}

#[cfg(windows)]
fn virtual_key_code(value: &str) -> Option<i32> {
    let key = value.trim().to_ascii_uppercase();
    if key.len() == 1 {
        let byte = key.as_bytes()[0];
        if byte.is_ascii_alphanumeric() {
            return Some(byte as i32);
        }
    }
    if let Some(number) = key
        .strip_prefix('F')
        .and_then(|value| value.parse::<i32>().ok())
    {
        if (1..=24).contains(&number) {
            return Some(0x70 + number - 1);
        }
    }
    if let Some(number) = key
        .strip_prefix("NUM")
        .and_then(|value| value.parse::<i32>().ok())
    {
        if (0..=9).contains(&number) {
            return Some(0x60 + number);
        }
    }
    Some(match key.as_str() {
        "BACKSPACE" => 0x08,
        "TAB" => 0x09,
        "ENTER" => 0x0D,
        "SHIFT" => 0x10,
        "CONTROL" | "CTRL" => 0x11,
        "ALT" => 0x12,
        "PAUSE" => 0x13,
        "CAPSLOCK" => 0x14,
        "ESCAPE" => 0x1B,
        "SPACE" | "SPACEBAR" => 0x20,
        "PAGEUP" => 0x21,
        "PAGEDOWN" => 0x22,
        "END" => 0x23,
        "HOME" => 0x24,
        "LEFT" => 0x25,
        "UP" => 0x26,
        "RIGHT" => 0x27,
        "DOWN" => 0x28,
        "PRINTSCREEN" => 0x2C,
        "INSERT" => 0x2D,
        "DELETE" => 0x2E,
        "META" | "WIN" | "WINDOWS" => 0x5B,
        "MENU" => 0x5D,
        "NUMMULTIPLY" => 0x6A,
        "NUMADD" => 0x6B,
        "NUMSUBTRACT" | "SUBTRACT" => 0x6D,
        "NUMDECIMAL" => 0x6E,
        "NUMDIVIDE" => 0x6F,
        "NUMLOCK" => 0x90,
        "SCROLLLOCK" => 0x91,
        ";" => 0xBA,
        "=" => 0xBB,
        "," => 0xBC,
        "-" => 0xBD,
        "." => 0xBE,
        "/" => 0xBF,
        "`" => 0xC0,
        "[" => 0xDB,
        "\\" => 0xDC,
        "]" => 0xDD,
        "'" => 0xDE,
        _ => return None,
    })
}

#[cfg(windows)]
fn start_global_hotkey_listener(app: tauri::AppHandle) {
    use std::time::Duration;
    use windows_sys::Win32::UI::Input::KeyboardAndMouse::GetAsyncKeyState;

    let (hotkeys, capture, ipc) = {
        let state = app.state::<AppState>();
        (
            state.hotkeys.clone(),
            state.hotkey_capture.clone(),
            state.ipc.clone(),
        )
    };
    let (cleanup_sender, cleanup_receiver) = std::sync::mpsc::sync_channel(1);
    let cleanup_app = app.clone();
    std::thread::spawn(move || {
        while cleanup_receiver.recv().is_ok() {
            let result = {
                let mut client = ipc.lock();
                if !client.state().connected { continue; }
                client.request("native.hotkey.destroy_all_entities", json!({}))
            };
            if let Err(error) = result {
                let _ = cleanup_app.emit("native-hotkey-error", error.to_string());
            }
        }
    });
    std::thread::spawn(move || {
        use std::time::Instant;
        let key_events = keyboard_events::listen(capture.clone());
        let mut release_edges = hotkey_edges::ReleaseEdges::default();
        let mut seed_edges = true;
        let mut previous_config: Option<HotkeyConfig> = None;
        let mut fly_was_down = false;
        let mut last_fly_emit = Instant::now() - Duration::from_secs(1);
        loop {
            let config = hotkeys.lock().clone();
            if previous_config.as_ref() != Some(&config) {
                release_edges.reset();
                seed_edges = true;
                previous_config = Some(config.clone());
            }
            if capture.load(Ordering::Relaxed) {
                if fly_was_down {
                    let _ = app.emit("hotkey-event", json!({"kind": "fly", "enabled": false}));
                    fly_was_down = false;
                }
                release_edges.reset();
                seed_edges = true;
                if let Some(events) = &key_events { events.try_iter().for_each(drop); }
                std::thread::sleep(Duration::from_millis(16));
                continue;
            }

            let open_vk = virtual_key_code(&config.open_menu);
            let destroy_vk = virtual_key_code(&config.destroy_actor);
            let fly_vk = virtual_key_code(&config.fly);
            let destroy_all_vk = virtual_key_code(&config.destroy_all_entities);
            let mut relevant = HashSet::new();
            for vk in [open_vk, destroy_vk, fly_vk, destroy_all_vk]
                .into_iter()
                .flatten()
            {
                relevant.insert(vk);
            }
            for binding in &config.custom {
                if let Some(vk) = virtual_key_code(&binding.key) {
                    relevant.insert(vk);
                }
            }
            let mut down = HashMap::new();
            for vk in relevant {
                let pressed = unsafe { (GetAsyncKeyState(vk) as u16 & 0x8000) != 0 };
                down.insert(vk, pressed);
            }
            let released = if let Some(events) = &key_events {
                let mut released = Vec::new();
                if seed_edges {
                    release_edges.sample(&down);
                    events.try_iter().for_each(drop);
                    seed_edges = false;
                } else {
                    for edge in events.try_iter() {
                        if edge.captured {
                            release_edges.suppress(edge.key, edge.pressed);
                        } else if down.contains_key(&edge.key) && release_edges.observe(edge.key, edge.pressed) {
                            released.push(edge.key);
                        }
                    }
                }
                released
            } else {
                release_edges.sample(&down).into_iter().collect()
            };

            for &key in &released {
                if open_vk == Some(key) {
                    request_menu_toggle(&app);
                }
                if destroy_vk == Some(key) {
                    let _ = app.emit("hotkey-event", json!({"kind": "destroy_actor"}));
                }
                if destroy_all_vk == Some(key) {
                    // Send on Rust's worker even when the WebView is hidden. The
                    // keyboard listener never waits for the serialized pipe lane.
                    let _ = cleanup_sender.try_send(());
                }
            }
            let fly_down = fly_vk.is_some_and(|key| *down.get(&key).unwrap_or(&false));
            if fly_down != fly_was_down
                // Match the Python watcher cadence and avoid flooding the
                // serialized IPC lane while a key is held.  The DLL keeps a
                // short lease, so 70 ms still provides responsive movement
                // and leaves enough headroom for the game thread.
                || (fly_down && last_fly_emit.elapsed() >= Duration::from_millis(70))
            {
                let _ = app.emit("hotkey-event", json!({"kind": "fly", "enabled": fly_down}));
                last_fly_emit = Instant::now();
                fly_was_down = fly_down;
            }

            let reserved: HashSet<i32> = [open_vk, destroy_vk, fly_vk, destroy_all_vk]
                .into_iter()
                .flatten()
                .collect();
            let mut assigned = HashSet::new();
            for binding in &config.custom {
                let Some(vk) = virtual_key_code(&binding.key) else {
                    continue;
                };
                if binding.feature_id.is_empty() || reserved.contains(&vk) || !assigned.insert(vk) {
                    continue;
                }
                for &key in &released {
                    if vk == key {
                        let _ = app.emit(
                            "hotkey-event",
                            json!({"kind": "custom", "feature_id": binding.feature_id}),
                        );
                    }
                }
            }
            std::thread::sleep(Duration::from_millis(16));
        }
    });
}

#[cfg(not(windows))]
fn start_global_hotkey_listener(_app: tauri::AppHandle) {}

#[cfg(windows)]
fn find_game_process(process_name: &str) -> Result<u32, String> {
    use std::mem::size_of;
    use windows_sys::Win32::System::Diagnostics::ToolHelp::{
        CreateToolhelp32Snapshot, Process32FirstW, Process32NextW, PROCESSENTRY32W,
        TH32CS_SNAPPROCESS,
    };
    unsafe {
        let snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot as isize) == (windows_sys::Win32::Foundation::INVALID_HANDLE_VALUE as isize) {
            return Err("无法枚举进程".into());
        }
        let mut entry = PROCESSENTRY32W {
            dwSize: size_of::<PROCESSENTRY32W>() as u32,
            ..std::mem::zeroed()
        };
        let mut found = 0u32;
        if Process32FirstW(snapshot, &mut entry) != 0 {
            loop {
                let length = entry
                    .szExeFile
                    .iter()
                    .position(|c| *c == 0)
                    .unwrap_or(entry.szExeFile.len());
                let name = String::from_utf16_lossy(&entry.szExeFile[..length]);
                if name.eq_ignore_ascii_case(process_name) {
                    found = entry.th32ProcessID;
                    break;
                }
                if Process32NextW(snapshot, &mut entry) == 0 {
                    break;
                }
            }
        }
        windows_sys::Win32::Foundation::CloseHandle(snapshot as _);
        if found == 0 {
            Err(format!("未找到 {process_name}"))
        } else {
            Ok(found)
        }
    }
}

#[cfg(not(windows))]
fn find_game_process(_process_name: &str) -> Result<u32, String> {
    Err("仅支持 Windows 游戏注入".into())
}

#[cfg(windows)]
#[derive(Clone)]
struct ProcessModule {
    name: String,
    path: PathBuf,
    base: usize,
    size: usize,
}

#[cfg(windows)]
fn process_modules(process_id: u32) -> Result<Vec<ProcessModule>, String> {
    use std::mem::size_of;
    use windows_sys::Win32::Foundation::{CloseHandle, INVALID_HANDLE_VALUE};
    use windows_sys::Win32::System::Diagnostics::ToolHelp::{
        CreateToolhelp32Snapshot, Module32FirstW, Module32NextW, MODULEENTRY32W, TH32CS_SNAPMODULE,
        TH32CS_SNAPMODULE32,
    };

    unsafe {
        let snapshot =
            CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, process_id);
        if snapshot as isize == INVALID_HANDLE_VALUE as isize {
            return Err(format!(
                "无法枚举 PID {process_id} 的模块: {}",
                std::io::Error::last_os_error()
            ));
        }
        let mut modules = Vec::new();
        let mut entry = MODULEENTRY32W {
            dwSize: size_of::<MODULEENTRY32W>() as u32,
            ..std::mem::zeroed()
        };
        if Module32FirstW(snapshot, &mut entry) != 0 {
            loop {
                let name_len = entry
                    .szModule
                    .iter()
                    .position(|value| *value == 0)
                    .unwrap_or(entry.szModule.len());
                let path_len = entry
                    .szExePath
                    .iter()
                    .position(|value| *value == 0)
                    .unwrap_or(entry.szExePath.len());
                modules.push(ProcessModule {
                    name: String::from_utf16_lossy(&entry.szModule[..name_len]),
                    path: PathBuf::from(String::from_utf16_lossy(&entry.szExePath[..path_len])),
                    base: entry.modBaseAddr as usize,
                    size: entry.modBaseSize as usize,
                });
                if Module32NextW(snapshot, &mut entry) == 0 {
                    break;
                }
            }
        }
        CloseHandle(snapshot);
        Ok(modules)
    }
}

#[cfg(windows)]
fn loaded_module(
    process_id: u32,
    dll_path: &std::path::Path,
) -> Result<Option<ProcessModule>, String> {
    let target_name = dll_path
        .file_name()
        .and_then(|value| value.to_str())
        .unwrap_or_default();
    let target_path = dll_path
        .canonicalize()
        .unwrap_or_else(|_| dll_path.to_path_buf());
    Ok(process_modules(process_id)?.into_iter().find(|module| {
        module.name.eq_ignore_ascii_case(target_name)
            || module
                .path
                .to_string_lossy()
                .eq_ignore_ascii_case(&target_path.to_string_lossy())
    }))
}

#[cfg(windows)]
fn inject_library(process_id: u32, dll_path: &str) -> Result<bool, String> {
    use std::ffi::c_void;
    use std::ptr::{null, null_mut};
    use windows_sys::Win32::Foundation::{CloseHandle, WAIT_OBJECT_0};
    use windows_sys::Win32::System::Diagnostics::Debug::WriteProcessMemory;
    use windows_sys::Win32::System::LibraryLoader::{GetModuleHandleW, GetProcAddress};
    use windows_sys::Win32::System::Memory::{
        VirtualAllocEx, VirtualFreeEx, MEM_COMMIT, MEM_RELEASE, MEM_RESERVE, PAGE_READWRITE,
    };
    use windows_sys::Win32::System::Threading::{
        CreateRemoteThread, GetExitCodeThread, OpenProcess, WaitForSingleObject,
        PROCESS_CREATE_THREAD, PROCESS_QUERY_INFORMATION, PROCESS_VM_OPERATION, PROCESS_VM_READ,
        PROCESS_VM_WRITE,
    };
    if std::mem::size_of::<usize>() != 8 {
        return Err("Escape the Backrooms 为 x64，请使用 x64 版本的 SEMOD免费版".into());
    }
    let path = std::path::Path::new(dll_path)
        .canonicalize()
        .map_err(|e| e.to_string())?;
    if loaded_module(process_id, &path)?.is_some() {
        return Ok(false);
    }
    let mut wide_path: Vec<u16> = path.as_os_str().to_string_lossy().encode_utf16().collect();
    wide_path.push(0);
    unsafe {
        let process = OpenProcess(
            PROCESS_CREATE_THREAD
                | PROCESS_QUERY_INFORMATION
                | PROCESS_VM_OPERATION
                | PROCESS_VM_WRITE
                | PROCESS_VM_READ,
            0,
            process_id,
        );
        if process.is_null() {
            return Err(format!(
                "OpenProcess 失败: {}",
                std::io::Error::last_os_error()
            ));
        }
        let remote = VirtualAllocEx(
            process as _,
            null(),
            (wide_path.len() * 2) as usize,
            MEM_COMMIT | MEM_RESERVE,
            PAGE_READWRITE,
        );
        if remote.is_null() {
            CloseHandle(process);
            return Err(format!(
                "VirtualAllocEx 失败: {}",
                std::io::Error::last_os_error()
            ));
        }

        let result = (|| -> Result<bool, String> {
            let mut written = 0usize;
            let byte_len = wide_path.len() * std::mem::size_of::<u16>();
            if WriteProcessMemory(
                process,
                remote,
                wide_path.as_ptr() as _,
                byte_len,
                &mut written,
            ) == 0
                || written != byte_len
            {
                return Err(format!(
                    "WriteProcessMemory 失败: {}",
                    std::io::Error::last_os_error()
                ));
            }

            let kernel = GetModuleHandleW(wide("kernel32.dll").as_ptr());
            if kernel.is_null() {
                return Err("无法解析本地 kernel32.dll".into());
            }
            let load_library = GetProcAddress(kernel, b"LoadLibraryW\0".as_ptr());
            let local_proc = load_library
                .map(|function| function as *const () as usize)
                .ok_or_else(|| "无法解析本地 LoadLibraryW".to_string())?;

            // LoadLibraryW is a forwarded export on current Windows versions.
            // Resolve the module that owns the returned address and carry only
            // its RVA into the game process; local absolute addresses are not
            // assumed to be valid remotely.
            let local_owner = process_modules(std::process::id())?
                .into_iter()
                .find(|module| local_proc >= module.base && local_proc < module.base + module.size)
                .ok_or_else(|| "无法确定 LoadLibraryW 所属系统模块".to_string())?;
            let remote_owner = process_modules(process_id)?
                .into_iter()
                .find(|module| module.name.eq_ignore_ascii_case(&local_owner.name))
                .ok_or_else(|| format!("游戏进程缺少系统模块 {}", local_owner.name))?;
            let remote_proc = remote_owner.base + (local_proc - local_owner.base);
            let start: Option<unsafe extern "system" fn(*mut c_void) -> u32> =
                Some(std::mem::transmute(remote_proc));
            let thread = CreateRemoteThread(process, null(), 0, start, remote, 0, null_mut());
            if thread.is_null() {
                return Err(format!(
                    "CreateRemoteThread 失败: {}",
                    std::io::Error::last_os_error()
                ));
            }
            let wait = WaitForSingleObject(thread, 8_000);
            if wait != WAIT_OBJECT_0 {
                CloseHandle(thread);
                return Err("等待 DLL 加载超时".into());
            }
            let mut exit_code = 0u32;
            let exit_ok = GetExitCodeThread(thread, &mut exit_code);
            CloseHandle(thread);
            if exit_ok == 0 {
                return Err(format!(
                    "GetExitCodeThread 失败: {}",
                    std::io::Error::last_os_error()
                ));
            }

            // GetExitCodeThread truncates a 64-bit HMODULE to DWORD. Module
            // enumeration is the authoritative success check.
            for _ in 0..30 {
                if loaded_module(process_id, &path)?.is_some() {
                    return Ok(true);
                }
                std::thread::sleep(std::time::Duration::from_millis(50));
            }
            if exit_code == 0 {
                Err("远程 LoadLibraryW 返回空值；请检查 DLL 架构和运行库依赖".into())
            } else {
                Err("LoadLibraryW 已返回，但游戏模块列表中未找到 SEMOD4.dll".into())
            }
        })();

        VirtualFreeEx(process, remote, 0, MEM_RELEASE);
        CloseHandle(process);
        result
    }
}

#[cfg(not(windows))]
fn inject_library(_process_id: u32, _dll_path: &str) -> Result<bool, String> {
    Err("仅支持 Windows 游戏注入".into())
}

#[derive(Deserialize)]
struct InjectRequest {
    #[serde(default = "default_process_name")]
    process_name: String,
    #[serde(default)]
    dll_path: String,
}
fn default_process_name() -> String {
    "Backrooms-Win64-Shipping.exe".into()
}

fn resolve_dll_path(app: &tauri::AppHandle, requested: &str) -> Result<PathBuf, String> {
    if !requested.trim().is_empty() {
        let requested_path = PathBuf::from(requested.trim());
        return requested_path
            .canonicalize()
            .map_err(|_| format!("找不到 DLL：{}", requested_path.display()));
    }
    let mut candidates = Vec::new();
    if let Ok(resource_dir) = app.path().resource_dir() {
        candidates.push(resource_dir.join("SEMOD4.dll"));
        candidates.push(resource_dir.join("_up_").join("SEMOD4.dll"));
    }
    if let Ok(executable) = std::env::current_exe() {
        if let Some(parent) = executable.parent() {
            candidates.push(parent.join("SEMOD4.dll"));
            candidates.push(parent.join("resources").join("SEMOD4.dll"));
        }
    }
    if let Ok(current) = std::env::current_dir() {
        candidates.push(current.join("SEMOD4.dll"));
        candidates.push(
            current
                .join("dll")
                .join("x64")
                .join("Release")
                .join("SEMOD4.dll"),
        );
        candidates.push(
            current
                .join("dll")
                .join("SEMOD4")
                .join("x64")
                .join("Release")
                .join("SEMOD4.dll"),
        );
    }
    candidates
        .into_iter()
        .find(|candidate| candidate.is_file())
        .and_then(|candidate| candidate.canonicalize().ok())
        .ok_or_else(|| "程序目录未找到 SEMOD4.dll".into())
}

#[tauri::command]
fn inject_dll(
    request: InjectRequest,
    app: tauri::AppHandle,
    state: tauri::State<'_, AppState>,
) -> Result<String, String> {
    if state.ipc.lock().connect().is_ok() {
        return Err("SEMOD免费版 DLL 已连接，跳过重复注入".into());
    }
    let dll = resolve_dll_path(&app, &request.dll_path)?;
    verify_release_dll(&dll)?;
    let pid = find_game_process(&request.process_name)?;
    let injected = inject_library(pid, &dll.to_string_lossy())?;
    if injected {
        Ok(format!(
            "SEMOD4.dll 已加载到 {} (PID {pid})",
            request.process_name
        ))
    } else {
        Ok(format!(
            "SEMOD4.dll 已存在于 {} (PID {pid})，未重复注入",
            request.process_name
        ))
    }
}

#[tauri::command]
fn close_window(window: tauri::Window) -> Result<(), String> {
    window.close().map_err(|e| e.to_string())
}

#[derive(Clone, Deserialize)]
struct PluginInspectRequest {
    path: String,
    #[serde(default)]
    password: String,
}

#[tauri::command]
fn inspect_plugin(request: PluginInspectRequest, state: tauri::State<'_, AppState>) -> Result<Value, String> {
    require_connection(&state.ipc)?;
    inspect_plugin_impl(request)
}

// No fixed content-size ceiling for locally edited/loaded plugins. Read actual
// bytes incrementally: never preallocate from an untrusted ZIP size field.
// CRC/decryption remain enforced by ZipFile, and allocation failures propagate.
fn read_plugin_entry(reader: &mut impl std::io::Read, declared_size: u64) -> Result<Vec<u8>, String> {
    let mut data = Vec::new();
    let mut chunk = [0u8; 64 * 1024];
    loop {
        let count = reader.read(&mut chunk).map_err(|error| error.to_string())?;
        if count == 0 { break; }
        if count as u64 > declared_size.saturating_sub(data.len() as u64) {
            return Err("SEPLUG ZIP 条目长度不一致".into());
        }
        data.try_reserve(count).map_err(|_| "SEPLUG 内容超出当前系统可用内存".to_string())?;
        data.extend_from_slice(&chunk[..count]);
    }
    if data.len() as u64 != declared_size { return Err("SEPLUG ZIP 条目长度不一致".into()); }
    Ok(data)
}

#[cfg(test)]
mod plugin_size_tests {
    use super::*;

    #[test]
    fn large_source_layout_and_manifest_survive_real_seplug_roundtrip() {
        let path = std::env::temp_dir().join(format!("semod-large-{}.seplug", Uuid::new_v4()));
        let source = format!("/*{}*/\nlet count:int=1;", "x".repeat(16*1024*1024+1));
        let ui = json!({"rows":[{"controls":[{"type":"list","items":vec!["x".repeat(3000);1100]}]}]});
        let manifest = json!({"schema":1,"plugin_id":"large_fixture","name":"Large fixture",
            "description":"x".repeat(300*1024),"source_file":"main.secmd","ui_file":"ui.json"});
        assert!(serde_json::to_vec(&ui).unwrap().len() > 2*1024*1024);
        build_plugin_impl(PluginBuildRequest{path:path.to_string_lossy().into_owned(),manifest:manifest.clone(),
            source:source.clone(),ui:ui.clone(),password:"fixture-password".into(),unreadable:false}).unwrap();
        assert_eq!(inspect_plugin_impl(PluginInspectRequest{path:path.to_string_lossy().into_owned(),password:String::new()}).unwrap_err(),"plugin_password_required");
        let bundle=inspect_plugin_impl(PluginInspectRequest{path:path.to_string_lossy().into_owned(),password:"fixture-password".into()}).unwrap();
        assert_eq!(bundle["source"],source);
        assert_eq!(bundle["manifest"],manifest);
        assert_eq!(bundle["ui"],ui);
        fs::remove_file(path).unwrap();
    }

    #[test]
    fn protected_source_beyond_previous_hex_limit_authenticates_and_executes() {
        let source = format!("/*{}*/\nreturn 7;", "x".repeat(18*1024*1024));
        let sealed = seal_plugin_source(source.as_bytes()).unwrap();
        let hex = hex::encode(&sealed);
        assert!(hex.len() > 34*1024*1024);
        assert_eq!(plugin_execution_source_impl(hex).unwrap(),source);
        let mut tampered=sealed;
        let end=tampered.len()-1;tampered[end]^=1;
        assert!(plugin_execution_source_impl(hex::encode(tampered)).unwrap_err().contains("authentication_failed"));
    }

    #[test]
    fn archive_reader_checks_sizes_without_preallocating_from_untrusted_headers() {
        use std::io::Cursor;
        assert_eq!(read_plugin_entry(&mut Cursor::new(b"abc"),3).unwrap(),b"abc");
        assert_eq!(read_plugin_entry(&mut Cursor::new(b""),0).unwrap(),b"");
        for size in [0,2,4,u64::MAX] {
            assert!(read_plugin_entry(&mut Cursor::new(b"abc"),size).unwrap_err().contains("长度不一致"));
        }
        let data=vec![7u8;192*1024+3];
        assert_eq!(read_plugin_entry(&mut Cursor::new(&data),data.len() as u64).unwrap(),data);
        assert!(read_plugin_entry(&mut Cursor::new(&data),data.len() as u64-1).is_err());
    }

    #[test]
    fn archive_reader_propagates_read_errors() {
        struct Broken;
        impl std::io::Read for Broken {
            fn read(&mut self,_:&mut [u8])->std::io::Result<usize>{Err(std::io::Error::other("fixture read failure"))}
        }
        assert_eq!(read_plugin_entry(&mut Broken,1).unwrap_err(),"fixture read failure");
    }

    #[test]
    fn plugin_reader_still_rejects_crc_tampering_and_zip_traversal() {
        use std::io::Write;
        let path=std::env::temp_dir().join(format!("semod-zip-validation-{}.seplug",Uuid::new_v4()));
        let mut archive=zip::ZipWriter::new(fs::File::create(&path).unwrap());
        let options=zip::write::SimpleFileOptions::default().compression_method(zip::CompressionMethod::Stored);
        for (name,contents) in [("manifest.json",r#"{"schema":1,"plugin_id":"zip_fixture","name":"ZIP"}"#),("main.secmd","return 1;"),("ui.json",r#"{"rows":[]}"#)] {
            archive.start_file(name,options).unwrap();archive.write_all(contents.as_bytes()).unwrap();
        }
        archive.finish().unwrap();
        let start={let mut archive=ZipArchive::new(fs::File::open(&path).unwrap()).unwrap();let start=archive.by_name("main.secmd").unwrap().data_start();start};
        let mut bytes=fs::read(&path).unwrap();bytes[start as usize]^=1;fs::write(&path,bytes).unwrap();
        assert!(inspect_plugin_impl(PluginInspectRequest{path:path.to_string_lossy().into_owned(),password:String::new()}).is_err());
        let mut archive=zip::ZipWriter::new(fs::File::create(&path).unwrap());
        archive.start_file("../main.secmd",options).unwrap();archive.write_all(b"return 1;").unwrap();archive.finish().unwrap();
        assert!(inspect_plugin_impl(PluginInspectRequest{path:path.to_string_lossy().into_owned(),password:String::new()}).unwrap_err().contains("不安全 ZIP 路径"));
        fs::remove_file(path).unwrap();
    }
}

fn inspect_plugin_impl(request: PluginInspectRequest) -> Result<Value, String> {
    let path = PathBuf::from(request.path.trim());
    if path
        .extension()
        .and_then(|value| value.to_str())
        .map(|value| value.eq_ignore_ascii_case("seplug"))
        != Some(true)
    {
        return Err("插件文件必须使用 .seplug 扩展名".into());
    }
    let canonical = path
        .canonicalize()
        .map_err(|error| format!("找不到插件文件：{error}"))?;
    let file = fs::File::open(&canonical).map_err(|error| error.to_string())?;
    let mut archive =
        ZipArchive::new(file).map_err(|error| format!("SEPLUG 不是有效 ZIP：{error}"))?;
    let mut encrypted = false;
    let mut names = std::collections::HashSet::new();
    for index in 0..archive.len() {
        // Read central-directory metadata without decrypting the payload.  The
        // normal by_index() path returns PASSWORD_REQUIRED before callers can
        // inspect ZipFile::encrypted(), which bypasses the UI password prompt.
        let entry = archive
            .by_index_raw(index)
            .map_err(|error| error.to_string())?;
        let name = entry.name().replace('\\', "/");
        if name.starts_with('/') || name.split('/').any(|part| part == "..") {
            return Err("SEPLUG 包含不安全 ZIP 路径".into());
        }
        if !names.insert(name) {
            return Err("SEPLUG 包含重复 ZIP 文件名".into());
        }
        if entry.encrypted() {
            encrypted = true;
        }
    }
    for required in ["manifest.json", "main.secmd", "ui.json"] {
        if !names.contains(required) {
            return Err("SEPLUG 缺少 manifest.json/main.secmd/ui.json".into());
        }
    }
    if encrypted && request.password.is_empty() {
        return Err("plugin_password_required".into());
    }
    let password = request.password.as_bytes();
    let read_entry = |archive: &mut ZipArchive<fs::File>, name: &str| -> Result<Vec<u8>, String> {
        let mut entry = if password.is_empty() {
            archive
                .by_name(name)
                .map_err(|error| format!("缺少或无法读取 {name}：{error}"))?
        } else {
            archive
                .by_name_decrypt(name, password)
                .map_err(|_| "plugin_password_invalid".to_string())?
        };
        if entry.is_dir() {
            return Err(format!("{name} 不能是目录"));
        }
        let declared_size = entry.size();
        read_plugin_entry(&mut entry, declared_size)
            .map_err(|error| format!("读取 {name} 失败：{error}"))
    };
    let manifest_raw = read_entry(&mut archive, "manifest.json")?;
    let source_raw = read_entry(&mut archive, "main.secmd")?;
    let ui_raw = read_entry(&mut archive, "ui.json")?;
    let manifest: Value = serde_json::from_slice(&manifest_raw)
        .map_err(|error| format!("manifest.json 格式错误：{error}"))?;
    let ui: Value =
        serde_json::from_slice(&ui_raw).map_err(|error| format!("ui.json 格式错误：{error}"))?;
    if manifest.get("schema").and_then(Value::as_i64) != Some(1) {
        return Err("不支持的 seplug 格式版本".into());
    }
    let name = manifest
        .get("name")
        .and_then(Value::as_str)
        .unwrap_or("")
        .trim();
    if name.is_empty() {
        return Err("插件名称不能为空".into());
    }
    let plugin_id = manifest
        .get("plugin_id")
        .and_then(Value::as_str)
        .unwrap_or("")
        .trim();
    if plugin_id.is_empty()
        || plugin_id.len() > 64
        || !plugin_id
            .bytes()
            .all(|byte| byte.is_ascii_alphanumeric() || byte == b'_' || byte == b'-')
    {
        return Err("插件 plugin_id 非法".into());
    }
    if !ui.is_object() {
        return Err("ui.json 根节点必须是对象".into());
    }
    validate_plugin_rate(&manifest)?;
    validate_plugin_ui_value(&ui)?;
    if manifest.get("source_file").and_then(Value::as_str).unwrap_or("main.secmd") != "main.secmd"
        || manifest.get("ui_file").and_then(Value::as_str).unwrap_or("ui.json") != "ui.json"
    {
        return Err("SEPLUG source_file/ui_file 必须使用固定安全路径 main.secmd/ui.json".into());
    }
    let unreadable=source_raw.starts_with(b"SEPLUG-AESGCM1\0");
    if unreadable { unseal_plugin_source(&source_raw)?; }
    let source=if unreadable {String::new()} else {String::from_utf8(source_raw.clone()).map_err(|_| "main.secmd 必须是 UTF-8 文本")?};
    Ok(json!({
        "path": canonical.to_string_lossy(),
        "manifest": manifest,
        "source": source,
        "unreadable": unreadable,
        "protected_source": if unreadable {hex::encode(source_raw)} else {String::new()},
        "ui": ui,
        "encrypted": encrypted,
    }))
}

#[derive(Deserialize)]
struct PluginBuildRequest {
    path: String,
    manifest: Value,
    source: String,
    ui: Value,
    #[serde(default)]
    password: String,
    #[serde(default)]
    unreadable: bool,
}

fn validate_plugin_rate(manifest: &Value) -> Result<(), String> {
    if let Some(rate)=manifest.get("calls_per_second") {
        if !rate.as_u64().is_some_and(|r|r<=100000) {return Err("插件 calls_per_second 应为0～100000整数".into());}
    }
    Ok(())
}

fn validate_plugin_ui_value(ui: &Value) -> Result<(), String> {
    let rows = ui.get("rows").and_then(Value::as_array).ok_or("插件 UI rows 必须是数组")?;
    if rows.len() > 128 { return Err("插件 UI 水平行数量超过 128".into()); }
    let allowed = ["text", "multiline", "label", "multiline_label", "button", "number", "list", "combo", "checkbox", "file"];
    for (row_index, row) in rows.iter().enumerate() {
        let controls = row.get("controls").and_then(Value::as_array)
            .ok_or_else(|| format!("第 {} 行 controls 必须是数组", row_index + 1))?;
        if controls.len() > 64 { return Err(format!("第 {} 行控件超过 64 个", row_index + 1)); }
        for control in controls {
            let kind = control.get("type").and_then(Value::as_str).unwrap_or("").to_ascii_lowercase();
            if !allowed.contains(&kind.as_str()) { return Err(format!("不支持的插件 UI 控件类型：{kind}")); }
            if kind == "number" && !matches!(control.get("number_type").and_then(Value::as_str).unwrap_or("float"), "int" | "float") {
                return Err("数值输入框 number_type 只能是 int/float".into());
            }
            if kind=="number" {
                for key in ["min","max","step"] {if let Some(value)=control.get(key){if !value.as_f64().is_some_and(|v|v.is_finite() && (key!="step" || v>0.0)){return Err(format!("插件数值 {key} 非法"));}}}
                if let (Some(min),Some(max))=(control["min"].as_f64(),control["max"].as_f64()){if min>max{return Err("插件数值 min 大于 max".into());}}
            }
            if kind=="checkbox" && control.get("preset").is_some_and(|v|!v.is_boolean()){return Err("checkbox preset 必须是 bool".into());}
            if kind=="file" && control.get("file_kind").is_some_and(|v|v.as_str()!=Some("audio")){return Err("插件只允许音频文件选择".into());}
            if control.get("confirm").is_some_and(|v|!v.is_string() || v.as_str().unwrap_or("").len()>4000){return Err("插件确认文本非法".into());}
            if control.get("persist").is_some_and(|v|!v.is_boolean()){return Err("插件 persist 必须是 bool".into());}
            if matches!(kind.as_str(), "list" | "combo")
                && !control.get("items").map(Value::is_array).unwrap_or(true) {
                return Err("列表/下拉选择框 items 必须是数组".into());
            }
        }
    }
    Ok(())
}

#[tauri::command]
fn build_plugin(request: PluginBuildRequest, state: tauri::State<'_, AppState>) -> Result<(), String> {
    require_connection(&state.ipc)?;
    build_plugin_impl(request)
}

fn build_plugin_impl(request: PluginBuildRequest) -> Result<(), String> {
    use std::io::Write;
    use zip::write::SimpleFileOptions;

    validate_plugin_rate(&request.manifest)?;
    let path = PathBuf::from(request.path.trim());
    if path
        .extension()
        .and_then(|value| value.to_str())
        .map(|value| value.eq_ignore_ascii_case("seplug"))
        != Some(true)
    {
        return Err("插件文件必须使用 .seplug 扩展名".into());
    }
    if !request.manifest.is_object() || !request.ui.is_object() {
        return Err("插件 manifest 和 ui 根节点必须是对象".into());
    }
    if request.manifest.get("schema").and_then(Value::as_i64) != Some(1) {
        return Err("不支持的 seplug 格式版本".into());
    }
    validate_plugin_ui_value(&request.ui)?;
    let plugin_id = request
        .manifest
        .get("plugin_id")
        .and_then(Value::as_str)
        .unwrap_or("")
        .trim();
    if plugin_id.is_empty()
        || plugin_id.len() > 64
        || !plugin_id
            .bytes()
            .all(|byte| byte.is_ascii_alphanumeric() || byte == b'_' || byte == b'-')
    {
        return Err("插件 plugin_id 非法".into());
    }
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent).map_err(|error| error.to_string())?;
    }
    let temp = path.with_extension("seplug.tmp");
    let file = fs::File::create(&temp).map_err(|error| format!("创建插件失败：{error}"))?;
    let mut archive = zip::ZipWriter::new(file);
    let base_options = SimpleFileOptions::default().compression_method(zip::CompressionMethod::Deflated);
    let entries = [
        (
            "manifest.json",
            serde_json::to_vec_pretty(&request.manifest).map_err(|error| error.to_string())?,
        ),
        ("main.secmd", if request.unreadable { seal_plugin_source(request.source.as_bytes())? } else { request.source.into_bytes() }),
        (
            "ui.json",
            serde_json::to_vec_pretty(&request.ui).map_err(|error| error.to_string())?,
        ),
    ];
    for (name, bytes) in entries {
        #[allow(deprecated)]
        let options = if request.password.is_empty() {
            base_options
        } else {
            use zip::unstable::write::FileOptionsExt;
            base_options.with_deprecated_encryption(request.password.as_bytes())
        };
        archive
            .start_file(name, options)
            .map_err(|error| format!("写入 {name} 失败：{error}"))?;
        archive
            .write_all(&bytes)
            .map_err(|error| format!("写入 {name} 失败：{error}"))?;
    }
    archive
        .finish()
        .map_err(|error| format!("完成插件压缩失败：{error}"))?;
    match fs::rename(&temp, &path) {
        Ok(()) => Ok(()),
        Err(rename_error) if cfg!(windows) => {
            fs::copy(&temp, &path).map_err(|_| format!("保存插件失败：{rename_error}"))?;
            fs::remove_file(&temp).map_err(|error| error.to_string())
        }
        Err(error) => Err(format!("保存插件失败：{error}")),
    }
}

fn managed_plugin_dir(app: &tauri::AppHandle) -> Result<PathBuf, String> {
    Ok(app.path().app_config_dir().map_err(|error| error.to_string())?.join("UserPlugins"))
}

#[tauri::command]
fn install_plugin(request: PluginInspectRequest, app: tauri::AppHandle, state: tauri::State<'_, AppState>) -> Result<Value, String> {
    require_connection(&state.ipc)?;
    install_plugin_impl(request, app)
}

fn install_plugin_impl(request: PluginInspectRequest, app: tauri::AppHandle) -> Result<Value, String> {
    let mut bundle = inspect_plugin_impl(request.clone())?;
    let plugin_id = bundle.get("manifest").and_then(|value| value.get("plugin_id"))
        .and_then(Value::as_str).ok_or("插件 plugin_id 非法")?.to_string();
    let source = PathBuf::from(bundle.get("path").and_then(Value::as_str).ok_or("插件路径无效")?);
    let managed = managed_plugin_dir(&app)?;
    fs::create_dir_all(&managed).map_err(|error| error.to_string())?;
    let target = managed.join(format!("{plugin_id}.seplug"));
    let temp = managed.join(format!(".{plugin_id}-{}.seplug.tmp", Uuid::new_v4()));
    fs::copy(&source, &temp).map_err(|error| format!("安装插件失败：{error}"))?;
    match fs::rename(&temp, &target) {
        Ok(()) => {}
        Err(rename_error) if cfg!(windows) => {
            fs::copy(&temp, &target).map_err(|_| format!("安装插件失败：{rename_error}"))?;
            fs::remove_file(&temp).map_err(|error| error.to_string())?;
        }
        Err(error) => return Err(format!("安装插件失败：{error}")),
    }
    bundle.as_object_mut().ok_or("插件数据无效")?.insert(
        "path".into(), Value::String(target.to_string_lossy().into_owned()));
    Ok(bundle)
}

#[derive(Deserialize)]
struct PluginRemoveRequest {
    plugin_id: String,
}

#[tauri::command]
fn remove_plugin(request: PluginRemoveRequest, app: tauri::AppHandle, state: tauri::State<'_, AppState>) -> Result<(), String> {
    require_connection(&state.ipc)?;
    let plugin_id = request.plugin_id.trim();
    if plugin_id.is_empty() || plugin_id.len() > 64
        || !plugin_id.bytes().all(|byte| byte.is_ascii_alphanumeric() || byte == b'_' || byte == b'-')
    {
        return Err("插件 plugin_id 非法".into());
    }
    let target = managed_plugin_dir(&app)?.join(format!("{plugin_id}.seplug"));
    match fs::remove_file(target) {
        Ok(()) => Ok(()),
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => Ok(()),
        Err(error) => Err(format!("删除插件失败：{error}")),
    }
}

#[derive(Deserialize)]
struct MarketplaceLoginRequest {
    account: String,
    password: String,
}

#[derive(Deserialize)]
struct MarketplaceDownloadRequest {
    plugin_id: String,
    #[serde(default)]
    password: String,
}

fn validate_marketplace_id(plugin_id: &str) -> Result<(), String> {
    if plugin_id.len() != 32 || !plugin_id.bytes().all(|byte| byte.is_ascii_hexdigit()) {
        return Err("插件编号无效".into());
    }
    Ok(())
}

#[tauri::command]
async fn marketplace_login(
    request: MarketplaceLoginRequest,
    state: tauri::State<'_, AppState>,
) -> Result<Value, String> {
    if request.account.trim().is_empty()
        || request.account.chars().count() > 100
        || request.password.is_empty()
        || request.password.chars().count() > 256
    {
        return Err("账号或密码长度无效".into());
    }
    let market = state.market.clone();
    tauri::async_runtime::spawn_blocking({let ipc=state.ipc.clone();move || {require_connection(&ipc)?;let result=market_transport::login(&mut market.lock(), &request.account, &request.password)?;require_connection(&ipc)?;Ok(result)}})
        .await.map_err(|_| "市场登录线程失败".to_string())?
}

#[tauri::command]
async fn marketplace_list(offset: Option<u32>, state: tauri::State<'_, AppState>) -> Result<Value, String> {
    let market = state.market.clone();
    tauri::async_runtime::spawn_blocking({let ipc=state.ipc.clone();move || {require_connection(&ipc)?;let result=market_transport::list(&mut market.lock(), offset.unwrap_or(0))?;require_connection(&ipc)?;Ok(result)}})
        .await.map_err(|_| "市场列表线程失败".to_string())?
}

#[tauri::command]
async fn marketplace_download(
    request: MarketplaceDownloadRequest,
    app: tauri::AppHandle,
    state: tauri::State<'_, AppState>,
) -> Result<Value, String> {
    validate_marketplace_id(&request.plugin_id)?;
    let market = state.market.clone();
    let ipc = state.ipc.clone();
    tauri::async_runtime::spawn_blocking(move || {
    require_connection(&ipc)?;
    let bytes = market_transport::download(&mut market.lock(), &request.plugin_id)?;
    require_connection(&ipc)?;
    let managed = managed_plugin_dir(&app)?;
    fs::create_dir_all(&managed).map_err(|error| error.to_string())?;
    let temp = managed.join(format!(".market-{}.seplug", Uuid::new_v4()));
    fs::write(&temp, &bytes).map_err(|error| format!("保存市场插件失败：{error}"))?;
    let result = install_plugin_impl(
        PluginInspectRequest {
            path: temp.to_string_lossy().into_owned(),
            password: request.password,
        },
        app,
    );
    let _ = fs::remove_file(&temp);
    result
    }).await.map_err(|_| "市场下载线程失败".to_string())?
}

#[tauri::command]
async fn marketplace_download_only(
    request: MarketplaceDownloadRequest,
    app: tauri::AppHandle,
    state: tauri::State<'_, AppState>,
) -> Result<Value, String> {
    validate_marketplace_id(&request.plugin_id)?;
    let market = state.market.clone();
    let ipc = state.ipc.clone();
    tauri::async_runtime::spawn_blocking(move || {
    require_connection(&ipc)?;
    let bytes = market_transport::download(&mut market.lock(), &request.plugin_id)?;
    require_connection(&ipc)?;
    let downloads = app
        .path()
        .download_dir()
        .map_err(|error| format!("无法定位下载目录：{error}"))?;
    fs::create_dir_all(&downloads).map_err(|error| error.to_string())?;
    let path = downloads.join(format!("{}.seplug", request.plugin_id));
    let temp = downloads.join(format!(".market-{}.seplug", Uuid::new_v4()));
    fs::write(&temp, &bytes).map_err(|error| format!("保存市场插件失败：{error}"))?;
    if let Err(error) = inspect_plugin_impl(PluginInspectRequest { path: temp.to_string_lossy().into_owned(), password: request.password }) {
        let _ = fs::remove_file(&temp);
        return Err(error);
    }
    match fs::rename(&temp, &path) {
        Ok(()) => {}
        Err(rename_error) if cfg!(windows) => {
            fs::copy(&temp, &path).map_err(|_| format!("保存市场插件失败：{rename_error}"))?;
            let _ = fs::remove_file(&temp);
        }
        Err(error) => return Err(format!("保存市场插件失败：{error}")),
    }
    Ok(json!({ "path": path.to_string_lossy() }))
    }).await.map_err(|_| "市场下载线程失败".to_string())?
}

#[tauri::command]
async fn marketplace_logout(state: tauri::State<'_, AppState>) -> Result<(), String> {
    let market = state.market.clone();
    tauri::async_runtime::spawn_blocking(move || {
        market_transport::logout(&mut market.lock());
    }).await.map_err(|_| "市场退出线程失败".to_string())
}

#[tauri::command]
fn pick_file(kind: String, app: tauri::AppHandle, state: tauri::State<'_, AppState>) -> Result<Option<String>, String> {
    #[cfg(windows)]
    {
        use std::mem::size_of;
        use windows_sys::Win32::UI::Controls::Dialogs::{
            GetOpenFileNameW, OFN_EXPLORER, OFN_FILEMUSTEXIST, OFN_HIDEREADONLY, OFN_PATHMUSTEXIST,
            OPENFILENAMEW,
        };
        let en = english_ui(&app);
        let (filter, title) = if kind.eq_ignore_ascii_case("plugin") {
            (
                "SEPLUG Plugin (*.seplug)\0*.seplug\0All Files (*.*)\0*.*\0\0",
                if en { "Select custom plugin" } else { "选择自定义插件" },
            )
        } else if kind.eq_ignore_ascii_case("amse") {
            ("AMSE Map (*.amse)\0*.amse\0\0", if en { "Open AMSE map" } else { "打开 AMSE 地图" })
        } else if kind.eq_ignore_ascii_case("secommand") {
            (
                "SECOMMAND / SEPLUG\0*.secmd;*.seplug\0Text (*.txt)\0*.txt\0All Files (*.*)\0*.*\0\0",
                if en { "Open SECOMMAND" } else { "打开 SECOMMAND" },
            )
        } else {
            ("Audio (*.mp3;*.wav)\0*.mp3;*.wav\0MP3 (*.mp3)\0*.mp3\0WAV (*.wav)\0*.wav\0All Files (*.*)\0*.*\0\0", if en { "Select audio file" } else { "选择音乐文件" })
        };
        let filter = filter.encode_utf16().collect::<Vec<u16>>();
        let title = title
            .encode_utf16()
            .chain(std::iter::once(0))
            .collect::<Vec<u16>>();
        let mut path = vec![0u16; 32768];
        let mut dialog: OPENFILENAMEW = unsafe { std::mem::zeroed() };
        dialog.lStructSize = size_of::<OPENFILENAMEW>() as u32;
        dialog.lpstrFilter = filter.as_ptr();
        dialog.lpstrFile = path.as_mut_ptr();
        dialog.nMaxFile = path.len() as u32;
        dialog.lpstrTitle = title.as_ptr();
        dialog.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
        let chosen = unsafe { GetOpenFileNameW(&mut dialog) != 0 };
        if !chosen {
            return Ok(None);
        }
        let len = path
            .iter()
            .position(|value| *value == 0)
            .unwrap_or(path.len());
        return Ok(Some(String::from_utf16_lossy(&path[..len])));
    }
    #[cfg(not(windows))]
    {
        let _ = kind;
        Ok(None)
    }
}

#[derive(Deserialize)]
struct TextFileRequest {
    path: String,
    #[serde(default)]
    contents: String,
}

#[tauri::command]
fn read_text_file(request: TextFileRequest, state: tauri::State<'_, AppState>) -> Result<String, String> {
    require_connection(&state.ipc)?;
    let path = PathBuf::from(request.path.trim())
        .canonicalize()
        .map_err(|error| format!("找不到文件：{error}"))?;
    let metadata = fs::metadata(&path).map_err(|error| error.to_string())?;
    if !metadata.is_file() {
        return Err("所选路径不是文件".into());
    }
    fs::read_to_string(path).map_err(|error| format!("读取文件失败：{error}"))
}

#[tauri::command]
fn write_text_file(request: TextFileRequest, state: tauri::State<'_, AppState>) -> Result<(), String> {
    require_connection(&state.ipc)?;
    let path = PathBuf::from(request.path.trim());
    if path.as_os_str().is_empty() {
        return Err("保存路径不能为空".into());
    }
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent).map_err(|error| format!("创建目录失败：{error}"))?;
    }
    let temp = path.with_extension("secmd.tmp");
    fs::write(&temp, request.contents.as_bytes())
        .map_err(|error| format!("写入临时文件失败：{error}"))?;
    match fs::rename(&temp, &path) {
        Ok(()) => Ok(()),
        Err(rename_error) if cfg!(windows) => {
            fs::copy(&temp, &path).map_err(|_| format!("保存文件失败：{rename_error}"))?;
            fs::remove_file(&temp).map_err(|error| error.to_string())
        }
        Err(error) => Err(format!("保存文件失败：{error}")),
    }
}

#[tauri::command]
fn pick_save_file(kind: String, suggested_name: String, app: tauri::AppHandle, state: tauri::State<'_, AppState>) -> Result<Option<String>, String> {
    #[cfg(windows)]
    {
        use std::mem::size_of;
        use windows_sys::Win32::UI::Controls::Dialogs::{
            GetSaveFileNameW, OFN_EXPLORER, OFN_HIDEREADONLY, OFN_OVERWRITEPROMPT,
            OFN_PATHMUSTEXIST, OPENFILENAMEW,
        };

        let en = english_ui(&app);
        let (filter, title, extension) = if kind.eq_ignore_ascii_case("amse") {
            ("AMSE Map (*.amse)\0*.amse\0\0", if en { "Save AMSE map" } else { "保存 AMSE 地图" }, "amse")
        } else if kind.eq_ignore_ascii_case("secommand") {
            (
                "SECOMMAND (*.secmd)\0*.secmd\0Text (*.txt)\0*.txt\0All Files (*.*)\0*.*\0\0",
                if en { "Save SECOMMAND" } else { "保存 SECOMMAND" },
                "secmd",
            )
        } else if kind.eq_ignore_ascii_case("plugin") {
            (
                "SEPLUG Plugin (*.seplug)\0*.seplug\0All Files (*.*)\0*.*\0\0",
                if en { "Package custom plugin" } else { "生成自定义插件" },
                "seplug",
            )
        } else {
            ("All Files (*.*)\0*.*\0\0", if en { "Save file" } else { "保存文件" }, "")
        };
        let filter = filter.encode_utf16().collect::<Vec<u16>>();
        let title = title
            .encode_utf16()
            .chain(std::iter::once(0))
            .collect::<Vec<u16>>();
        let extension = extension
            .encode_utf16()
            .chain(std::iter::once(0))
            .collect::<Vec<u16>>();
        let mut path = vec![0u16; 32768];
        let suggested = if suggested_name.trim().is_empty() {
            if en { "Untitled.secmd" } else { "未命名.secmd" }
        } else {
            suggested_name.trim()
        };
        let encoded = suggested.encode_utf16().collect::<Vec<u16>>();
        let copy_len = encoded.len().min(path.len().saturating_sub(1));
        path[..copy_len].copy_from_slice(&encoded[..copy_len]);

        let mut dialog: OPENFILENAMEW = unsafe { std::mem::zeroed() };
        dialog.lStructSize = size_of::<OPENFILENAMEW>() as u32;
        dialog.lpstrFilter = filter.as_ptr();
        dialog.lpstrFile = path.as_mut_ptr();
        dialog.nMaxFile = path.len() as u32;
        dialog.lpstrTitle = title.as_ptr();
        dialog.lpstrDefExt = extension.as_ptr();
        dialog.Flags = OFN_EXPLORER | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_OVERWRITEPROMPT;
        if unsafe { GetSaveFileNameW(&mut dialog) } == 0 {
            return Ok(None);
        }
        let length = path
            .iter()
            .position(|value| *value == 0)
            .unwrap_or(path.len());
        Ok(Some(String::from_utf16_lossy(&path[..length])))
    }
    #[cfg(not(windows))]
    {
        let _ = (kind, suggested_name);
        Ok(None)
    }
}

pub fn run() {
    tauri::Builder::default()
        .manage(AppState::new())
        .on_window_event(|window, event| {
            if let tauri::WindowEvent::Destroyed = event {
                let state=window.state::<AppState>();
                let mut scan=state.reflection.lock();
                if scan.writer.as_ref().is_some_and(|(_,label)|label==window.label()) { scan.writer=None; }
            }
            if matches!(window.label(), "secommand" | "actor-card" | "secmd-docs" | "plugin-preview") {
                if let tauri::WindowEvent::CloseRequested { api, .. } = event {
                    api.prevent_close();
                    let _ = window.hide();
                }
            }
        })
        .setup(|app| {
            if let Ok(config)=load_user_config(app.handle().clone()) { localize_window_titles(app.handle(), &config.language); }
            let on_top = load_user_config(app.handle().clone()).map(|c| c.always_on_top).unwrap_or(true);
            app.state::<AppState>().main_always_on_top.store(on_top, Ordering::Relaxed);
            if let Some(main) = app.get_webview_window("main") {
                let _ = apply_window_top(&main.as_ref().window(), on_top);
            }
            if let Some(window) = app.get_webview_window("actor-card") {
                let _ = window.set_ignore_cursor_events(true);
            }
            start_global_hotkey_listener(app.handle().clone());
            plugin_host::start(app.handle().clone());
            Ok(())
        })
        .invoke_handler(tauri::generate_handler![
            connect_dll,
            require_runtime_connection,
            native_request,
            plugin_host::plugin_host,
            connection_state,
            load_user_config,
            save_user_config,
            set_window_top,
            hide_window,
            show_window,
            configure_hotkeys,
            set_hotkey_capture,
            set_game_keyboard_forwarding,
            forward_game_key,
            update_actor_card_window,
            open_secommand_window,
            open_aux_window,
            get_aux_payload,
            reflection_snapshot,
            reflection_scan_control,
            plugin_execution_source,
            api_transport::openclaw_api_request,
            api_transport::coding_ai_request,
            api_transport::coding_ai_website_request,
            api_transport::coding_ai_website_models,
            api_transport::coding_ai_cancel,
            coding_preset::coding_ai_system_preset,
            coding_sdk::coding_ai_sdk,
            inject_dll,
            close_window,
            pick_file,
            pick_save_file,
            read_text_file,
            write_text_file,
            inspect_plugin,
            build_plugin,
            development_plugins::development_plugin,
            install_plugin,
            remove_plugin,
            marketplace_login,
            marketplace_list,
            marketplace_download,
            marketplace_download_only,
            marketplace_logout,
            plugin_secrets::protect_plugin_password,
            plugin_secrets::unprotect_plugin_password,
        ])
        .run(tauri::generate_context!())
        .expect("error while running SEMOD Free");
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn language_selection_obeys_explicit_choice_and_chinese_system_locales() {
        assert!(ui_language_is_english("en-US", 0x0804));
        assert!(!ui_language_is_english("zh-CN", 0x0409));
        for locale in [0x0404, 0x0804, 0x0c04, 0x1004, 0x1404] { assert!(!ui_language_is_english("system", locale)); }
        assert!(ui_language_is_english("system", 0x0409));
        assert!(ui_language_is_english("system", 0x0411));
    }

    fn manifest() -> Value {
        json!({
            "schema": 1,
            "plugin_id": "roundtrip_plugin",
            "name": "Roundtrip",
            "description": "",
            "developer_mode": false,
            "run_global_code": true,
            "source_file": "main.secmd",
            "ui_file": "ui.json"
        })
    }

    #[test]
    fn encrypted_seplug_roundtrip_uses_password() {
        let path = std::env::temp_dir().join(format!("semod-free-{}.seplug", uuid::Uuid::new_v4()));
        build_plugin_impl(PluginBuildRequest {
            path: path.to_string_lossy().into_owned(),
            manifest: manifest(),
            source: "let message = \"hello\"\n".into(),
            ui: json!({"rows": [{"controls": [{"type": "label", "preset": "hello"}]}]}),
            password: "secret".into(),
            unreadable: false,
        }).expect("encrypted package should build");
        let missing = inspect_plugin_impl(PluginInspectRequest {
            path: path.to_string_lossy().into_owned(), password: String::new(),
        }).expect_err("encrypted package must require a password");
        assert_eq!(missing, "plugin_password_required");
        let bundle = inspect_plugin_impl(PluginInspectRequest {
            path: path.to_string_lossy().into_owned(), password: "secret".into(),
        }).expect("correct password should decrypt package");
        assert_eq!(bundle["manifest"]["plugin_id"], "roundtrip_plugin");
        fs::remove_file(path).expect("temporary package should be removable");
    }

    #[test]
    fn plugin_ui_rejects_unknown_controls() {
        let error = validate_plugin_ui_value(&json!({
            "rows": [{"controls": [{"type": "webview"}]}]
        })).expect_err("unknown controls must be rejected");
        assert!(error.contains("不支持"));
    }

    #[test]
    fn protected_source_authentication_and_roundtrip() {
        let text=b"let private_value = 314159;";
        let mut encrypted=seal_plugin_source(text).unwrap();
        assert!(!encrypted.windows(text.len()).any(|w|w==text));
        assert_eq!(unseal_plugin_source(&encrypted).unwrap(),text);
        let end=encrypted.len()-1;encrypted[end]^=1;
        assert!(unseal_plugin_source(&encrypted).is_err());
    }

    #[test]
    fn unreadable_plugin_has_no_editor_plaintext() {
        let path=std::env::temp_dir().join(format!("semod-protected-{}.seplug",Uuid::new_v4()));
        build_plugin_impl(PluginBuildRequest{path:path.to_string_lossy().into_owned(),manifest:manifest(),source:"let private_value = 314159;".into(),ui:json!({"rows":[]}),password:String::new(),unreadable:true}).unwrap();
        let bundle=inspect_plugin_impl(PluginInspectRequest{path:path.to_string_lossy().into_owned(),password:String::new()}).unwrap();
        assert_eq!(bundle["source"],"");assert_eq!(bundle["unreadable"],true);
        let decoded=plugin_execution_source_impl(bundle["protected_source"].as_str().unwrap().into()).unwrap();
        assert_eq!(decoded,"let private_value = 314159;");fs::remove_file(path).unwrap();
    }
}
