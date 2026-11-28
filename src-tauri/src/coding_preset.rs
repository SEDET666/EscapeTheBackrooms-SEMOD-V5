//! Fixed, optional text preset. No caller-controlled URL or credentials.
const MAX_BYTES: usize = 64 * 1024;

fn accept(status: u32, bytes: Vec<u8>) -> Option<String> {
    if status != 200 || bytes.len() > MAX_BYTES { return None; }
    let text = String::from_utf8(bytes).ok()?;
    if text.trim().is_empty() { None } else { Some(text) }
}

#[cfg(windows)]
fn fetch() -> Option<String> {
    use std::{ffi::c_void, sync::{Arc, Mutex, mpsc}, time::Duration};
    use windows_sys::Win32::Networking::WinHttp::*;
    fn wide(s: &str) -> Vec<u16> { s.encode_utf16().chain(Some(0)).collect() }
    struct Handle(*mut c_void);
    impl Drop for Handle { fn drop(&mut self) { if !self.0.is_null() { unsafe { WinHttpCloseHandle(self.0); } } } }
    // Closing the request on the watchdog also bounds a slow/dripping body.
    // The shared slot gives the watchdog and Drop exactly one close owner.
    struct Deadline { slot: Arc<Mutex<usize>>, done: mpsc::Sender<()> }
    impl Drop for Deadline {
        fn drop(&mut self) {
            let _ = self.done.send(());
            let raw = std::mem::take(&mut *self.slot.lock().unwrap_or_else(|e| e.into_inner()));
            if raw != 0 { unsafe { WinHttpCloseHandle(raw as *mut c_void); } }
        }
    }
    unsafe {
        let session = Handle(WinHttpOpen(wide("SEMOD-V5/5.20").as_ptr(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, std::ptr::null(), std::ptr::null(), 0));
        if session.0.is_null() || WinHttpSetTimeouts(session.0,1000,1000,1000,1000)==0 { return None; }
        let connection = Handle(WinHttpConnect(session.0,wide("vip.sedet.top").as_ptr(),443,0));
        if connection.0.is_null() { return None; }
        let raw = WinHttpOpenRequest(connection.0,wide("GET").as_ptr(),wide("/secommand_prompt.txt").as_ptr(),std::ptr::null(),std::ptr::null(),std::ptr::null(),WINHTTP_FLAG_SECURE);
        if raw.is_null() { return None; }
        let slot = Arc::new(Mutex::new(raw as usize));
        let (done,finished) = mpsc::channel();
        let _deadline = Deadline { slot:slot.clone(), done };
        std::thread::Builder::new().name("coding-preset-deadline".into()).spawn(move || {
            if matches!(finished.recv_timeout(Duration::from_secs(4)),Err(mpsc::RecvTimeoutError::Timeout)) {
                let raw=std::mem::take(&mut *slot.lock().unwrap_or_else(|e|e.into_inner()));
                if raw!=0 { WinHttpCloseHandle(raw as *mut c_void); }
            }
        }).ok()?;
        let redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        let disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
        if WinHttpSetOption(raw,WINHTTP_OPTION_REDIRECT_POLICY,&redirect as *const _ as *const c_void,4)==0 ||
            WinHttpSetOption(raw,WINHTTP_OPTION_DISABLE_FEATURE,&disabled as *const _ as *const c_void,4)==0 { return None; }
        let headers=wide("Accept: text/plain\r\nCache-Control: no-cache\r\n");
        if WinHttpSendRequest(raw,headers.as_ptr(),(headers.len()-1) as u32,std::ptr::null(),0,0,0)==0 || WinHttpReceiveResponse(raw,std::ptr::null_mut())==0 { return None; }
        let mut status=0u32;let mut size=4u32;
        if WinHttpQueryHeaders(raw,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,std::ptr::null(),&mut status as *mut _ as *mut c_void,&mut size,std::ptr::null_mut())==0 || status!=200 { return None; }
        let mut bytes=Vec::new();let mut buffer=[0u8;4096];
        loop {
            let mut read=0;
            if WinHttpReadData(raw,buffer.as_mut_ptr() as *mut c_void,buffer.len() as u32,&mut read)==0 { return None; }
            if read==0 { break; }
            if bytes.len()+read as usize>MAX_BYTES { return None; }
            bytes.extend_from_slice(&buffer[..read as usize]);
        }
        accept(status,bytes)
    }
}

#[cfg(not(windows))]
fn fetch() -> Option<String> { None }

#[tauri::command]
pub async fn coding_ai_system_preset(window:tauri::WebviewWindow,state:tauri::State<'_,crate::AppState>) -> Result<String,String> {
    if window.label()!="secommand" { return Err("此操作仅限SECOMMAND窗口".into()); }
    let ipc=state.ipc.clone();
    tauri::async_runtime::spawn_blocking(move || {
        crate::require_connection(&ipc)?;
        let result=fetch().unwrap_or_default();
        crate::require_connection(&ipc)?;
        Ok(result)
    }).await.map_err(|_|"任务准备失败".to_string())?
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test] fn accepts_nonempty_utf8_verbatim_only_on_success() {
        assert_eq!(accept(200,b" \r\nraw text\n ".to_vec()).as_deref(),Some(" \r\nraw text\n "));
        for status in [204,301,401,500] { assert!(accept(status,b"text".to_vec()).is_none()); }
        assert!(accept(200,b" \r\n\t".to_vec()).is_none());assert!(accept(200,vec![255]).is_none());
    }
    #[test] fn caps_response_size() {
        assert_eq!(accept(200,vec![b'x';MAX_BYTES]).unwrap().len(),MAX_BYTES);
        assert!(accept(200,vec![b'x';MAX_BYTES+1]).is_none());
    }
}
