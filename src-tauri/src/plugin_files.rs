//! User-selected file capabilities. No plugin supplies a filesystem path.
use super::*;
pub(super) struct Grant { path: PathBuf, write: bool, extension: String }
const MAX_BYTES: usize=8*1024*1024;
fn no_reparse(path: &std::path::Path) -> Result<(),String> {
    for p in path.ancestors() {
        let meta=fs::symlink_metadata(p).map_err(|e|e.to_string())?;
        #[cfg(windows)] {use std::os::windows::fs::MetadataExt;if meta.file_attributes()&0x400!=0{return Err("plugin_file_reparse_forbidden".into());}}
        if meta.file_type().is_symlink(){return Err("plugin_file_symlink_forbidden".into());}
    }Ok(())
}
fn checked_path(path: PathBuf,extension: &str,write: bool) -> Result<PathBuf,String> {
    if !path.is_absolute() || !path.extension().is_some_and(|s|s.eq_ignore_ascii_case(extension)) {return Err("plugin_file_extension_invalid".into());}
    // Reject devices, ADS and UNC/network paths as well as traversal.
    let text=path.to_string_lossy();
    if text.starts_with("\\\\") || text.chars().skip(2).any(|c|c==':') || path.components().any(|c|matches!(c,std::path::Component::ParentDir)) {return Err("plugin_file_path_forbidden".into());}
    let parent=path.parent().ok_or("plugin_file_parent_required")?;no_reparse(parent)?;
    if path.exists(){no_reparse(&path)?;if !path.is_file(){return Err("plugin_file_required".into());}}
    else if !write{return Err("plugin_file_not_found".into());}
    let parent=parent.canonicalize().map_err(|e|e.to_string())?;
    Ok(parent.join(path.file_name().ok_or("plugin_file_name_required")?))
}
fn validate(grant: &Grant) -> Result<(),String> {
    if grant.path.extension().is_none_or(|s|!s.eq_ignore_ascii_case(&grant.extension)){return Err("plugin_file_grant_invalid".into());}
    no_reparse(grant.path.parent().ok_or("plugin_file_parent_required")?)?;
    if grant.path.exists(){no_reparse(&grant.path)?;if !grant.path.is_file(){return Err("plugin_file_required".into());}}Ok(())
}
pub(super) fn choose(kind: &str,en: bool) -> Result<Option<Grant>,String> {
    let (extension,write)=match kind {"track_open"=>("track",false),"track_save"=>("track",true),"amse_open"=>("amse",false),"amse_save"=>("amse",true),_=>return Err("plugin_file_kind_forbidden".into())};
    #[cfg(windows)] {
        use windows_sys::Win32::UI::Controls::Dialogs::{GetOpenFileNameW,GetSaveFileNameW,OPENFILENAMEW,OFN_EXPLORER,OFN_FILEMUSTEXIST,OFN_PATHMUSTEXIST,OFN_HIDEREADONLY,OFN_OVERWRITEPROMPT,OFN_NOCHANGEDIR};
        let filter:Vec<u16>=format!("{extension} files\0*.{extension}\0\0").encode_utf16().collect();let title=wide(if en {if write{"Save plugin data file"}else{"Open plugin data file"}} else if write{"保存插件数据文件"}else{"打开插件数据文件"});let ext=wide(extension);let mut path=vec![0u16;32768];
        let mut dialog:OPENFILENAMEW=unsafe{std::mem::zeroed()};dialog.lStructSize=std::mem::size_of::<OPENFILENAMEW>() as u32;
        dialog.lpstrFilter=filter.as_ptr();dialog.lpstrTitle=title.as_ptr();dialog.lpstrDefExt=ext.as_ptr();dialog.lpstrFile=path.as_mut_ptr();dialog.nMaxFile=path.len() as u32;
        dialog.Flags=OFN_EXPLORER|OFN_PATHMUSTEXIST|OFN_HIDEREADONLY|OFN_NOCHANGEDIR|if write{OFN_OVERWRITEPROMPT}else{OFN_FILEMUSTEXIST};
        let result=unsafe{if write{GetSaveFileNameW(&mut dialog)}else{GetOpenFileNameW(&mut dialog)}};
        if result==0{return Ok(None);}
        let path=PathBuf::from(String::from_utf16_lossy(&path[..path.iter().position(|v|*v==0).unwrap_or(path.len())]));
        return Ok(Some(Grant{path:checked_path(path,extension,write)?,write,extension:extension.into()}));
    }
    #[cfg(not(windows))] {let _=(extension,write);Ok(None)}
}
pub(super) fn name(grant: &Grant) -> String {grant.path.file_name().unwrap_or_default().to_string_lossy().into_owned()}
pub(super) fn read(grant: &Grant) -> Result<String,String> {
    validate(grant)?;
    use std::io::Read;
    let file=fs::File::open(&grant.path).map_err(|e|e.to_string())?;
    if file.metadata().map_err(|e|e.to_string())?.len()>MAX_BYTES as u64{return Err("plugin_file_size_limit".into());}
    let mut bytes=Vec::new();file.take(MAX_BYTES as u64+1).read_to_end(&mut bytes).map_err(|e|e.to_string())?;
    if bytes.len()>MAX_BYTES{return Err("plugin_file_size_limit".into());}
    String::from_utf8(bytes).map_err(|_|"plugin_file_utf8_required".into())
}
pub(super) fn write(grant: &Grant,text: &str) -> Result<(),String> {
    if !grant.write{return Err("plugin_file_readonly_grant".into());}validate(grant)?;
    if text.len()>MAX_BYTES{return Err("plugin_file_size_limit".into());}
    let temp=grant.path.with_extension(format!("{}.tmp",Uuid::new_v4()));
    let result=(||{use std::io::Write;
        let mut file=fs::OpenOptions::new().write(true).create_new(true).open(&temp).map_err(|e|e.to_string())?;
        file.write_all(text.as_bytes()).and_then(|_|file.sync_all()).map_err(|e|e.to_string())?;drop(file);validate(grant)?;
        #[cfg(windows)] {use windows_sys::Win32::Storage::FileSystem::{MoveFileExW,MOVEFILE_REPLACE_EXISTING,MOVEFILE_WRITE_THROUGH};
            if unsafe{MoveFileExW(wide(&temp.to_string_lossy()).as_ptr(),wide(&grant.path.to_string_lossy()).as_ptr(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)}==0{return Err(std::io::Error::last_os_error().to_string());}Ok(())}
        #[cfg(not(windows))] {fs::rename(&temp,&grant.path).map_err(|e|e.to_string())}
    })();if result.is_err(){let _=fs::remove_file(temp);}result
}
#[cfg(test)] mod tests {
    use super::*;
    #[test] fn capability_file_roundtrip_and_readonly() {
        let dir=std::env::temp_dir().join(format!("semod-grant-{}",Uuid::new_v4()));fs::create_dir(&dir).unwrap();
        let path=checked_path(dir.join("motion.track"),"track",true).unwrap();
        let mut grant=Grant{path:path.clone(),write:true,extension:"track".into()};
        write(&grant,"frame data").unwrap();assert_eq!(read(&grant).unwrap(),"frame data");
        grant.write=false;assert!(write(&grant,"changed").is_err());assert_eq!(read(&grant).unwrap(),"frame data");
        assert!(checked_path(dir.join("secret.ini"),"track",true).is_err());assert!(checked_path(PathBuf::from("relative.track"),"track",true).is_err());
        assert!(write(&Grant{path:path.clone(),write:true,extension:"track".into()},&"x".repeat(MAX_BYTES+1)).is_err());
        fs::remove_file(path).unwrap();fs::remove_dir(dir).unwrap();
    }
}
