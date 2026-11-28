use serde::Deserialize;

#[derive(Deserialize)]
pub struct PluginSecretRequest {
    pub plugin_id: String,
    pub value: String,
}

fn transform(request: PluginSecretRequest, decrypt: bool) -> Result<String, String> {
    if request.plugin_id.is_empty() || request.plugin_id.len() > 64
        || !request.plugin_id.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_' || b == b'-')
    {
        return Err("插件标识无效".into());
    }
    #[cfg(windows)]
    {
        use windows_sys::Win32::Foundation::LocalFree;
        use windows_sys::Win32::Security::Cryptography::{
            CryptProtectData, CryptUnprotectData, CRYPT_INTEGER_BLOB, CRYPTPROTECT_UI_FORBIDDEN,
        };
        if request.value.len() > 16384 { return Err("密码密文过长".into()); }
        let mut input = if decrypt {
            hex::decode(&request.value).map_err(|_| "密码密文格式无效")?
        } else { request.value.into_bytes() };
        if !decrypt && input.len() > 1024 { return Err("插件密码过长".into()); }
        let mut entropy = format!("SEMOD-V5-Plugin-Password:{}", request.plugin_id).into_bytes();
        let data = CRYPT_INTEGER_BLOB { cbData: input.len() as u32, pbData: input.as_mut_ptr() };
        let extra = CRYPT_INTEGER_BLOB { cbData: entropy.len() as u32, pbData: entropy.as_mut_ptr() };
        let mut output: CRYPT_INTEGER_BLOB = unsafe { std::mem::zeroed() };
        let ok = unsafe {
            if decrypt {
                CryptUnprotectData(&data, std::ptr::null_mut(), &extra, std::ptr::null(), std::ptr::null(), CRYPTPROTECT_UI_FORBIDDEN, &mut output)
            } else {
                CryptProtectData(&data, std::ptr::null(), &extra, std::ptr::null(), std::ptr::null(), CRYPTPROTECT_UI_FORBIDDEN, &mut output)
            }
        };
        input.fill(0);
        if ok == 0 { return Err("Windows 无法读取此用户的插件密码，请重新输入密码".into()); }
        let bytes = unsafe { std::slice::from_raw_parts(output.pbData, output.cbData as usize) };
        let result = if decrypt { String::from_utf8(bytes.to_vec()).map_err(|_| "插件密码编码无效".to_string()) } else { Ok(hex::encode(bytes)) };
        unsafe {
            std::ptr::write_bytes(output.pbData, 0, output.cbData as usize);
            LocalFree(output.pbData as _);
        }
        result
    }
    #[cfg(not(windows))]
    { let _ = (request, decrypt); Err("插件密码保管需要 Windows".into()) }
}

#[tauri::command]
pub fn protect_plugin_password(request: PluginSecretRequest, state: tauri::State<'_, crate::AppState>) -> Result<String, String> { crate::require_connection(&state.ipc)?; transform(request, false) }

#[tauri::command]
pub fn unprotect_plugin_password(request: PluginSecretRequest, state: tauri::State<'_, crate::AppState>) -> Result<String, String> { crate::require_connection(&state.ipc)?; transform(request, true) }

#[cfg(all(test, windows))]
mod tests {
    use super::*;
    #[test]
    fn user_password_roundtrip_and_plugin_binding() {
        let sealed = transform(PluginSecretRequest { plugin_id: "test".into(), value: "example-password".into() }, false).unwrap();
        assert_ne!(sealed, hex::encode("example-password"));
        assert_eq!(transform(PluginSecretRequest { plugin_id: "test".into(), value: sealed.clone() }, true).unwrap(), "example-password");
        assert!(transform(PluginSecretRequest { plugin_id: "other".into(), value: sealed }, true).is_err());
    }
}
