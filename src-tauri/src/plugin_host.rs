//! Narrow, instance-scoped plugin resources. No generic invoke, filesystem or HTTP bridge.
use super::*;
use std::collections::VecDeque;
use std::time::{Duration, Instant};
#[path="plugin_files.rs"] mod files;

#[derive(Default)]
pub(crate) struct Host {
    scopes: Mutex<HashMap<String, Scope>>,
    // Orders release against requests already in flight, without blocking the key hook.
    lane: Mutex<()>,
}
struct Scope {
    plugin: String,
    window: String,
    seen: Instant,
    hotkeys: HashMap<String, Binding>,
    events: VecDeque<Value>,
    card: Option<Value>,
    world: u64,
    rules: Vec<Value>,
    rules_started: bool,
    files: HashMap<String,files::Grant>,
    native_started: bool,
}
struct Binding {
    key: i32,
    command: String,
    params: Value,
    down: bool,
    armed: bool,
    last_repeat: Instant,
}
impl Binding {
    // Returns (pressed, repeat, cancelled). Capturing a key cancels flight,
    // but must never execute a destructive release action or its callback.
    fn observe(&mut self, down: bool, captured: bool, now: Instant) -> Option<(bool,bool,bool)> {
        if captured {let was=self.down;self.down=false;self.armed=false;return was.then_some((false,false,true));}
        if !self.armed {if !down{self.armed=true;}return None;}
        if down==self.down && (!down||now.duration_since(self.last_repeat)<Duration::from_millis(70)){return None;}
        let repeat=down&&self.down;self.down=down;self.last_repeat=now;Some((down,repeat,false))
    }
}
fn valid_id(id: &str) -> bool {
    !id.is_empty() && id.len() <= 64 && id.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_' || b == b'-')
}
fn checked_json(value: &Value, limit: usize) -> Result<(), String> {
    fn walk(v: &Value, depth: usize) -> bool {
        if depth > 16 { return false; }
        match v {
            Value::Object(m) => m.len() <= 512 && m.iter().all(|(k,v)|
                !matches!(k.as_str(), "__proto__"|"prototype"|"constructor") && k.len() <= 256 && walk(v,depth+1)),
            Value::Array(a) => a.len() <= 1024 && a.iter().all(|v| walk(v,depth+1)),
            _ => true,
        }
    }
    if !walk(value,0) || serde_json::to_vec(value).map_err(|e|e.to_string())?.len() > limit {
        return Err("plugin_value_invalid_or_too_large".into());
    }
    Ok(())
}
fn validate_action(command: &str) -> Result<(), String> {
    if matches!(command, "native.hotkey.fly_state" | "native.hotkey.destroy_crosshair_actor" | "native.hotkey.destroy_all_entities") {
        return Ok(());
    }
    let manifest: Value = serde_json::from_str(include_str!("../../ui/data/native_feature_manifest.json"))
        .map_err(|error| error.to_string())?;
    if !manifest["features"].as_array().is_some_and(|features|
        features.iter().any(|entry| entry["command"].as_str() == Some(command))) {
        return Err("plugin_hotkey_action_not_allowed".into());
    }
    Ok(())
}

