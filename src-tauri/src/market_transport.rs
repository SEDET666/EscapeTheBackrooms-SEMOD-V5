use serde_json::{json, Value};
use std::collections::HashMap;

pub const MARKET_HOST: &str = "vip.sedet.top";
pub const MARKET_PORT: u16 = 443;

#[derive(Default)]
pub struct MarketSession {
    pub cookie: String,
    pub csrf: String,
}

pub struct MarketResponse {
    pub status: u32,
    pub headers: String,
    pub body: Vec<u8>,
}

fn merge_cookie(existing: &str, headers: &str) -> String {
    let mut values: HashMap<String, String> = existing
        .split(';')
        .filter_map(|part| part.trim().split_once('='))
        .map(|(name, value)| (name.trim().to_ascii_lowercase(), format!("{}={}", name.trim(), value.trim())))
        .collect();
    for line in headers.lines() {
        if !line.to_ascii_lowercase().starts_with("set-cookie:") { continue; }
        let value = line.split_once(':').map(|(_, value)| value.trim()).unwrap_or("");
        if let Some((name, cookie_value)) = value.split_once('=') {
            let name = name.trim();
            let value = cookie_value.split(';').next().unwrap_or("").trim();
            if name.eq_ignore_ascii_case("SEMODSESSID") && !value.is_empty() && value.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b',') {
                values.insert(name.to_ascii_lowercase(), format!("{}={}", name, value));
            }
        }
    }
    values.into_values().collect::<Vec<_>>().join("; ")
}

fn json_response(response: MarketResponse) -> Result<Value, String> {
    let value: Value = serde_json::from_slice(&response.body).map_err(|_| format!("网站接口返回无效 JSON（HTTP {}）", response.status))?;
    if !(200..300).contains(&response.status) || value.get("success").and_then(Value::as_bool) == Some(false) {
        return Err(value.get("message").and_then(Value::as_str).unwrap_or("市场请求失败").to_owned());
    }
    Ok(value)
}

