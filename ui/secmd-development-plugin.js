(function(root){
  'use strict';
  const inflight=new Map(),errorText=e=>String(e?.message||e),wait=ms=>new Promise(r=>setTimeout(r,ms));
  function snapshot(file){
    root.SECMD.parse(file.source);
    const design=root.SECMDDesignerAI.design(file);
    if(!file.designer){
      design.plugin_id='dev_'+String(file.id).replace(/-/g,'');
      design.name=String(file.name||'开发中的插件').replace(/\.(?:secmd|seplug)$/i,'');
      design.calls_per_second=file.callsPerSecond??60;
    }
    root.SECMDDesignerAI.validate(design,file.source);
    return {file_id:file.id,manifest:{schema:1,...design,ui:undefined,developer_mode:!!file.developerMode,source_file:'main.secmd',ui_file:'ui.json'},source:file.blueprintSource===file.source&&file.blueprint?root.SECMDBlueprint.pack(file.source,file.blueprint):file.source,ui:structuredClone(design.ui),disable_global:!!file.developmentDisableGlobal};
  }
  function deploy(file,{invoke,onStatus=()=>{},persist=()=>{}}){
    if(inflight.has(file.id))return inflight.get(file.id);
    // Snapshot before the first await: switching tabs/AI edits cannot mix
    // another file or a newer layout into the submitted development build.
    let request;try{request=snapshot(file);}catch(e){return Promise.reject(e);}
    const job=(async()=>{
      onStatus('正在打包并加载：'+request.manifest.name+'…');
      const staged=await invoke('development_plugin',{request:{action:'stage',...request}});
      file.developmentLastJob=staged.id;persist();
      for(;;){
        const result=await invoke('development_plugin',{request:{action:'status',id:staged.id}});
        if(result.status==='loaded'){onStatus('已加入已加载插件：'+result.name);return result;}
        if(result.status==='cancelled'){onStatus('已取消加载开发插件');return result;}
        if(result.status==='failed')throw Error(result.error||'开发插件加载失败');
        onStatus((result.status==='loading'?'正在启动插件：':'等待主界面加载：')+request.manifest.name+'…');
        await wait(250);
      }
    })().finally(()=>inflight.delete(file.id));inflight.set(file.id,job);return job;
  }
  function createMain({invoke,ready,load,report=()=>{}}){
    let running=false,again=false;
    async function wake(){
      again=true;if(running||!ready())return;running=true;
      try{
        do{again=false;
          const pending=await invoke('development_plugin',{request:{action:'pending'}});
          for(const row of pending.jobs||[]){
            if(!ready())return;
            let job;try{job=await invoke('development_plugin',{request:{action:'take',id:row.id}});}catch(e){report(errorText(e),'error');continue;}
            let status='loaded',error='';
            try{const result=await load(job);if(result?.cancelled)status='cancelled';}
            catch(e){status='failed';error=errorText(e);report(error,'error');}
            await invoke('development_plugin',{request:{action:'complete',id:job.id,status,error}});
          }
        }while(again);
      }catch(e){report(errorText(e),'error');}
      finally{running=false;}
    }
    return {wake,get running(){return running;}};
  }
  root.SECMDDevelopmentPlugin={snapshot,deploy,createMain,isLoading:file=>inflight.has(file.id)};
  if(typeof module==='object'&&module.exports)module.exports=root.SECMDDevelopmentPlugin;
})(globalThis);
