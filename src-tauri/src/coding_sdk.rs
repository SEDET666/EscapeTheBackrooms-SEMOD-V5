use serde::Deserialize;
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use std::{fs, io::{BufRead, BufReader, Cursor, Read, Write}, path::{Path, PathBuf}, process::{Child, Command, Stdio}, sync::{Arc, Mutex, OnceLock}, time::{Duration, Instant}};

const SDK: &[u8] = include_bytes!("../resources/coding-sdk/game-sdk.zip");
const RG: &[u8] = include_bytes!("../resources/coding-sdk/rg.exe");
const NOTE: &str = "SDK_20261102 游戏SDK声明/参数；*_functions.cpp仅ProcessEvent包装，不是蓝图实现。先核对类、继承及参数，再用get_function取得运行时身份，用prepare_blueprint/dump_blueprint读取实际蓝图逻辑。原生C++没有可导出的蓝图函数体。";

#[derive(Deserialize)]
#[serde(tag = "action", rename_all = "snake_case", deny_unknown_fields)]
pub enum SdkRequest {
    Search { query: String, #[serde(default)] kind: String, #[serde(default)] file: String, #[serde(default)] cursor: usize, #[serde(default = "default_limit")] limit: usize },
    Read { path: String, start_line: usize, line_count: usize },
}
fn default_limit() -> usize { 20 }
struct SourceFile { path: String, start: usize, end: usize, first_line: u64, lines: usize }
struct SdkIndex { files: Vec<SourceFile>, text: Arc<Vec<u8>> }
fn index() -> Result<&'static SdkIndex, String> {
    static INDEX: OnceLock<Result<SdkIndex, String>> = OnceLock::new();
    INDEX.get_or_init(|| {
        let mut zip = zip::ZipArchive::new(Cursor::new(SDK)).map_err(|e| e.to_string())?;
        let mut files = Vec::new(); let mut text = Vec::new(); let mut line = 1;
        for n in 0..zip.len() {
            let mut entry = zip.by_index(n).map_err(|e| e.to_string())?;
            let path = entry.name().to_owned();
            if entry.enclosed_name().is_none() || !["hpp", "h", "cpp", "inl"].iter().any(|ext| path.ends_with(&format!(".{ext}"))) { return Err("内置SDK文件索引无效".into()); }
            let mut source = String::new(); entry.read_to_string(&mut source).map_err(|e| e.to_string())?;
            let source = source.trim_start_matches('\u{feff}').replace("\r\n", "\n"); let lines = source.lines().count();
            let start = text.len(); text.extend_from_slice(source.as_bytes()); let end = text.len();
            if !source.ends_with('\n') { text.push(b'\n'); }
            files.push(SourceFile { path, start, end, first_line: line, lines }); line += lines.max(1) as u64;
        }
        Ok(SdkIndex { files, text: Arc::new(text) })
    }).as_ref().map_err(Clone::clone)
}
fn source<'a>(sdk: &'a SdkIndex, file: &SourceFile) -> &'a str { std::str::from_utf8(&sdk.text[file.start..file.end]).expect("validated SDK UTF-8") }
fn exact_file<'a>(sdk: &'a SdkIndex, path: &str) -> Result<&'a SourceFile, String> {
    // The path is a name in the immutable embedded ZIP, never a filesystem path.
    sdk.files.iter().find(|f| f.path == path).ok_or_else(|| "只能读取内置游戏SDK索引返回的精确相对文件名".into())
}
fn checked_query(query: &str, cursor: usize, limit: usize) -> Result<(), String> {
    if query.trim().is_empty() || query.chars().count() > 256 || query.contains(['\n', '\r', '\0']) || cursor > 20000 || !(1..=50).contains(&limit) { return Err("SDK搜索需1..256字关键词、cursor=0..20000、limit=1..50；仅支持字面关键词".into()); } Ok(())
}
fn sdk_read(path: &str, start_line: usize, line_count: usize) -> Result<Value, String> {
    let sdk=index()?;let file=exact_file(sdk,path)?;
    if start_line==0 || start_line>file.lines.max(1) || !(1..=200).contains(&line_count) { return Err("SDK读取需有效行号及line_count=1..200".into()); }
    let text=source(sdk,file);let mut rows=Vec::new();let mut size=0;
    for (i,line) in text.lines().enumerate().skip(start_line-1).take(line_count) {
        if size+line.chars().count()>24000 { break; }size+=line.chars().count();rows.push(json!({"line":i+1,"text":line}));
    }
    let next=start_line+rows.len();Ok(json!({"path":path,"total_lines":file.lines,"total_characters":text.chars().count(),"start_line":start_line,"next_line":if next<=file.lines {Some(next)}else{None},"lines":rows,"note":NOTE}))
}
fn rg_executable(cache: &Path) -> Result<PathBuf, String> {
    let digest=hex::encode(Sha256::digest(RG));let dir=cache.join(format!("coding-ripgrep-{}",&digest[..16]));fs::create_dir_all(&dir).map_err(|e|e.to_string())?;
    let path=dir.join("rg.exe");let matches=fs::read(&path).map(|b|Sha256::digest(&b)==Sha256::digest(RG)).unwrap_or(false);
    if !matches { let temp=dir.join(format!("rg-{}.tmp",uuid::Uuid::new_v4()));fs::write(&temp,RG).map_err(|e|e.to_string())?;
        if path.exists(){fs::remove_file(&path).map_err(|e|e.to_string())?;}fs::rename(&temp,&path).map_err(|e|e.to_string())?;
    }
    if fs::read(&path).map(|b|Sha256::digest(&b)!=Sha256::digest(RG)).unwrap_or(true) { return Err("内置ripgrep校验失败".into()); }Ok(path)
}
struct SearchChild(Child);
impl Drop for SearchChild { fn drop(&mut self) { let _=self.0.kill();let _=self.0.wait(); } }
fn sdk_search(cache: &Path, query: &str, kind: &str, file_name: &str, cursor: usize, limit: usize) -> Result<Value, String> {
    checked_query(query,cursor,limit)?;let sdk=index()?;
    if kind=="files" { let q=query.to_lowercase();let files:Vec<_>=sdk.files.iter().filter(|f|f.path.to_lowercase().contains(&q)).collect();let end=(cursor+limit).min(files.len());
        return Ok(json!({"sdk_files":sdk.files.len(),"total":files.len(),"cursor":cursor,"next_cursor":if end<files.len(){Some(end)}else{None},"files":files.iter().skip(cursor).take(limit).map(|f|json!({"path":f.path,"lines":f.lines,"characters":source(sdk,f).chars().count()})).collect::<Vec<_>>(),"note":NOTE})); }
    if !kind.is_empty() && kind!="text" { return Err("SDK搜索kind只能为text或files".into()); }
    let selected=if file_name.is_empty(){None}else{Some(exact_file(sdk,file_name)?)};
    let bytes=sdk.text.clone();let (start,end)=selected.map(|f|(f.start,f.end)).unwrap_or((0,bytes.len()));
    let mut cmd=Command::new(rg_executable(cache)?);
    // No shell, path, regex, environment configuration or arbitrary arguments.
    // rg only sees the embedded game SDK on stdin, never the user's disk.
    cmd.args(["--no-config","--json","--fixed-strings","--ignore-case","--text","--color=never","--threads=1","-e",query,"--","-"]).stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::null());
    #[cfg(windows)] { use std::os::windows::process::CommandExt;cmd.creation_flags(0x08000000); }
    let mut child=SearchChild(cmd.spawn().map_err(|e|format!("内置ripgrep无法启动：{e}"))?);
    let mut input=child.0.stdin.take().ok_or("SDK搜索输入不可用")?;let output=child.0.stdout.take().ok_or("SDK搜索输出不可用")?;
    let writer=std::thread::spawn(move||{let _=input.write_all(&bytes[start..end]);});
    let (tx,rx)=std::sync::mpsc::sync_channel(8);
    let reader=std::thread::spawn(move||{for line in BufReader::new(output).lines(){if tx.send(line).is_err(){break;}}});
    let started=Instant::now();let mut matches=Vec::new();let mut found=0;let mut more=false;
    let result=(||{loop {
        let remaining=Duration::from_secs(8).checked_sub(started.elapsed()).ok_or("SDK搜索超时，请缩小到具体文件或更明确的关键词")?;
        let line=match rx.recv_timeout(remaining){Ok(v)=>v.map_err(|e|e.to_string())?,Err(std::sync::mpsc::RecvTimeoutError::Disconnected)=>break,Err(_)=>return Err("SDK搜索超时，请缩小到具体文件或更明确的关键词".to_owned())};
        let value:Value=serde_json::from_str(&line).map_err(|_|"SDK搜索返回无效索引")?;if value["type"]!="match"{continue;}
        if found<cursor {found+=1;continue;}if matches.len()==limit {more=true;break;}
        let line_number=value["data"]["line_number"].as_u64().ok_or("SDK搜索缺少行号")?;
        let (file,number)=if let Some(file)=selected {(file,line_number)}else{let at=sdk.files.partition_point(|f|f.first_line<=line_number);let file=sdk.files.get(at.saturating_sub(1)).ok_or("SDK搜索行号无效")?;(file,line_number-file.first_line+1)};
        let text=value["data"]["lines"]["text"].as_str().unwrap_or("").trim_end_matches(['\r','\n']);let preview:String=text.chars().take(1800).collect();
        matches.push(json!({"path":file.path,"line":number,"text":preview,"line_truncated":text.chars().count()>1800}));found+=1;
    }
    Ok(json!({"engine":"ripgrep 15.2.0 / literal","sdk_files":sdk.files.len(),"cursor":cursor,"next_cursor":if more{Some(cursor+matches.len())}else{None},"matches":matches,"note":NOTE}))})();
    drop(rx);if more||result.is_err(){let _=child.0.kill();}let status=child.0.wait();let _=writer.join();let _=reader.join();
    if result.is_ok() && !more && !status.map(|s|s.success()||s.code()==Some(1)).unwrap_or(false){return Err("SDK搜索进程未正常完成".into());}result
}
pub fn execute(request: SdkRequest, cache: &Path) -> Result<Value, String> {
    // Serialize the bounded read/search worker. Never use the UE/game thread.
    static GATE:Mutex<()>=Mutex::new(());let _guard=GATE.try_lock().map_err(|_|"SDK搜索忙，请稍后重试")?;
    match request { SdkRequest::Read{path,start_line,line_count}=>sdk_read(&path,start_line,line_count),SdkRequest::Search{query,kind,file,cursor,limit}=>sdk_search(cache,&query,&kind,&file,cursor,limit) }
}

// Tauri boundary: no caller-specified root or arbitrary process/file command.
#[tauri::command]
pub async fn coding_ai_sdk(request: SdkRequest, app: tauri::AppHandle, state: tauri::State<'_,crate::AppState>) -> Result<Value, String> {
    use tauri::Manager;
    let ipc=state.ipc.clone();crate::require_connection(&ipc)?;let cache=app.path().app_cache_dir().map_err(|e|e.to_string())?;
    tauri::async_runtime::spawn_blocking(move||{crate::require_connection(&ipc)?;let result=execute(request,&cache)?;crate::require_connection(&ipc)?;Ok(result)}).await.map_err(|_|"SDK搜索工作线程失败".to_owned())?
}
