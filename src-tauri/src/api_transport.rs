use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::collections::HashMap;
#[path = "coding_api_response.rs"]
mod coding_api_response;
#[path = "coding_website.rs"]
mod coding_website;
pub use coding_website::{WebsiteCodingRequest,WebsiteModelsRequest};

#[derive(Deserialize)]
pub struct ApiRequest {
    pub url: String,
    pub headers: HashMap<String, String>,
    pub body: String,
    /// HTTP verb. Existing callers omit this field and continue to use POST.
    #[serde(default)]
    pub method: Option<String>,
}

#[derive(Serialize)]
pub struct ApiResponse {
    pub status: u32,
    pub data: Value,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub events: Option<Vec<Value>>,
}

#[cfg(windows)]
fn send(request: ApiRequest) -> Result<ApiResponse, String> { send_cancellable(request, None) }

#[cfg(windows)]
fn send_cancellable(request: ApiRequest, cancellation: Option<&CodingCancellation>) -> Result<ApiResponse, String> {
    use std::ffi::c_void;
    use windows_sys::Win32::Networking::WinHttp::*;
    fn wide(value: &str) -> Vec<u16> { value.encode_utf16().chain(Some(0)).collect() }
    struct Handle(*mut c_void);
    impl Drop for Handle {
        fn drop(&mut self) { if !self.0.is_null() { unsafe { WinHttpCloseHandle(self.0); } } }
    }
    fn check(value: i32, stage: &str) -> Result<(), String> {
        if value == 0 { Err(format!("API {stage} failed: {}", std::io::Error::last_os_error())) } else { Ok(()) }
    }
    unsafe fn header(handle: *mut c_void, query: u32) -> String {
        let mut buffer = vec![0u16; 1024];
        let mut size = (buffer.len() * 2) as u32;
        if WinHttpQueryHeaders(handle,query,std::ptr::null(),buffer.as_mut_ptr() as *mut c_void,&mut size,std::ptr::null_mut())==0 { return String::new(); }
        String::from_utf16_lossy(&buffer[..(size as usize/2).min(buffer.len())]).trim_end_matches('\0').to_owned()
    }
    let url = url::Url::parse(&request.url).map_err(|_| "Invalid API URL")?;
    let local = matches!(url.host_str(), Some("localhost" | "127.0.0.1" | "[::1]"));
    if url.scheme() != "https" && !(local && url.scheme() == "http") { return Err("API requires HTTPS".into()); }
    if !url.username().is_empty() || url.password().is_some() { return Err("Credentials must be in the request body or headers".into()); }
    if request.body.len() > 2 * 1024 * 1024 { return Err("API request too large".into()); }
    let coding = cancellation.is_some();
    let response_budget=if coding {coding_api_response::response_budget(&request.body)} else {8*1024*1024};
    let host = wide(url.host_str().ok_or("API host missing")?);
    let mut path = url.path().to_owned();
    if let Some(query) = url.query() { path.push('?'); path.push_str(query); }
    let path = wide(&path);
    let mut headers = String::new();
    for (name, value) in request.headers {
        if name.is_empty() || !name.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'-') || value.contains(['\r', '\n', '\0']) { return Err("Invalid API header".into()); }
        if name.eq_ignore_ascii_case("host") || name.eq_ignore_ascii_case("content-length") { return Err("Reserved API header".into()); }
        if coding && name.eq_ignore_ascii_case("accept-encoding") { continue; }
        headers.push_str(&format!("{name}: {value}\r\n"));
    }
    if coding { headers.push_str("Accept-Encoding: gzip, deflate\r\n"); }
    unsafe {
        let session = Handle(WinHttpOpen(wide("SEMOD-V5-OpenClaw/5").as_ptr(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, std::ptr::null(), std::ptr::null(), 0));
        if session.0.is_null() { return Err("API session creation failed".into()); }
        check(WinHttpSetTimeouts(session.0, 15000, 15000, 30000, 200000), "timeouts")?;
        let connection = Handle(WinHttpConnect(session.0, host.as_ptr(), url.port_or_known_default().ok_or("API port missing")?, 0));
        if connection.0.is_null() { return Err("API connection creation failed".into()); }
        let flags = if url.scheme() == "https" { WINHTTP_FLAG_SECURE } else { 0 };
        let method = request.method.as_deref().unwrap_or("POST");
        if !matches!(method, "GET" | "POST") { return Err("API method is not allowed".into()); }
        let raw_message = WinHttpOpenRequest(connection.0, wide(method).as_ptr(), path.as_ptr(), std::ptr::null(), std::ptr::null(), std::ptr::null(), flags);
        let message = CodingMessage::new(raw_message, cancellation)?;
        if message.0.is_null() { return Err("API request creation failed".into()); }
        // Do not redirect account credentials to a different endpoint.
        let redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        check(WinHttpSetOption(message.0, WINHTTP_OPTION_REDIRECT_POLICY, &redirect as *const _ as *const c_void, std::mem::size_of_val(&redirect) as u32), "redirect policy")?;
        let headers = wide(&headers);
        let (body_ptr, body_len) = if request.body.is_empty() {
            (std::ptr::null(), 0)
        } else {
            (request.body.as_ptr() as *const c_void, request.body.len() as u32)
        };
        check(WinHttpSendRequest(message.0, headers.as_ptr(), (headers.len() - 1) as u32, body_ptr, body_len, body_len, 0), "send")?;
        check(WinHttpReceiveResponse(message.0, std::ptr::null_mut()), "receive")?;
        let mut status = 0u32;
        let mut size = std::mem::size_of_val(&status) as u32;
        check(WinHttpQueryHeaders(message.0, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, std::ptr::null(), &mut status as *mut _ as *mut c_void, &mut size, std::ptr::null_mut()), "status")?;
        let mut bytes = Vec::new();
        loop {
            let mut available = 0;
            check(WinHttpQueryDataAvailable(message.0, &mut available), "body length")?;
            if available == 0 { break; }
            if available as usize > response_budget.saturating_sub(bytes.len()) { return Err("API response too large".into()); }
            let start = bytes.len(); bytes.resize(start + available as usize, 0);
            let mut read = 0;
            check(WinHttpReadData(message.0, bytes[start..].as_mut_ptr() as *mut c_void, available, &mut read), "body")?;
            bytes.truncate(start + read as usize);
            if read == 0 { break; }
        }
        if cancellation.is_some() {
            let decoded=coding_api_response::decode_bounded(&bytes,status,&header(message.0,WINHTTP_QUERY_CONTENT_TYPE),&header(message.0,WINHTTP_QUERY_CONTENT_ENCODING),response_budget)?;
            Ok(ApiResponse { status, data:decoded.data, events:decoded.events })
        } else {
            let data=serde_json::from_slice(&bytes).map_err(|_|format!("API did not return JSON (HTTP {status})"))?;
            Ok(ApiResponse { status, data, events:None })
        }
    }
}

