(function(root) {
  "use strict";
  const S=root.SECMD, named=S.named;
  // UE4 exposes BlueprintPure as the 0x10000000 function flag.  Some shipped
  // functions (and the hand-authored UE base catalog) do not carry reflection
  // flags, so keep the fallback deliberately query-oriented.  Mutating,
  // spawning, loading, networking and lifecycle verbs are always excluded.
  const BLUEPRINT_PURE_FLAG=0x10000000;
  const pureBuiltins=new Set(['ParseAMSE','SerializeAMSE','ArrayRepeat','World','Class','Actor','Instances','DefaultObject','GetProperty','Vector','Rotator','Quat','Transform','Length','Keys','Values','String','Number','Bool','ParseJSON','JSON','Now','Random','Abs','Min','Max','Floor','Ceil','Round','Sqrt','Pow','Sin','Cos','Tan','Atan2','Log','Exp']);
  const queryName=/^(?:K2_)?(?:Get|Is|Has|Can|Should|Does|Find|Query)(?:[A-Z_]|$)/;
  const mutatingName=/(?:^|[a-z_])(?:Set|Add|Remove|Spawn|Destroy|Create|Load|Save|Write|Register|Hook|Execute|Invoke|Trigger|Start|Stop|Update|Consume|Clear|Attach|Detach|Move|Teleport|Activate|Toggle|Open|Close|Send|Play|Travel|Print|Draw|Flush|Commit|Apply|Reset|Initialize|Increment|Decrement|Advance|Pop|Push|Use|Take|Give|Fire|Release|Allocate|Construct)(?:[A-Z_]|$)/;
  function inferPure(entry={}) {
    const fn=entry.function||entry;
    if(entry.pure===true||entry.is_pure===true||fn.pure===true||entry.metadata?.pure===true)return true;
    if(entry.kind==='constant'||entry.kind==='ue-class')return true;
    if(entry.kind==='ue-property')return !entry.write;
    if(entry.kind==='builtin')return pureBuiltins.has(entry.name);
    const raw=Number(fn.flags_raw??entry.flags_raw??entry.metadata?.flags_raw??entry.metadata?.function_flags_raw);
    if(Number.isFinite(raw)&&((raw>>>0)&BLUEPRINT_PURE_FLAG)!==0)return true;
    const flags=fn.flags||entry.flags||entry.metadata?.flags||entry.metadata?.function_flags;
    if(Array.isArray(flags)&&flags.some(flag=>String(flag).toLowerCase()==='blueprintpure'))return true;
    if(entry.kind==='ue'||entry.kind==='ue-base'){
      const name=String(fn.name||entry.name||'');
      // Query names need readable outputs. Never infer purity for RPC/event/
      // delegate/latent actions, even if someone named them GetSomething.
      const forbidden=0x00000040|0x00000100|0x00000200|0x00000800|0x00001000|0x00004000|0x00008000|0x00010000|0x00100000|0x00200000|0x01000000|0x08000000|0x20000000;
      // A blueprint's unmarked GetFoo body may perform arbitrary actions.
      // Infer only native query APIs; explicit BlueprintPure remains authoritative.
      const native=Number.isFinite(raw)&&((raw>>>0)&0x00000400)!==0||Array.isArray(flags)&&flags.includes('Native');
      return native&&!(Number.isFinite(raw)&&((raw>>>0)&forbidden))&&
        !(Array.isArray(flags)&&flags.some(flag=>/^(?:Net.*|Exec|Event|UbergraphFunction|Delegate|MulticastDelegate|BlueprintEvent|EditorOnly|Latent)$/.test(flag)))&&
        (entry.returns||entry.metadata?.returns||[]).length>0&&
        !(entry.parameters||entry.metadata?.parameters||[]).some(p=>p.direction==='inout'||/LatentInfo/i.test(p.name||''))&&
        queryName.test(name)&&!mutatingName.test(name)&&!/^GetOr(?:Create|Load|Add)/.test(name);
    }
    return false;
  }
  function errorText(error,fallback='操作失败：未返回错误信息') {
    const meaningful=value=>typeof value==='string'&&value.trim()&&!['undefined','null','[object Object]'].includes(value.trim());
    if(meaningful(error))return error;
    if(meaningful(error?.message))return error.message;
    if(meaningful(error?.error))return error.error;
    if(meaningful(error?.error?.message))return error.error.message;
    try{if(error&&typeof error==='object'){const details=JSON.stringify(error);if(details&&details!=='{}')return details;}}catch{}
    return fallback;
  }
  const invoke=async(command,args={})=>{
    try{if(!root.__TAURI__?.core?.invoke)throw Error('Native client unavailable');return await root.__TAURI__.core.invoke(command,args);}
    catch(error){throw new Error(errorText(error,'后端命令 '+command+' 失败：未返回错误信息'),{cause:error});}
  };
  async function request(command,params={}) { const response=await invoke("native_request",{request:{command,params}}); if(response?.success===false || response?.ok===false) throw new Error(response.error||response.message||command+" failed"); return response?.data ?? response; }
  let connectionCheck = null;
  async function requireGameConnection() {
    connectionCheck ||= invoke("require_runtime_connection").then(result => {
      if (result?.connected !== true) throw Error("请先连接 DLL");
      return result;
    }).finally(() => { connectionCheck = null; });
    return connectionCheck;
  }
  const openDatabase=()=>new Promise((resolve,reject)=>{ const r=indexedDB.open("semod-free-secommand",1); r.onupgradeneeded=()=>r.result.createObjectStore("cache"); r.onsuccess=()=>resolve(r.result); r.onerror=()=>reject(r.error); });
  async function cache(key,value) { const db=await openDatabase(); try { return await new Promise((resolve,reject)=>{ const tx=db.transaction("cache",value===undefined?"readonly":"readwrite"),store=tx.objectStore("cache"); const r=value===undefined?store.get(key):store.put(value,key); let result; r.onsuccess=()=>result=r.result; tx.oncomplete=()=>resolve(result); tx.onerror=()=>reject(tx.error); }); } finally { db.close(); } }
  async function removeLegacyReflection() { const db=await openDatabase(); try { await new Promise((resolve,reject)=>{ const tx=db.transaction("cache","readwrite");tx.objectStore("cache").delete("reflection");tx.oncomplete=resolve;tx.onerror=()=>reject(tx.error); }); } finally { db.close(); } }
  const reflectionCache=(snapshot,scanToken)=>invoke("reflection_snapshot",snapshot===undefined?{}:{snapshot,scanToken});
  const isCompleteReflection=value=>value?.scan_format===2&&value.asset_discovery_complete===true&&value.symbolsComplete===true&&value.complete===true&&Array.isArray(value.classes)&&Array.isArray(value.functions);
  const dynamicResourceBindings=new Set(["dropped_items","hand_items","entity_classes","actor_classes","static_meshes","maps","amse_maps"]);
  class Catalog {
    constructor() { this.entries=[]; this.map=new Map(); this.reflection=null; this.loaded=false; this.loading=null; this.scanning=null; this.scanController=null; this.scanStatus=null; this.workingReflection=null; }
    add(entry) { entry.pure=inferPure(entry); const previous=this.map.get(entry.name),item=previous||entry;if(previous)Object.assign(previous,entry);else{this.map.set(entry.name,entry);this.entries.push(entry);}delete item.translationRevision;delete item.localizedSearch;Object.defineProperty(item,'searchText',{value:(item.name+' '+item.title+' '+item.description+' '+item.category+' '+(item.parameters||[]).map(p=>p.name+' '+p.type).join(' ')+' '+(item.returns||[]).map(p=>p.name+' '+p.type).join(' ')).toLowerCase(),writable:true,configurable:true});return item; }
    updated() { this.revision=(this.revision||0)+1;root.dispatchEvent?.(new Event('secmd-catalog-updated')); }
    uniqueName(name,identity) { let key=name,index=1,existing;while((existing=this.map.get(key))&&(existing.function?.full_name||existing.class?.full_name||existing.description)!==identity)key=name+'__'+(++index);return key; }
    load() { return this.loading ||= this.loadOnce().catch(error=>{this.loading=null;throw error;}); }
    async loadOnce() {
      if(this.loaded) return this;
      const [manifest,layout,language,sourceOptions,additional,ueBase,mapOrder,constants]=await Promise.all(["native_feature_manifest","legacy_widget_layout","secommand_language","source_options","secmd-native-commands","secmd-ue-base","map_order","secmd-constants"].map(name=>fetch("data/"+name+".json").then(r=>r.json())));
      this.authoredMaps=sourceOptions.maps||[];this.originalMapOrder=mapOrder||[];
      this.mapPreferences=await invoke('load_user_config').catch(()=>({}));
      if(!this.mapPreferenceListener && root.__TAURI__?.event?.listen) {
        this.mapPreferenceListener=root.__TAURI__.event.listen('config-updated',()=>this.refreshMapPreferences().catch(()=>{})).catch(()=>{});
      }
      const controls=new Map(),associated=new Map(),sections=new Map();
      Object.values(layout.pages||{}).flat().forEach(section=>{
        function walk(node) {
          if(!node) return;
          if(node.name) {controls.set(section.id+"."+node.name,node);if(/EditableTextBox|SpinBox|ComboBoxString|CheckBox/.test(node.class)&&!node.readonly&&!node.read_only){if(!sections.has(section.id))sections.set(section.id,[]);sections.get(section.id).push(node);}}
          if(node.class==="HorizontalBox") {
            const inputs=(node.children||[]).filter(n=>/EditableTextBox|SpinBox|ComboBoxString|CheckBox/.test(n.class)&&!n.readonly&&!n.read_only);
            (node.children||[]).filter(n=>n.class==="Button").forEach(n=>associated.set(section.id+"."+n.name,inputs));
          } (node.children||[]).forEach(walk);
        } walk(section.body);
      });
      const parameters=(n,section)=>{const binding=layout.combo_bindings?.[section+"."+n.name];return {name:n.name,type:/SpinBox/.test(n.class)?"number":/CheckBox/.test(n.class)?"bool":/ComboBox/.test(n.class)?"selection":"string",default:/CheckBox/.test(n.class)?!!n.checked:n.value??n.text??n.selected??null,options:dynamicResourceBindings.has(binding)?[]:sourceOptions[binding]||n.options||[],binding,control:n};};
      for(const item of manifest.features||[]) {
        const key=item.section+"."+item.control,control=controls.get(key),params=sections.get(item.section)||associated.get(key)||[];
        this.add({name:item.section+"_"+item.control,title:item.title,category:"SEMOD / "+item.section_title,command:item.command,parameters:[{name:"Player",type:"int",default:0},...(item.toggle?[{name:"enabled",type:"bool",default:true}]:[]),...params.map(n=>parameters(n,item.section))],description:control?.tooltip||item.title,returns:[],kind:"native"});
      }
      for(const entry of constants)this.add({...entry,pure:true});
      for(const entry of additional)this.add({...entry,pure:inferPure(entry)});
      for(const entry of baseEntries) this.add({...entry,pure:inferPure(entry),category:entry.category||"语言",parameters:entry.parameters.map(p=>{const result=typeof p==='string'?{name:p,type:builtinTypes[entry.name]?.[p]||'any'}:p;if(entry.name==='Quat'&&p==='W')result.default=1;if(entry.name==='Transform')result.fields=(p==='Rotation'?['Pitch','Yaw','Roll']:['X','Y','Z']).map(name=>({name,type:'number',default:p==='Scale'?1:0}));return result;}),kind:"builtin"});
      for(const entry of ueBase)this.add({...entry,pure:inferPure(entry)});
      // The old language index contains obsolete signatures; retain the current
      // parameter contracts and descriptions instead of overwriting them.
      await removeLegacyReflection().catch(()=>{});
      this.reflection=await reflectionCache();if(this.reflection?.scan_format!==2)this.reflection=null; if(this.reflection) this.installReflection(); this.loaded=true;this.applyResourceOptions();this.refreshResources().catch(()=>{}); return this;
    }
    applyResourceOptions() {
      const maps=root.SEMapCatalog.options(this.mapPreferences||{},this.resourceOptions?.maps||[],this.authoredMaps||[],this.originalMapOrder||[]);
      const data={...this.resourceOptions,maps,amse_maps:root.SEMapCatalog.autoLoadOptions(maps)};
      for(const entry of this.entries)for(const p of entry.parameters||[])if(dynamicResourceBindings.has(p.binding))p.options=data[p.binding]||[];
      this.updated();return data;
    }
    async refreshMapPreferences() {
      const config=await invoke('load_user_config');
      if(JSON.stringify(root.SEMapCatalog.preferences(config))===JSON.stringify(root.SEMapCatalog.preferences(this.mapPreferences)))return;
      this.mapPreferences=config;
      return this.applyResourceOptions();
    }
    async refreshResources() {
      if(this.resourceLoading)return this.resourceLoading;
      const work=(async()=>{let last="";for(;;){
        const result=await request('system.get_resource_catalog',{}),next={...result.options_by_binding};
        if(this.mapsComplete&&!result.done)next.maps=this.resourceOptions?.maps||[];
        if(result.done)this.mapsComplete=true;
        const signature=JSON.stringify(next);
        if(last!==signature){this.resourceOptions=next;last=signature;this.applyResourceOptions();}
        if(result.done)return this.applyResourceOptions();
        await new Promise(resolve=>setTimeout(resolve,50));
      }})();
      this.resourceLoading=work;try{return await work;}finally{if(this.resourceLoading===work)this.resourceLoading=null;}
    }
    installReflection() {
      // Replace the entire scanned catalog. Base/builtin/native entries survive;
      // unloaded classes and functions from a previous scan must disappear.
      this.entries=this.entries.filter(e=>!e.scanned);
      this.map=new Map(this.entries.map(e=>[e.name,e]));
      for(const fn of this.reflection?.functions||[]) {
        if(!this.reflection?.metadata?.[fn.full_name]&&this.reflection?.complete===false)continue;
        const meta=this.reflection.metadata?.[fn.full_name];
        fn.secmd_name=this.uniqueName(fn.call_name,fn.full_name);
        this.add({name:fn.secmd_name,title:fn.owner_class+' · '+fn.name,category:"UE / 扫描函数",description:fn.full_name,parameters:[...(fn.static?[]:[{name:"Target",type:"object"}]),...(meta?.parameters||[]).filter(p=>!isWorld(p)&&p.direction!=="out"&&!p.is_return).map(p=>({...p,type:p.display_type||p.type}))],returns:meta?.returns||[],scanned:true,gameClass:fn.owner_full_name||fn.owner_class,kind:"ue",function:fn,metadata:meta});
      }
      for(const type of this.reflection?.classes||[])this.add({name:this.uniqueName('Class_'+symbol(type.full_name),type.full_name),title:type.name||type.full_name,category:'UE / 扫描类',description:type.full_name,parameters:[],returns:[{name:'ReturnValue',type:'class'}],scanned:true,gameClass:type.full_name,kind:'ue-class',class:type,metadata:type});
      const seen=new Set(),classMap=new Map((this.reflection?.classes||[]).map(c=>[c.full_name,c]));
      for(const [fullName,data]of Object.entries(this.reflection?.properties||{}))for(const property of data.properties||[]){
        const owner=property.owner_full_name||fullName,key=owner+'.'+property.name;if(seen.has(key))continue;seen.add(key);
        const type=classMap.get(owner),descriptor={...property,type:property.display_type||property.type};
        for(const [mode,enabled]of [['Get',property.readable],['Set',property.writable]])if(enabled)this.add({name:this.uniqueName(mode+'_'+symbol(key),key),title:(mode==='Get'?'读取 ':'设置 ')+(property.owner_class||type?.name||owner)+' · '+property.name,category:'UE / 扫描变量',description:key,parameters:[{name:'Target',type:'object'},...(mode==='Set'?[{...descriptor,name:'Value'}]:[])],returns:mode==='Get'?[{...descriptor,name:'ReturnValue'}]:[],scanned:true,gameClass:owner,kind:'ue-property',property,ownerFullName:owner,ownerIndex:type?.object_index??-1,write:mode==='Set',metadata:property});
      }
      // Earlier SDKs stripped the directory from package names. Preserve saved
      // class/property calls without duplicating blocks in the palette. A short
      // name shared by different packages is ambiguous and must never silently
      // resolve to whichever class happened to be scanned first.
      const aliases=new Map();
      for(const entry of this.entries){
        const alias=entry.kind==='ue-class'?'Class_'+symbol(legacyFullName(entry.class.full_name)):
          entry.kind==='ue-property'?(entry.write?'Set_':'Get_')+symbol(legacyFullName(entry.ownerFullName)+'.'+entry.property.name):null;
        if(alias&&alias!==entry.name)aliases.set(alias,aliases.has(alias)?null:entry);
      }
      for(const [alias,entry]of aliases)if(entry&&!this.map.has(alias))this.map.set(alias,entry);
      this.reflectionCounts={properties:Object.values(this.reflection?.properties||{}).reduce((total,data)=>total+(data.properties?.length||0),0)};
      this.updated();
    }
    hasScan(){return !!this.reflection;}
    cancelScan(){this.scanController?.abort();}
    scan(onProgress=()=>{},options={}) {
      if(this.scanning)return this.scanning;
      const controller=new AbortController();this.scanController=controller;
      const signal=controller.signal,check=()=>{if(signal.aborted)throw new Error('扫描已停止，可继续未完成扫描或确认重新扫描');};
      const progress=p=>{this.scanStatus={...p,state:'running'};onProgress(this.scanStatus);root.dispatchEvent?.(new Event('secmd-scan-progress'));};
      const work=async()=>{
        check();progress({stage:'authorizing',current:0,total:0});await requireGameConnection();check();
        const saved=await reflectionCache();check();if(saved)this.reflection=saved;
        if(isCompleteReflection(saved)&&!options.force){this.installReflection();progress({stage:'cached',current:saved.functions.length,total:saved.functions.length});return saved;}
        const previous=this.reflection,transactional=!!options.force&&!!previous;
        if(options.force&&!transactional)this.reflection=null;
        try{return await this.scanOnce(progress,transactional,signal,options.force?null:previous);}
        catch(error){if(transactional)this.reflection=previous;this.scanStatus={...this.scanStatus,state:signal.aborted?'stopped':'failed',error:String(error.message||error)};throw error;}
      };
      const acquire=async()=>{
        let token=null;
        try {
          await requireGameConnection();
          for(;;){
            check();
            const claim=await invoke('reflection_scan_control',{action:'begin',force:options.force===true});
            if(claim?.status==='cached'){
              if(!isCompleteReflection(claim.snapshot))throw Error('宿主返回的完整扫描目录无效');
              this.reflection=claim.snapshot;this.installReflection();progress({stage:'cached',current:claim.snapshot.functions.length,total:claim.snapshot.functions.length});return claim.snapshot;
            }
            if(claim?.status==='acquired'&&typeof claim.token==='string'){token=claim.token;break;}
            if(claim?.status!=='busy')throw Error('游戏类扫描协调失败，请更新宿主');
            progress({stage:'lock',current:0,total:0});
            await new Promise(resolve=>setTimeout(resolve,100));
          }
          this.scanToken=token;return await work();
        } finally {
          this.scanToken=null;
          if(token){
            // Release temporary DLL scan references on cancellation/error too. The
            // serialized session snapshot remains in the existing host cache.
            await request('secommand.dev.scan_symbols',{release_assets:true}).catch(()=>{});
            await invoke('reflection_scan_control',{action:'end',token}).catch(()=>{});
          }
        }
      };
      this.scanning=acquire().then(data=>{this.scanStatus={stage:'complete',state:'complete',current:data.functions?.length||0,total:data.functions?.length||0,warnings:data.warnings?.length||0};return data;},error=>{
        this.scanStatus={...this.scanStatus,state:signal.aborted?'stopped':'failed',error:String(error.message||error)};throw error;
      }).finally(()=>{this.scanning=null;this.scanController=null;this.workingReflection=null;root.dispatchEvent?.(new Event('secmd-scan-progress'));});
      return this.scanning;
    }
    async scanOnce(onProgress=()=>{},transactional=false,signal=null,resume=null) {
      const data=resume?.scan_format===2?resume:{scan_format:2,classes:[],functions:[],actors:[],metadata:{},properties:{},cursor:0,scan_limit:-1,complete:false};
      data.metadata||={};data.properties||={};data.propertyPending||={};data.warnings||=[];data.propertyTotal=Object.values(data.properties).reduce((total,page)=>total+(page.properties?.length||0),0);delete data.lastError;this.workingReflection=data;
      if(!transactional)this.reflection=data;
      const check=()=>{if(signal?.aborted)throw Error('扫描已停止，可继续未完成扫描或确认重新扫描');};
      const transient=error=>/^(?:DLL response error: )?(?:class_not_loaded|class_changed_refresh_required|function_not_loaded|function_changed_refresh_required|function_not_in_selected_class|function_parameter_buffer_invalid|function_parameter_guard_exceeded|function_return_guard_exceeded|debug_function_parameter_query_failed|debug_property_query_failed)$/.test(String(error.message||error));
      let lastCheckpoint=Date.now(),lastYield=Date.now(),lastProgress=0;
      const report=(stage,current,total,force=false)=>{data.progress={stage,current,total};if(force||Date.now()-lastProgress>=100){lastProgress=Date.now();onProgress(data.progress);}};
      const checkpoint=async(force=false)=>{if(transactional||!force&&Date.now()-lastCheckpoint<2000)return;await reflectionCache(data,this.scanToken);lastCheckpoint=Date.now();};
      const breathe=async()=>{if(Date.now()-lastYield>=16){await new Promise(resolve=>setTimeout(resolve,0));lastYield=Date.now();}check();};
      const read=async(command,params)=>{check();const result=await request(command,params);check();return result;};
      const classNames=new Set(data.classes.map(c=>c.full_name)),functionNames=new Set(data.functions.map(f=>f.full_name)),actorNames=new Set(data.actors.map(a=>a.full_name));
      try{
        report('symbols',data.cursor,data.scan_limit,true);
        let restartAssets=!resume;
        while(!data.symbolsComplete){
          const oldCursor=data.cursor,result=await read('secommand.dev.scan_symbols',{cursor:data.cursor,scan_limit:data.scan_limit,limit:2048,budget_us:1000,...(restartAssets?{restart_assets:true}:{})});
          restartAssets=false;
          if(result.discovering_assets){
            report('assets',result.current||0,result.total||-1);await checkpoint();await new Promise(resolve=>setTimeout(resolve,50));await breathe();continue;
          }
          if(result.asset_discovery_complete!==true)throw Error('DLL 没有确认完整资源发现，请更新 DLL 后重新扫描');
          data.asset_discovery_complete=true;
          if(!Number.isInteger(result.cursor)||!Number.isInteger(result.scan_limit)||result.cursor<oldCursor||!result.done&&result.cursor===oldCursor)throw Error('扫描类列表没有推进，请确认 DLL 版本后重新扫描');
          for(const [key,names]of [['classes',classNames],['functions',functionNames],['actors',actorNames]])for(const row of result[key]||[])if(!names.has(row.full_name)){names.add(row.full_name);data[key].push(row);}
          data.cursor=result.cursor;data.scan_limit=result.scan_limit;data.symbolsComplete=Boolean(result.done);report('symbols',data.cursor,data.scan_limit);await checkpoint();await breathe();
        }
        await checkpoint(true);
        // Publish classes as soon as the symbol pass succeeds. Parameter and
        // variable entries arrive as their metadata finishes, not only at the
        // end of tens of thousands of requests.
        if(!transactional)this.installReflection();
        let metadataCount=Object.keys(data.metadata).length;
        report('parameters',metadataCount,data.functions.length,true);
        // A separate IPC task for every function made a large SDK take one
        // game-thread tick per function (the dispatcher intentionally drains
        // one task per tick to protect frame time). Send a small identity batch
        // instead. The DLL applies its own microsecond budget and returns a
        // continuation cursor, so complex nested structs still yield safely.
        const pendingFunctions=data.functions.filter(fn=>!data.metadata[fn.full_name]);
        let parameterCursor=0;
        while(parameterCursor<pendingFunctions.length){
          const chunk=pendingFunctions.slice(parameterCursor,parameterCursor+32);
          let result;
          try{result=await read('secommand.dev.get_function_parameters_batch',{
            functions:chunk.map(functionParams),cursor:0,limit:chunk.length,budget_us:1000
          });}catch(error){throw Error('读取函数参数失败：'+chunk[0].full_name+'\n'+errorText(error));}
          if(!Number.isInteger(result?.cursor)||result.cursor<=0||result.cursor>chunk.length||!Array.isArray(result.items)||result.items.length!==result.cursor)
            throw Error('函数参数批次没有推进，请确认 DLL 版本后重新扫描');
          for(let index=0;index<result.items.length;index++){
            const item=result.items[index];
            const fullName=item?.function_full_name;
            if(fullName!==chunk[index].full_name||typeof item?.ok!=='boolean'||item.ok&&(!Array.isArray(item.metadata?.parameters)||!Array.isArray(item.metadata?.returns)||typeof item.metadata.callable!=='boolean'))
              throw Error('函数参数批次内容无效：'+chunk[index].full_name);
            if(item.ok===true&&item.metadata){data.metadata[fullName]=item.metadata;}
            else{
              const message=errorText(item.error,'函数参数读取失败');
              if(!transient(new Error(message)))throw Error('读取函数参数失败：'+fullName+'\n'+message);
              data.metadata[fullName]={callable:false,parameters:[],returns:[],error:message,scan_error:message};
              data.warnings.push({stage:'parameters',name:fullName,error:message});
            }
            ++metadataCount;
          }
          parameterCursor+=result.cursor;
          report('parameters',metadataCount,data.functions.length);await checkpoint();await breathe();
        }
        await checkpoint(true);if(!transactional)this.installReflection();
        let propertyCount=Object.keys(data.properties).length;report('properties',propertyCount,data.classes.length,true);
        const pendingClasses=data.classes.filter(type=>!data.properties[type.full_name]);
        let propertyCursor=0;
        while(propertyCursor<pendingClasses.length){
          const chunk=pendingClasses.slice(propertyCursor,propertyCursor+32),first=chunk[0];
          const fieldCursor=data.propertyPending[first.full_name]?.field_cursor||0;
          let result;
          try{result=await read('secommand.dev.get_properties_batch',{
            classes:chunk.map(type=>({class_index:type.object_index,class_full_name:type.full_name})),
            cursor:0,field_cursor:fieldCursor,budget_us:1000
          });}catch(error){throw Error('读取类变量失败：'+first.full_name+'\n'+errorText(error));}
          if(!Number.isInteger(result?.cursor)||result.cursor<0||result.cursor>chunk.length||!Array.isArray(result.items)||result.items.length!==result.cursor+(result.cursor<chunk.length&&result.field_cursor>0?1:0)||result.cursor===0&&(!Number.isInteger(result.field_cursor)||result.field_cursor<=fieldCursor))
            throw Error('变量扫描没有推进：'+first.full_name);
          for(let index=0;index<result.items.length;index++){
            const item=result.items[index],type=chunk[index],fullName=type.full_name;
            if(item?.class_full_name!==fullName||typeof item?.ok!=='boolean')throw Error('变量批次内容无效：'+fullName);
            if(item.ok){
              const page=item.page,partial=data.propertyPending[fullName]||{properties:[],field_cursor:0};
              if(!Array.isArray(page?.properties)||typeof page.done!=='boolean'||page.done!==(index<result.cursor)||(!page.done&&(!Number.isInteger(page.field_cursor)||page.field_cursor<=partial.field_cursor||page.field_cursor!==result.field_cursor)))throw Error('变量扫描没有推进：'+fullName);
              partial.properties.push(...page.properties);partial.field_cursor=page.field_cursor||0;
              if(!page.done){data.propertyPending[fullName]=partial;continue;}
              data.properties[fullName]={properties:partial.properties};
            }else{
              if(index>=result.cursor)throw Error('变量批次内容无效：'+fullName);
              const message=errorText(item.error,'类变量读取失败');
              if(!transient(new Error(message)))throw Error('读取类变量失败：'+fullName+'\n'+message);
              data.properties[fullName]={properties:[],scan_error:message};data.warnings.push({stage:'properties',name:fullName,error:message});
            }
            delete data.propertyPending[fullName];data.propertyTotal+=data.properties[fullName].properties.length;++propertyCount;
          }
          propertyCursor+=result.cursor;
          report('properties',propertyCount,data.classes.length);await checkpoint();await breathe();
        }
        delete data.propertyPending;
        check();data.complete=true;data.scannedAt=new Date().toISOString();delete data.lastError;
        await reflectionCache(data,this.scanToken);this.reflection=data;this.installReflection();reflectionChannel?.postMessage('updated');return data;
      }catch(error){
        data.complete=false;data.lastError=String(error.message||error);if(!transactional){await checkpoint(true).catch(()=>{});this.installReflection();}throw error;
      }
    }
    search(text,limit=60) { const terms=String(text).toLowerCase().split(/\s+/).filter(Boolean),i18n=root.SEMODI18n;return this.entries.filter(e=>{const original=e.searchText||(e.name+' '+e.title+' '+e.description+' '+e.category).toLowerCase();if(i18n?.english()&&e.translationRevision!==i18n.revision){e.localizedSearch=[e.title,e.description,e.category].map(v=>i18n.t(v)).join(' ').toLowerCase();e.translationRevision=i18n.revision;}return terms.every(t=>original.includes(t)||(i18n?.english()&&e.localizedSearch?.includes(t)));}).slice(0,limit); }
  }
  function functionParams(fn) { return {class_index:fn.owner_class_index??-1,class_full_name:fn.owner_full_name||"",function_index:fn.object_index??-1,function_full_name:fn.full_name||""}; }
  function isWorld(p) { return /^(?:__)?WorldContext(?:Object)?$/i.test(p.name||"") || /GetWorldContentObject/i.test(p.name||""); }
  function parameterDefault(p) { if(p.default!==undefined)return p.default;if(p.fields)return Object.fromEntries(p.fields.map(f=>[f.name,parameterDefault(f)]));return undefined; }
  function symbol(value) { return String(value).replace(/^Class /,'').replace(/[^\p{L}\p{N}_$]/gu,'_'); }
  function legacyFullName(value) { return String(value).replace(/(^|\s)(\/[^.\s]+)/g,(_,prefix,path)=>prefix+path.slice(path.lastIndexOf('/')+1)); }
  function normalizeObjects(value) {return value && typeof value==='object' ? (value.full_name&&Number.isInteger(value.object_index)?{object_index:value.object_index,full_name:value.full_name,...(value.object_serial!==undefined?{object_serial:value.object_serial}:{}),...(value.world_generation!==undefined?{world_generation:value.world_generation}:{})}:Array.isArray(value)?value.map(normalizeObjects):Object.fromEntries(Object.entries(value).map(([key,v])=>[key,normalizeObjects(v)]))) : value;}
  function makeTransform(Location={X:0,Y:0,Z:0},Rotation={Pitch:0,Yaw:0,Roll:0},Scale={X:1,Y:1,Z:1}) {
    Location=Location||{X:0,Y:0,Z:0};Rotation=Rotation||{Pitch:0,Yaw:0,Roll:0};Scale=Scale||{X:1,Y:1,Z:1};
    if(Rotation.W===undefined){const d=Math.PI/360,p=(Rotation.Pitch||0)*d,y=(Rotation.Yaw||0)*d,r=(Rotation.Roll||0)*d,sp=Math.sin(p),cp=Math.cos(p),sy=Math.sin(y),cy=Math.cos(y),sr=Math.sin(r),cr=Math.cos(r);Rotation={X:cr*sp*sy-sr*cp*cy,Y:-cr*sp*cy-sr*cp*sy,Z:cr*cp*sy-sr*sp*cy,W:cr*cp*cy+sr*sp*sy};}
    return {Translation:Location,Rotation,Scale3D:Scale};
  }
  function objectParams(target) {
    if(target&&typeof target==='object'&&(target.object_serial!==undefined||target.world_generation!==undefined))
      return {object_index:-1,object_full_name:'',object_path:JSON.stringify(normalizeObjects(target))};
    return typeof target==="object" && target ? {object_index:target.object_index??-1,object_full_name:target.full_name||target.object_full_name||"",object_path:target.object_path||""} : {object_index:-1,object_full_name:"",object_path:String(target||"")};
  }
  const baseEntries=[
    ["RunNative",["Command","Params"],"调用 SEMOD 原生功能"],["World",[],"当前世界对象"],["Class",["Path"],"解析类软路径或完整名称"],["Actor",["Path"],"从蓝图类软路径查找当前世界 Actor"],["Instances",["Class"],"当前世界类实例数组"],["DefaultObject",["Class"],"类默认对象"],
    ["UE",["Function","Target","Args"],"精确反射函数调用，返回输出参数对象"],["GetProperty",["Target","Name"],"读取反射变量"],["SetProperty",["Target","Name","Value"],"修改反射变量"],["Hook",["Class","Function","Callback","Block"],"注册 Hook 并返回 ID"],["Unhook",["Id"],"卸载 Hook"],
    ["Sleep",["Seconds"],"非阻塞等待"],["Print",["Value"],"执行记录"],["Vector",["X","Y","Z"],"UE FVector"],["Rotator",["Pitch","Yaw","Roll"],"UE FRotator"],["Quat",["X","Y","Z","W"],"UE FQuat，默认单位四元数"],["Transform",["Location","Rotation","Scale"],"UE FTransform，Rotator 自动转换为四元数"],["Length",["Value"],"长度"],["Keys",["Object"],"键名数组"],["Values",["Object"],"值数组"],["String",["Value"],"转字符串"],["Number",["Value"],"转数字"],["Bool",["Value"],"转布尔"],["ParseJSON",["Text"],"解析 JSON"],["JSON",["Value"],"编码 JSON"],["Now",[],"Unix 毫秒时间"],["Random",[],"0 到 1 随机数"],
    ...["Abs","Min","Max","Floor","Ceil","Round","Sqrt","Pow","Sin","Cos","Tan","Atan2","Log","Exp"].map(n=>[n,["Min","Max","Pow","Atan2"].includes(n)?["A","B"]:["A"],"数学运算"])
  ].map(([name,parameters,description])=>({name,parameters,description,title:name,category:['World','Class','Actor','Instances','DefaultObject','UE','GetProperty','SetProperty','Hook','Unhook','Vector','Rotator','Quat','Transform'].includes(name)?'UE / 基础':'语言'}));
  baseEntries.push({title:'导出蓝图执行逻辑',name:'DumpBlueprint',kind:'builtin',pure:false,category:'UE / 调试',description:'分页导出当前函数实际 Kismet 可读控制流；cursor=0开始，用next_cursor续读，原生C++没有Kismet函数体。',parameters:[{name:'Name',type:'string'},{name:'Cursor',type:'int',default:0}],returns:[{name:'Result',type:'object'}]});
  // High-level helper: one actor-forward trace with stable named outputs. It
  // is implemented in the worker by composing the existing reflected UE
  // calls, so it needs no new DLL protocol and keeps world context implicit.
  baseEntries.push({title:'检测 Actor 前方目标',name:'DetectActorInFront',category:'UE / 基础 / 射线与形状检测',kind:'builtin',pure:false,
    description:'从 Actor 位置沿前方向检测目标，返回命中 Actor、距离、命中标记和完整 FHitResult。',
    parameters:[{name:'Target',type:'actor',default:null},{name:'Distance',type:'number',default:1000},{name:'TraceChannel',type:'int',default:0},{name:'bTraceComplex',type:'bool',default:false},{name:'bIgnoreSelf',type:'bool',default:true},{name:'ActorsToIgnore',type:'object[]',default:[]}],
    returns:[{name:'HitActor',type:'object',project:true},{name:'HitDistance',type:'number',project:true},{name:'Hit',type:'bool',project:true},{name:'HitResult',type:'struct FHitResult',project:true}]});
  const pluginEntries = [
    ['RegisterHotkey',['Key','Callback','Command','Params'],'注册插件全局按键，返回 ID。回调事件含 pressed/released/repeat；绑定动作由宿主在松开执行一次，fly_state 按住每 70ms 续租。'],
    ['UnregisterHotkey',['Id'],'释放本插件的快捷键及对应飞行租约。'],
    ['OpenActorCard',['Target'],'打开受控准心 Actor 悬浮卡片。Target 是 player_index 等玩家身份参数，宿主查询间隔至少100ms。'],
    ['UpdateActorCard',['Target'],'更新本插件卡片的查询目标，不接收任意窗口内容。'],
    ['CloseActorCard',[],'关闭本插件的 Actor 卡片；切图自动关闭。'],
    ['LoadPluginParameters',[],'读取当前插件 ID 的参数 JSON，不执行游戏动作。'],
    ['SavePluginParameters',['Value'],'保存当前插件 ID 的参数 JSON；不提供任意文件路径。'],
    ['ChoosePluginFile',['Kind'],'打开音频文件选择器，Kind=audio；只返回用户选择的路径。'],
    ['ConfirmPluginAction',['Message'],'显示确认对话框，返回 bool。'],
    ['LoadPluginHookRules',[],'读取本插件保存的精确类路径与函数路径规则。'],
    ['SavePluginHookRules',['Rules'],'保存精确路径规则数组，不保存 UObject 指针或索引。'],
    ['RestorePluginHookRules',[],'幂等恢复本插件的精确拦截规则，返回带 id 的规则数组；停用时释放。']
  ];
  for(const [name,parameters,description] of pluginEntries)baseEntries.push({name,title:name,parameters,description,category:'SEPLUG / 宿主',pure:false});
  const builtinTypes={Class:{Path:'class'},Actor:{Path:'actor'},Instances:{Class:'class'},DefaultObject:{Class:'class'},GetProperty:{Target:'object',Name:'string'},SetProperty:{Target:'object',Name:'string'},UE:{Function:'string',Target:'object',Args:'object'},Hook:{Class:'class',Function:'string',Callback:'function',Block:'bool'},Unhook:{Id:'int'},Sleep:{Seconds:'number'},Vector:{X:'number',Y:'number',Z:'number'},Rotator:{Pitch:'number',Yaw:'number',Roll:'number'},Quat:{X:'number',Y:'number',Z:'number',W:'number'},Transform:{Location:'FVector',Rotation:'FRotator',Scale:'FVector'},DetectActorInFront:{Target:'actor',Distance:'number',TraceChannel:'int',bTraceComplex:'bool',bIgnoreSelf:'bool',ActorsToIgnore:'object[]'}};
  Object.assign(builtinTypes,{
    RegisterHotkey:{Key:'string',Callback:'function',Command:'string',Params:'object'},UnregisterHotkey:{Id:'string'},
    OpenActorCard:{Target:'object'},UpdateActorCard:{Target:'object'},SavePluginParameters:{Value:'object'},ChoosePluginFile:{Kind:'string'},ConfirmPluginAction:{Message:'string'},SavePluginHookRules:{Rules:'object[]'}
  });
  for(const e of baseEntries.filter(e=>e.category==='SEPLUG / 宿主')){
    const type=e.name==='RegisterHotkey'?'string':e.name==='LoadPluginParameters'?'object':/PluginHookRules$/.test(e.name)&&!e.name.startsWith('Save')?'object[]':e.name==='ChoosePluginFile'?'any':'bool';
    e.returns=[{name:e.name==='RegisterHotkey'?'Id':'ReturnValue',type}];
  }

  const physicsEntries=[
    ['HookControlled',['Class','Function','Object','Phase','Callback','Operations','BudgetUs'],'绑定资源对象的有界同步pre/post回调；仅FrameOp受限操作，卸载自动回收。'],
    ['LeaseObject',['Object'],'将当前关卡对象绑定为插件隔离、World代次和UE弱序号保护的资源租约。'],
    ['SpawnLeasedActor',['Path','Transform'],'对已异步加载的Actor类进行延迟生成并返回受插件作用域管理的租约；必须显式完成生成。'],
    ['ReleaseObjectLease',['Lease'],'释放租约；本插件创建的组件/材质会清理或还原。'],
    ['ResourceOp',['Operation','Target','Arguments'],'受限通用资源操作；不接受裸指针、RPC、任意文件或网络。'],
    ['RegisterPhysicsTask',['Config','Callback','OnStopped'],'注册固定pre/post physics游戏线程任务；可声明cleanup_leases和独立有界恢复回调。'],
    ['PostPhysicsTaskMessage',['Id','Message'],'向物理任务发送最多2048字节值消息；队列最多32条。'],
    ['ReadPhysicsTask',['Id'],'读取复制的任务状态、错误、帧数和回调返回快照。'],
    ['StopPhysicsTask',['Id'],'停止物理任务并回收其两个引擎Tick组件。'],
    ['ResetWorldResources',[],'只在World代次变化后撤销旧关卡资源并恢复新关卡作用域；同关卡失败不可复位。'],
    ['GetRuntimeStatus',[],'读取当前插件资源／同步回调的失败状态；失败后需重新加载插件以建立新作用域。'],
    ['FrameOp',['Operation','Target','Arguments'],'仅物理回调可用；read/write/invoke固定基础白名单，每项占用已预留预算。']
  ];
  for(const [name,parameters,description] of physicsEntries)baseEntries.push({name,title:name,parameters,description,category:'UE / 物理任务',kind:'builtin',pure:false});
  Object.assign(builtinTypes,{
    HookControlled:{Class:'class',Function:'string',Object:'object',Phase:'string',Callback:'function',Operations:'int',BudgetUs:'int'},
    LeaseObject:{Object:'object'},SpawnLeasedActor:{Path:'string',Transform:'FTransform'},ReleaseObjectLease:{Lease:'object'},
    ResourceOp:{Operation:'string',Target:'object',Arguments:'object'},FrameOp:{Operation:'string',Target:'object',Arguments:'object'},
    RegisterPhysicsTask:{Config:'object',Callback:'function',OnStopped:'function'},PostPhysicsTaskMessage:{Id:'string',Message:'object'},
    ReadPhysicsTask:{Id:'string'},StopPhysicsTask:{Id:'string'}
  });
  for(const entry of baseEntries.filter(e=>e.category==='UE / 物理任务'))entry.returns=[{name:'ReturnValue',
    type:entry.name==='HookControlled'?'int':entry.name==='RegisterPhysicsTask'?'string':entry.name==='ReleaseObjectLease'?'bool':'object'}];
  const foundationEntries=[["ReleaseNativeValue", ["Value"], "撤销本运行实例持有的原生结构体值；不得跨插件传递。"], ["GetCallsPerSecond", [], "读取当前脚本的游戏函数每秒执行上限；0 表示不限次数。"], ["ParseAMSE", ["Text"], "解析 AMSE V2/V3/V4 地图文本，保留完整记录。"], ["SerializeAMSE", ["Document"], "将地图文档转换为 AMSE V4 文本；保存需用户选择文件。"], ["GetFunctionMetadata", ["Function"], "读取精确完整函数名的真实参数、返回值、类型、标志和可调用状态。"], ["GetClassFunctions", ["Class"], "读取已加载类的真实函数元数据。"], ["GetClassProperties", ["Class", "Cursor"], "分页读取类属性元数据。"], ["BeginAssetScan", ["Path", "Recursive"], "开始插件作用域资源目录扫描；返回任务ID。"], ["AssetScanPage", ["Id", "Cursor", "Limit"], "读取资源分页和进度；最多256项，不同步加载资源。"], ["CancelAssetScan", ["Id"], "撤销资源扫描及其会话缓存。"], ["LoadAsset", ["Path", "IsClass"], "加载指定软路径资源；切换关卡后需重新获取。"], ["BeginUEBatch", ["Operations"], "提交通用反射操作事务；对象必须来自Instances的完整弱身份快照。"], ["PollUEBatch", ["Id"], "读取批量操作进度和每项结果。"], ["CancelUEBatch", ["Id"], "取消尚未执行的事务项；已成功的操作不会自动撤销。"], ["ArrayRepeat", ["Value", "Count"], "创建最多 8192 项的数组。"], ["ReadPluginFile", ["Grant"], "读取用户选定track/amse文件，Grant仅本插件本次加载有效。"], ["WritePluginFile", ["Grant", "Text"], "原子保存用户选定track/amse文件；不接受任意路径。"]];
  for(const [name,parameters,description] of foundationEntries)baseEntries.push({name,title:name,parameters,description,category:"UE / 通用基础",kind:"builtin",pure:["ArrayRepeat","ParseAMSE","SerializeAMSE"].includes(name)});
  Object.assign(builtinTypes,{
    GetFunctionMetadata:{Function:'string'},GetClassFunctions:{Class:'class'},GetClassProperties:{Class:'class',Cursor:'int'},
    BeginAssetScan:{Path:'string',Recursive:'bool'},AssetScanPage:{Id:'string',Cursor:'int',Limit:'int'},CancelAssetScan:{Id:'string'},
    LoadAsset:{Path:'string',IsClass:'bool'},BeginUEBatch:{Operations:'object[]'},PollUEBatch:{Id:'string'},CancelUEBatch:{Id:'string'},
    ReleaseNativeValue:{Value:"object"},ParseAMSE:{Text:'string'},SerializeAMSE:{Document:'object'},ArrayRepeat:{Value:'any',Count:'int'},ReadPluginFile:{Grant:'object'},WritePluginFile:{Grant:'object',Text:'string'}
  });
  for(const entry of baseEntries.filter(e=>e.category==='UE / 通用基础')){
    const type=entry.name==='GetCallsPerSecond'?'int':['BeginAssetScan','BeginUEBatch'].includes(entry.name)?'string':entry.name==='ArrayRepeat'?'any[]':['ReadPluginFile','SerializeAMSE'].includes(entry.name)?'string':/^(?:Cancel|Assert|Write|Release)/.test(entry.name)?'bool':'object';
    entry.returns=[{name:'ReturnValue',type}];
  }
  const catalog=new Catalog();
  function nativeParameters(entry,args,kwargs) {
    const params={},indices={maps:'map_index',difficulties:'difficulty_index',runtime_spawned_entities:'entity_index',runtime_spawned_objects:'object_index',runtime_world_actors:'selection_index',runtime_amse_autoload:'entry_index',runtime_player_blacklist:'blacklist_index',runtime_location_characters:'location_character_index',colors:'color_index',itemopt_special_classes:'special_index',weather_types:'weather_index',view_modes:'view_mode_index'};
    entry.parameters.forEach(function(p,i){let value=Object.prototype.hasOwnProperty.call(kwargs,p.name)?kwargs[p.name]:args[i]===undefined?p.default:args[i];if(value===undefined||value===null)return;const options=p.options||[];let index=typeof value==='number'?value:options.findIndex(function(o){return (o.value===undefined?o:o.value)===value;});if(typeof value==='number'&&p.type==='selection'&&options[value]!==undefined&&p.binding&&!p.binding.startsWith('runtime_'))value=options[value].value===undefined?options[value]:options[value].value;params[p.name==='Player'?'player_index':p.name]=value;if(indices[p.binding]&&index>=0)params[indices[p.binding]]=index;if(p.binding==='maps'){params.map_name=value;params.map_index=-1;}if(p.binding==='dropped_items'){params.item_class_path=value;params.item_index=-1;}if(p.binding==='hand_items')params.hand_item_class_path=value;if(p.binding==='runtime_collected_classes'){params.custom_class_path=value;params.custom_class_index=index;}if(p.binding==='runtime_player_skins'){params.skin_path=typeof value==='string'?value:'';params.skin_index=index;}});return params;
  }
  const reflectionChannel=typeof document!=="undefined"&&typeof BroadcastChannel!=="undefined"?new BroadcastChannel("semod-reflection"):null;
  if(reflectionChannel) reflectionChannel.onmessage=async()=>{const saved=await reflectionCache().catch(()=>null);if(isCompleteReflection(saved)&&!catalog.scanning){catalog.reflection=saved;catalog.installReflection();}};
  function createRuntime(options={}) {
    if(typeof document!=="undefined"){
      if(typeof Worker!=="function"||!root.SECMDWorkerRuntime)throw Error("SECOMMAND 独立执行线程不可用");
      return new root.SECMDWorkerRuntime(options);
    }
    let runtime;
    const rawRequest=options.request||root.SECMDService.request;
    const rateValue=Number(options.callsPerSecond ?? 60);
    const nativeRate=Number.isFinite(rateValue)&&rateValue>=0?Math.min(100000,Math.floor(rateValue)):60;
    let dispatchReady=null;
    function configureDispatch() {
      // Configure the original DLL dispatcher once. The Worker never counts
      // calls or waits for rate slots. Older DLLs must report an error here.
      dispatchReady ||= rawRequest('secommand.dispatch.configure',{
        owner_token:runtime.owner,_secmd_owner:runtime.owner,calls_per_second:nativeRate
      });
      return dispatchReady;
    }
    const traced=async(kind,name,args,fn)=>{if(!options.trace)return fn();const id=crypto.randomUUID(),started=Date.now();options.trace({id,kind,name,arguments:args,state:'running'});try{const result=await fn();options.trace({id,kind,name,arguments:args,result,state:'completed',durationMs:Date.now()-started});return result;}catch(error){options.trace({id,kind,name,arguments:args,error:String(error.message||error),state:'failed',durationMs:Date.now()-started});throw error;}};
    const request=(command,params={})=>traced('native',command,params,async()=>{
      await authorization();
      if(runtime.cancelled)throw Error("Execution stopped");

      await configureDispatch();
      if(runtime.cancelled)throw Error("Execution stopped");
      // Route native features through the script dispatcher with their owner token.
      if(!command.startsWith('secommand.')&&!command.startsWith('openclaw.'))
        return rawRequest('secommand.execute_native',{native_command:command,native_params:JSON.stringify(params),_secmd_owner:runtime.owner});
      if(runtime.cancelled)throw Error("Execution stopped");
      return rawRequest(command,{...params,_secmd_owner:runtime.owner});
    });
    let lastAuthorized=-Infinity;
    async function authorization(force=false) {
      if(!force&&Date.now()-lastAuthorized<1000)return;
      try{await requireGameConnection();lastAuthorized=Date.now();}
      catch(error){runtime?.stop(error);throw error;}
    }
    const metadataCache=new Map(),asyncHooks=new Map();let hookPoll=null,polling=false;
    async function pollHooks(){if(polling||runtime.cancelled||!asyncHooks.size)return;polling=true;try{const result=await request("secommand.hook.poll",{owner_token:runtime.owner,limit:16});for(const e of result.events||[]){if(runtime.cancelled)break;const callback=asyncHooks.get(e.hook_id);if(!callback)continue;await runtime.call(callback,[{...e,object:{object_index:e.context_object_index,full_name:e.context_full_name,class_index:e.context_class_index,class_full_name:e.context_class_full_name},function_name:e.function_full_name?.split(".").pop()}]);}}catch(error){if(!runtime.cancelled)options.log?.("HookAsync: "+errorText(error));}finally{polling=false;}}
    const classLoads=new Map();
    async function withLoadedClass(fullName,operation) {
      try{return await operation();}catch(error){
        // GC may unload a class after the full JSON snapshot has been published.
        // Reload only this exact asset asynchronously, using the existing owner,
        // world-generation checks and rate policy; never rescan the game here.
        const path=String(fullName||'').replace(/^(?:Class|BlueprintGeneratedClass)\s+/,'');
        if(!/^(?:DLL response error: )?(?:class_not_loaded|function_not_loaded)$/.test(String(error.message||error)) ||
            !/^\/(?!Script\/)[^\s'"\\:]+\.[^\s'"\\:.]+_C$/.test(path))throw error;
        let load=classLoads.get(path);
        if(!load){load=builtins.LoadAsset(path,true);classLoads.set(path,load);}
        try{await load;}finally{if(classLoads.get(path)===load)classLoads.delete(path);}
        return operation();
      }
    }
    async function functionMetadata(fn) {
      if(metadataCache.has(fn.full_name))return metadataCache.get(fn.full_name);
      let meta=catalog.reflection?.metadata?.[fn.full_name];
      // A saved unsupported result can come from an older DLL marshaller. Check
      // this one function on first use, without rescanning the saved catalog.
      if(!meta||meta.callable===false){metadataCache.set(fn.full_name,withLoadedClass(fn.owner_full_name,()=>request('secommand.dev.get_function_parameters',functionParams(fn))).catch(error=>{metadataCache.delete(fn.full_name);throw error;}));meta=await metadataCache.get(fn.full_name);if(catalog.reflection?.metadata?.[fn.full_name]){catalog.reflection.metadata[fn.full_name]=meta;const entry=catalog.map.get(fn.secmd_name||fn.call_name);if(entry)entry.metadata=meta;}}
      return meta;
    }
    async function invokeUE(fn,target,args) {
      const meta=await functionMetadata(fn);
      if(meta?.callable===false){const unsupported=[...(meta.parameters||[]),...(meta.returns||[])].filter(p=>p.supported===false).map(p=>p.name+': '+(p.display_type||p.type));throw new Error('Unsupported UE parameter type: '+(meta.error||fn.full_name)+(unsupported.length?' · '+[...new Set(unsupported)].join(', '):''));}
      const result=await withLoadedClass(fn.owner_full_name,()=>request('secommand.dev.invoke_function',{...functionParams({...fn,owner_class_index:meta?.class_index??fn.owner_class_index,object_index:meta?.function_index??fn.object_index}),...objectParams(target),args:normalizeObjects(args)}));
      if(meta){if(Number.isInteger(result.class_index))meta.class_index=result.class_index;if(Number.isInteger(result.function_index))meta.function_index=result.function_index;}
      return result.out && Object.keys(result.out).length ? {ReturnValue:result.return,...result.out} : result.return;
    }
    const hotkeyCallbacks=new Map();
    const pluginHost=(operation,params={})=>{if(!options.pluginHost)throw Error('此命令需要插件作用域');return options.pluginHost(operation,params);};
    const resolveFunction=name=>{const match=String(name).match(/^Function (.+)\.([^\.]+)$/);if(!match)throw Error('需要精确函数完整名 Function 包.类.函数');return {owner_full_name:'Class '+match[1],full_name:name};};
    const classIdentity=async value=>{const type=typeof value==='object'?value:await builtins.Class(value);return {class_index:type.object_index,class_full_name:type.full_name};};
    const builtins={
      HookControlled:async(type,fn,object,phase,callback,operations=16,budgetUs=1000)=>{
        if(callback?.kind!=='closure'||!['pre','post'].includes(phase)||typeof object?.$ue_resource!=='string')throw Error('需要有效对象租约、pre/post阶段与SECOMMAND回调');
        const r=await request('secommand.hook.controlled',{owner_token:runtime.owner,class_name:typeof type==='object'?type.full_name:type,
          function_name:fn,object_lease:object.$ue_resource,phase,operations,budget_us:budgetUs,callback_program:root.SECMDHookCompiler.compile(callback,runtime,{physics:true})});
        runtime.hooks.set(r.hook_id,callback);return r.hook_id;
      },
      LeaseObject:object=>request('secommand.runtime.lease',{object}).then(r=>r.lease),
      SpawnLeasedActor:(path,transform=makeTransform())=>request('secommand.runtime.spawn',{path,transform}).then(r=>r.lease),
      ReleaseObjectLease:lease=>request('secommand.runtime.release',{lease}).then(()=>true),
      ResourceOp:(operation,target,args={})=>request('secommand.runtime.op',{operation,target,arguments:args}),
      RegisterPhysicsTask:(config,callback,onStopped=null)=>{
        if(callback?.kind!=='closure')throw Error('物理任务回调必须是SECOMMAND函数');
        if(onStopped!==null && onStopped?.kind!=='closure')throw Error('恢复回调必须是SECOMMAND函数');
        return request('secommand.physics.register',{config,callback_program:root.SECMDHookCompiler.compile(callback,runtime,{physics:true}),
          cleanup_program:onStopped===null?'':root.SECMDHookCompiler.compile(onStopped,runtime,{physics:true})}).then(r=>r.id);
      },
      PostPhysicsTaskMessage:(id,message)=>request('secommand.physics.message',{id,message}),
      ReadPhysicsTask:id=>request('secommand.physics.read',{id}),
      StopPhysicsTask:id=>request('secommand.physics.stop',{id}),
      ResetWorldResources:()=>request('secommand.runtime.world_reset',{}),
      GetRuntimeStatus:()=>request('secommand.runtime.status',{}),
      FrameOp:()=>{throw Error('FrameOp仅允许在受控物理阶段回调内执行');},
      ReleaseNativeValue:value=>{const id=value?.$ue_native;if(typeof id!=="string"||!/^([0-9a-f]{48})$/.test(id))throw Error("需要有效的原生值句柄");return request("secommand.value.release",{id}).then(()=>true);},
      GetCallsPerSecond:async()=>{await authorization();const applied=await configureDispatch();if(!Number.isInteger(applied.calls_per_second))throw Error("DLL未返回已应用的调度速率");return applied.calls_per_second;},
      DumpBlueprint:async(name,cursor=0)=>{const fn=resolveFunction(name);const type=await builtins.Class(fn.owner_full_name.replace(/^(?:Class|BlueprintGeneratedClass) /,''));return request('secommand.dev.dump_blueprint',{class_index:type.object_index,class_full_name:type.full_name,function_index:fn.object_index??-1,function_full_name:fn.full_name,cursor,limit:48,budget_us:1000});},
      GetFunctionMetadata:async name=>{const fn=resolveFunction(name);const type=await builtins.Class(fn.owner_full_name.slice(6));return functionMetadata({...fn,owner_full_name:type.full_name,owner_class_index:type.object_index});},
      GetClassFunctions:async value=>request('secommand.hook.get_functions',await classIdentity(value)),
      GetClassProperties:async(value,cursor=0)=>request('secommand.dev.get_properties',{...await classIdentity(value),field_cursor:cursor,limit:256,budget_us:1000}),
      BeginAssetScan:(path='/Game',recursive=true)=>request('secommand.resource.begin',{path,recursive}).then(v=>v.id),
      AssetScanPage:(id,cursor=0,limit=128)=>request('secommand.resource.page',{id,cursor,limit}),
      CancelAssetScan:id=>request('secommand.resource.cancel',{id}),
      LoadAsset:async(path,isClass=false)=>{const {id}=await request('secommand.asset.begin',{path,is_class:isClass});let done=false;
        try{for(;;){await runtime.checkpoint();const page=await request('secommand.asset.poll',{id});if(page.done){done=true;return page.object;}await builtins.Sleep(0.02);}}
        finally{if(!done&&!runtime.cancelled)await request('secommand.asset.cancel',{id}).catch(e=>options.log?.(String(e)));}},
      BeginUEBatch:operations=>request('secommand.batch.begin',{operations}).then(v=>v.id),
      PollUEBatch:id=>request('secommand.batch.poll',{id}),CancelUEBatch:id=>request('secommand.batch.cancel',{id}),

      ParseAMSE:text=>{if(typeof text!=='string'||new TextEncoder().encode(text).length>8*1024*1024)throw Error('AMSE文本超过8MiB');if(!root.AMSE)throw Error('AMSE编解码组件未加载');return root.AMSE.parse(text);},
      SerializeAMSE:doc=>{if(!root.AMSE)throw Error('AMSE编解码组件未加载');const text=root.AMSE.serialize(doc);if(new TextEncoder().encode(text).length>8*1024*1024)throw Error('AMSE文本超过8MiB');return text;},
      ArrayRepeat:(value,count)=>{if(!Number.isInteger(count)||count<0||count>8192)throw Error('ArrayRepeat Count 应为0～8192整数');return Array.from({length:count},()=>structuredClone(value));},
      ReadPluginFile:grant=>pluginHost('file.read',{grant}),WritePluginFile:(grant,text)=>pluginHost('file.write',{grant,text}),
      RegisterHotkey:async(key,callback=null,command='',params={})=>{if(callback!=null&&callback.kind!=='closure')throw Error('快捷键回调必须是函数');const result=await pluginHost('hotkey.register',{key:String(key),command:String(command||''),params:params||{}});if(callback)hotkeyCallbacks.set(result.id,callback);return result.id;},
      UnregisterHotkey:async id=>{hotkeyCallbacks.delete(id);return pluginHost('hotkey.unregister',{id});},
      OpenActorCard:(target={})=>pluginHost('card.open',target),UpdateActorCard:(target={})=>pluginHost('card.update',target),CloseActorCard:()=>pluginHost('card.close'),
      LoadPluginParameters:()=>pluginHost('parameters.load'),SavePluginParameters:value=>pluginHost('parameters.save',{value}),
      ChoosePluginFile:(kind='audio')=>pluginHost('dialog.file',{kind}),ConfirmPluginAction:message=>pluginHost('dialog.confirm',{message:String(message)}),
      LoadPluginHookRules:()=>pluginHost('rules.load'),SavePluginHookRules:rules=>pluginHost('rules.save',{rules}),RestorePluginHookRules:()=>pluginHost('rules.restore'),
      RunNative:named(async(...args)=>{const kwargs=args.pop(),command=kwargs.Command??args[0],params=kwargs.Params??args[1]??{};return request(command,{...params,...kwargs,...(Object.hasOwn(kwargs,"Player")?{player_index:kwargs.Player}:{})});}),

      World:()=>request("secommand.dev.get_world_context"),Class:path=>withLoadedClass(typeof path==="object"?path.full_name:path,()=>request("secommand.dev.resolve_class",{class_name:typeof path==="object"?path.full_name:path})),
      DefaultObject:path=>withLoadedClass(typeof path==="object"?path.full_name:path,()=>request("secommand.dev.get_default_object",{class_name:typeof path==="object"?path.full_name:path})),
      Instances:async path=>{ const type=typeof path==="object"?path:await builtins.Class(path);let page={cursor:0,scan_limit:-1,done:false},instances=[];do {await runtime.checkpoint();page=await request("secommand.dev.scan_instances",{class_index:type.object_index,class_full_name:type.full_name,current_world:true,cursor:page.cursor,scan_limit:page.scan_limit,limit:256,budget_us:350});instances.push(...(page.instances||[]));}while(!page.done);return instances; },
      Actor:async path=>{ const actors=(await builtins.Instances(path)).filter(a=>a.is_actor&&!a.is_default_object); if(!actors.length) throw new Error("Actor not found: "+path); return actors[0]; },
      UE:async(name,target,args={})=>{
        let fn=catalog.map.get(name)?.function || catalog.reflection?.functions?.find(f=>f.full_name===name||f.call_name===name);
        if(!fn&&typeof name==='string'){const match=name.match(/^Function (.+)\.([^\.]+)$/);if(match){const type=await builtins.Class(target?.class_full_name||match[1]);fn={owner_full_name:type.full_name,owner_class_index:type.object_index,full_name:name};}}
        if(!fn) throw new Error("Function absent from catalog; use an exact reflected full name: "+name);
        return invokeUE(fn,target,args);
      },
      SpawnActorClass:async(type,transform=makeTransform(),collision=1,owner=null)=>{const start=catalog.map.get('BeginDeferredActorSpawnFromClass'),finish=catalog.map.get('FinishSpawningActor');if(!start||!finish)throw new Error('UE basic catalog not loaded');const unpack=v=>v&&Object.hasOwn(v,'ReturnValue')?v.ReturnValue:v,actor=unpack(await invokeUE(start.function,null,{ActorClass:type,SpawnTransform:transform,CollisionHandlingOverride:collision,Owner:owner}));if(!actor)throw new Error('Actor spawn returned null');return unpack(await invokeUE(finish.function,null,{Actor:actor,SpawnTransform:transform}));},
      DetectActorInFront:async(target,distance=1000,traceChannel=0,bTraceComplex=false,bIgnoreSelf=true,actorsToIgnore=[])=>{
        if(!target)throw new Error('DetectActorInFront requires Target Actor');
        const locationFn=catalog.map.get('GetActorLocation'),forwardFn=catalog.map.get('GetActorForwardVector'),traceFn=catalog.map.get('KismetSystemLibrary_LineTraceSingle');
        if(!locationFn||!forwardFn||!traceFn)throw new Error('UE basic catalog missing actor trace functions');
        const unpack=v=>v&&Object.hasOwn(v,'ReturnValue')?v.ReturnValue:v;
        const location=unpack(await invokeUE(locationFn.function,target,{}))||{X:0,Y:0,Z:0};
        const forward=unpack(await invokeUE(forwardFn.function,target,{}))||{X:1,Y:0,Z:0};
        const length=Number(distance);const end={X:Number(location.X||0)+Number(forward.X||0)*length,Y:Number(location.Y||0)+Number(forward.Y||0)*length,Z:Number(location.Z||0)+Number(forward.Z||0)*length};
        const raw=await invokeUE(traceFn.function,null,{Start:location,End:end,TraceChannel:Number(traceChannel)||0,bTraceComplex:Boolean(bTraceComplex),ActorsToIgnore:Array.isArray(actorsToIgnore)?actorsToIgnore:[],bIgnoreSelf:Boolean(bIgnoreSelf)});
        const hit=raw&&typeof raw==='object'?raw:{};const result=hit.OutHit||hit.HitResult||{};const didHit=Boolean(hit.ReturnValue??hit.Hit??result.bBlockingHit);const actor=result.Actor??null;const hitDistance=Number(result.Distance??(didHit&&result.TraceStart&&result.TraceEnd?Math.hypot((result.TraceEnd.X||0)-(result.TraceStart.X||0),(result.TraceEnd.Y||0)-(result.TraceStart.Y||0),(result.TraceEnd.Z||0)-(result.TraceStart.Z||0)):0))||0;
        return {HitActor:actor,HitDistance:didHit?hitDistance:0,Hit:didHit,HitResult:result};
      },
      GetProperty:async(target,name)=>{ const type=target?.class_full_name||""; const result=await request("secommand.dev.read_property",{...objectParams(target),class_index:target?.class_index??-1,class_full_name:type,property_name:name}); return result.json_value??result.value; },
      SetProperty:(target,name,value)=>request("secommand.dev.write_property",{...objectParams(target),class_index:target?.class_index??-1,class_full_name:target?.class_full_name||"",property_name:name,value:typeof value==="string"?value:JSON.stringify(value)}),
      Hook:async(type,fn,callback=null,block=false)=>{
        // Decisions for the current call run in the DLL. UI callbacks receive
        // observations without making the game thread wait for IPC.
        const callbackProgram=callback?.kind==="closure"?root.SECMDHookCompiler.compile(callback,runtime):"";
        const result=await request("secommand.hook.register",{owner_token:runtime.owner,class_name:typeof type==="object"?type.full_name:type,function_name:fn,observe:false,block:Boolean(block),callback_program:callbackProgram});
        const id=result.hook_id; runtime.hooks.set(id,callback); return id;
      },
      HookAsync:async(type,fn,callback,block=false)=>{if(callback?.kind!=="closure")throw Error("HookAsync requires a callback function");const result=await request("secommand.hook.register",{owner_token:runtime.owner,class_name:typeof type==="object"?type.full_name:type,function_name:fn,observe:true,block:Boolean(block)});asyncHooks.set(result.hook_id,callback);runtime.hooks.set(result.hook_id,callback);hookPoll ||= setInterval(pollHooks,50);return result.hook_id;},
      Unhook:async id=>{asyncHooks.delete(id); await request("secommand.hook.destroy",{owner_token:runtime.owner,hook_id:id}); runtime.hooks.delete(id); },
      Sleep:async seconds=>{ const end=Date.now()+Math.max(0,Number(seconds)*1000); while(Date.now()<end) { await new Promise(r=>setTimeout(r,Math.min(50,end-Date.now()))); await runtime.checkpoint(); } },
      Print:value=>{ options.log?.(typeof value==="string"?value:JSON.stringify(value)); return value; },
      Vector:(X=0,Y=0,Z=0)=>({X,Y,Z}),Rotator:(Pitch=0,Yaw=0,Roll=0)=>({Pitch,Yaw,Roll}),Quat:(X=0,Y=0,Z=0,W=1)=>({X,Y,Z,W}),Transform:makeTransform,
      Length:v=>v?.length??Object.keys(v||{}).length,Keys:Object.keys,Values:Object.values,String:v=>String(v),Number:v=>Number(v),Bool:v=>Boolean(v),ParseJSON:JSON.parse,JSON:JSON.stringify,Now:Date.now,Random:Math.random
    };
    for(const n of ["Abs","Min","Max","Floor","Ceil","Round","Sqrt","Pow","Sin","Cos","Tan","Atan2","Log","Exp"]) builtins[n]=Math[n.toLowerCase()];
    builtins.Min=(...values)=>Math.min(...values.filter(v=>v!==undefined&&v!==null));builtins.Max=(...values)=>Math.max(...values.filter(v=>v!==undefined&&v!==null));
    for(const entry of catalog.entries) {
      if(entry.kind==="native") builtins[entry.name]=named(async(...args)=>{const kwargs=args.pop();return request(entry.command,nativeParameters(entry,args,kwargs));});
      if(entry.kind==='ue'||entry.kind==='ue-base') builtins[entry.name]=named(async(...args)=>{ const kwargs=args.pop(),values={}; let target=null; entry.parameters.forEach((p,i)=>{ const v=Object.hasOwn(kwargs,p.name)?kwargs[p.name]:args[i]===undefined?parameterDefault(p):args[i]; if(p.receiver||!entry.function.static&&p.name==='Target') target=v; else if(v!==undefined)values[p.name]=v; });return invokeUE(entry.function,target,values); });
      if(entry.kind==='ue-class')builtins[entry.name]=()=>builtins.Class(entry.class.full_name);
      if(entry.kind==='ue-property')builtins[entry.name]=named(async(...args)=>{const kwargs=args.pop(),target=Object.hasOwn(kwargs,'Target')?kwargs.Target:args[0],value=Object.hasOwn(kwargs,'Value')?kwargs.Value:args[1],params={...objectParams(target),class_index:entry.ownerIndex,class_full_name:entry.ownerFullName,property_name:entry.property.name};if(entry.write)return request('secommand.dev.write_property',{...params,value:typeof value==='string'?value:JSON.stringify(normalizeObjects(value))});const result=await request('secommand.dev.read_property',params);return result.json_value??result.value;});
    }
    for(const [alias,entry]of catalog.map)if(alias!==entry.name&&builtins[entry.name]&&!Object.hasOwn(builtins,alias))builtins[alias]=builtins[entry.name];
    const callable={...builtins};
    for(const entry of baseEntries) if(typeof builtins[entry.name]==="function"&&!builtins[entry.name].secmdNamed) {
      const fn=builtins[entry.name];callable[entry.name]=named((...args)=>{const kwargs=args.pop();const values=entry.parameters.map((p,i)=>{const name=typeof p==='string'?p:p.name;return Object.hasOwn(kwargs,name)?kwargs[name]:args[i];});return fn(...values);});
    }
    callable.SpawnActorClass=named((...args)=>{const kwargs=args.pop(),parameters=['ActorClass','SpawnTransform','CollisionHandlingOverride','Owner'];return builtins.SpawnActorClass(...parameters.map((p,i)=>Object.hasOwn(kwargs,p)?kwargs[p]:args[i]));});
    if(options.trace)for(const [name,fn]of Object.entries(callable)){const wrapped=(...args)=>traced('function',name,args,()=>fn(...args));wrapped.secmdNamed=fn.secmdNamed;callable[name]=wrapped;}
    let releaseActive;
    runtime=new S.Runtime(callable,{...options,authorize:authorization,onStop:(_,error)=>{options.onStop?.(runtime,error);if(hookPoll)clearInterval(hookPoll);asyncHooks.clear();releaseActive?.();return rawRequest("secommand.hook.clear",{owner_token:runtime.owner}).catch(()=>{});}});
    for(const entry of catalog.entries)if(entry.kind==='constant')runtime.root.define(entry.name,entry.value,true);
    runtime.dispatchHotkeys=async events=>{for(const event of events||[]){await runtime.checkpoint();const callback=hotkeyCallbacks.get(event.id);if(callback)await runtime.call(callback,[event]);}};
    runtime.ueFunctions=new Map();
    if(root.navigator?.locks)navigator.locks.request("semod-runtime-"+runtime.owner,()=>new Promise(resolve=>{releaseActive=resolve;if(runtime.cancelled)resolve();})).catch(()=>{});
    return runtime;
  }
  builtinTypes.HookAsync=builtinTypes.Hook;
  baseEntries.push({title:'HookAsync',name:'HookAsync',parameters:['Class','Function','Callback','Block'],category:'UE / Hook',description:'回调在脚本 Worker 异步执行，支持循环、Sleep 和 UE 调用。Block 仅控制固定拦截状态；回调返回值不能改变已经发生的调用。返回 Hook ID。'});
  const tasks=new Map();
  let savingTasks=Promise.resolve();
  function saveTasks() { savingTasks=savingTasks.catch(()=>{}).then(async()=>{const history=await cache("task-history")||[],all=new Map(history.map(t=>[t.id,t]));for(const [id,{runtime,promise,...task}] of tasks)all.set(id,task);await cache("task-history",[...all.values()]);});return savingTasks; }
  async function startTask(name,source,options={}) {
    await requireGameConnection(); await catalog.load(); const id=crypto.randomUUID(),task={id,name,source,status:"running",logs:[],startedAt:new Date().toISOString(),runtime:null};
    // Background tasks configure the same original DLL dispatcher as editor runs.
    task.runtime=createRuntime({request:options.request,callsPerSecond:60,log:value=>{ task.logs.push(String(value)); task.logs=task.logs.slice(-100); }}); tasks.set(id,task);
    await saveTasks();
    task.promise=task.runtime.run(source).then(()=>{task.status="completed";},error=>{task.status=task.runtime.cancelled?"stopped":"failed";task.logs.push(String(error.message||error));});
    task.promise.finally(saveTasks).catch(()=>{}); return id;
  }
  root.SECMDService={isCompleteReflection,invoke,request,errorText,requireGameConnection,cache,catalog,createRuntime,startTask,tasks,functionParams,objectParams,isWorld,nativeParameters,baseEntries,normalizeObjects,makeTransform,symbol,parameterDefault,inferPure,BLUEPRINT_PURE_FLAG};
})(globalThis);
