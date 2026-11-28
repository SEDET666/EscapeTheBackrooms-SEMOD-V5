//! A development build is a real SEPLUG staged by the editor and consumed once
//! by the main window. Only server-owned paths cross this bridge.
use super::*;
use std::time::{Duration, Instant};

#[derive(Deserialize)]
#[serde(tag = "action", rename_all = "snake_case", deny_unknown_fields)]
pub(super) enum Request {
    Stage { file_id: String, manifest: Value, source: String, ui: Value, #[serde(default)] disable_global: bool },
    Pending,
    Take { id: String },
    Status { id: String },
    Complete { id: String, status: Completion, #[serde(default)] error: String },
}

#[derive(Deserialize)]
#[serde(rename_all = "snake_case")]
pub(super) enum Completion { Loaded, Failed, Cancelled }

struct StagedFile { directory: PathBuf }
impl StagedFile {
    fn path(&self) -> PathBuf { self.directory.join("draft.seplug") }
}
impl Drop for StagedFile {
    fn drop(&mut self) {
        // No recursive deletion and no caller-controlled paths.
        let _ = fs::remove_file(self.path());
        let _ = fs::remove_file(self.directory.join("draft.seplug.tmp"));
        let _ = fs::remove_dir(&self.directory);
    }
}

struct Job {
    id: String, file_id: String, plugin_id: String, name: String,
    status: &'static str, error: String, disable_global: bool,
    created: Instant, claimed: Option<Instant>, staged: Option<StagedFile>,
}
impl Job {
    fn terminal(&self) -> bool { matches!(self.status, "loaded" | "failed" | "cancelled") }
    fn summary(&self) -> Value {
        json!({"id":self.id,"file_id":self.file_id,"plugin_id":self.plugin_id,"name":self.name,"status":self.status,"error":self.error})
    }
}

#[derive(Default)]
pub(super) struct Host { jobs: Mutex<HashMap<String, Job>> }
impl Host {
    fn expire(jobs: &mut HashMap<String, Job>) {
        for job in jobs.values_mut() {
            if job.status == "pending" && job.created.elapsed() > Duration::from_secs(300) {
                job.status = "failed";job.error = "主界面未领取开发插件，请重新加载".into();job.staged.take();
            }
            if job.status == "loading" && job.claimed.is_some_and(|at|at.elapsed()>Duration::from_secs(120)) {
                job.status="failed";job.error="主界面加载中断，请检查已加载插件状态后手动重试".into();job.staged.take();
            }
        }
        if jobs.len() >= 64 {
            let mut old: Vec<_> = jobs.values().filter(|j| j.terminal()).map(|j| (j.id.clone(), j.created)).collect();
            old.sort_by_key(|(_, time)| *time);
            for (id, _) in old.into_iter().take(jobs.len().saturating_sub(48)) { jobs.remove(&id); }
        }
    }
    fn reserve(&self, file_id: String, manifest: &Value, disable_global: bool) -> Result<(String, PathBuf), String> {
        Uuid::parse_str(&file_id).map_err(|_| "开发文件身份无效".to_string())?;
        let plugin_id = manifest["plugin_id"].as_str().ok_or("插件 plugin_id 非法")?.to_string();
        if plugin_id.is_empty() || plugin_id.len() > 64 || !plugin_id.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_' || b == b'-') { return Err("插件 plugin_id 非法".into()); }
        let name = manifest["name"].as_str().ok_or("插件名称不能为空")?.trim().to_string();
        if name.is_empty() || name.chars().count() > 200 { return Err("插件名称为空或过长".into()); }
        let mut jobs = self.jobs.lock();Self::expire(&mut jobs);
        if jobs.values().filter(|j| !j.terminal()).count() >= 16 { return Err("开发插件加载队列已满".into()); }
        if jobs.values().any(|j| !j.terminal() && (j.file_id == file_id || j.plugin_id == plugin_id)) { return Err("此文件或插件正在加载，请等待完成".into()); }
        let id = Uuid::new_v4().to_string();
        let staged = StagedFile { directory: std::env::temp_dir().join("SEMOD-V5-Development").join(&id) };
        let path = staged.path();
        jobs.insert(id.clone(),Job { id:id.clone(),file_id,plugin_id,name,status:"building",error:String::new(),disable_global,created:Instant::now(),claimed:None,staged:Some(staged) });
        Ok((id,path))
    }
    fn staged(&self, id: &str) -> Result<Value,String> {
        let mut jobs = self.jobs.lock();let job = jobs.get_mut(id).ok_or("开发插件任务不存在")?;
        if job.status != "building" { return Err("开发插件任务状态无效".into()); }
        job.status = "pending";Ok(job.summary())
    }
    fn failed(&self, id: &str, error: &str) {
        if let Some(job) = self.jobs.lock().get_mut(id) { job.status="failed";job.error=error.chars().take(4000).collect();job.staged.take(); }
    }
    fn pending(&self) -> Value {
        let mut jobs=self.jobs.lock();Self::expire(&mut jobs);
        let mut pending:Vec<_>=jobs.values().filter(|j|j.status=="pending").collect();pending.sort_by_key(|j|j.created);
        json!({"jobs":pending.iter().map(|j|j.summary()).collect::<Vec<_>>()})
    }
    fn take(&self, id: &str) -> Result<Value,String> {
        let mut jobs=self.jobs.lock();Self::expire(&mut jobs);let job=jobs.get_mut(id).ok_or("开发插件任务不存在")?;
        if job.status!="pending" { return Err("开发插件已领取或已结束".into()); }
        let path=job.staged.as_ref().ok_or("开发插件暂存文件不存在")?.path();job.status="loading";job.claimed=Some(Instant::now());
        Ok(json!({"id":job.id,"file_id":job.file_id,"plugin_id":job.plugin_id,"name":job.name,"path":path,"disable_global":job.disable_global}))
    }
    fn status(&self, id:&str) -> Result<Value,String> {
        let mut jobs=self.jobs.lock();Self::expire(&mut jobs);jobs.get(id).map(Job::summary).ok_or_else(||"开发插件任务不存在或已过期".into())
    }
    fn complete(&self,id:&str,status:Completion,error:String) -> Result<Value,String> {
        let mut jobs=self.jobs.lock();let job=jobs.get_mut(id).ok_or("开发插件任务不存在")?;
        if job.status!="loading" { return Err("开发插件尚未领取或已结束".into()); }
        job.status=match status {Completion::Loaded=>"loaded",Completion::Failed=>"failed",Completion::Cancelled=>"cancelled"};
        job.error=error.chars().take(4000).collect();job.staged.take();Ok(job.summary())
    }
}

fn allowed(window:&str,request:&Request) -> bool {
    match request {Request::Stage{..}|Request::Status{..}=>window=="secommand",_=>window=="main"}
}

#[tauri::command]
pub(super) async fn development_plugin(request:Request,window:tauri::WebviewWindow,app:tauri::AppHandle,state:tauri::State<'_,AppState>) -> Result<Value,String> {
    if !allowed(window.label(),&request) { return Err("开发插件操作不允许从此窗口发起".into()); }
    let host=state.development_plugins.clone();let ipc=state.ipc.clone();
    tauri::async_runtime::spawn_blocking(move || {
        require_connection(&ipc)?;
        match request {
            Request::Stage{file_id,manifest,source,ui,disable_global}=>{
                // Use the regular SEPLUG validator; development builds have no
                // separate byte ceiling for source, layout or manifest.
                let(id,path)=host.reserve(file_id,&manifest,disable_global)?;
                let result: Result<Value,String>=(|| {
                    build_plugin_impl(PluginBuildRequest{path:path.to_string_lossy().into_owned(),manifest,source,ui,password:String::new(),unreadable:false})?;
                    inspect_plugin_impl(PluginInspectRequest{path:path.to_string_lossy().into_owned(),password:String::new()})?;
                    require_connection(&ipc)?;let result=host.staged(&id)?;
                    // Notification is a wake-up only. Main can recover pending
                    // jobs if this event precedes its listener registration.
                    let _=app.emit_to("main","development-plugin-pending",json!({"id":id}));Ok(result)
                })();
                if let Err(ref error)=result {host.failed(&id,error);}result
            }
            Request::Pending=>Ok(host.pending()),
            Request::Take{id}=>host.take(&id),
            Request::Status{id}=>host.status(&id),
            Request::Complete{id,status,error}=>host.complete(&id,status,error),
        }
    }).await.map_err(|_|"开发插件打包线程失败".to_string())?
}

#[cfg(test)]
mod tests {
    use super::*;
    fn manifest()->Value {json!({"plugin_id":"dev_fixture","name":"开发插件"})}
    #[test] fn stage_take_complete_is_single_consumer_and_cleans_exact_temp_files() {
        let host=Host::default();let(id,path)=host.reserve(Uuid::new_v4().to_string(),&manifest(),false).unwrap();
        fs::create_dir_all(path.parent().unwrap()).unwrap();fs::write(&path,b"fixture").unwrap();host.staged(&id).unwrap();
        assert_eq!(host.pending()["jobs"].as_array().unwrap().len(),1);assert_eq!(host.take(&id).unwrap()["path"],path.to_string_lossy().as_ref());assert!(host.take(&id).is_err());
        host.complete(&id,Completion::Loaded,String::new()).unwrap();assert!(!path.exists());assert!(!path.parent().unwrap().exists());assert_eq!(host.status(&id).unwrap()["status"],"loaded");assert!(host.complete(&id,Completion::Loaded,String::new()).is_err());
    }
    #[test] fn duplicate_file_or_plugin_is_rejected_until_terminal() {
        let host=Host::default();let file=Uuid::new_v4().to_string();let(id,_)=host.reserve(file.clone(),&manifest(),true).unwrap();
        assert!(host.reserve(file.clone(),&json!({"plugin_id":"other","name":"另一个"}),false).is_err());assert!(host.reserve(Uuid::new_v4().to_string(),&manifest(),false).is_err());
        host.failed(&id,"failed");assert!(host.reserve(file,&manifest(),false).is_ok());
    }
    #[test] fn invalid_identity_and_cross_window_operations_are_rejected() {
        let host=Host::default();assert!(host.reserve("../../path".into(),&manifest(),false).is_err());assert!(host.reserve(Uuid::new_v4().to_string(),&json!({"plugin_id":"../bad","name":"test"}),false).is_err());
        assert!(allowed("main",&Request::Pending));assert!(!allowed("secommand",&Request::Pending));assert!(!allowed("plugin-preview",&Request::Status{id:"x".into()}));
        assert!(serde_json::from_value::<Request>(json!({"action":"stage","file_id":Uuid::new_v4(),"manifest":manifest(),"source":"","ui":{},"path":"C:/arbitrary"})).is_err());
    }
    #[test] fn expired_unclaimed_jobs_fail_and_release_staging() {
        let host=Host::default();let(id,path)=host.reserve(Uuid::new_v4().to_string(),&manifest(),false).unwrap();fs::create_dir_all(path.parent().unwrap()).unwrap();fs::write(&path,b"fixture").unwrap();host.staged(&id).unwrap();
        host.jobs.lock().get_mut(&id).unwrap().created=Instant::now()-Duration::from_secs(301);assert_eq!(host.status(&id).unwrap()["status"],"failed");assert!(!path.exists());assert!(host.take(&id).is_err());
    }
    #[test] fn interrupted_claims_expire_without_replaying_installation() {
        let host=Host::default();let(id,path)=host.reserve(Uuid::new_v4().to_string(),&manifest(),false).unwrap();fs::create_dir_all(path.parent().unwrap()).unwrap();fs::write(&path,b"fixture").unwrap();host.staged(&id).unwrap();host.take(&id).unwrap();
        host.jobs.lock().get_mut(&id).unwrap().claimed=Some(Instant::now()-Duration::from_secs(121));assert_eq!(host.status(&id).unwrap()["status"],"failed");assert!(!path.exists());assert!(host.take(&id).is_err());
    }
    #[test] fn staging_produces_real_loadable_seplug_and_managed_copy_survives_cleanup() {
        let host=Host::default();let m=json!({"schema":1,"plugin_id":"dev_fixture","name":"开发插件","source_file":"main.secmd","ui_file":"ui.json","calls_per_second":60,"run_global_code":false});
        let(id,path)=host.reserve(Uuid::new_v4().to_string(),&m,false).unwrap();let ui=json!({"rows":[{"controls":[{"type":"button","text":"运行","callback":"Click"}]}]});
        let source="let value=1;def Click(){value++;}";
        build_plugin_impl(PluginBuildRequest{path:path.to_string_lossy().into_owned(),manifest:m,source:source.into(),ui:ui.clone(),password:String::new(),unreadable:false}).unwrap();
        let bundle=inspect_plugin_impl(PluginInspectRequest{path:path.to_string_lossy().into_owned(),password:String::new()}).unwrap();assert_eq!(bundle["source"],source);assert_eq!(bundle["ui"],ui);
        host.staged(&id).unwrap();host.take(&id).unwrap();let persisted=path.parent().unwrap().with_file_name(format!("managed-{}.seplug",Uuid::new_v4()));fs::copy(&path,&persisted).unwrap();host.complete(&id,Completion::Loaded,String::new()).unwrap();
        assert!(!path.exists());let installed=inspect_plugin_impl(PluginInspectRequest{path:persisted.to_string_lossy().into_owned(),password:String::new()}).unwrap();assert_eq!(installed["manifest"]["plugin_id"],"dev_fixture");fs::remove_file(persisted).unwrap();
    }
}