#[tauri::command]
pub async fn openclaw_api_request(request: ApiRequest, state: tauri::State<'_, crate::AppState>) -> Result<ApiResponse, String> {
    #[cfg(windows)]
    { let ipc=state.ipc.clone();tauri::async_runtime::spawn_blocking(move || {
        crate::require_connection(&ipc)?;
        let response=send(request)?;
        crate::require_connection(&ipc)?;
        Ok(response)
    }).await.map_err(|_| "API worker failed".to_owned())? }
    #[cfg(not(windows))]
    { crate::require_connection(&state.ipc)?; let _ = request; Err("Desktop API transport requires Windows".into()) }
}


// AI editor requests are independent of OpenClaw. Each in-flight request has
// an unguessable ID, an explicit cancellation handle, and a bounded registry.
#[cfg(windows)]
#[derive(Default)]
struct CodingCancellation {
    cancelled: std::sync::atomic::AtomicBool,
    handle: std::sync::Mutex<usize>,
}
#[cfg(windows)]
impl CodingCancellation {
    fn cancel(&self) {
        use std::sync::atomic::Ordering;
        self.cancelled.store(true, Ordering::Release);
        let raw = std::mem::take(&mut *self.handle.lock().unwrap_or_else(|e| e.into_inner()));
        if raw != 0 { unsafe { windows_sys::Win32::Networking::WinHttp::WinHttpCloseHandle(raw as *mut _); } }
    }
}
#[cfg(windows)]
struct CodingMessage<'a>(*mut std::ffi::c_void, Option<&'a CodingCancellation>);
#[cfg(windows)]
impl<'a> CodingMessage<'a> {
    fn new(raw: *mut std::ffi::c_void, state: Option<&'a CodingCancellation>) -> Result<Self,String> {
        if let Some(state)=state {
            let mut handle=state.handle.lock().unwrap_or_else(|e| e.into_inner());
            if state.cancelled.load(std::sync::atomic::Ordering::Acquire) {
                if !raw.is_null() { unsafe { windows_sys::Win32::Networking::WinHttp::WinHttpCloseHandle(raw); } }
                return Err("AI request cancelled".into());
            }
            *handle=raw as usize;
        }
        Ok(Self(raw,state))
    }
}
#[cfg(windows)]
impl Drop for CodingMessage<'_> {
    fn drop(&mut self) {
        let raw=if let Some(state)=self.1 { std::mem::take(&mut *state.handle.lock().unwrap_or_else(|e|e.into_inner())) } else { self.0 as usize };
        if raw!=0 { unsafe { windows_sys::Win32::Networking::WinHttp::WinHttpCloseHandle(raw as *mut _); } }
    }
}
#[cfg(windows)]
#[derive(Default)]
struct CodingRequests {
    active: std::collections::HashMap<String,std::sync::Arc<CodingCancellation>>,
    cancelled: std::collections::HashMap<String,std::time::Instant>,
}
#[cfg(windows)]
fn coding_requests() -> &'static std::sync::Mutex<CodingRequests> {
    static REGISTRY: std::sync::OnceLock<std::sync::Mutex<CodingRequests>>=std::sync::OnceLock::new();
    REGISTRY.get_or_init(Default::default)
}
fn validate_coding_request_id(id:&str)->Result<(),String> {
    if id.len()<36 || id.len()>80 || !id.bytes().all(|b|b.is_ascii_alphanumeric()||b==b'-') { return Err("Invalid AI request identity".into()); } Ok(())
}
#[tauri::command]
pub async fn coding_ai_website_models(request:WebsiteModelsRequest,request_id:String,window:tauri::WebviewWindow,state:tauri::State<'_,crate::AppState>)->Result<ApiResponse,String> {
    if window.label()!="secommand" { return Err("此操作仅限SECOMMAND窗口".into()); }
    crate::require_connection(&state.ipc)?;
    coding_ai_request(request.into_api()?,request_id,state).await
}
#[tauri::command]
pub async fn coding_ai_website_request(request:WebsiteCodingRequest,request_id:String,window:tauri::WebviewWindow,state:tauri::State<'_,crate::AppState>)->Result<ApiResponse,String> {
    if window.label()!="secommand" { return Err("此操作仅限SECOMMAND窗口".into()); }
    crate::require_connection(&state.ipc)?;
    // Reuse the same cancellable transport, authorization recheck and registry.
    coding_ai_request(request.into_api()?,request_id,state).await
}
#[tauri::command]
pub async fn coding_ai_request(request:ApiRequest,request_id:String,state:tauri::State<'_,crate::AppState>)->Result<ApiResponse,String> {
    validate_coding_request_id(&request_id)?;
    #[cfg(windows)] {
        let ipc=state.ipc.clone();
        crate::require_connection(&ipc)?;
        let cancellation=std::sync::Arc::new(CodingCancellation::default());
        {
            let mut registry=coding_requests().lock().unwrap_or_else(|e|e.into_inner());
            registry.cancelled.retain(|_,time|time.elapsed().as_secs()<60);
            if registry.cancelled.remove(&request_id).is_some(){return Err("AI request cancelled".into());}
            if registry.active.len()>=8{return Err("Too many simultaneous AI requests".into());}
            if registry.active.contains_key(&request_id){return Err("Duplicate AI request identity".into());}
            registry.active.insert(request_id.clone(),cancellation.clone());
        }
        let result=tauri::async_runtime::spawn_blocking(move||{
            crate::require_connection(&ipc)?;
            let result=send_cancellable(request,Some(&cancellation))?;
            if cancellation.cancelled.load(std::sync::atomic::Ordering::Acquire){return Err("AI request cancelled".into());}
            crate::require_connection(&ipc)?;Ok(result)
        }).await.map_err(|_|"AI request worker failed".to_owned());
        coding_requests().lock().unwrap_or_else(|e|e.into_inner()).active.remove(&request_id);
        result?
    }
    #[cfg(not(windows))] {crate::require_connection(&state.ipc)?;let _=request;Err("AI API requires Windows".into())}
}
#[tauri::command]
pub fn coding_ai_cancel(request_id:String)->Result<(),String> {
    validate_coding_request_id(&request_id)?;
    // Cancellation releases only this opaque ID. It stays available after a
    // active request finishes so cancelling cannot strand sockets.
    #[cfg(windows)] {
        let mut registry=coding_requests().lock().unwrap_or_else(|e|e.into_inner());
        if let Some(call)=registry.active.get(&request_id){call.cancel();}
        else {
            registry.cancelled.retain(|_,time|time.elapsed().as_secs()<60);
            if registry.cancelled.len()>=128 {return Err("AI cancellation queue full".into());}
            registry.cancelled.insert(request_id,std::time::Instant::now());
        }
    }
    Ok(())
}