fn validate_rules(rules: &Value) -> Result<Vec<Value>, String> {
    let rows=rules.as_array().ok_or("plugin_rules_must_be_array")?;
    if rows.len()>128 { return Err("plugin_rule_limit".into()); }
    let mut result=Vec::new(); let mut seen=HashSet::new();
    for row in rows {
        let c=row["class_full_name"].as_str().unwrap_or("");
        let f=row["function_full_name"].as_str().unwrap_or("");
        if !(c.starts_with("Class ")||c.starts_with("BlueprintGeneratedClass ")) || !c.contains('.') ||
            !f.starts_with("Function ") || !f.contains('.') || c.len()>1024 || f.len()>1024 ||
            c.chars().chain(f.chars()).any(|ch| ch.is_control() || ch=='*' || ch=='?') {
            return Err("plugin_hook_requires_exact_paths".into());
        }
        if seen.insert((c.to_string(),f.to_string())) {result.push(json!({"class_full_name":c,"function_full_name":f}));}
    }
    Ok(result)
}
fn rule_function_name(row: &Value,metadata: &Value) -> Result<String,String> {
    if metadata["class_full_name"]!=row["class_full_name"] {return Err("plugin_hook_class_changed".into());}
    let full=row["function_full_name"].as_str().ok_or("plugin_hook_requires_exact_paths")?;
    let name=full.rsplit('.').next().filter(|n|!n.is_empty()).ok_or("plugin_hook_requires_exact_paths")?;
    // This DLL's hook registration takes a short function name and resolves the
    // first match along the class hierarchy. Check its exact path beforehand.
    let resolved=metadata["functions"].as_array().and_then(|rows|rows.iter().find(|r|r["name"].as_str()==Some(name)));
    if !resolved.is_some_and(|r|r["full_name"].as_str()==Some(full)) {return Err("plugin_hook_function_not_loaded_or_shadowed".into());}
    Ok(name.into())
}
fn player_identity_matches(players: &Value,index: usize,steam: &str) -> bool {
    let position=match players.get("player_indices") {
        Some(indices)=>indices.as_array().and_then(|rows|rows.iter().position(|v|v.as_u64()==Some(index as u64))),
        None=>Some(index),
    };
    position.and_then(|i|players["steam_ids"].get(i)).and_then(Value::as_str)==Some(steam)
}
fn storage_path(app: &tauri::AppHandle, id: &str) -> Result<PathBuf,String> {
    if !valid_id(id) { return Err("plugin_id_invalid".into()); }
    // Windows treats names case-insensitively and reserves CON/NUL/etc.
    // Hash the exact ID so different plugin IDs never alias those filenames.
    Ok(app.path().app_config_dir().map_err(|e|e.to_string())?.join("plugin-parameters").join(storage_name(id)))
}
fn storage_name(id: &str) -> String {format!("{}.json",hex::encode(Sha256::digest(id.as_bytes())))}
fn load_saved(app: &tauri::AppHandle, id: &str) -> Result<Value,String> {
    let path=storage_path(app,id)?;
    if !path.exists() { return Ok(json!({"parameters":{},"rules":[]})); }
    if fs::metadata(&path).map_err(|e|e.to_string())?.len()>128*1024 {return Err("plugin_config_too_large".into());}
    let value: Value=serde_json::from_slice(&fs::read(path).map_err(|e|e.to_string())?).map_err(|e|e.to_string())?;
    checked_json(&value,128*1024)?;
    if !value.is_object() || !value["parameters"].is_object() || !value["rules"].is_array() {
        return Err("plugin_config_invalid".into());
    }
    Ok(value)
}
fn save_part(app: &tauri::AppHandle,id: &str,key: &str,value: Value) -> Result<(),String> {
    let mut saved=load_saved(app,id)?;
    saved[key]=value;
    checked_json(&saved,128*1024)?;
    let path=storage_path(app,id)?;
    fs::create_dir_all(path.parent().unwrap()).map_err(|e|e.to_string())?;
    let temp=path.with_extension(format!("{}.tmp",Uuid::new_v4()));
    fs::write(&temp,serde_json::to_vec(&saved).map_err(|e|e.to_string())?).map_err(|e|e.to_string())?;
    #[cfg(windows)]
    let result = {
        use windows_sys::Win32::Storage::FileSystem::{MoveFileExW,MOVEFILE_REPLACE_EXISTING,MOVEFILE_WRITE_THROUGH};
        if unsafe {MoveFileExW(wide(&temp.to_string_lossy()).as_ptr(),wide(&path.to_string_lossy()).as_ptr(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)} == 0 {
            Err(std::io::Error::last_os_error().to_string())
        } else {Ok(())}
    };
    #[cfg(not(windows))]
    let result=fs::rename(&temp,&path).map_err(|e|e.to_string());
    if result.is_err() {let _=fs::remove_file(temp);} result
}
fn native(ipc: &Arc<Mutex<IpcClient>>,owner: &str,command: &str,params: Value) -> Result<Value,String> {
    if command != "openclaw.get_crosshair_trace" { validate_action(command)?; }
    if let Some(index)=params.get("player_index") {
        let index=index.as_u64().filter(|i|*i<=1023).ok_or("plugin_player_index_invalid")? as usize;
        if let Some(steam)=params.get("steam_id").and_then(Value::as_str).filter(|s|!s.is_empty()) {
            let players=ipc.lock().request("system.get_player_list",json!({})).map_err(|e|e.to_string())?;
            if !player_identity_matches(&players,index,steam){return Err("plugin_selected_player_changed_refresh_required".into());}
        }
    }
    ipc.lock().request("secommand.execute_native",json!({"native_command":command,
        "native_params":serde_json::to_string(&params).map_err(|e|e.to_string())?,"_secmd_owner":owner})).map_err(|e|e.to_string())
}
fn poll_scope(host: &Host,token: &str,label: &str) -> Result<Value,String> {
    // Polling does not take the IPC lane. Validate and drain under one lock,
    // including when close/reload/heartbeat expiry races this request.
    let mut scopes=host.scopes.lock();let scope=scopes.get_mut(token).ok_or("plugin_scope_closed")?;
    if scope.window!=label {return Err("plugin_scope_window_mismatch".into());}
    scope.seen=Instant::now();
    Ok(json!({"events":scope.events.drain(..).collect::<Vec<_>>()}))
}
fn release(app: &tauri::AppHandle,host: &Host,token: &str,ipc: &Arc<Mutex<IpcClient>>) {
    let scope=host.scopes.lock().remove(token);
    if let Some(scope)=scope {
        if scope.hotkeys.values().any(|b| b.command=="native.hotkey.fly_state" && b.down) {
            let _=native(ipc,token,"native.hotkey.fly_state",json!({"enabled":false}));
        }
        // Existing clear also cancels queued DLL dispatches for this owner.
        if scope.rules_started || scope.native_started {let _=ipc.lock().request("secommand.hook.clear",json!({"owner_token":token}));}
        if scope.card.is_some() {let _=update_actor_card_window(app.clone(),false,json!({}));}
    }
}

#[tauri::command]
pub(crate) async fn plugin_host(app: tauri::AppHandle,window: tauri::Window,
    state: tauri::State<'_,AppState>,operation: String,token: Option<String>,plugin_id: Option<String>,params: Option<Value>) -> Result<Value,String> {
    if !matches!(window.label(),"main"|"secommand"|"plugin-preview") {return Err("plugin_host_window_forbidden".into());}
    let label=window.label().to_string(); let host=state.plugin_host.clone();let ipc=state.ipc.clone();
    tauri::async_runtime::spawn_blocking(move || {
        let p=params.unwrap_or(json!({}));checked_json(&p,if operation=="file.write"{8*1024*1024+4096}else{72*1024})?;
        let _lane=if operation=="scope.poll" || operation.starts_with("dialog.") {None} else {Some(host.lane.lock())};
        if operation=="scope.open" {
            require_connection(&ipc)?;
            if label=="plugin-preview" {return Err("preview_requires_simulated_plugin_host".into());}
            let id=plugin_id.unwrap_or_default();if !valid_id(&id) {return Err("plugin_id_invalid".into());}
            let previous:Vec<_>=host.scopes.lock().iter().filter(|(_,s)|s.plugin==id && s.window==label).map(|(t,_)|t.clone()).collect();
            for previous in previous {release(&app,&host,&previous,&ipc);}
            if host.scopes.lock().len()>=64 {return Err("plugin_scope_limit".into());}
            let token=Uuid::new_v4().to_string();
            host.scopes.lock().insert(token.clone(),Scope{plugin:id,window:label,seen:Instant::now(),
                hotkeys:HashMap::new(),events:VecDeque::new(),card:None,world:0,rules:Vec::new(),rules_started:false,files:HashMap::new(),native_started:false});
            return Ok(json!({"token":token}));
        }
        let token=token.ok_or("plugin_scope_required")?;
        if operation=="scope.poll" {return poll_scope(&host,&token,&label);}
        let id={let mut scopes=host.scopes.lock();let scope=scopes.get_mut(&token).ok_or("plugin_scope_closed")?;
            if scope.window!=label {return Err("plugin_scope_window_mismatch".into());}
            scope.seen=Instant::now();scope.plugin.clone()};
        if operation=="scope.close" {release(&app,&host,&token,&ipc);return Ok(json!(true));}
        if !matches!(operation.as_str(), "hotkey.unregister" | "card.close" | "scope.world") { require_connection(&ipc)?; }
        match operation.as_str() {
            "parameters.load" => Ok(load_saved(&app,&id)?["parameters"].clone()),
            "parameters.save" => {
                let value=p.get("value").cloned().ok_or("plugin_parameters_missing")?;
                if !value.is_object(){return Err("plugin_parameters_must_be_object".into());}
                checked_json(&value,64*1024)?;save_part(&app,&id,"parameters",value)?;Ok(json!(true))
            },
            "hotkey.register" => {
                let key=p["key"].as_str().unwrap_or("");
                #[cfg(windows)] let vk=virtual_key_code(key).ok_or("plugin_hotkey_invalid")?;
                #[cfg(not(windows))] let vk={let _=key;return Err("windows_required".into());0};
                let config=app.state::<AppState>().hotkeys.lock().clone();
                if [&config.open_menu,&config.fly,&config.destroy_actor,&config.destroy_all_entities].into_iter().any(|k|virtual_key_code(k)==Some(vk)) || config.custom.iter().any(|b|virtual_key_code(&b.key)==Some(vk)) {return Err("plugin_hotkey_conflicts_with_main_binding".into());}
                let command=p["command"].as_str().unwrap_or("");
                if !command.is_empty() { validate_action(command)?; }
                if command=="native.hotkey.fly_state" && !config.fly.trim().is_empty(){return Err("plugin_flight_conflicts_with_main_binding".into());}
                let params=p.get("params").cloned().unwrap_or(json!({}));
                if !params.is_object(){return Err("plugin_hotkey_params_invalid".into());}checked_json(&params,16*1024)?;
                let mut scopes=host.scopes.lock();
                if scopes.values().any(|s|s.hotkeys.values().any(|b|b.key==vk || command=="native.hotkey.fly_state" && b.command==command)) {return Err("plugin_hotkey_already_registered".into());}
                let s=scopes.get_mut(&token).unwrap();if s.hotkeys.len()>=32{return Err("plugin_hotkey_limit".into());}
                let id=Uuid::new_v4().to_string();
                s.hotkeys.insert(id.clone(),Binding{key:vk,command:command.into(),params,down:false,armed:false,last_repeat:Instant::now()});
                Ok(json!({"id":id}))
            },
            "hotkey.unregister" => {
                let b=host.scopes.lock().get_mut(&token).unwrap().hotkeys.remove(p["id"].as_str().unwrap_or(""));
                if b.is_some_and(|b|b.command=="native.hotkey.fly_state"&&b.down) {
                    native(&ipc,&token,"native.hotkey.fly_state",json!({"enabled":false}))?;
                }
                Ok(json!(true))
            },
            "card.open"|"card.update" => {
                let player=p["player_index"].as_i64().unwrap_or(0);if !(0..=1023).contains(&player){return Err("plugin_player_index_invalid".into());}
                let mut scopes=host.scopes.lock();
                if scopes.iter().any(|(t,s)|t!=&token&&s.card.is_some()){return Err("plugin_actor_card_in_use".into());}
                // Only a trace query's target may be supplied, never HTML or arbitrary window data.
                let mut target=json!({"player_index":player});
                for key in ["steam_id","player_name","steam_name","selected_player_index"] {
                    if let Some(v)=p.get(key){target[key]=v.clone();}
                }
                scopes.get_mut(&token).unwrap().card=Some(target);Ok(json!(true))
            },
            "card.close" => {let owned=host.scopes.lock().get_mut(&token).unwrap().card.take().is_some();
                if owned {update_actor_card_window(app,false,json!({}))?;}Ok(json!(true))},
            "scope.world" => {
                let (card,fly)={let mut scopes=host.scopes.lock();let s=scopes.get_mut(&token).unwrap();s.world+=1;let card=s.card.take().is_some();s.events.clear();
                    let fly=s.hotkeys.values().any(|b|b.command=="native.hotkey.fly_state"&&b.down);
                    for b in s.hotkeys.values_mut(){b.armed=false;b.down=false;}(card,fly)};
                if fly{let _=native(&ipc,&token,"native.hotkey.fly_state",json!({"enabled":false}));}
                if card{let _=update_actor_card_window(app,false,json!({}));}Ok(json!(true))
            },
            "dialog.file" => {
                let kind=p["kind"].as_str().unwrap_or("audio");
                if kind=="audio" {let chosen=choose_audio(english_ui(&app))?;if !host.scopes.lock().contains_key(&token){return Err("plugin_scope_closed".into());}return Ok(json!(chosen));}
                if host.scopes.lock().get(&token).ok_or("plugin_scope_closed")?.files.len()>=32{return Err("plugin_file_grant_limit".into());}
                let chosen=files::choose(kind,english_ui(&app))?;
                let mut scopes=host.scopes.lock();let scope=scopes.get_mut(&token).ok_or("plugin_scope_closed")?;
                scope.seen=Instant::now();
                if let Some(grant)=chosen{let id=Uuid::new_v4().to_string();let name=files::name(&grant);scope.files.insert(id.clone(),grant);Ok(json!({"grant":id,"name":name,"kind":kind}))}else{Ok(Value::Null)}
            },
            "file.read" | "file.write" => {
                let grant=p["grant"].as_str().or_else(||p["grant"]["grant"].as_str()).ok_or("plugin_file_grant_required")?;
                let scopes=host.scopes.lock();let scope=scopes.get(&token).ok_or("plugin_scope_closed")?;
                let grant=scope.files.get(grant).ok_or("plugin_file_grant_not_owned")?;
                if operation=="file.read"{Ok(json!(files::read(grant)?))}else{files::write(grant,p["text"].as_str().ok_or("plugin_file_text_required")?)?;Ok(json!(true))}
            },
            "dialog.confirm" => {
                let message=p["message"].as_str().ok_or("plugin_confirmation_required")?;
                if message.is_empty()||message.len()>4000{return Err("plugin_confirmation_too_long".into());}
                let result=confirm(&id,message,english_ui(&app));
                if !host.scopes.lock().contains_key(&token){return Err("plugin_scope_closed".into());}Ok(json!(result))
            },
            "rules.load"|"rules.save"|"rules.restore" => {
                if operation=="rules.load" {return Ok(json!(validate_rules(&load_saved(&app,&id)?["rules"])?));}
                if operation=="rules.save" {
                    let rows=validate_rules(&p["rules"])?;save_part(&app,&id,"rules",json!(rows))?;return Ok(json!(true));
                }
                let rows=validate_rules(&load_saved(&app,&id)?["rules"])?;
                let old=host.scopes.lock().get_mut(&token).unwrap().rules.clone();
                if !rows.is_empty()||!old.is_empty(){host.scopes.lock().get_mut(&token).unwrap().rules_started=true;}
                let mut active=old.clone();
                // Update bookkeeping after each successful mutation. A failed
                // resolution must not orphan earlier hooks or duplicate them on retry.
                for rule in old.iter().filter(|r|!rows.iter().any(|a|a["class_full_name"]==r["class_full_name"]&&a["function_full_name"]==r["function_full_name"])) {
                    ipc.lock().request("secommand.hook.destroy",json!({"owner_token":token,"hook_id":rule["id"]})).map_err(|e|e.to_string())?;
                    active.retain(|r|r["id"]!=rule["id"]);
                    host.scopes.lock().get_mut(&token).unwrap().rules=active.clone();
                }
                for row in rows {
                    if active.iter().any(|r|r["class_full_name"]==row["class_full_name"]&&r["function_full_name"]==row["function_full_name"]){continue;}
                    let metadata=ipc.lock().request("secommand.hook.get_functions",json!({"class_index":-1,"class_full_name":row["class_full_name"]})).map_err(|e|e.to_string())?;
                    let function=rule_function_name(&row,&metadata)?;
                    let result=ipc.lock().request("secommand.hook.register",json!({"owner_token":token,
                        "class_name":row["class_full_name"],"function_name":function,"observe":false,"block":true})).map_err(|e|e.to_string())?;
                    if result["hook_id"].as_u64().is_none() || result["class_full_name"]!=row["class_full_name"] || result["function_full_name"]!=row["function_full_name"] {
                        release(&app,&host,&token,&ipc);return Err("plugin_hook_identity_changed".into());
                    }
                    let mut rule=row;rule["id"]=result["hook_id"].clone();active.push(rule);
                    host.scopes.lock().get_mut(&token).unwrap().rules=active.clone();
                }
                host.scopes.lock().get_mut(&token).unwrap().rules=active.clone();Ok(json!(active))
            },
            _=>Err("plugin_host_operation_forbidden".into()),
        }
    }).await.map_err(|e|e.to_string())?
}


#[cfg(windows)]
fn choose_audio(en: bool) -> Result<Option<String>,String> {
    use windows_sys::Win32::UI::Controls::Dialogs::{GetOpenFileNameW,OPENFILENAMEW,OFN_EXPLORER,OFN_FILEMUSTEXIST,OFN_PATHMUSTEXIST,OFN_HIDEREADONLY};
    let filter:Vec<u16>="Audio (*.mp3;*.wav)\0*.mp3;*.wav\0\0".encode_utf16().collect();
    let title=wide(if en {"Select plugin audio file"} else {"选择插件音频文件"});let mut path=vec![0u16;32768];
    let mut dialog:OPENFILENAMEW=unsafe{std::mem::zeroed()};dialog.lStructSize=std::mem::size_of::<OPENFILENAMEW>() as u32;
    dialog.lpstrFilter=filter.as_ptr();dialog.lpstrTitle=title.as_ptr();dialog.lpstrFile=path.as_mut_ptr();dialog.nMaxFile=path.len() as u32;
    dialog.Flags=OFN_EXPLORER|OFN_FILEMUSTEXIST|OFN_PATHMUSTEXIST|OFN_HIDEREADONLY;
    if unsafe{GetOpenFileNameW(&mut dialog)}==0{return Ok(None);}
    let path=PathBuf::from(String::from_utf16_lossy(&path[..path.iter().position(|v|*v==0).unwrap_or(path.len())]));
    let path=path.canonicalize().map_err(|e|e.to_string())?;
    if !path.is_file() || !path.extension().is_some_and(|e|e.eq_ignore_ascii_case("mp3")||e.eq_ignore_ascii_case("wav")){return Err("plugin_audio_file_required".into());}
    Ok(Some(path.to_string_lossy().into_owned()))
}
#[cfg(not(windows))] fn choose_audio(en: bool)->Result<Option<String>,String>{Ok(None)}
#[cfg(windows)]
fn confirm(id:&str,message:&str,en:bool)->bool{
    use windows_sys::Win32::UI::WindowsAndMessaging::{MessageBoxW,MB_YESNO,MB_ICONQUESTION,MB_DEFBUTTON2,IDYES};
    unsafe{MessageBoxW(std::ptr::null_mut(),wide(message).as_ptr(),wide(&if en {format!("Plugin {id} requests confirmation")} else {format!("插件 {id} 请求确认")}).as_ptr(),MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2)==IDYES}
}
#[cfg(not(windows))]fn confirm(_:&str,_:&str,_:bool)->bool{false}

// The physical listener produces bounded observations; only this worker sends game requests.
#[cfg(windows)]
pub(crate) fn start(app: tauri::AppHandle) {
    let state=app.state::<AppState>();let host=state.plugin_host.clone();let ipc=state.ipc.clone();let capture=state.hotkey_capture.clone();
    std::thread::spawn(move || {
        use windows_sys::Win32::UI::Input::KeyboardAndMouse::GetAsyncKeyState;
        let events=keyboard_events::listen(capture.clone());
        let mut last_connection_check=Instant::now()-Duration::from_secs(2);let mut last_card=Instant::now();
        loop {
            std::thread::sleep(Duration::from_millis(16));
            let _lane=host.lane.lock();
            let expired:Vec<_>=host.scopes.lock().iter().filter(|(_,s)|s.seen.elapsed()>Duration::from_millis(1500)).map(|(t,_)|t.clone()).collect();
            for token in expired{release(&app,&host,&token,&ipc);}
            if host.scopes.lock().is_empty(){if let Some(e)=&events{e.try_iter().for_each(drop);}continue;}
            if last_connection_check.elapsed()>=Duration::from_secs(1) {
                last_connection_check=Instant::now();if require_connection(&ipc).is_err(){
                    let tokens:Vec<_>=host.scopes.lock().keys().cloned().collect();for t in tokens{release(&app,&host,&t,&ipc);}continue;
                }
            }
            let config=app.state::<AppState>().hotkeys.lock().clone();
            let conflicts:Vec<_>=host.scopes.lock().iter().filter(|(_,s)|s.hotkeys.values().any(|b|
                [&config.open_menu,&config.fly,&config.destroy_actor,&config.destroy_all_entities].into_iter().any(|k|virtual_key_code(k)==Some(b.key)) ||
                config.custom.iter().any(|c|virtual_key_code(&c.key)==Some(b.key)) || b.command=="native.hotkey.fly_state"&&!config.fly.trim().is_empty())).map(|(t,_)|t.clone()).collect();
            for token in conflicts {release(&app,&host,&token,&ipc);}
            let physical:Vec<_>=events.as_ref().map(|e|e.try_iter().take(512).collect()).unwrap_or_default();
            let captured=capture.load(Ordering::Relaxed);let mut actions=Vec::new();let mut overflow=Vec::new();
            {let mut scopes=host.scopes.lock();
                for (token,s) in scopes.iter_mut(){
                    for (id,b) in s.hotkeys.iter_mut(){
                        let current=unsafe{(GetAsyncKeyState(b.key) as u16 & 0x8000)!=0};
                        let mut observations:Vec<(bool,bool)>=physical.iter().filter(|e|e.key==b.key).map(|e|(e.pressed,e.captured)).collect();
                        if events.is_none() || observations.last().is_none_or(|v|v.0!=current){observations.push((current,captured));}
                        for (down,edge_captured) in observations {
                            let Some((down,repeat,cancelled))=b.observe(down,captured||edge_captured,Instant::now()) else {continue;};
                            if cancelled {if b.command=="native.hotkey.fly_state"{actions.push((token.clone(),b.command.clone(),json!({"enabled":false})));}continue;}
                            s.events.push_back(json!({"id":id,"pressed":down,"released":!down,"repeat":repeat}));
                            if b.command=="native.hotkey.fly_state" {let mut p=b.params.clone();p["enabled"]=json!(down);actions.push((token.clone(),b.command.clone(),p));}
                            else if !down&&!b.command.is_empty(){actions.push((token.clone(),b.command.clone(),b.params.clone()));}
                        }
                    }
                    if s.events.len()>256{overflow.push(token.clone());}
                }
            }
            for token in overflow{release(&app,&host,&token,&ipc);}
            for (token,command,params) in actions {
                {let mut scopes=host.scopes.lock();let Some(scope)=scopes.get_mut(&token) else {continue;};scope.native_started=true;}
                if let Err(error)=native(&ipc,&token,&command,params) {
                    let _=app.emit("plugin-host-error",json!({"token":token,"error":error}));release(&app,&host,&token,&ipc);
                }
            }
            if last_card.elapsed()>=Duration::from_millis(100){
                last_card=Instant::now();
                let card=host.scopes.lock().iter().find_map(|(t,s)|s.card.clone().map(|p|(t.clone(),p)));
                if let Some((token,p))=card {
                    if let Some(scope)=host.scopes.lock().get_mut(&token){scope.native_started=true;}
                    let result=native(&ipc,&token,"openclaw.get_crosshair_trace",p);
                    let data=result.unwrap_or_else(|e|json!({"error":e}));
                    if host.scopes.lock().get(&token).is_some_and(|s|s.card.is_some()) {let _=update_actor_card_window(app.clone(),true,data);}
                }
            }
        }
    });
}
#[cfg(not(windows))]
pub(crate) fn start(_:tauri::AppHandle) {}

#[cfg(test)]
mod tests {
    use super::*;
    #[test] fn strict_actions_and_values(){
        assert!(validate_action("native.feature.WBP_ItemOpt.Button_Test5555").is_ok());
        assert!(validate_action("native.feature.WBP_PlayerPlay.Button_5").is_ok());
        for c in ["license.bootstrap","send_game_key","openclaw.agent.run","unknown","debug.invoke_function"]{assert!(validate_action(c).is_err());}
        assert!(!valid_id("../other"));assert!(!valid_id(""));assert!(valid_id("semod513_Debug"));
        assert_ne!(storage_name("Plugin"),storage_name("plugin"));
        assert!(storage_name("NUL").len()==69 && !storage_name("NUL").starts_with("NUL"));
        assert!(poll_scope(&Host::default(),"closed","main").is_err());
        assert!(checked_json(&json!({"__proto__":{}}),1024).is_err());
        assert!(validate_rules(&json!([{"class_full_name":"Actor","function_full_name":"Tick"}])).is_err());
        assert_eq!(validate_rules(&json!([{"class_full_name":"Class /Script/Engine.Actor","function_full_name":"Function Engine.Actor.ReceiveTick"}])).unwrap().len(),1);
    }
    #[test] fn physical_edges_repeat_and_capture(){
        let now=Instant::now();let mut b=Binding{key:117,command:String::new(),params:json!({}),down:false,armed:false,last_repeat:now};
        assert_eq!(b.observe(true,false,now),None); // registering while held cannot invent a press
        assert_eq!(b.observe(false,false,now),None);
        assert_eq!(b.observe(true,false,now),Some((true,false,false)));
        assert_eq!(b.observe(true,false,now+Duration::from_millis(30)),None);
        assert_eq!(b.observe(true,false,now+Duration::from_millis(70)),Some((true,true,false)));
        assert_eq!(b.observe(false,false,now+Duration::from_millis(75)),Some((false,false,false)));
        assert_eq!(b.observe(false,false,now+Duration::from_millis(80)),None);
        assert_eq!(b.observe(true,false,now+Duration::from_millis(90)),Some((true,false,false)));
        assert_eq!(b.observe(false,true,now+Duration::from_millis(95)),Some((false,false,true)));
        assert_eq!(b.observe(true,false,now+Duration::from_millis(100)),None);
    }
    #[test] fn compatible_schema_and_backend_limits(){
        assert!(validate_plugin_ui_value(&json!({"rows":[{"controls":[
            {"type":"checkbox","preset":false,"persist":true},
            {"type":"number","min":-5,"max":5,"step":0.1},
            {"type":"file","file_kind":"audio"},
            {"type":"button","confirm":"确认执行？"},
            {"type":"text"},{"type":"combo","items":[]}
        ]}]})).is_ok());
        for control in [json!({"type":"number","step":0}),json!({"type":"number","min":2,"max":1}),
            json!({"type":"checkbox","preset":1}),json!({"type":"file","file_kind":"any"}),
            json!({"type":"button","confirm":{}}),json!({"type":"text","persist":"true"})] {
            assert!(validate_plugin_ui_value(&json!({"rows":[{"controls":[control]}]})).is_err());
        }
    }
    #[test] fn exact_rules_follow_existing_dll_short_name_contract(){
        let rule=json!({"class_full_name":"Class Engine.Pawn","function_full_name":"Function Engine.Actor.ReceiveBeginPlay"});
        let mut metadata=json!({"class_full_name":"Class Engine.Pawn","functions":[{"name":"ReceiveBeginPlay","full_name":"Function Engine.Actor.ReceiveBeginPlay"}]});
        assert_eq!(rule_function_name(&rule,&metadata).unwrap(),"ReceiveBeginPlay");
        metadata["functions"]=json!([{"name":"ReceiveBeginPlay","full_name":"Function Engine.Pawn.ReceiveBeginPlay"},{"name":"ReceiveBeginPlay","full_name":"Function Engine.Actor.ReceiveBeginPlay"}]);
        assert!(rule_function_name(&rule,&metadata).is_err());
        metadata["class_full_name"]=json!("Class Engine.Actor");assert!(rule_function_name(&rule,&metadata).is_err());
    }
    #[test] fn selected_identity_uses_player_indices_when_present(){
        let players=json!({"steam_ids":["a","b"],"player_indices":[4,9]});
        assert!(player_identity_matches(&players,9,"b"));assert!(!player_identity_matches(&players,1,"b"));
        assert!(!player_identity_matches(&players,9,"a"));
        assert!(player_identity_matches(&json!({"steam_ids":["a","b"]}),1,"b"));
    }
}