#[cfg(windows)]
fn send(method: &str, path: &str, headers: &str, body: &[u8]) -> Result<MarketResponse, String> {
    use std::ffi::c_void;
    use windows_sys::Win32::Networking::WinHttp::*;

    fn wide(value: &str) -> Vec<u16> { value.encode_utf16().chain(std::iter::once(0)).collect() }
    struct Handle(*mut c_void);
    impl Drop for Handle { fn drop(&mut self) { if !self.0.is_null() { unsafe { WinHttpCloseHandle(self.0); } } } }
    fn check(value: i32, stage: &str) -> Result<(), String> { if value == 0 { Err(format!("市场请求 {} 失败", stage)) } else { Ok(()) } }
    if !path.starts_with("/api/") || path.contains(['\r','\n','\0']) || !matches!(method, "GET" | "POST") || headers.contains('\0') { return Err("市场请求参数无效".into()); }
    if body.len() > 8 * 1024 * 1024 { return Err("市场请求过大".into()); }
    unsafe {
        let session = Handle(WinHttpOpen(wide("SEMOD-V5-Plugin-Market/1").as_ptr(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, std::ptr::null(), std::ptr::null(), 0));
        if session.0.is_null() { return Err("无法创建 HTTPS 会话".into()); }
        check(WinHttpSetTimeouts(session.0, 15000, 15000, 30000, 120000), "超时设置")?;
        let host = wide(MARKET_HOST);
        let connection = Handle(WinHttpConnect(session.0, host.as_ptr(), MARKET_PORT, 0));
        if connection.0.is_null() { return Err("无法连接插件市场".into()); }
        let response_limit = if path.starts_with("/api/plugin_market_download.php?") { 3145728 } else { 1024 * 1024 };
        let method = wide(method); let path = wide(path);
        let request = Handle(WinHttpOpenRequest(connection.0, method.as_ptr(), path.as_ptr(), std::ptr::null(), std::ptr::null(), std::ptr::null(), WINHTTP_FLAG_SECURE));
        if request.0.is_null() { return Err("无法创建市场请求".into()); }
        let redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        check(WinHttpSetOption(request.0, WINHTTP_OPTION_REDIRECT_POLICY, &redirect as *const _ as *const c_void, std::mem::size_of_val(&redirect) as u32), "重定向策略")?;
        let header_wide = wide(headers);
        check(WinHttpSendRequest(request.0, header_wide.as_ptr(), (header_wide.len() - 1) as u32, if body.is_empty() { std::ptr::null() } else { body.as_ptr() as *const c_void }, body.len() as u32, body.len() as u32, 0), "发送")?;
        check(WinHttpReceiveResponse(request.0, std::ptr::null_mut()), "接收")?;
        let mut status = 0u32; let mut status_size = std::mem::size_of::<u32>() as u32;
        check(WinHttpQueryHeaders(request.0, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, std::ptr::null(), &mut status as *mut _ as *mut c_void, &mut status_size, std::ptr::null_mut()), "状态码")?;
        let mut header_size = 0u32;
        let _ = WinHttpQueryHeaders(request.0, WINHTTP_QUERY_RAW_HEADERS_CRLF, std::ptr::null(), std::ptr::null_mut(), &mut header_size, std::ptr::null_mut());
        // WinHttpQueryHeaders reports the buffer size in bytes, including UTF-16 headers.
        if header_size > 65536 { return Err("市场响应头过大".into()); }
        let mut header_buf = vec![0u16; (header_size as usize).div_ceil(2).max(1)];
        let header_ptr = header_buf.as_mut_ptr() as *mut c_void;
        let header_text = if WinHttpQueryHeaders(request.0, WINHTTP_QUERY_RAW_HEADERS_CRLF, std::ptr::null(), header_ptr, &mut header_size, std::ptr::null_mut()) != 0 {
            String::from_utf16_lossy(&header_buf[..header_size as usize / 2]).trim_end_matches('\0').to_owned()
        } else { String::new() };
        let mut bytes = Vec::new();
        loop {
            let mut available = 0u32; check(WinHttpQueryDataAvailable(request.0, &mut available), "读取长度")?;
            if available == 0 { break; }
            if bytes.len() + available as usize > response_limit { return Err("市场响应过大".into()); }
            let start = bytes.len(); bytes.resize(start + available as usize, 0);
            let mut read = 0u32; check(WinHttpReadData(request.0, bytes[start..].as_mut_ptr() as *mut c_void, available, &mut read), "读取内容")?;
            bytes.truncate(start + read as usize); if read == 0 { break; }
        }
        Ok(MarketResponse { status, headers: header_text, body: bytes })
    }
}

#[cfg(not(windows))]
fn send(_method: &str, _path: &str, _headers: &str, _body: &[u8]) -> Result<MarketResponse, String> { Err("插件市场客户端仅支持 Windows".into()) }

pub fn login(session: &mut MarketSession, account: &str, password: &str) -> Result<Value, String> {
    if account.trim().is_empty() || password.is_empty() { return Err("请输入账号和密码".into()); }
    logout(session);
    let first = send("GET", "/api/session.php", "Accept: application/json\r\n", &[])?;
    session.cookie = merge_cookie(&session.cookie, &first.headers);
    let first_json = json_response(first)?;
    session.csrf = first_json.get("csrf").and_then(Value::as_str).unwrap_or("").to_string();
    if session.csrf.len() != 64 || !session.csrf.bytes().all(|b| b.is_ascii_hexdigit()) { return Err("网站未返回有效安全令牌".into()); }
    let body = serde_json::to_vec(&json!({"account":account,"password":password})).map_err(|_| "登录请求编码失败")?;
    let headers = format!("Content-Type: application/json\r\nAccept: application/json\r\nX-CSRF-Token: {}\r\nCookie: {}\r\n", session.csrf, session.cookie);
    let response = send("POST", "/api/login.php", &headers, &body)?;
    session.cookie = merge_cookie(&session.cookie, &response.headers);
    let value = json_response(response)?;
    if value.get("success").and_then(Value::as_bool) != Some(true) { return Err(value.get("message").and_then(Value::as_str).unwrap_or("登录失败").to_string()); }
    session.csrf = value.get("csrf").and_then(Value::as_str).unwrap_or(&session.csrf).to_string();
    Ok(value)
}

pub fn list(session: &mut MarketSession, offset: u32) -> Result<Value, String> {
    let headers = format!("Accept: application/json\r\nCookie: {}\r\n", session.cookie);
    let response = send("GET", &format!("/api/plugin_market_list.php?limit=50&offset={}", offset.min(10000)), &headers, &[])?;
    session.cookie = merge_cookie(&session.cookie, &response.headers);
    json_response(response)
}

pub fn download(session: &mut MarketSession, id: &str) -> Result<Vec<u8>, String> {
    if !id.bytes().all(|byte| byte.is_ascii_hexdigit()) || id.len() != 32 { return Err("插件编号无效".into()); }
    let path = format!("/api/plugin_market_download.php?id={id}");
    let headers = format!("Accept: application/octet-stream\r\nCookie: {}\r\n", session.cookie);
    let response = send("GET", &path, &headers, &[])?;
    session.cookie = merge_cookie(&session.cookie, &response.headers);
    if response.status != 200 { let value = json_response(response)?; return Err(value.get("message").and_then(Value::as_str).unwrap_or("插件下载失败").to_string()); }
    if response.body.len() > 3145728 { return Err("下载插件超过 3 MB 安全上限".into()); }
    Ok(response.body)
}

pub fn logout(session: &mut MarketSession) { session.cookie.clear(); session.csrf.clear(); }

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn rotated_session_cookie_and_header_injection() {
        assert_eq!(merge_cookie("SEMODSESSID=old", "Set-Cookie: SEMODSESSID=new; Path=/\r\nSet-Cookie: other=unneeded\r\n"), "SEMODSESSID=new");
        assert_eq!(merge_cookie("", "Set-Cookie: SEMODSESSID=evil\0value; Path=/"), "");
    }
    #[test]
    fn market_errors_are_propagated() {
        let response = MarketResponse { status:401, headers:String::new(), body:br#"{"success":false,"message":"login required"}"#.to_vec() };
        assert_eq!(json_response(response).unwrap_err(), "login required");
    }
}
