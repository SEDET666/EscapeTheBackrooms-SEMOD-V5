(function(root){
  'use strict';
  const listeners=new WeakMap(),clone=value=>structuredClone(value);
  const TYPES=['text','multiline','label','multiline_label','button','number','list','combo','checkbox','file'];
  const COMMON=['type','stretch'],VALUE=['preset','bind','getter'],EDIT=['readonly','callback','persist'];
  const fields={text:[...VALUE,...EDIT],multiline:[...VALUE,...EDIT,'height','dynamic_height'],label:VALUE,multiline_label:[...VALUE,'height','dynamic_height'],button:['text','text_bind','text_getter','callback','confirm'],number:[...VALUE,...EDIT,'number_type','min','max','step'],checkbox:[...VALUE,...EDIT,'text'],file:[...VALUE,...EDIT,'file_kind'],list:['items','items_bind','items_getter','selected','selected_bind','selected_getter','callback','height','persist'],combo:['items','items_bind','items_getter','selected','selected_bind','selected_getter','callback','persist']};
  const defaults=()=>({name:'我的 SECOMMAND 插件',description:'',plugin_id:'my_plugin',run_global_code:true,calls_per_second:60,ui:{rows:[]}});
  const design=file=>{const value=file.designer||{};return {...defaults(),...Object.fromEntries(['name','description','plugin_id','run_global_code','calls_per_second','ui'].filter(k=>Object.hasOwn(value,k)).map(k=>[k,clone(value[k])]))};};
  function bindings(source){const ast=root.SECMD.parse(source);return {variables:ast.body.filter(n=>n.kind==='let').map(n=>({name:n.name,type:n.type,writable:n.declaration!=='const'})),functions:ast.body.filter(n=>n.kind==='fn').map(n=>({name:n.name,parameters:n.params.map(p=>({name:p.name,type:p.type,optional:!!p.value})),returns:root.SECMD.functionReturns(n),type:n.type}))};}
  const object=(v,label)=>{if(!v||typeof v!=='object'||Array.isArray(v))throw Error(label+' 必须是对象');};
  function keys(v,allowed,label){object(v,label);for(const k of Object.keys(v))if(!allowed.includes(k))throw Error(label+' 不支持字段 '+k);}
  const compatible=(actual,want)=>actual==='any'||actual===want||want==='float'&&actual==='int';
  function validate(value,source){
    if(typeof source!=='string')throw Error('源码必须是字符串');
    keys(value,['name','description','plugin_id','run_global_code','calls_per_second','ui'],'设计');
    for(const k of ['name','description','plugin_id'])if(typeof value[k]!=='string')throw Error(k+' 必须是字符串');
    if(!value.name.trim()||value.name.length>200||value.description.length>4000||!/^[A-Za-z0-9_-]{1,64}$/.test(value.plugin_id))throw Error('插件名称、简介或plugin_id无效');
    if(typeof value.run_global_code!=='boolean'||!Number.isInteger(value.calls_per_second)||value.calls_per_second<0||value.calls_per_second>100000)throw Error('全局执行开关或原UE调用预算无效');
    keys(value.ui,['rows'],'ui');if(!Array.isArray(value.ui.rows)||value.ui.rows.length>128)throw Error('最多128行');
    const index=bindings(source),warnings=[];
    value.ui.rows.forEach((row,r)=>{keys(row,['controls'],'行');if(!Array.isArray(row.controls)||row.controls.length>64)throw Error('每行最多64控件');
      row.controls.forEach((c,i)=>{
        object(c,'控件');if(!TYPES.includes(c.type))throw Error('不支持的控件 '+c.type);const where=`第${r+1}行第${i+1}控件`;
        keys(c,[...COMMON,...fields[c.type]],where);
        for(const [k,v]of Object.entries(c)){
          if(['readonly','persist','dynamic_height'].includes(k)&&typeof v!=='boolean')throw Error(where+' '+k+' 必须是布尔值');
          if(['height','stretch','min','max','step','selected'].includes(k)&&(!Number.isFinite(v)||Math.abs(v)>1e9))throw Error(where+' '+k+' 数值无效');
          if(k==='height'&&(v<16||v>4000)||k==='stretch'&&(v<0||v>100)||k==='step'&&v<=0||k==='selected'&&(!Number.isInteger(v)||v<0))throw Error(where+' '+k+' 超出范围');
          if(['text','confirm','bind','getter','text_bind','text_getter','items_bind','items_getter','selected_bind','selected_getter','callback'].includes(k)&&(typeof v!=='string'||v.length>(k==='confirm'?4000:16000)))throw Error(where+' '+k+' 字符串无效');
        }
        if(c.type==='number'){
          if(!['int','float'].includes(c.number_type))throw Error(where+' number_type应为int或float');
          if(c.preset!==undefined&&(!Number.isFinite(c.preset)||c.number_type==='int'&&!Number.isInteger(c.preset)))throw Error(where+' 预设数值无效');
          if(c.min!==undefined&&c.max!==undefined&&c.min>c.max||c.preset!==undefined&&(c.min!==undefined&&c.preset<c.min||c.max!==undefined&&c.preset>c.max))throw Error(where+' 预设值/范围冲突');
        }else if(c.preset!==undefined&&(c.type==='checkbox'?typeof c.preset!=='boolean':typeof c.preset!=='string'||c.preset.length>16000))throw Error(where+' 预设类型无效');
        if(c.type==='file'&&c.file_kind!=='audio')throw Error(where+' 仅支持音频文件选择');
        if(c.items!==undefined&&(!Array.isArray(c.items)||c.items.length>4096||c.items.some(v=>typeof v!=='string'||v.length>4000)))throw Error(where+' 列表需要字符串数组');
        const expected=c.type==='checkbox'?'bool':c.type==='number'?c.number_type:'string';
        for(const [b,g,type]of [['bind','getter',expected],['text_bind','text_getter','string'],['items_bind','items_getter','string[]'],['selected_bind','selected_getter','int']]){
          if(c[b]&&c[g])throw Error(where+' '+b+'与'+g+'不能同时绑定');
          if(c[b]){const v=index.variables.find(v=>v.name===c[b]);if(!v||!compatible(v.type,type))throw Error(where+' 绑定变量不存在或类型不符：'+c[b]);if(!c.readonly&&['bind','selected_bind'].includes(b)&&!['label','multiline_label'].includes(c.type)&&!v.writable)throw Error(where+' 可编辑控件不能绑定常量');}
          if(c[g]){const f=index.functions.find(f=>f.name===c[g]);if(!f||f.parameters.some(p=>!p.optional)||!compatible(f.type,type)||f.returns.length>1)throw Error(where+' getter签名不符：'+c[g]);}
        }
        if(c.callback){const f=index.functions.find(f=>f.name===c.callback),type=['list','combo'].includes(c.type)?'int':expected,count=c.type==='button'?0:1;
          if(!f||f.parameters.slice(count).some(p=>!p.optional)||count===1&&f.parameters.length&&(!['value','index'].includes(f.parameters[0].name)||!compatible(f.parameters[0].type,type)))throw Error(where+' 回调签名不符：按钮无必填参数，其他控件参数名为value/index并匹配类型');
        }
        if(c.persist&&!c.bind&&!c.selected_bind)warnings.push(where+' 未绑定可持久化变量');
      });
    });return {valid:true,rows:value.ui.rows.length,controls:value.ui.rows.reduce((n,r)=>n+r.controls.length,0),bindings:index,warnings};
  }
  function snapshot(file){return {file_id:file.id,revision:file.designerRevision||0,source_revision:file.aiRevision||0,design:design(file),bindings:bindings(file.source),selection:listeners.get(file)?.selection?.()||null,schema:{types:TYPES,fields,common:COMMON,limits:{rows:128,controls_per_row:64},binding_rules:'变量必须为顶层声明；getter无必填参数；button回调无必填参数，其他控件回调可省略参数或使用value/index。list/combo传int索引，number传int/float，checkbox传bool，文本/file传string。bind/getter互斥。persist保存参数不重放操作。',layout:'ui.rows按顺序纵向布局，每行controls按顺序水平布局，stretch控制伸展。无HTML/CSS/JS或任意文件、网络接口。'}};}
  function manual(file,next){if(JSON.stringify(file.designer)!==JSON.stringify(next)){file.designer=clone(next);file.designerRevision=(file.designerRevision||0)+1;file.dirty=true;return true;}return false;}
  function attach(file,actions){listeners.set(file,actions);return()=>{if(listeners.get(file)===actions)listeners.delete(file);};}
  function refresh(file){listeners.get(file)?.update?.();}
  function commit(editor,file,next,revision,sourceRevision,source=file.source){
    if(!editor.files.includes(file))throw Error('文件已关闭');if(revision!==(file.designerRevision||0)||sourceRevision!==(file.aiRevision||0))throw Error('源码或布局修订冲突，请重新读取，不覆盖用户改动');
    const result=validate(next,source),old=file.designer,rev=file.designerRevision;
    file.designer=clone(next);file.designerRevision=(rev||0)+1;
    try{if(source!==file.source)editor.replaceFromAI(file,source,sourceRevision);}catch(e){file.designer=old;file.designerRevision=rev;throw e;}
    file.dirty=true;try{refresh(file);}catch(e){result.warnings.push('设计器刷新失败：'+String(e.message||e));}let saved=false;try{saved=editor.persist()===true;}catch(e){result.warnings.push('布局本地保存失败：'+String(e.message||e));}try{editor.refreshDesigner?.();}catch(e){result.warnings.push('标签页刷新失败：'+String(e.message||e));}
    return {applied:true,file_id:file.id,name:file.name,revision:file.designerRevision,source_revision:file.aiRevision||0,saved_locally:saved,...result,note:'布局和代码已保存；未执行游戏操作'};
  }
  async function preview(file,invoke){const d=design(file);validate(d,file.source);await invoke('open_aux_window',{kind:'preview',payload:{manifest:d,source:file.source,ui:d.ui}});return {opened:true,mode:'模拟加载独立窗口',note:'窗口已请求打开；不代表视觉验收或游戏效果成功'};}
  async function simulate(file,args,signal){
    const d=design(file),source=file.source;validate(d,source);if(!Array.isArray(args.actions)||args.actions.length>32||!Array.isArray(args.variables)||args.variables.length>32)throw Error('最多32次交互和32个变量');
    if(!Number.isInteger(args.timeout_ms)||args.timeout_ms<100||args.timeout_ms>15000)throw Error('模拟超时应为100..15000ms');
    const logs=[],requests=[],host=document.createElement('div');host.hidden=true;document.body.append(host);let plugin,timer,abort;
    const request=async(command,params)=>{if(requests.length<100)requests.push({command,params:clone(params)});if(command==='secommand.dispatch.configure'||command==='secommand.hook.clear')return {simulated:true};throw Error('UI模拟禁止真实游戏/网络调用：'+command);};
    try{
      plugin=new root.SECMDPlugin.Plugin({manifest:d,source,ui:d.ui},{simulated:true,request,maxSteps:100000,log:v=>{if(logs.length<100)logs.push(String(v));},simulateConfirm:()=>args.confirm===true});
      const operation=(async()=>{
        plugin.render(host);await plugin.ready;const actions=[];
        for(const a of args.actions){
          if(signal.aborted)throw Error('任务已停止');keys(a,['row','control','action','value'],'模拟交互');const c=d.ui.rows[a.row]?.controls[a.control];if(!Number.isInteger(a.row)||!Number.isInteger(a.control)||!c)throw Error('模拟控件位置无效');
          if(c.readonly||['label','multiline_label'].includes(c.type))throw Error('不能操作只读控件');if(a.action!==(c.type==='button'?'click':'change'))throw Error('交互类型应为click/change');
          const index=d.ui.rows.slice(0,a.row).reduce((n,r)=>n+r.controls.length,0)+a.control,node=plugin.controls[index].node;
          if(c.type!=='button'){const value=plugin.validate(c,a.value);if(['list','combo'].includes(c.type)){const items=await plugin.value(c,'items_bind','items_getter','items');if(!Number.isInteger(value)||value<0||value>=items.length)throw Error('模拟选项序号无效');}if(c.type==='checkbox')node.checked=value;else node.value=String(value);}
          await plugin.interact(index);
          if(plugin.closed||plugin.stopping)throw Error('模拟插件已异常停止');actions.push({row:a.row,control:a.control,action:a.action});
        }
        const variables=Object.create(null);for(const name of args.variables){if(!bindings(source).variables.some(v=>v.name===name))throw Error('模拟变量不是顶层声明：'+name);variables[name]=await plugin.engine.getGlobal(name);}
        await plugin.refresh(true);const controls=plugin.controls.map(({node,control,kind})=>({type:kind,value:['label','multiline_label','button'].includes(kind)?node.textContent:kind==='checkbox'?node.checked:node.value,readonly:!!control.readonly}));
        return {simulated:true,actions,variables,controls,logs,requests,note:'真实插件渲染器/解析器/Worker模拟，游戏/网络调用被拒绝；不是实机验证'};
      })();
      return await Promise.race([operation,new Promise((_,reject)=>{abort=()=>{plugin.engine?.stop();reject(Error('任务已停止'));};signal.addEventListener('abort',abort,{once:true});timer=setTimeout(()=>{plugin.engine?.stop();reject(Error('UI模拟超时，Worker已终止'));},args.timeout_ms);if(signal.aborted)abort();})]);
    }finally{clearTimeout(timer);signal.removeEventListener('abort',abort);await plugin?.stop();host.remove();}
  }
  root.SECMDDesignerAI={design,bindings,validate,snapshot,manual,attach,refresh,commit,preview,simulate};
})(globalThis);
