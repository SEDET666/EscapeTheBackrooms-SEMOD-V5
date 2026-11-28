(async function(){
  'use strict';
  const S=SECMD,V=SECMDService,G=SECMDGraph,B=SECMDBlueprint,C=SECMDCompletion,$=id=>document.getElementById(id);
  const element=(tag,cls='',text='')=>{const e=document.createElement(tag);e.className=cls;e.textContent=text;return e;};
  const icons=()=>globalThis.lucide?.createIcons();
  const key='semod-free-editor-files',beginnerKey='secommand-beginner-mode',files=[],paletteGroups=new Map();let current=0,graph=null,selected=null,scanRunning=false,scanPreparing=false,scanRunId=0,paletteRevision=0,editorReady=false,editorInitializing=null,editorBusy=true,beginnerMode=localStorage.getItem(beginnerKey)==='1';
  const doc=()=>files[current];
  const normalizeCallsPerSecond=value=>{if(value===null||value===undefined||String(value).trim()==='')return 60;const n=Number(value);return Number.isFinite(n)?Math.max(0,Math.min(100000,Math.floor(n))):60;};
  const errorText=error=>V.errorText?V.errorText(error):typeof error==='string'&&error.trim()?error:error?.message||error?.error||'操作失败：未返回错误信息';
  const tr=value=>globalThis.SEMODI18n?.t(value)??String(value??'');
  const status=text=>$('status').textContent=String(text);
  function sourceUsesScan(source,state=null){
    if(state?.nodes?.some(record=>record?.node?.scanned||record?.node?.gameClass))return true;
    try{return new S.Lexer(String(source||'')).tokens.some(token=>token.kind==='name'&&(/^(?:Functions_|Class_|Get_|Set_)/.test(token.value)||V.catalog.map.get(token.value)?.scanned));}
    catch{return /\b(?:Functions_|Class_|Get_|Set_)\w+/.test(String(source||''));}
  }
  function newFile(source='',path='',plugin=null){const restored=B.unpack(source);source=restored.source;if(files.length)saveView();const file={id:crypto.randomUUID(),name:path.split(/[\\/]/).pop()||'Untitled '+(files.length+1)+'.secmd',path,source,mode:'code',developerMode:false,positions:{},blueprint:restored.state,blueprintSource:restored.state?source:null,usesScan:sourceUsesScan(source,restored.state),zoom:100,logs:[],history:[],future:[],dirty:false,callsPerSecond:60,designer:plugin?{...plugin.manifest,ui:plugin.ui}:null,runtime:null};files.push(file);current=files.length-1;showFile();return file;}
  function persist(){if(!editorReady||editorBusy)return;try{localStorage.setItem(key,JSON.stringify({current,files:files.map(({runtime,history,future,...f})=>({...f,usesScan:f.usesScan||sourceUsesScan(f.source,f.blueprint)}))}));return true;}catch(error){status(errorText(error));return false;}}
  function checkpoint(){const f=doc();f.history.push({source:f.source,positions:structuredClone(f.positions),blueprint:f.blueprintSource===f.source?structuredClone(f.blueprint):null,blueprintSource:f.blueprintSource});if(f.history.length>100)f.history.shift();f.future=[];}
  function updateSource(source,record=true){const f=doc();if(source===f.source)return;if(record)checkpoint();f.aiRevision=(f.aiRevision||0)+1;f.source=source;f.dirty=true;persist();renderTabs();}
  function syncGraph(){const f=doc();graph=new B.Workspace(f.source,f.blueprintSource===f.source?f.blueprint:null,name=>V.catalog.map.get(name)||null);graph.markPure();/* Building the graph must never rewrite the user's source. Conversion is
    committed only when the user explicitly switches back to code mode. */
    f.blueprint=graph.snapshot();f.blueprintSource=f.source;selected=null;}
  function graphChanged(){doc().dirty=true;const snapshot=graph.snapshot();doc().usesScan=doc().usesScan||snapshot.nodes.some(record=>record.node?.scanned||record.node?.gameClass);renderPalette();try{updateSource(graph.source(),false);doc().blueprint=snapshot;doc().blueprintSource=doc().source;renderGraph();renderTabs();persist();}catch(error){doc().blueprint=snapshot;doc().blueprintSource=doc().source;renderGraph();status(errorText(error));}}
  function renderTabs(){const host=$('fileTabs');host.replaceChildren();files.forEach((f,i)=>{const b=element('button','file-tab'+(i===current?' active':''));b.append(element('span','raw-runtime',f.name+(f.dirty?' *':'')));const close=element('span','tab-close');close.innerHTML='<i data-lucide="x"></i>';close.onclick=event=>{event.stopPropagation();closeFile(i);};b.append(close);b.onclick=()=>{saveView();current=i;showFile();};host.append(b);});icons();}
  function closeFile(i){const f=files[i];if(f.dirty&&!confirm('关闭 '+f.name+'？未保存的更改将从会话中移除。'))return;f.runtime?.stop();globalThis.SECMDCodingPanel?.closeFile(f);files.splice(i,1);if(i<current)current--;current=Math.min(current,files.length-1);if(!files.length)newFile();else showFile();persist();}
  function saveView(){const f=doc();if(!f)return;f.scroll=$('source').scrollTop;f.selection=[$('source').selectionStart,$('source').selectionEnd];f.graphScroll=[$('graphScroll').scrollLeft,$('graphScroll').scrollTop];f.developerMode=$('developerMode').checked;f.callsPerSecond=normalizeCallsPerSecond($('callsPerSecond').value);}
  function showFile(){const f=doc();globalThis.SECMDCodingPanel?.showFile(f);f.callsPerSecond=normalizeCallsPerSecond(f.callsPerSecond);$('source').scrollTop=f.scroll||0;$('zoom').value=f.zoom;$('callsPerSecond').value=String(f.callsPerSecond);$('developerMode').checked=!!f.developerMode;try{syncGraph();}catch(error){f.mode='code';status(errorText(error));}$('source').value=f.source;if(f.selection)$('source').setSelectionRange(...f.selection);$('codePanel').hidden=f.mode!=='code';$('graphPanel').hidden=f.mode!=='graph';$('codeMode').setAttribute('aria-pressed',f.mode==='code');$('graphMode').setAttribute('aria-pressed',f.mode==='graph');$('log').textContent=f.logs.join('\n');gutter();renderTabs();renderPalette();if(f.mode==='graph'){renderGraph();requestAnimationFrame(()=>{$('graphScroll').scrollLeft=f.graphScroll?.[0]||0;$('graphScroll').scrollTop=f.graphScroll?.[1]||0;});}persist();}
  function gutter(){$('gutter').textContent=doc().source.split('\n').map((_,i)=>i+1).join('\n');}
  function mode(value){if(doc().mode==='graph'){try{graph.source();}catch(error){status(errorText(error));return;}}saveView();if(value==='graph'){try{syncGraph();}catch(error){status(errorText(error));return;}}doc().mode=value;showFile();}
  function information(entry){return C.describe(entry)+(entry.command?'\n'+tr('原生命令：')+entry.command:'')+(entry.function?'\n'+tr('UE 函数：')+entry.function.full_name:'');}
  function inspect(entry){$('inspectorTitle').textContent=entry.title||entry.name;$('inspector').replaceChildren(element('pre','raw-runtime',information(entry)));}
  function tooltip(event,text){const t=$('tooltip');t.setAttribute('data-no-i18n','true');t.textContent=text;t.hidden=false;t.style.left=Math.max(8,Math.min(event.clientX+12,innerWidth-470))+'px';t.style.top=Math.max(8,Math.min(event.clientY+12,innerHeight-t.offsetHeight-8))+'px';}
  function attachInfo(node,entry){node.onpointerenter=e=>{inspect(entry);tooltip(e,information(entry));};node.onpointerleave=()=>$('tooltip').hidden=true;}
  function localEntries(){try{return (doc().mode==='graph'&&graph?[...graph.nodes.values()].filter(r=>r.node.kind==='fn').map(r=>graph.expressionAST(r.id)):S.parse(doc().source).body).filter(n=>n.kind==='fn').map(n=>({name:n.name,title:n.name,category:'当前文件',kind:'local',description:'自定义函数',parameters:n.params.map(p=>({...p,default:p.value?.kind==='literal'?p.value.value:null})),returns:S.functionReturns(n)}));}catch{return [];}}
  function applyBeginnerMode(){
    document.body.classList.toggle('beginner-mode',beginnerMode);
    const toggle=$('beginnerMode');if(toggle)toggle.checked=beginnerMode;
    const hint=$('beginnerHint');if(hint)hint.hidden=!beginnerMode;
    if(beginnerMode&&!['all','basic','native','constants','logic','language'].includes($('paletteSource')?.value))$('paletteSource').value='all';
  }
  function beginnerEntryAllowed(entry){
    if(!beginnerMode)return true;
    if(entry.kind==='native'||entry.kind==='constant'||entry.kind==='template')return true;
    if(entry.kind!=='builtin')return false;
    if(entry.name==='Hook'||entry.name==='HookAsync'||entry.name==='Unhook'||entry.name==='UE'||entry.name==='GetProperty'||entry.name==='SetProperty')return false;
    return entry.category==='语言'||String(entry.category||'').startsWith('UE / 基础');
  }
  function renderPalette(){
    const revision=++paletteRevision,host=$('palette');host.replaceChildren();const query=$('search').value.trim().toLowerCase(),rawSource=$('paletteSource').value||'all',source=beginnerMode&&!['all','basic','native','constants','logic','language'].includes(rawSource)?'all':rawSource;
    const chooser=$('paletteUECategory'),chosen=chooser.value||'all';chooser.hidden=source!=='basic';
    const categories=[...new Set(V.catalog.entries.filter(e=>e.category?.startsWith('UE / 基础')).map(e=>e.category))].sort();chooser.replaceChildren();for(const name of ['all',...categories]){const option=element('option','',name==='all'?'全部 UE 基础功能':name==="UE / 基础"?"通用反射 / 结构体 / Hook":name.replace(/^UE \/ 基础(?: \/ )?/,''));option.value=name;chooser.append(option);}chooser.value=chosen==='all'||categories.includes(chosen)?chosen:'all';
    const classChooser=$('paletteGameClass'),classChoice=classChooser.value||'all';classChooser.hidden=!['scanned','functions','properties','classes'].includes(source);
    const scannedClasses=new Map((V.catalog.reflection?.classes||[]).map(c=>[c.full_name,c.name||c.full_name]));for(const e of V.catalog.entries)if(e.scanned&&e.gameClass&&!scannedClasses.has(e.gameClass))scannedClasses.set(e.gameClass,e.gameClass.replace(/^Class /,''));
    classChooser.replaceChildren();for(const [value,label]of [['all','全部游戏类'],...[...scannedClasses].sort((a,b)=>a[1].localeCompare(b[1]))]){const option=element('option','',label);option.value=value;option.title=value;classChooser.append(option);}classChooser.value=scannedClasses.has(classChoice)?classChoice:'all';
    const ancestry=new Set([classChooser.value]),classIndex=new Map((V.catalog.reflection?.classes||[]).map(c=>[c.full_name,c]));
    let parent=classIndex.get(classChooser.value)?.super_full_name;
    while(parent&&!ancestry.has(parent)&&ancestry.size<65){ancestry.add(parent);parent=classIndex.get(parent)?.super_full_name;}
    const matches=e=>beginnerEntryAllowed(e)&&!(e.scanned&&['scanned','functions','properties','classes'].includes(source)&&classChooser.value!=='all'&&e.gameClass!==classChooser.value&&(!['ue','ue-property'].includes(e.kind)||!ancestry.has(e.gameClass)))&&!(source==='basic'&&chooser.value!=='all'&&e.category!==chooser.value)&&(!query||query.split(/\s+/).every(t=>(e.name+' '+e.title+' '+e.description+' '+e.category+' '+[e.title,e.description,e.category].map(v=>globalThis.SEMODI18n?.t(v)||v).join(' ')).toLowerCase().includes(t)));
    const entries=[...localEntries().filter(matches),...V.catalog.search(query,V.catalog.entries.length).filter(matches)],groups=new Map(['basic','functions','properties','classes','local','logic','language','native','constants'].map(id=>[id,[]]));
    for(const e of entries){const id=e.kind==='ue'?'functions':e.kind==='ue-property'?'properties':e.kind==='ue-class'?'classes':e.category?.startsWith('UE / 基础')?'basic':e.kind==='constant'?'constants':e.kind==='native'?'native':e.kind==='local'?'local':'language';groups.get(id).push(e);}
    for(const [kind]of Object.entries(G.templates))if(matches({name:kind,title:G.labels[kind],category:'逻辑与值'}))groups.get('logic').push({kind:'template',name:kind,title:G.labels[kind],category:'逻辑与值',description:G.labels[kind],parameters:[]});
    let gameModule=null;const gameGroups=new Set(['functions','properties','classes']);
    const labels={basic:'UE 基础 · 无需扫描',functions:'UE 扫描函数',properties:'UE 扫描变量 · 读取 / 设置',classes:'UE 扫描类',local:'当前文件函数',logic:'逻辑与值',language:'语言函数',native:'SEMOD 功能',constants:'中文常量 · 原固定列表'};
    for(const [id,list]of groups){if(!list.length||source!=='all'&&source!==id&&!(source==='scanned'&&['functions','properties','classes'].includes(id)))continue;
      let state=paletteGroups.get(id);if(!state){state={open:id==='basic',limit:id==='basic'?16:40};paletteGroups.set(id,state);}
      const details=element('details','palette-section'),summary=element('summary','palette-group',labels[id]+' ('+list.length+')'),body=element('div','palette-list');details.dataset.group=id;details.open=!!query||source!=='all'||state.open;details.append(summary,body);
      let fillVersion=0;
      const item=entry=>{const b=element('button','palette-item');b.dataset.entry=entry.name;b.append(element('span','',entry.title||entry.name));b.title=entry.name+'\n'+(entry.category||'');attachInfo(b,entry);b.onclick=()=>entry.kind==='template'?addBlock(entry.name):addCall(entry);draggable(b,entry.kind==='template'?{kind:entry.name}:{name:entry.name});return b;};
      const fill=()=>{
        const version=++fillVersion;body.replaceChildren();if(!details.open)return;
        const limit=state.all?list.length:source==='basic'?Math.max(80,state.limit):query?Math.max(40,state.limit):state.limit;
        let count=0;const visible=list.slice(0,limit),progress=element('p','muted');
        const batch=()=>{
          if(version!==fillVersion||revision!==paletteRevision||!details.open)return;
          const end=state.all?Math.min(visible.length,count+120):visible.length;
          for(;count<end;count++)body.append(item(visible[count]));
          if(count<visible.length){progress.textContent='正在全部显示 '+count+' / '+list.length+' 项';if(!progress.parentElement)body.append(progress);requestAnimationFrame(batch);return;}
          progress.remove();
          if(visible.length<list.length){
            const controls=element('div','palette-controls'),more=element('button','palette-item palette-more','再显示 40 项 · 剩余 '+(list.length-visible.length)),all=element('button','palette-item palette-all','全部显示 ('+list.length+' 项)');
            more.onclick=()=>{state.limit=visible.length+40;fill();};all.onclick=()=>{state.all=true;fill();};controls.append(more,all);body.append(controls);
          }
        };batch();
      };
      details.ontoggle=()=>{state.open=details.open;fill();};fill();
      if(gameGroups.has(id)){
        if(!gameModule){gameModule=element('details','palette-section game-classes');gameModule.dataset.module='game-classes';gameModule.open=source!=='all'||!!query||!!V.catalog.reflection;gameModule.append(element('summary','palette-group','游戏类 · 扫描结果'));host.append(gameModule);}
        gameModule.append(details);
      }else host.append(details);

    }
    if(!host.children.length)host.append(element('p','muted',source==='scanned'||['functions','properties','classes'].includes(source)?'暂无匹配的已扫描结果。首次请点击上方“扫描”。':'没有匹配的积木。'));
    renderScanStatus();
  }
  function renderScanStatus(){
    const r=V.catalog.reflection,p=V.catalog.scanStatus,active=!!V.catalog.scanning||scanRunning,propertyCount=r?.propertyTotal??V.catalog.reflectionCounts?.properties??0;
    const stages={authorizing:'正在验证扫描权限',lock:'正在取得扫描锁',assets:'发现并异步加载蓝图类',symbols:'扫描类与函数',parameters:'读取函数参数',properties:'读取类变量',cached:'读取本次启动目录'};
    let text=r?.complete?'本次启动已保存：'+(r.classes?.length||0)+' 类 / '+(r.functions?.length||0)+' 函数 / '+propertyCount+' 变量':r?'已有未完成扫描：'+(r.classes?.length||0)+' 类 / '+(r.functions?.length||0)+' 函数。可继续扫描，或点击扫描确认重新扫描。':'UE 基础可直接使用；扫描后游戏类显示在独立模块。';
    if(active&&p)text+='\n'+(stages[p.stage]||p.stage)+' '+p.current+' / '+(p.total<0?'待确定':p.total);
    else if(r&&!r.complete&&(p?.error||r.lastError))text+='\n上次停止原因：'+(p?.error||r.lastError);
    else if(p?.state==='failed')text+='\n上次重扫失败：'+p.error;
    if(r?.warnings?.length)text+='\n'+r.warnings.length+' 个元数据告警，详情已保存在扫描目录。';
    $('paletteStatus').textContent=text;$('paletteStatus').classList.add('scan-progress');
    $('scanResults').disabled=!r;$('scanResults').hidden=!r;
    $('resumeScan').hidden=!r||r.complete||active;$('cancelScan').hidden=!active;
    $('scan').disabled=scanPreparing||editorBusy;$('scan').title=active?'扫描正在进行，再次点击可确认停止并重新扫描':r?'重新扫描游戏类（需要确认）':'首次扫描游戏类';
  }

  function addBlock(kind,position){if(doc().mode==='code'){const node=G.templates[kind]();insert(G.expressions.has(kind)?S.expression(node)+';':S.print(node));}else{checkpoint();graph.add(kind,position);graphChanged();}}
  function addCall(entry,position){if(entry.scanned)doc().usesScan=true;if(doc().mode==='code'){if(entry.kind==='constant'){insert(entry.name);return;}const node={kind:'call',pure:!!entry.pure,scanned:!!entry.scanned,callee:{kind:'name',name:entry.name},args:entry.parameters.filter(p=>entry.kind!=='local'||!p.value).map(p=>({name:p.name,value:G.defaultValue(p)}))};insert(S.expression(node)+';');}else{checkpoint();graph.call(entry,position);graphChanged();}}
  function insert(text){const input=$('source'),start=input.selectionStart,end=input.selectionEnd;input.setRangeText(text,start,end,'end');updateSource(input.value);gutter();input.focus();}
  const canvas=new SECMDBlueprintCanvas({before:checkpoint,change:graphChanged,persist:()=>{if(graph){doc().blueprint=graph.snapshot();doc().blueprintSource=doc().source;}persist();},status,entries:()=>[...localEntries(),...V.catalog.entries],classes:()=>V.catalog.reflection?.classes?.filter(c=>c.is_actor)||[],developer:()=>$('developerMode').checked,info:attachInfo,drop:(data,position)=>{if(doc().mode!=='graph')return;if(data.kind)addBlock(data.kind,position);else{const entry=localEntries().find(e=>e.name===data.name)||V.catalog.map.get(data.name);if(entry)addCall(entry,position);}}});
  function renderGraph(){canvas.render(graph,doc());}
  function drawWires(){canvas.draw();}
  function draggable(button,data){button.draggable=true;button.title=(button.title?button.title+'\n':'')+'拖拽到画布，然后连接引脚';button.ondragstart=event=>{event.dataTransfer.setData('application/semod-block',JSON.stringify(data));event.dataTransfer.effectAllowed='copy';$('tooltip').hidden=true;};}
  let suggestions=null,completionIndex=0,completionLimit=100;
  function acceptCompletion(index=completionIndex){if(!suggestions?.items[index])return;const input=$('source'),item=suggestions.items[index];input.setRangeText(item.insert,suggestions.start,suggestions.end,'end');updateSource(input.value);gutter();$('completion').hidden=true;input.focus();signature();}
  $('signature').setAttribute('data-no-i18n','true');
  function signature(){const result=C.suggest($('source').value,$('source').selectionStart,V.catalog);$('signature').textContent=result.signature;$('signature').hidden=!result.signature;}
  function completion(force=false){const input=$('source');suggestions=C.suggest(input.value,input.selectionStart,V.catalog);completionIndex=0;completionLimit=100;const before=input.value.slice(0,input.selectionStart);const visible=force||/[\p{L}\p{N}_$.]$/u.test(before)||before.endsWith('(')||before.endsWith(',');$('signature').textContent=suggestions.signature;$('signature').hidden=!suggestions.signature;if(!visible){$('completion').hidden=true;return;}renderCompletion();}
  function renderCompletion(){const host=$('completion');host.replaceChildren();suggestions.items.slice(0,completionLimit).forEach((entry,i)=>{const b=element('button',i===completionIndex?'active':'',entry.title||entry.name);b.setAttribute('role','option');b.setAttribute('aria-selected',i===completionIndex);b.append(element('small','raw-runtime',entry.parameters?C.signature(entry):tr(entry.description||entry.type||entry.kind)));b.onpointerenter=e=>tooltip(e,entry.parameters?C.describe(entry):entry.description||entry.name);b.onpointerleave=()=>$('tooltip').hidden=true;b.onmousedown=e=>{e.preventDefault();acceptCompletion(i);};host.append(b);});if(suggestions.items.length>completionLimit){const more=element('button','muted','继续显示 · 共 '+suggestions.items.length+' 项');more.onmousedown=e=>{e.preventDefault();completionLimit+=100;renderCompletion();};host.append(more);}host.hidden=!suggestions.items.length;const input=$('source'),style=getComputedStyle(input),r=input.getBoundingClientRect(),panel=$('codePanel').getBoundingClientRect(),lines=input.value.slice(0,input.selectionStart).split('\n');codeMeasure.font=style.font;host.style.left=Math.max(0,Math.min(r.left-panel.left+parseFloat(style.paddingLeft)+codeMeasure.measureText(lines.at(-1)).width-input.scrollLeft,panel.width-host.offsetWidth))+'px';host.style.top=Math.max(0,Math.min(parseFloat(style.paddingTop)+lines.length*22-input.scrollTop,panel.height-host.offsetHeight))+'px';}
  const codeMeasure=document.createElement('canvas').getContext('2d');
  function codeHover(event){const input=$('source'),r=input.getBoundingClientRect(),style=getComputedStyle(input);codeMeasure.font=style.font;const lines=input.value.split('\n'),row=Math.floor((event.clientY-r.top+input.scrollTop-parseFloat(style.paddingTop))/parseFloat(style.lineHeight));if(row<0||row>=lines.length){$('tooltip').hidden=true;return;}const x=event.clientX-r.left+input.scrollLeft-parseFloat(style.paddingLeft);let width=0,column=0;for(const ch of lines[row]){const step=codeMeasure.measureText(ch==='\t'?'  ':ch).width;if(width+step/2>x)break;width+=step;column+=ch.length;}const match=[...lines[row].matchAll(/[\p{L}_$][\p{L}\p{N}_$]*/gu)].find(m=>column>=m.index&&column<=m.index+m[0].length);const entry=match&&(V.catalog.map.get(match[0])||C.symbols(input.value,lines.slice(0,row).reduce((n,line)=>n+line.length+1,0)+column,V.catalog.entries).find(e=>e.name===match[0]));if(entry)tooltip(event,entry.parameters?C.describe(entry):(entry.name+': '+entry.type+'\n'+(entry.description||'')));else $('tooltip').hidden=true;}
  async function save(){const f=doc();let path=f.path.toLowerCase().endsWith('.secmd')?f.path:await V.invoke('pick_save_file',{kind:'secommand',suggestedName:f.name.replace(/\.seplug$/i,'.secmd')});if(!path)return;await V.invoke('write_text_file',{request:{path,contents:f.blueprintSource===f.source&&f.blueprint?B.pack(f.source,f.blueprint):f.source}});f.path=path;f.name=path.split(/[\\/]/).pop();f.dirty=false;renderTabs();persist();status('已保存');}
  async function open(){
    if(editorBusy||!editorReady)return;
    const path=await V.invoke('pick_file',{kind:'secommand'});if(!path)return;
    let source,plugin=null;
    if(/\.seplug$/i.test(path)){let password='';try{plugin=await V.invoke('inspect_plugin',{request:{path,password}});}catch(error){if(!String(error).includes('password'))throw error;password=prompt('ZIP 密码')??'';if(!password)return;plugin=await V.invoke('inspect_plugin',{request:{path,password}});}if(plugin.unreadable)throw Error('此插件不可读，不能在编辑器打开源代码');source=plugin.source;}
    else source=await V.invoke('read_text_file',{request:{path}});
    // Inspect the marker only for dependency detection here. Constructing the
    // restored Workspace is deliberately deferred until the catalog is ready.
    if(sourceUsesScan(source,blueprintDependencies(source))&&!V.catalog.reflection?.complete){
      editorBusy=true;setEditing(false);try{await ensureReflection();}finally{editorBusy=false;setEditing(true);}
    }
    newFile(source,path,plugin);
  }
  function log(f,value){f.logs.push(String(value));f.logs=f.logs.slice(-300);if(doc()===f){$('log').textContent=f.logs.join('\n');$('log').scrollTop=$('log').scrollHeight;}}
  async function run(){if(doc().mode==='graph')graph.source();const f=doc();f.runtime?.stop();f.callsPerSecond=normalizeCallsPerSecond($('callsPerSecond').value);$('callsPerSecond').value=String(f.callsPerSecond);await V.catalog.load();/* Parsing runs in the execution Worker. */f.runtime=V.createRuntime({log:value=>log(f,value),callsPerSecond:f.callsPerSecond});status('运行中');try{const result=await f.runtime.run(f.source);if(result!==undefined)log(f,'返回：'+JSON.stringify(result));status('执行完成');}catch(error){log(f,errorText(error));status(errorText(error));}persist();}
  async function theme(){try{const c=await V.invoke('load_user_config');const t=c.theme||'system';document.documentElement.dataset.theme=t==='system'?(matchMedia('(prefers-color-scheme:light)').matches?'light':'dark'):t;}catch{document.documentElement.dataset.theme=matchMedia('(prefers-color-scheme:light)').matches?'light':'dark';}}
  $('source').oninput=()=>{updateSource($('source').value);gutter();completion();};$('source').onscroll=()=>$('gutter').scrollTop=$('source').scrollTop;$('source').onkeydown=e=>{if(!$('completion').hidden){if(['ArrowDown','ArrowUp'].includes(e.key)){e.preventDefault();completionIndex=Math.max(0,Math.min(suggestions.items.length-1,completionIndex+(e.key==='ArrowDown'?1:-1)));completionLimit=Math.max(completionLimit,completionIndex+1);renderCompletion();$('completion').children[completionIndex]?.scrollIntoView({block:'nearest'});return;}if(e.key==='Enter'||e.key==='Tab'){e.preventDefault();acceptCompletion();return;}if(e.key==='Escape'){e.preventDefault();$('completion').hidden=true;return;}}if(e.key==='Tab'){e.preventDefault();insert('  ');}if(e.ctrlKey&&e.key===' '){e.preventDefault();completion(true);}if(e.ctrlKey&&e.key.toLowerCase()==='s'){e.preventDefault();save().catch(err=>status(errorText(err)));}};$('source').onblur=()=>setTimeout(()=>{$('completion').hidden=true;$('signature').hidden=true;},180);$('source').onkeyup=e=>{if(['ArrowLeft','ArrowRight','Backspace',',','('].includes(e.key))signature();};$('source').onclick=signature;
  window.addEventListener('semod-language-updated',()=>{renderPalette();if(doc().mode==='graph')renderGraph();});
  $('search').oninput=renderPalette;$('callsPerSecond').onchange=()=>{const f=doc();f.callsPerSecond=normalizeCallsPerSecond($('callsPerSecond').value);$('callsPerSecond').value=String(f.callsPerSecond);persist();};$('new').onclick=()=>newFile();$('open').onclick=()=>open().catch(e=>status(errorText(e)));$('save').onclick=()=>save().catch(e=>status(errorText(e)));$('codeMode').onclick=()=>mode('code');$('graphMode').onclick=()=>mode('graph');$('run').onclick=()=>run().catch(e=>status(errorText(e)));$('stop').onclick=()=>doc().runtime?.stop();$('clearLog').onclick=()=>{doc().logs=[];$('log').textContent='';};
  $('beginnerMode').onchange=()=>{beginnerMode=$('beginnerMode').checked;localStorage.setItem(beginnerKey,beginnerMode?'1':'0');applyBeginnerMode();renderPalette();};
  for(const [id,from,to]of [['undo','history','future'],['redo','future','history']])$(id).onclick=()=>{const f=doc(),entry=f[from].pop();if(!entry)return;f[to].push({source:f.source,positions:structuredClone(f.positions),blueprint:structuredClone(f.blueprint),blueprintSource:f.blueprintSource});f.aiRevision=(f.aiRevision||0)+1;f.source=entry.source;f.positions=entry.positions;f.blueprint=entry.blueprint;f.blueprintSource=entry.blueprintSource;f.dirty=true;showFile();};
  $('graphFit').onclick=()=>{doc().positions={};for(const n of graph.nodes.values())n.position=null;renderGraph();};$('graphAdd').onclick=()=>{$('search').focus();};$('zoom').oninput=()=>{doc().zoom=Number($('zoom').value);$('graphCanvas').style.transform='scale('+doc().zoom/100+')';drawWires();persist();};$('developerMode').onchange=renderPalette;
  async function confirmRescan(active=false){
    return new Promise(resolve=>{
      const host=$('dialogRoot');host.replaceChildren();host.hidden=false;
      const panel=element('section','dialog scan-confirm'),heading=element('h3','','重新扫描游戏类'),text=element('p','',active?'扫描正在进行，已经有保存的扫描结果。确定停止当前扫描并重新扫描吗？取消会继续当前扫描。':'已经有本次启动保存的扫描结果，确定重新扫描吗？取消会保留已有结果；重扫成功后替换结果，失败保留已有结果。'),actions=element('div','dialog-actions'),cancel=element('button','','取消'),ok=element('button','','确定重新扫描');
      panel.setAttribute('role','dialog');panel.setAttribute('aria-modal','true');
      const finish=value=>{host.hidden=true;host.replaceChildren();document.removeEventListener('keydown',keys);resolve(value);};
      const keys=e=>{if(e.key==='Escape'){e.preventDefault();finish(false);}if(e.key==='Tab'){e.preventDefault();(document.activeElement===cancel?ok:cancel).focus();}};
      cancel.onclick=()=>finish(false);ok.onclick=()=>finish(true);actions.append(cancel,ok);panel.append(heading,text,actions);host.append(panel);document.addEventListener('keydown',keys);cancel.focus();
    });
  }
  async function startScan(resume=false){
    if(!editorReady||editorBusy)return initializeEditor();
    if(scanPreparing)return;scanPreparing=true;renderScanStatus();
    let id=null,ownsPreparing=true;
    try{
      status('正在检查扫描状态与游戏连接…');await V.requireGameConnection();
      const saved=await V.invoke('reflection_snapshot')||V.catalog.reflection,running=!!V.catalog.scanning;
      if(!resume&&(saved||running)&&!(await confirmRescan(running))){status(running?'已取消重新扫描，当前扫描继续':'已取消重新扫描，保留本次启动的扫描结果');return;}
      const inFlight=V.catalog.scanning;
      if(inFlight){V.catalog.cancelScan();status('正在停止当前扫描，随后重新开始…');await inFlight.catch(()=>{});}
      scanPreparing=false;ownsPreparing=false;scanRunning=true;id=++scanRunId;renderScanStatus();
      const result=await V.catalog.scan(p=>{status(({assets:'发现并异步加载蓝图类',symbols:'扫描类与函数',parameters:'读取函数参数',properties:'读取类变量',authorizing:'验证权限',lock:'取得扫描锁',cached:'读取本次启动目录'}[p.stage]||p.stage)+' '+p.current+' / '+(p.total<0?'待确定':p.total));renderScanStatus();},{force:!resume});
      if(!V.isCompleteReflection(result))throw Error('扫描没有返回完整的类 / 函数目录，请检查连接与扫描状态后重试');
      $('paletteSource').value='scanned';$('search').value='';$('paletteGameClass').value='all';$('developerMode').checked=true;doc().developerMode=true;
      const counts=result.classes.length+' 类 / '+result.functions.length+' 函数 / '+(result.propertyTotal??V.catalog.reflectionCounts?.properties??0)+' 变量';
      status('扫描完成：'+counts+'，已显示在“游戏类”模块'+(result.warnings?.length?'（'+result.warnings.length+' 个元数据告警）':''));renderPalette();persist();
    }catch(error){status(errorText(error));if(V.catalog.reflection?.classes?.length||V.catalog.reflection?.functions?.length){$('paletteSource').value='scanned';$('search').value='';$('paletteGameClass').value='all';}renderPalette();}
    finally{if(ownsPreparing)scanPreparing=false;if(id===scanRunId)scanRunning=false;renderScanStatus();}
  }
  $('scan').onclick=()=>startScan(false);$('resumeScan').onclick=()=>startScan(true);
  $('cancelScan').onclick=()=>{V.catalog.cancelScan();status('正在停止扫描，保留本次启动的结果…');};
  window.addEventListener('secmd-scan-progress',renderScanStatus);

  async function loadDevelopmentPlugin(file=doc()){
    if(!files.includes(file))throw Error('文件已关闭');
    if(doc()===file)saveView();
    const button=$('loadDevelopmentPlugin');button.disabled=true;
    try{return await SECMDDevelopmentPlugin.deploy(file,{invoke:V.invoke,persist,onStatus:status});}
    finally{button.disabled=!editorReady||editorBusy;}
  }
  $('loadDevelopmentPlugin').onclick=()=>loadDevelopmentPlugin().catch(e=>status(errorText(e)));
  $('pluginDesigner').onclick=()=>{try{const file=doc();S.parse(file.source);SEPluginDesigner.open({state:file,invoke:V.invoke,setStatus:status,persist,loadDevelopmentPlugin:()=>loadDevelopmentPlugin(file),refreshDesigner:renderTabs,serializeSource:()=>file.blueprintSource===file.source&&file.blueprint?B.pack(file.source,file.blueprint):file.source,syncSourceFromGraph:()=>{if(doc()===file&&file.mode==='graph')graph.source();},syncGraphFromCodeNow:()=>S.parse(file.source)});}catch(error){status(errorText(error));}};
  $('docs').onclick=()=>V.invoke('open_aux_window',{kind:'docs',payload:{}}).catch(e=>status(errorText(e)));
  const win=globalThis.__TAURI__?.window?.getCurrentWindow();$('close').onclick=()=>{saveView();persist();win?.hide();};$('minimize').onclick=()=>win?.minimize();$('maximize').onclick=()=>win?.toggleMaximize();
  $('search').oninput=()=>{for(const state of paletteGroups.values()){state.limit=40;state.all=false;}renderPalette();};$('paletteSource').onchange=renderPalette;$('paletteUECategory').onchange=renderPalette;$('paletteGameClass').onchange=renderPalette;$('paletteShowAll').onclick=()=>{for(const id of ['basic','functions','properties','classes','local','logic','language','native','constants']){const state=paletteGroups.get(id)||{limit:40};state.all=true;state.open=true;paletteGroups.set(id,state);}renderPalette();};$('scanResults').onclick=()=>{$('paletteSource').value='scanned';$('search').value='';$('paletteGameClass').value='all';renderPalette();};$('source').onpointermove=codeHover;$('source').onpointerleave=()=>$('tooltip').hidden=true;window.addEventListener('secmd-catalog-updated',()=>{if(doc())renderPalette();});
  $('developerMode').onchange=()=>{doc().developerMode=$('developerMode').checked;renderPalette();persist();};
  function setEditing(enabled){
    document.querySelectorAll('.toolbar button,.toolbar input,.palette button,.palette input,.palette select,.graph-tools button,.graph-tools input,.logbar button').forEach(e=>e.disabled=!enabled);
    $('source').disabled=!enabled;$('graphPanel').inert=!enabled;$('fileTabs').inert=!enabled;
    for(const id of ['new','open','save','codeMode','graphMode','run','stop','undo','redo','pluginDesigner','loadDevelopmentPlugin','developerMode'])$(id).disabled=!enabled;
    if(enabled)renderScanStatus();
  }
  function blueprintDependencies(source){
    const match=String(source||'').match(/\n\/\* @semod-blueprint-v1:([A-Za-z0-9+/=]+) \*\/\s*$/);
    if(match)try{return JSON.parse(decodeURIComponent(escape(atob(match[1])))).state;}catch{}
    return null;
  }
  async function ensureReflection(){
    if(V.catalog.scanning)await V.catalog.scanning;
    const shared=await V.invoke('reflection_snapshot');
    if(V.isCompleteReflection(shared)){V.catalog.reflection=shared;V.catalog.installReflection();}
    if(!V.isCompleteReflection(V.catalog.reflection)){
      status('正在恢复已保存代码需要的游戏类目录…');
      const result=await V.catalog.scan(p=>{status(({authorizing:'正在验证扫描权限',lock:'正在取得扫描锁',assets:'发现并异步加载蓝图类',symbols:'扫描类与函数',parameters:'读取函数参数',properties:'读取类变量',cached:'读取本次启动目录'}[p.stage]||p.stage)+' '+p.current+' / '+(p.total<0?'待确定':p.total));renderScanStatus();});
      if(!V.isCompleteReflection(result))throw Error('扫描尚未完成，请检查游戏连接后重试');
    }
    if(!V.isCompleteReflection(V.catalog.reflection))throw Error('未取得完整的游戏类目录，请重试');
  }
  async function restoreSavedFiles(){
    let saved=null;try{saved=JSON.parse(localStorage.getItem(key)||'null');}catch{}
    const savedFiles=Array.isArray(saved?.files)?saved.files.filter(f=>f&&typeof f.source==='string'):[];
    const needsScan=savedFiles.some(file=>file.usesScan===true||sourceUsesScan(file.source,file.blueprint)||sourceUsesScan(file.source,blueprintDependencies(file.source)));
    // The reflection catalog is session-scoped. If an auto-saved editor file
    // refers to scanned classes, finish one scan before constructing its graph;
    // otherwise the first render would downgrade those call nodes to unknown
    // expressions and rewrite the saved blueprint.
    if(needsScan)await ensureReflection();
    if(savedFiles.length){files.push(...savedFiles.map(f=>({...f,history:[],future:[],runtime:null,positions:f.positions||{},logs:f.logs||[],callsPerSecond:normalizeCallsPerSecond(f.callsPerSecond),usesScan:f.usesScan===true||sourceUsesScan(f.source,f.blueprint)})));current=Math.max(0,Math.min(Number.isInteger(saved.current)?saved.current:0,files.length-1));showFile();}
    else newFile();
  }
  function initializeEditor(){
    if(editorInitializing)return editorInitializing;
    editorBusy=true;setEditing(false);
    editorInitializing=(async()=>{
      try{
        await V.requireGameConnection();await V.catalog.load();
        if(!editorReady){await restoreSavedFiles();editorReady=true;status('已恢复编辑会话');}
        editorBusy=false;setEditing(true);renderPalette();persist();return true;
      }catch(error){
        if(!editorReady){files.length=0;graph=null;}
        status('编辑器准备失败：'+errorText(error)+'。原自动保存内容已保留，连接游戏后点击“扫描”重试。');
        $('scan').disabled=false;return false;
      }finally{editorInitializing=null;}
    })();return editorInitializing;
  }
  // Tauri pre-creates this hidden WebView. Opening it, rather than application
  // startup, is the point at which authorization / scan / restoration begins.
  applyBeginnerMode();setEditing(false);status('打开 SECOMMAND 后恢复编辑会话');
  function replaceFromAI(file,source,revision){
    if(!files.includes(file))throw Error('文件已关闭');
    if(!Number.isInteger(revision)||revision!==(file.aiRevision||0))throw Error('源码修订冲突：请重新读取文件，不覆盖用户改动');
    if(typeof source!=='string')throw Error('源码必须是字符串');
    S.parse(source);
    file.history.push({source:file.source,positions:structuredClone(file.positions),blueprint:structuredClone(file.blueprint),blueprintSource:file.blueprintSource});
    if(file.history.length>100)file.history.shift();file.future=[];file.source=source;file.aiRevision=(file.aiRevision||0)+1;file.blueprint=null;file.blueprintSource=null;file.usesScan=sourceUsesScan(source);file.dirty=true;
    // The source is committed once. Rendering failure must not turn a successful
    // edit into an apparent failure and cause the Agent to repeat that edit.
    const warnings=[];let saved=false;
    try{saved=persist()===true;}catch(e){warnings.push('本地会话保存失败：'+errorText(e));}
    try{if(doc()===file)showFile();else renderTabs();}catch(e){warnings.push('编辑视图刷新失败：'+errorText(e));}
    if(!saved)warnings.push('源码已写入标签页，但本地自动保存未确认；请手动保存文件。');
    return {applied:true,file_id:file.id,name:file.name,revision:file.aiRevision,characters:source.length,saved_locally:saved,warnings,note:'已写入绑定的文件标签页，未执行游戏操作'};
  }
  globalThis.SECMDEditor={newFile,mode,files,doc,persist,replaceFromAI,refreshDesigner:renderTabs,graph:()=>graph,canvas:()=>canvas};
  globalThis.SECMDCodingPanel?.initialize(globalThis.SECMDEditor);
  await globalThis.__TAURI__?.event?.listen('secommand-opened',async()=>{await theme();await initializeEditor();});
  await theme();matchMedia('(prefers-color-scheme:light)').addEventListener('change',theme);globalThis.__TAURI__?.event?.listen('config-updated',theme);
  window.addEventListener('beforeunload',()=>{if(editorReady&&!editorBusy){saveView();persist();}});
  icons();if(!win?.isVisible||await win.isVisible())await initializeEditor();
})();
