(function(root){
  'use strict';
  const A=root.SECMDCodingAgent,H=root.SECMDCodingHistory,V=root.SECMDService,S=root.SECMD;
  const records=new Map(),shared=root.SECMDCodingSettings.create(V);let editor=null,current=null,panel=null,requestSequence=0,refreshSettings=null,dock=null,showSequence=0,modelQuery=null;
  const el=(tag,cls='',text='')=>{const n=document.createElement(tag);n.className=cls;n.textContent=text;return n;};
  const err=e=>V.errorText?.(e)||String(e.message||e);
  const safeName=entry=>({name:entry.name,title:entry.title,kind:entry.kind,description:entry.description,parameters:entry.parameters,returns:entry.returns,function:entry.function,property:entry.property});
  const brief=entry=>({name:entry.name,title:entry.title,kind:entry.kind,identity:entry.function?.full_name||entry.class?.full_name||entry.description,parameters:entry.parameters?.length||0,returns:entry.returns?.length||0});
  function page(rows,args){const cursor=args.cursor??0,limit=args.limit??30;if(!Number.isInteger(cursor)||cursor<0||!Number.isInteger(limit)||limit<1||limit>50)throw Error('目录分页需要cursor>=0、limit=1..50');const end=Math.min(rows.length,cursor+limit);return {total:rows.length,cursor,next_cursor:end<rows.length?end:null,items:rows.slice(cursor,end)};}
  const matches=(value,query)=>String(query||'').toLowerCase().split(/\s+/).filter(Boolean).every(q=>JSON.stringify(value).toLowerCase().includes(q));
  function reflection(){const r=V.catalog.reflection;if(!V.isCompleteReflection(r))throw Error('没有本次启动的完整扫描结果；如用户允许，请调用scan_game_classes。不会自动扫描。');return r;}
  function classData(name){const r=reflection(),rows=r.classes.filter(c=>c.full_name===name||c.name===name);if(rows.length!==1)throw Error(rows.length?'类名有歧义，请使用搜索返回的精确full_name':'完整扫描中没有此类，请先search_classes');const type=rows[0],chain=[],seen=new Set();let c=type;
    while(c&&!seen.has(c.full_name)&&chain.length<64){chain.push(c);seen.add(c.full_name);c=r.classes.find(v=>v.full_name===c.super_full_name);}
    const owners=new Set(chain.map(c=>c.full_name)),functions=r.functions.filter(f=>owners.has(f.owner_full_name)),properties=[];
    for(const owner of chain){for(const p of r.properties?.[owner.full_name]?.properties||[])properties.push({...p,owner_full_name:p.owner_full_name||owner.full_name});}
    const unique=new Map(properties.map(p=>[p.owner_full_name+'.'+p.name,p]));return {r,type,chain,functions,properties:[...unique.values()]};
  }
  function readableBlueprint(data){return '// '+data.function_full_name+'\n// '+(data.note||data.format||'UE4.27 Kismet readable control flow')+'\n'+(data.statements||[]).map(s=>s.label+': '+s.logic).join('\n');}
  async function exportBlueprint(name,cursor,signal,record){const e=exact(name),pages=[],started=Date.now();let last=cursor,bytes=null,size=0,reason='';
    for(let i=0;i<512;i++){
      if(signal.aborted)throw Error('任务已停止');const data=await loaded(e,()=>V.request('secommand.dev.dump_blueprint',{...identity(e),cursor:last,limit:48,budget_us:1000}),signal);
      if(data.function_full_name!==e.function.full_name||bytes!==null&&data.byte_count!==bytes)throw Error('导出时函数身份或字节码长度改变，请重新查询');bytes=data.byte_count;
      const text=readableBlueprint(data);pages.push(text);size+=text.length;
      if(data.done||data.decode_failed)return {...data,statements:undefined,logic:pages.join('\n'),export_pages:pages.length,start_cursor:cursor,complete:cursor===0&&!!data.done&&!data.decode_failed};
      if(!Number.isInteger(data.next_cursor)||data.next_cursor<=last)throw Error('蓝图导出游标未推进，已停止');last=data.next_cursor;
      if(size>=4*1024*1024||Date.now()-started>=60000){reason='export_budget_reached';break;}
      if(i%8===7){record.agent?.event('蓝图逻辑导出进度',{function:name,pages:pages.length,characters:size,cursor:last,byte_count:bytes});await new Promise(resolve=>setTimeout(resolve,0));}
    }
    return {function_full_name:e.function.full_name,start_cursor:cursor,logic:pages.join('\n'),byte_count:bytes,next_cursor:last,done:false,complete:false,export_pages:pages.length,error:reason||'export_page_limit_reached',note:'仅导出部分；请从next_cursor继续，不将部分长度作为完整函数长度。'};
  }
  function exact(name){const e=V.catalog.map.get(name)||V.catalog.entries.find(e=>e.function?.full_name===name);if(!e)throw Error('目录中没有精确匹配：'+name+'，请先 search_catalog');return e;}
  function identity(e){const f=e.function;if(!f)throw Error('此条目不是 UE UFunction');return {class_index:f.owner_class_index??-1,class_full_name:f.owner_full_name,function_index:f.object_index??-1,function_full_name:f.full_name};}
  async function loaded(e,call,signal){try{return await call();}catch(error){if(!/^(?:DLL response error: )?(?:class_not_loaded|function_not_loaded)$/.test(err(error)))throw error;const path=String(e.function?.owner_full_name||'').replace(/^(?:Class|BlueprintGeneratedClass) /,'');if(!path.startsWith('/')||!path.endsWith('_C'))throw error;const runtime=V.createRuntime();const abort=()=>runtime.stop();signal?.addEventListener('abort',abort,{once:true});try{await runtime.run('LoadAsset('+JSON.stringify(path)+',true);');if(signal?.aborted)throw Error('任务已停止');return await call();}finally{runtime.stop();signal?.removeEventListener('abort',abort);}}}
  function snapshotExecution(record){return record.execution?JSON.parse(A.clean({...record.execution,duration_ms:record.execution.status==='running'?Date.now()-record.execution.started:record.execution.duration_ms},Infinity)): {status:'not_run'};}
  function monitor(record,runtime,operation,signal,timeoutMs,keep,metadata={}){
    const execution=record.execution={id:metadata.id||crypto.randomUUID(),status:'running',started:Date.now(),logs:metadata.logs||[],trace:metadata.trace||[],retained:keep,...metadata};
    let timer,abort;
    const promise=(async()=>{
      try{const value=await Promise.race([operation(),new Promise((_,reject)=>{timer=setTimeout(()=>{runtime.stop();reject(Error('调试执行超时，已停止Worker'));},Math.max(100,Math.min(120000,timeoutMs)));abort=()=>{runtime.stop();reject(Error('任务已停止'));};signal.addEventListener('abort',abort,{once:true});if(signal.aborted)abort();})]);Object.assign(execution,{status:'completed',value,note:'代码已返回；游戏效果需另行查询验证'});}
      catch(error){Object.assign(execution,{status:signal.aborted||execution.status==='stopped'?'stopped':'failed',error:err(error)});}
      finally{clearTimeout(timer);signal.removeEventListener('abort',abort);execution.duration_ms=Date.now()-execution.started;execution.retained=keep&&!runtime.cancelled;if(!execution.retained){runtime.stop();if(record.runtime===runtime)record.runtime=null;}}
      return JSON.parse(A.clean(execution,Infinity));
    })();
    return promise;
  }
  async function beginExecution(host,file,record,args,signal,keep){
    if(args.code.length>512*1024)throw Error('单次调试代码超过512KiB');S.parse(args.code);await host.stop();await V.catalog.load();if(signal.aborted)throw Error('任务已停止');
    const logs=[],trace=[],runtime=record.runtime=V.createRuntime({callsPerSecond:file.callsPerSecond,maxSteps:200000,trace:value=>{trace.push(value);if(trace.length>100)trace.shift();},log:value=>{logs.push(String(value));if(logs.length>200)logs.shift();}});
    const promise=monitor(record,runtime,()=>runtime.run(args.code),signal,args.timeout_ms,keep,{phase:'script',mode:keep?'debug':'one_shot',source_length:args.code.length,logs,trace});
    if(keep){record.debugPromise=promise;return snapshotExecution(record);}return promise;
  }
  function createHost(file,record){return {
    authorize:()=>V.requireGameConnection(),
    knowledge:()=>root.SECMDCodingKnowledge.build(V.baseEntries),
    systemPreset:()=>V.invoke('coding_ai_system_preset'),
    stop:async()=>{record.runtime?.stop();record.runtime=null;if(record.execution){record.execution.retained=false;if(record.execution.status==='running'){record.execution.status='stopped';record.execution.error='运行已停止';record.execution.duration_ms=Date.now()-record.execution.started;}}},
    async queryCode(source,signal){
      S.parse(source);const runtime=V.createRuntime({callsPerSecond:file.callsPerSecond,maxSteps:100000});let timer,abort;
      try{return await Promise.race([runtime.run(source),new Promise((_,reject)=>{timer=setTimeout(()=>{runtime.stop();reject(Error('查询超时'));},30000);abort=()=>{runtime.stop();reject(Error('任务已停止'));};signal.addEventListener('abort',abort,{once:true});if(signal.aborted)abort();})]);}
      finally{clearTimeout(timer);signal.removeEventListener('abort',abort);runtime.stop();}
    },
    async tool(name,args,signal){
      if(!editor.files.includes(file))throw Error('文件已关闭');
      switch(name){
        case 'read_plugin_ui':return root.SECMDDesignerAI.snapshot(file);
        case 'validate_plugin_ui':return root.SECMDDesignerAI.validate(args.design,args.source??file.source);
        case 'replace_plugin_ui':return applyDesign(file,record,args);
        case 'preview_plugin_ui':return root.SECMDDesignerAI.preview(file,V.invoke);
        case 'simulate_plugin_ui':return root.SECMDDesignerAI.simulate(file,args,signal);
        case 'list_plugin_ui_checkpoints':return (record.data.designerCheckpoints||[]).map(c=>({id:c.id,time:c.time,revision:c.revision,source_revision:c.source_revision,characters:c.source.length,rows:c.design.ui.rows.length}));
        case 'restore_plugin_ui_checkpoint':{const c=record.data.designerCheckpoints?.find(c=>c.id===args.checkpoint);if(!c)throw Error('UI检查点不存在');return applyDesign(file,record,{...args,design:c.design,source:c.source});}
        case 'read_document':{const offset=args.offset??0,length=args.length??file.source.length;if(!Number.isInteger(offset)||offset<0||offset>file.source.length||!Number.isInteger(length)||length<0||(args.length!==undefined&&(length<1||length>24000)))throw Error('源码分页需要有效offset，length=1..24000');const end=Math.min(file.source.length,offset+length);return {file_id:file.id,name:file.name,source:file.source.slice(offset,end),revision:file.aiRevision||0,mode:file.mode,calls_per_second:file.callsPerSecond,running:!!record.runtime,source_characters:file.source.length,offset,next_offset:end<file.source.length?end:null};}
        case 'replace_source':return applySource(file,record,args.source,args.revision);
        case 'edit_source':{if(args.edits.length>64)throw Error('单次最多64项编辑');let source=file.source;for(const edit of args.edits){if(typeof edit.old!=='string'||!edit.old||typeof edit.new!=='string')throw Error('编辑必须含非空old及字符串new');const first=source.indexOf(edit.old);if(first<0||source.indexOf(edit.old,first+1)!==-1)throw Error('old必须恰好匹配一次，未作任何修改');source=source.slice(0,first)+edit.new+source.slice(first+edit.old.length);}return applySource(file,record,source,args.revision);}
        case 'validate_code':return {valid:true,statements:S.parse(args.code).body.length,note:'仅语法校验，未执行游戏操作'};
        case 'search_catalog':{await V.catalog.load();const rows=V.catalog.entries.filter(e=>matches(e.searchText||[e.name,e.title,e.description,e.category],args.query)),result=page(rows,args);return {...result,items:undefined,entries:result.items.map(brief),reflection_ready:!!V.isCompleteReflection(V.catalog.reflection),catalog_total:V.catalog.entries.length};}
        case 'search_classes':{await V.catalog.load();const r=reflection();return page(r.classes.filter(c=>matches([c.name,c.full_name],args.query)).map(c=>({name:c.name,full_name:c.full_name,super_full_name:c.super_full_name,is_actor:c.is_actor})),args);}
        case 'search_game_sdk':return V.invoke('coding_ai_sdk',{request:{action:'search',...args}});
        case 'read_game_sdk':return V.invoke('coding_ai_sdk',{request:{action:'read',...args}});
        case 'get_class_info':{await V.catalog.load();const {r,type,chain,functions,properties}=classData(args.class_name);return {class:type,ancestors:chain.slice(1).map(c=>c.full_name),declared_functions:functions.filter(f=>f.owner_full_name===type.full_name).length,inherited_functions:functions.filter(f=>f.owner_full_name!==type.full_name).length,declared_properties:properties.filter(p=>p.owner_full_name===type.full_name).length,inherited_properties:properties.filter(p=>p.owner_full_name!==type.full_name).length,property_scan_errors:chain.filter(c=>r.properties?.[c.full_name]?.scan_error).map(c=>({class:c.full_name,error:r.properties[c.full_name].scan_error})),function_metadata_errors:functions.filter(f=>!r.metadata?.[f.full_name]||r.metadata[f.full_name].scan_error).length,note:'成员数量来自本次启动已完成扫描；仅已扫描继承链，不返回整个SDK。'};}
        case 'list_class_members':{await V.catalog.load();const data=classData(args.class_name);if(!['functions','properties'].includes(args.kind))throw Error('kind必须是functions或properties');const rows=(args.kind==='functions'?data.functions:data.properties).filter(v=>(args.include_inherited||v.owner_full_name===data.type.full_name)&&matches([v.name,v.full_name,v.owner_full_name],args.query)).map(v=>args.kind==='functions'?{name:v.name,full_name:v.full_name,call_name:v.secmd_name||v.call_name,owner_full_name:v.owner_full_name,parameters:data.r.metadata?.[v.full_name]?.parameters?.length,returns:data.r.metadata?.[v.full_name]?.returns?.length,metadata_error:data.r.metadata?.[v.full_name]?.scan_error}:{name:v.name,owner_full_name:v.owner_full_name,type:v.display_type||v.type,readable:v.readable,writable:v.writable});return {...page(rows,args),class_full_name:data.type.full_name,kind:args.kind};}
        case 'get_function':{const e=exact(args.name);return e.function?{entry:safeName(e),metadata:await loaded(e,()=>V.request('secommand.dev.get_function_parameters',identity(e)),signal)}:safeName(e);}
        case 'dump_blueprint':{const e=exact(args.name),data=await loaded(e,()=>V.request('secommand.dev.dump_blueprint',{...identity(e),cursor:args.cursor,limit:48,budget_us:1000}),signal);return {...data,logic:readableBlueprint(data)};}
        case 'prepare_blueprint':return exportBlueprint(args.name,args.cursor??0,signal,record);
        case 'read_game_context':return V.request('openclaw.get_dynamic_context');
        case 'read_selection':{const active=editor.doc()===file,area=document.getElementById('source');let parsed,error;try{parsed=S.parse(file.source);}catch(e){error=err(e);}return {active,mode:file.mode,selection:active&&area?file.source.slice(area.selectionStart,area.selectionEnd):'',statements:parsed?.body?.length,error,graph_nodes:(active?editor.graph()?.snapshot()?.nodes:file.blueprint?.nodes)?.slice(0,200).map(n=>({id:n.id,kind:n.node?.kind,name:n.node?.callee?.name||n.node?.name}))||[],note:'图形化由同一源码解析，使用源码编辑工具保留转换链路'};}
        case 'preview_source':{const ast=S.parse(args.source),before=file.source.split('\n'),after=args.source.split('\n');let head=0,tail=0;while(head<before.length&&head<after.length&&before[head]===after[head])head++;while(tail<before.length-head&&tail<after.length-head&&before.at(-1-tail)===after.at(-1-tail))tail++;return {valid:true,revision:file.aiRevision||0,statements:ast.body.length,first_line:head+1,removed:before.slice(head,before.length-tail),added:after.slice(head,after.length-tail),applied:false};}
        case 'list_checkpoints':return (record.data.checkpoints||[]).map(c=>({id:c.id,time:c.time,revision:c.revision,characters:c.source.length}));
        case 'restore_checkpoint':{const c=record.data.checkpoints?.find(c=>c.id===args.checkpoint);if(!c)throw Error('检查点不存在');return applySource(file,record,c.source,args.revision);}
        case 'get_class_properties':return this.queryCode('return GetClassProperties('+JSON.stringify(args.class_name)+','+Math.max(0,args.cursor)+');',signal);
        case 'find_instances':{const type=await this.queryCode('return Class('+JSON.stringify(args.class_name)+');',signal);return V.request('secommand.dev.scan_instances',{class_index:type.object_index,class_full_name:type.full_name,current_world:true,cursor:Math.max(0,args.cursor),scan_limit:-1,limit:128,budget_us:350});}
        case 'read_properties':{if(args.names.length>32||args.names.some(n=>typeof n!=='string'))throw Error('最多32个属性名称');const statements=args.names.map((n,i)=>JSON.stringify(n)+': GetProperty(target,'+JSON.stringify(n)+')').join(',');return this.queryCode('let target='+JSON.stringify(args.object)+'; return {'+statements+'};',signal);}
        case 'write_property':{if(typeof args.value.json!=='string')throw Error('value.json必须为JSON文本');const value=JSON.parse(args.value.json);return this.queryCode('return SetProperty('+JSON.stringify(args.object)+','+JSON.stringify(args.name)+','+JSON.stringify(value)+');',signal);}
        case 'invoke_function':{const e=exact(args.name);if(!e.function)throw Error('需要精确UE函数');return this.queryCode('return UE('+JSON.stringify(e.name)+','+JSON.stringify(Object.keys(args.target).length?args.target:null)+','+JSON.stringify(args.arguments)+');',signal);}
        case 'trace_actor':return this.queryCode('return DetectActorInFront('+JSON.stringify(args.object)+','+Number(args.distance)+');',signal);
        case 'trace_crosshair':return V.request('openclaw.get_crosshair_trace');
        case 'runtime_status':return this.queryCode('return GetRuntimeStatus();',signal);
        case 'search_assets':{const result=await this.queryCode('let id=BeginAssetScan('+JSON.stringify(args.path)+',true); let page=AssetScanPage(id,'+Math.max(0,args.cursor)+',128); CancelAssetScan(id); return page;',signal);const rows=result.items||result.assets||[];return {...result,filtered:rows.filter(v=>JSON.stringify(v).toLowerCase().includes(args.query.toLowerCase()))};}
        case 'start_background_task':{S.parse(args.code);if(!args.name.trim()||args.name.length>120)throw Error('任务名称需要1..120字符');const id=await V.startTask(args.name,args.code);(record.data.tasks||=[]).push(id);await save(record);return {id,name:args.name,status:'running',note:'可在SECOMMAND后台任务列表查看、终止'};}
        case 'list_background_tasks':return (record.data.tasks||[]).map(id=>{const t=V.tasks.get(id);return t?{id,name:t.name,source:t.source,status:t.status,logs:t.logs}: {id,status:'not_running_in_this_window'};});
        case 'stop_background_task':{if(!record.data.tasks?.includes(args.id))throw Error('只能停止本文件创建的任务');const t=V.tasks.get(args.id);if(t){t.runtime?.stop();t.status='stopped';}return {id:args.id,stopped:true};}

        case 'read_documentation':return root.SECMDCodingKnowledge.read(args);
        case 'scan_game_classes':{const result=await V.catalog.scan(p=>record.agent.event('扫描进度',{stage:p.stage,current:p.current,total:p.total}));return {complete:V.isCompleteReflection(result),classes:result.classes?.length,functions:result.functions?.length};}
        case 'stop_execution':await this.stop();return {stopped:true};
        case 'read_execution':if(record.execution?.status==='running'&&args.wait_ms>0){await new Promise((resolve,reject)=>{const timer=setTimeout(done,Math.min(1000,args.wait_ms));function done(){signal.removeEventListener('abort',cancel);resolve();}function cancel(){clearTimeout(timer);reject(Error('任务已停止'));}signal.addEventListener('abort',cancel,{once:true});if(signal.aborted)cancel();});}return snapshotExecution(record);
        case 'execute_code':return beginExecution(this,file,record,args,signal,false);
        case 'start_debug':return beginExecution(this,file,record,args,signal,true);
        case 'read_debug_variables':{
          const runtime=record.runtime;if(!runtime||runtime.cancelled)throw Error('没有保留的调试Worker，请先start_debug');if(record.execution?.status==='running')throw Error('调试正在运行，请先read_execution；不能阻塞Worker读取变量');
          if(args.names.length>32||args.names.some(n=>typeof n!=='string'||!/^[\p{L}_$][\p{L}\p{N}_$]*$/u.test(n)))throw Error('最多32个有效变量名');const values=Object.create(null);for(const name of args.names){if(signal.aborted)throw Error('任务已停止');try{values[name]={value:await runtime.getGlobal(name)};}catch(e){values[name]={error:err(e)};}}return {id:record.execution.id,variables:values};
        }
        case 'call_debug_function':{
          const runtime=record.runtime;if(!runtime||runtime.cancelled)throw Error('没有保留的调试Worker，请先start_debug');if(record.execution?.status==='running')throw Error('调试正在运行，请先read_execution');
          const fn=await runtime.getGlobal(args.name);if(fn?.kind!=='remote-closure')throw Error('只能调用调试代码定义的自定义函数');if(signal.aborted)throw Error('任务已停止');
          const previous=record.execution;return monitor(record,runtime,()=>runtime.callName(args.name,args.arguments),signal,args.timeout_ms,true,{id:previous.id,phase:'function',function:args.name,arguments:args.arguments,logs:previous.logs,trace:previous.trace});
        }
        default:throw Error('工具未开放：'+name);
      }
    }
  };}
  function applyDesign(file,record,args){
    const old={id:Math.max(Date.now(),(record.data.designerCheckpoints?.at(-1)?.id||0)+1),time:new Date().toISOString(),revision:file.designerRevision||0,source_revision:file.aiRevision||0,source:file.source,design:root.SECMDDesignerAI.design(file)};
    const result=root.SECMDDesignerAI.commit(editor,file,args.design,args.revision,args.source_revision,args.source??file.source),rows=record.data.designerCheckpoints||=[];rows.push(old);let size=rows.reduce((n,c)=>n+JSON.stringify(c).length,0);while(rows.length>20||size>4*1024*1024&&rows.length>1)size-=JSON.stringify(rows.shift()).length;return {...result,checkpoint:old.id};
  }
  function applySource(file,record,source,revision){
    const old={id:Math.max(Date.now(),(record.data.checkpoints?.at(-1)?.id||0)+1),time:new Date().toISOString(),revision:file.aiRevision||0,source:file.source};
    const result=editor.replaceFromAI(file,source,revision);const c=record.data.checkpoints||=[];c.push(old);let size=c.reduce((n,v)=>n+v.source.length,0);while(c.length>20||size>4*1024*1024&&c.length>1)size-=c.shift().source.length;try{root.SECMDDesignerAI?.refresh?.(file);}catch(e){(result.warnings||=[]).push('设计器刷新失败：'+err(e));}return {...result,file_id:file.id,name:file.name,checkpoint:old.id};
  }
  function normalizeHistory(saved){const data=saved&&typeof saved==='object'?saved:{};const sessions=(data.sessions||[]).filter(s=>s&&typeof s.id==='string'&&Array.isArray(s.state?.messages));if(!sessions.length)sessions.push({id:crypto.randomUUID(),title:'新会话',state:{messages:[],events:[]}});return {fastMode:data.fastMode===true,ptc:data.ptc===true,longTask:data.longTask===true,config:{...A.defaults,...data.config},sealedKey:typeof data.sealedKey==='string'?data.sealedKey:'',checkpoints:Array.isArray(data.checkpoints)?data.checkpoints.slice(-20):[],designerCheckpoints:Array.isArray(data.designerCheckpoints)?data.designerCheckpoints.slice(-20):[],tasks:Array.isArray(data.tasks)?data.tasks.slice(-200):[],active:sessions.some(s=>s.id===data.active)?data.active:sessions[0].id,sessions};}
  async function acquire(file){if(records.has(file.id))return records.get(file.id).ready;const r={file,busy:false,agent:null,runtime:null,execution:null,saving:Promise.resolve()};records.set(file.id,r);
    r.ready=(async()=>{await shared.load([file,...editor.files.filter(f=>f!==file)]);r.data=normalizeHistory(await V.cache('coding-ai-file-'+file.id));
      for(const session of r.data.sessions)H.restore(session);
      useSession(r);return r;})().catch(e=>{records.delete(file.id);throw e;});return r.ready;
  }
  function save(r){for(const session of r.data.sessions)H.sync(session);const snapshot=structuredClone(r.data);if(shared.persisted){delete snapshot.config;delete snapshot.sealedKey;}r.saving=r.saving.catch(()=>{}).then(()=>V.cache('coding-ai-file-'+r.file.id,snapshot));return r.saving;}
  function useSession(r){const session=r.data.sessions.find(s=>s.id===r.data.active);session.state.session_id=session.id;r.agent=new A.Agent({host:createHost(r.file,r),state:session.state,save:state=>{session.state=state;return save(r);},emit:()=>{if(current===r)paintTimeline(r);},transport:async(request,signal)=>{
      const id=crypto.randomUUID()+'-'+(++requestSequence);let abort;
      const website=request.provider==='website';let command='coding_ai_request',payload=request;
      if(website){const b=JSON.parse(request.body);command='coding_ai_website_request';payload={account:b.account,password:b.password,model_name:b.model_name,messages:b.messages,tools:b.tools,parallel_tool_calls:b.parallel_tool_calls===true,max_completion_tokens:b.max_completion_tokens,...(b.reasoning_effort?{reasoning_effort:b.reasoning_effort}:{})};}
      try{return await Promise.race([V.invoke(command,{request:payload,requestId:id}).then(result=>{if(result.status<200||result.status>=300){const error=Error(result.data?.error?.message||result.data?.message||'API HTTP '+result.status);error.apiCode=result.data?.error?.code||result.data?.error?.type;error.httpStatus=result.status;throw error;}return result.events?root.SECMDCodingStream.assemble(website?'website':request.headers['anthropic-version']?'anthropic':'openai',result.events):result.data;}),new Promise((_,reject)=>{abort=()=>{V.invoke('coding_ai_cancel',{requestId:id}).catch(()=>{});reject(Error('任务已停止'));};signal.addEventListener('abort',abort,{once:true});if(signal.aborted)abort();})]);}
      finally{signal.removeEventListener('abort',abort);}
    }});
  }
  function showImage(image){const I=root.SECMDCodingImages;I.validate(image);const dialog=el('dialog','coding-ai-image-dialog'),heading=el('div','coding-ai-heading'),close=()=>{dialog.close?.();dialog.remove();};heading.append(el('strong','raw-runtime',image.name+' · '+image.width+'×'+image.height),button('关闭图片',close));const img=el('img');img.src=image.data_url;img.alt=image.name;img.dataset.noI18n='1';dialog.append(heading,img);dialog.oncancel=e=>{e.preventDefault();close();};dialog.onkeydown=e=>{e.stopPropagation();if(e.key==='Escape')close();};dialog.onclick=e=>{if(e.target===dialog)close();};document.body.append(dialog);if(dialog.showModal)dialog.showModal();else dialog.setAttribute('open','');}
  function imageGallery(images,remove=null){const gallery=el('div','coding-ai-images');for(const image of images){const card=el('div','coding-ai-image');try{root.SECMDCodingImages.validate(image);const view=button('',()=>showImage(image)),img=el('img');img.src=image.data_url;img.alt=image.name;img.dataset.noI18n='1';img.loading='lazy';img.decoding='async';view.className='coding-ai-image-thumb';view.setAttribute('aria-label','查看图片 '+image.name);view.append(img);card.append(view,el('small','raw-runtime',image.name+' · '+image.width+'×'+image.height+' · '+Math.ceil(image.bytes/1024)+'KB'));if(remove){const del=button('移除',()=>remove(image.id));del.dataset.idle='1';del.setAttribute('aria-label','移除图片 '+image.name);card.append(del);}}catch(e){card.append(el('small','',err(e)));}gallery.append(card);}return gallery;}
  const views=new Map();
  const sessionOf=r=>r.data.sessions.find(s=>s.id===r.data.active);
  const idle=r=>!r.agent.running&&!r.busy&&!r.imageBusy&&!r.modelsBusy;
  function cancelModels(){const q=modelQuery;modelQuery=null;if(q){q.controller.abort();q.record.modelsBusy=false;if(current===q.record)paintTimeline(q.record);}}
  async function fetchModels(account,password,signal,progress){
    if(!account.trim()||account.trim().length>100||!password||password.length>256)throw Error('请先填写网站账号和密码');
    for(let attempt=0;;attempt++){
      if(signal.aborted)throw Error('已取消获取模型');await V.requireGameConnection();
      const id=crypto.randomUUID()+'-'+(++requestSequence);let abort;
      try{
        const result=await Promise.race([V.invoke('coding_ai_website_models',{request:{account:account.trim(),password},requestId:id}),new Promise((_,reject)=>{abort=()=>{V.invoke('coding_ai_cancel',{requestId:id}).catch(()=>{});reject(Error('已取消获取模型'));};signal.addEventListener('abort',abort,{once:true});if(signal.aborted)abort();})]);
        if(result.status<200||result.status>=300)throw Error(result.data?.error?.message||result.data?.message||'网站 HTTP '+result.status);
        return A.availableModels(result.data);
      }catch(e){if(signal.aborted||attempt>=5)throw e;progress('获取失败，正在重试 '+(attempt+1)+'/5…');await new Promise((resolve,reject)=>{const stop=()=>{clearTimeout(timer);reject(Error('已取消获取模型'));},timer=setTimeout(()=>{signal.removeEventListener('abort',stop);resolve();},Math.min(1000*2**attempt,8000));signal.addEventListener('abort',stop,{once:true});if(signal.aborted)stop();});}
      finally{signal.removeEventListener('abort',abort);}
    }
  }
  async function switchVersion(r,index,version){if(!idle(r)||r.editing)return;r.busy=true;paintTimeline(r);try{await r.agent.stop();H.select(sessionOf(r),index,version);r.execution=null;useSession(r);await save(r);}finally{r.busy=false;if(current===r)render(r);}}
  function beginEdit(r,index){if(!idle(r))return;if(r.editing)throw Error('请先保存或取消当前编辑');const message=r.agent.state.messages[index];r.editing={session:r.data.active,index,message_id:message.history_id,text:message.content};render(r);panel.querySelector('.coding-ai-message-editor textarea')?.focus?.();}
  function connectionSecret(common){A.settings(common.config);const website=common.config.provider==='website',secret=website?common.password:common.key;if(!secret)throw Error(website?'请先保存网站账号和密码':'请先保存 API Key 与模型设置');return secret;}
  async function continueVersion(r){if(!idle(r)||r.editing)return;const common=shared.snapshot(),secret=connectionSecret(common);r.busy=true;paintTimeline(r);try{await r.agent.run('',{...common.config,longTask:r.data.longTask,ptc:r.data.ptc,fastMode:r.data.fastMode},secret,[],{resume:true});}finally{r.busy=false;await save(r);if(current===r)render(r);}}
  async function commitEdit(r,resend){if(!idle(r)||!r.editing)return;const edit=r.editing,session=sessionOf(r);if(edit.session!==session.id||session.state.messages[edit.index]?.history_id!==edit.message_id)throw Error('对话已改变，请重新打开编辑');
    r.busy=true;paintTimeline(r);let changed=false;try{changed=H.fork(session,edit.index,edit.text);r.editing=null;if(changed){r.execution=null;useSession(r);await save(r);}}finally{r.busy=false;if(current===r)render(r);}if(resend&&changed)await continueVersion(r);
  }
  function messageActions(r,event,view){const index=event.message_index,message=r.agent.state.messages[index];if(!message)return;const footer=view.footer;footer.replaceChildren();
    if(r.editing?.message_id===message.history_id){const edit=el('div','coding-ai-message-editor'),input=el('textarea');input.value=r.editing.text;input.setAttribute('aria-label','编辑对话内容');input.oninput=()=>{r.editing.text=input.value;};const actions=el('div'),store=button('保存版本',()=>commitEdit(r,false)),cancel=button('取消编辑',()=>{r.editing=null;render(r);});store.dataset.idle=cancel.dataset.idle='1';actions.append(store);
      if(message.role==='user'){const send=button('保存并发送',()=>commitEdit(r,true));send.dataset.idle='1';actions.append(send);}actions.append(cancel);edit.append(input,actions,el('small','','原版本及后续对话会完整保留。新版本从本条分叉；不会回滚或重复已执行的代码/游戏操作。'));footer.append(edit);return;
    }
    const edit=button('编辑',()=>beginEdit(r,index));edit.dataset.idle='1';edit.setAttribute('aria-label','编辑'+(message.role==='user'?'用户指令':'AI回复'));footer.append(edit);const version=H.info(sessionOf(r),index);
    if(version){const prev=button('‹',()=>switchVersion(r,index,version.current-1)),next=button('›',()=>switchVersion(r,index,version.current+1)),count=el('span','coding-ai-version-count',version.current+'/'+version.total),select=el('select');prev.setAttribute('aria-label','上一个对话版本');next.setAttribute('aria-label','下一个对话版本');count.setAttribute('title','当前版本序号 / 累计修改次数；原始版本为0');select.setAttribute('aria-label','选择对话版本');
      version.versions.forEach((_,i)=>{const option=el('option','',i===0?'原始版本（0）':'第 '+i+' 次修改');option.value=String(i);select.append(option);});select.value=String(version.current);select.onchange=()=>switchVersion(r,index,Number(select.value)).catch(showError);select.disabled=!idle(r)||!!r.editing;prev.disabled=!idle(r)||!!r.editing||version.current===0;next.disabled=!idle(r)||!!r.editing||version.current===version.total;footer.append(prev,count,next,select);
    }
    if(event.detail.edited)footer.append(el('small','','已编辑'));
    if(message.role==='user'&&index===r.agent.state.messages.length-1){const resume=button('从此版本继续',()=>continueVersion(r));resume.dataset.idle='1';footer.append(resume);}
  }
  function paintTimeline(r){if(current!==r||!panel)return;const host=panel.querySelector('.coding-ai-timeline');if(!host)return;const follow=host.scrollHeight-host.scrollTop-host.clientHeight<100;
    H.stamp(r.agent.state);
    for(const event of H.timeline(r.agent.state)){
      const role=event.kind==='user'||event.title==='收到编程要求'?'user':event.kind==='answer'||event.title==='AI 答复'?'assistant':null;
      let v=views.get(event.id);if(!v){
        const item=el(role?'article':'details',role?'coding-ai-message coding-ai-message-'+role:'coding-ai-step'),heading=el(role?'div':'summary',role?'coding-ai-message-heading':''),title=el(role?'strong':'span'),meta=el('small'),body=el('div',role?'coding-ai-message-body':'coding-ai-step-body');
        const footer=role?el('div','coding-ai-message-actions'):null;if(role){item.dataset.role=role;item.setAttribute('aria-label',role==='user'?'用户指令':'AI回复');}heading.append(title,meta);item.append(heading,body);if(footer)item.append(footer);host.append(item);v={item,title,meta,body,footer};views.set(event.id,v);
      }
      if(role&&v.footer){const key=JSON.stringify([event.message_index,H.info(sessionOf(r),event.message_index)?.current,H.info(sessionOf(r),event.message_index)?.total,!!r.agent.running,!!r.busy,!!r.imageBusy,r.editing?.message_id]);if(v.actionsKey!==key){v.actionsKey=key;messageActions(r,event,v);}}
      const tool=event.title.startsWith('执行 · ')?A.tools.find(t=>t.name===event.title.slice(5)):null;
      v.title.textContent=role==='user'?'你':role==='assistant'?'AI':event.title+(!event.detail.summary&&tool?' · '+tool.description.split('。')[0]:'');if(!role&&event.detail.summary)v.title.append(el('span','raw-runtime',' · '+event.detail.summary.slice(0,120)));
      v.meta.textContent=role?(role==='assistant'?'任务回复':'用户指令'):( {running:'进行中',completed:'完成',failed:'失败',stopped:'停止'}[event.status]||event.status);v.item.dataset.state=event.status;
      const serialized=JSON.stringify(event.detail);if(v.serialized!==serialized){
        v.serialized=serialized;v.body.replaceChildren();const detail={...event.detail};let markdown=detail.answer??detail.summary??detail.prompt;
        // UI messages use full persisted text, not the bounded diagnostic copy.
        if(role&&Number.isInteger(event.message_index)){const message=r.agent.state.messages[event.message_index];if(message?.role===role)markdown=message.content;}
        if(typeof markdown==='string'&&markdown){const content=el('div','coding-ai-markdown');root.SECMDCodingMarkdown.render(content,markdown);v.body.append(content);}
        const refs=role&&Number.isInteger(event.message_index)?r.agent.state.messages[event.message_index]?.images:null;
        const images=refs?.length?refs.map(id=>r.agent.state.images?.[id]).filter(Boolean):(detail.images||[]).map(info=>r.agent.state.images?.[info.id]).filter(Boolean);
        if(images.length)v.body.append(imageGallery(images));
        if(!role){delete detail.images;delete detail.answer;delete detail.summary;delete detail.prompt;if(Object.keys(detail).length)v.body.append(el('pre','',JSON.stringify(detail,null,2)));}
      }
    }
    if(follow)host.scrollTop=host.scrollHeight;for(const button of panel.querySelectorAll('[data-idle]'))button.disabled=!idle(r);for(const control of panel.querySelectorAll('[data-compose]'))control.disabled=!idle(r)||!!r.editing;const stop=panel.querySelector('[data-stop]');if(stop)stop.disabled=!r.agent.running&&!r.modelsBusy;
  }
  function button(title,fn){const b=el('button','',title);b.onclick=()=>Promise.resolve().then(fn).catch(e=>showError(e));return b;}
  function showError(e){const n=panel?.querySelector('.coding-ai-error');if(n)n.textContent=err(e);}
  function render(r){if(current!==r)return;cancelModels();panel.replaceChildren();views.clear();const heading=el('div','coding-ai-heading'),title=el('strong','','AI '+(dock?'插件开发':'编程')+' · ');title.append(el('span','raw-runtime',r.file.name));heading.append(title,button('收起',()=>toggle(false)));panel.append(heading);
    const common=shared.snapshot(),error=el('div','coding-ai-error',common.keyError||'');error.setAttribute('role','status');
    const settings=el('details','coding-ai-settings'),summary=el('summary','','AI 服务 / 共用设置');settings.append(summary,el('small','','所有文件和会话共用；对话记录分别保存。修改设置在下次发送时生效。'));const fields={};
    function field(key,label,type='text',options=null,parent=settings){const wrap=el('label','',label);let input=el(options?'select':'input');if(options)for(const [value,text]of options){const o=el('option','',text);o.value=value;input.append(o);}else input.type=type;input.value=key==='key'?common.key:key==='password'?common.password:String(common.config[key]??'');input.setAttribute('aria-label',label);input.disabled=r.agent.running;input.dataset.idle='1';wrap.append(input);parent.append(wrap);fields[key]=input;return input;}
    field('provider','AI 服务','text',[['website','SEMOD 网站服务（默认）'],['custom','自定义 API（高级）']]);
    const website=el('div','coding-ai-website-settings');settings.append(website);field('account','网站账号（用户ID / 用户名 / 邮箱）','text',null,website);field('password','网站密码（Windows用户加密保存）','password',null,website);fields.account.autocomplete='username';fields.password.autocomplete='current-password';website.append(el('small','','使用 vip.sedet.top 账号密码调用，需网站有效 Ultra / Ultra+ 权益。'));
    let models=Array.isArray(common.config.websiteModels)?[...common.config.websiteModels]:[];
    const modelSelect=field('websiteModel','网站模型','text',[],website),modelStatus=el('small','coding-ai-model-status');
    function setModels(names,selected){models=[...names];modelSelect.replaceChildren();if(!models.length){const option=el('option','','请先获取可用模型');option.value='';modelSelect.append(option);}for(const name of models){const option=el('option','raw-runtime',name);option.value=name;modelSelect.append(option);}modelSelect.value=models.includes(selected)?selected:models[0]||'';}
    setModels(models,common.config.websiteModel);
    const loadModels=button('登录并获取可用模型',async()=>{if(!idle(r))return;const account=fields.account.value,password=fields.password.value,controller=new AbortController(),q={controller,record:r};cancelModels();modelQuery=q;r.modelsBusy=true;modelStatus.textContent='正在获取可用模型…';paintTimeline(r);try{const names=await fetchModels(account,password,controller.signal,text=>modelStatus.textContent=text);if(controller.signal.aborted||modelQuery!==q||fields.account.value!==account||fields.password.value!==password)return;setModels(names,modelSelect.value);modelStatus.textContent='已获取 '+names.length+' 个模型，请选择后保存设置。';}catch(e){if(!controller.signal.aborted)modelStatus.textContent=err(e);}finally{if(modelQuery===q){modelQuery=null;r.modelsBusy=false;paintTimeline(r);}}});loadModels.dataset.idle='1';website.append(loadModels,modelStatus);
    fields.account.oninput=fields.password.oninput=()=>{cancelModels();setModels([],null);modelStatus.textContent='账号或密码已更改，请重新获取可用模型。';};
    const custom=el('details','coding-ai-custom-settings');custom.append(el('summary','','自定义 API（高级）'));custom.open=false;settings.append(custom);
    field('format','API 格式','text',[['openai','OpenAI · Chat Completions'],['anthropic','Anthropic · Messages']],custom);field('endpoint','API 基础地址','text',null,custom);field('model','模型名称','text',null,custom);field('key','API Key（Windows用户加密保存）','password',null,custom);field('thinking','Anthropic 思考模式','text',[['adaptive','自适应'],['budget','固定预算']],custom);field('budgetTokens','Anthropic 固定思考预算','number',null,custom);
    field('effort','思考强度（由服务商/模型支持决定）','text',['default','none','minimal','low','medium','high','xhigh','max'].map(k=>[k,k==='default'?'默认（不传此参数）':k]));field('maxTokens','最大输出 tokens','number');fields.maxTokens.min='1024';fields.maxTokens.max='10000000';fields.maxTokens.step='1';fields.budgetTokens.min='1024';fields.budgetTokens.max='9999999';fields.budgetTokens.step='1';settings.append(el('small','','单次最大输出可设为 10,000,000 tokens；实际可用额度和模型上限由服务商决定。'));settings.append(el('small','','Agent 不限制轮数，可随时点击停止。'));
    const route=el('small','coding-ai-route');function previewRoute(){const site=fields.provider.value==='website';website.hidden=!site;for(const option of fields.effort.children)if(option.value==='max')option.disabled=site;if(site){route.textContent='实际请求：'+A.WEBSITE_ENDPOINT;return;}try{const url=new URL(A.endpoint(fields.endpoint.value,fields.format.value));route.textContent='实际请求：'+url.origin+url.pathname+'（根域名自动补 /v1；也可填写完整API路径）';}catch(e){route.textContent=err(e);}}fields.endpoint.oninput=fields.format.onchange=previewRoute;fields.provider.onchange=()=>{if(fields.provider.value==='website'&&fields.effort.value==='max')fields.effort.value='default';if(fields.provider.value==='custom')custom.open=true;previewRoute();};settings.append(route);previewRoute();
    const store=button('保存设置',async()=>{if(!idle(r))return;const raw={websiteModels:models};for(const [k,n]of Object.entries(fields))if(!['key','password'].includes(k))raw[k]=['maxTokens','budgetTokens'].includes(k)?Number(n.value):n.value;await shared.save(raw,fields.key.value,fields.password.value);await save(r);error.textContent='共用设置已保存，所有文件和会话均使用此配置';});store.dataset.idle='1';settings.append(store);refreshSettings=()=>{cancelModels();const c=shared.snapshot();for(const [k,n]of Object.entries(fields))n.value=k==='key'?c.key:k==='password'?c.password:String(c.config[k]??'');setModels(c.config.websiteModels||[],c.config.websiteModel);previewRoute();};try{connectionSecret(common);}catch{settings.open=true;}panel.append(settings);
    const bar=el('div','coding-ai-sessions'),select=el('select');select.setAttribute('aria-label','此文件的AI会话');for(const session of r.data.sessions){const o=el('option',session.state.messages.length?'raw-runtime':'',session.title);o.value=session.id;select.append(o);}select.value=r.data.active;select.disabled=!idle(r)||!!r.editing;select.dataset.idle=select.dataset.compose='1';select.onchange=async()=>{if(!idle(r)||r.editing)return;r.data.active=select.value;useSession(r);await save(r);render(r);};
    const add=button('新会话',async()=>{if(!idle(r)||r.editing)return;const s={id:crypto.randomUUID(),title:'新会话',state:{messages:[],events:[]}};r.data.sessions.push(s);r.data.active=s.id;useSession(r);await save(r);render(r);});add.dataset.idle=add.dataset.compose='1';bar.append(select,add);panel.append(bar,error);
    const modes=el('div','coding-ai-task-modes');modes.setAttribute('role','group');modes.setAttribute('aria-label','AI任务模式');
    function modeToggle(key,name,description,aria=name){const label=el('label'),input=el('input');input.type='checkbox';input.checked=r.data[key];input.setAttribute('aria-label',aria);input.setAttribute('aria-description',description);input.setAttribute('title',description);label.setAttribute('title',description);input.dataset.idle='1';input.disabled=!idle(r);
      input.onchange=async()=>{if(!idle(r)){input.checked=r.data[key];return;}const before=r.data[key];r.data[key]=input.checked;try{await save(r);}catch(e){r.data[key]=before;input.checked=before;showError(e);}};
      label.append(input,el('span','',name));modes.append(label);
    }
    modeToggle('fastMode','快速模式','优先直接完成代码与插件UI，减少重复查询、计划和无关检查；保留必要验证及用户设置的模型与思考强度。可与长任务、PTC同时开启，按文件保存，下次任务生效。');
    modeToggle('longTask','长任务模式','失败持续重试，超过5次也继续；工具错误由AI核查修复。可随时停止，关闭文件或游戏断连仍立即停止。按文件保存，下次任务生效。');
    modeToggle('ptc','PTC 模式','AI一次提交最多16条指令，按顺序执行并统一返回结果，支持引用前序结果，减少请求往返。保留逐项校验和停止能力。按文件保存，下次任务生效。','PTC模式');
    panel.append(modes);
    const timeline=el('div','coding-ai-timeline');timeline.setAttribute('role','log');panel.append(timeline);const compose=el('div','coding-ai-compose'),prompt=el('textarea'),session=r.data.sessions.find(s=>s.id===r.data.active),I=root.SECMDCodingImages;
    session.draft||={prompt:'',images:[]};const draft=session.draft;prompt.value=draft.prompt||'';prompt.placeholder='描述要求，可添加图片或在这里粘贴截图…';prompt.setAttribute('aria-label','AI编程要求');prompt.dataset.idle=prompt.dataset.compose='1';prompt.disabled=!idle(r)||!!r.editing;
    prompt.oninput=()=>{draft.prompt=prompt.value;clearTimeout(r.draftTimer);r.draftTimer=setTimeout(()=>save(r).catch(showError),250);};
    const gallery=el('div','coding-ai-draft-images'),actions=el('div'),fileInput=el('input');fileInput.type='file';fileInput.accept='image/png,image/jpeg,image/webp';fileInput.multiple=true;fileInput.hidden=true;fileInput.setAttribute('aria-label','选择AI参考图片');fileInput.dataset.idle=fileInput.dataset.compose='1';
    function refreshImages(){gallery.replaceChildren();if(draft.images?.length)gallery.append(imageGallery(draft.images,async id=>{if(!idle(r)||r.editing)return;draft.images=draft.images.filter(image=>image.id!==id);await save(r);refreshImages();}));}
    async function appendImages(files){if(!idle(r)||r.editing)return;files=Array.from(files||[]);if(!files.length)return;if(files.length+(draft.images?.length||0)>I.limits.count)throw Error('每次最多添加 4 张图片');r.imageBusy=true;error.textContent='正在处理图片…';paintTimeline(r);try{const added=[];for(const file of files)added.push(await I.prepare(file));const group=I.group([...(draft.images||[]),...added]);draft.images=group;await save(r);error.textContent='已添加 '+added.length+' 张参考图片';}finally{r.imageBusy=false;if(current===r){refreshImages();paintTimeline(r);}}}
    fileInput.onchange=async()=>{const files=Array.from(fileInput.files||[]);fileInput.value='';try{await appendImages(files);}catch(e){error.textContent=err(e);}};
    compose.onpaste=e=>{const clipboard=e.clipboardData,files=Array.from(clipboard?.items||[]).filter(item=>item.kind==='file'&&item.type.startsWith('image/')).map(item=>item.getAsFile()).filter(Boolean);if(!files.length)for(const f of Array.from(clipboard?.files||[]))if(f.type.startsWith('image/'))files.push(f);if(!files.length)return;e.preventDefault();e.stopPropagation();appendImages(files).catch(e=>{error.textContent=err(e);});};
    const addImage=button('添加图片',()=>fileInput.click());addImage.dataset.idle=addImage.dataset.compose='1';
    const send=button('发送',async()=>{const goal=prompt.value.trim(),images=draft.images||[];if((!goal&&!images.length)||!idle(r)||r.editing)return;error.textContent='';const common=shared.snapshot();let secret;try{secret=connectionSecret(common);}catch(e){settings.open=true;if(common.config.provider==='custom')custom.open=true;throw e;}clearTimeout(r.draftTimer);draft.prompt=prompt.value;const agent=r.agent,before=agent.state.messages.length;if(!before)session.title=(goal||'图片参考').slice(0,28);r.busy=true;paintTimeline(r);try{await agent.run(goal,{...common.config,longTask:r.data.longTask,ptc:r.data.ptc,fastMode:r.data.fastMode},secret,images);}finally{if(agent.state.messages.length>before)session.draft={prompt:'',images:[]};r.busy=false;await save(r);if(current===r)render(r);}});send.dataset.idle=send.dataset.compose='1';
    const stop=button('停止',()=>{cancelModels();return r.agent.stop();});stop.dataset.stop='1';actions.append(addImage,send,stop);prompt.onkeydown=e=>{if((e.ctrlKey||e.metaKey)&&e.key==='Enter'){e.preventDefault();send.click();}};refreshImages();compose.append(prompt,gallery,fileInput,actions,el('small','','可添加 PNG / JPEG / WebP，或在输入区 Ctrl+V 粘贴截图。每次最多4张，自动缩放压缩，可点图放大；模型须支持图片。图片随本文件会话保存。Ctrl+Enter 发送，展开步骤查看详细操作。'));panel.append(compose);paintTimeline(r);
  }
  async function showFile(file){if(!panel||!file)return;file=dock?.file||file;const ticket=++showSequence,visible=dock?file.designerAiOpen!==false:file.aiOpen!==false;panel.hidden=!visible;
    if(dock)dock.host.classList.toggle('ai-open',visible);else document.querySelector('.workspace')?.classList.toggle('coding-ai-visible',visible);
    const toggle=document.getElementById('codingAIToggle');if(toggle)toggle.setAttribute('aria-pressed',visible);if(!visible){cancelModels();current=null;return;}if(current?.file===file){paintTimeline(current);return;}cancelModels();current=null;panel.textContent='加载此文件的 AI 会话…';try{const r=await acquire(file);if(ticket!==showSequence)return;current=r;render(r);}catch(e){if(ticket===showSequence)panel.textContent='AI 会话加载失败：'+err(e);}}
  function toggle(force){const f=dock?.file||editor.doc();if(!f)return;const key=dock?'designerAiOpen':'aiOpen';f[key]=force??(f[key]===false);editor.persist();showFile(f);}
  function mountDesigner(file,host){if(dock)throw Error('已有插件设计器AI面板');const parent=panel.parentNode,next=panel.nextSibling;dock={file,host};host.append(panel);current=null;showFile(file);let closed=false;return {toggle:()=>toggle(),close(){if(closed)return;closed=true;dock=null;if(next?.parentNode===parent)parent.insertBefore(panel,next);else parent.append(panel);current=null;showFile(editor.doc());}};}
  function closeFile(file){const r=records.get(file.id);if(modelQuery?.record===r)cancelModels();clearTimeout(r?.draftTimer);r?.agent?.stop();if(r)save(r).catch(showError);if(current===r)current=null;}
  function initialize(api){editor=api;shared.subscribe(()=>refreshSettings?.());panel=document.getElementById('codingAI');if(!panel)return;document.getElementById('codingAIToggle').onclick=()=>toggle();window.addEventListener('beforeunload',()=>{cancelModels();for(const r of records.values())r.agent?.stop();});}
  root.SECMDCodingPanel={initialize,showFile,closeFile,createHost,normalizeHistory,mountDesigner};
})(globalThis);
