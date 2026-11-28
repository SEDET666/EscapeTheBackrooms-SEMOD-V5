(function(root){
  'use strict';
  const CACHE='coding-ai-global-settings',SCOPE='coding-ai-global',WEBSITE_SCOPE=SCOPE+'-website';
  const create=V=>{
    let state=null,ready=null,queue=Promise.resolve(),persisted=false;
    const listeners=new Set();
    const config=value=>Object.fromEntries(Object.entries(root.SECMDCodingAgent.defaults).map(([k,v])=>[k,value?.[k]??v]));
    const snapshot=()=>({...state,config:structuredClone(state.config)});
    async function decode(saved,scope){
      const raw={...saved?.config};if(saved&&!raw.provider&&(raw.model||saved.sealedKey))raw.provider='custom';
      const result={config:config(raw),key:'',password:'',keyError:''};
      if(saved?.sealedKey)try{result.key=await V.invoke('unprotect_plugin_password',{request:{plugin_id:scope,value:saved.sealedKey}});}catch(e){result.keyError='API Key 读取失败，请重新填写并保存：'+String(e.message||e);}
      if(saved?.sealedPassword)try{result.password=await V.invoke('unprotect_plugin_password',{request:{plugin_id:WEBSITE_SCOPE,value:saved.sealedPassword}});}catch(e){result.keyError+=' 网站密码读取失败，请重新填写并保存。';}
      return result;
    }
    async function commit(value,key,password){
      const normalized=root.SECMDCodingAgent.settings(config(value));
      await V.requireGameConnection();
      const sealedKey=key?await V.invoke('protect_plugin_password',{request:{plugin_id:SCOPE,value:key}}):'';
      const sealedPassword=password?await V.invoke('protect_plugin_password',{request:{plugin_id:WEBSITE_SCOPE,value:password}}):'';
      // Publish only after IndexedDB commits; a failed save keeps the old settings.
      await V.cache(CACHE,{version:2,config:normalized,sealedKey,sealedPassword});
      state={config:normalized,key,password,keyError:''};persisted=true;
      for(const fn of listeners)fn(snapshot());
      return snapshot();
    }
    function save(value,key,password=state?.password||''){const job=queue.catch(()=>{}).then(()=>commit(value,String(key||'').trim(),String(password||'')));queue=job;return job;}
    function load(files=[]){return ready||=(async()=>{
      const saved=await V.cache(CACHE);
      if(saved){state=await decode(saved,SCOPE);persisted=true;return snapshot();}
      // Import the first configured open file once. Other files cannot overwrite
      // an existing global record when switching conversations or tabs.
      for(const file of files){
        const legacy=await V.cache('coding-ai-file-'+file.id);
        if(!legacy?.config?.model&&!legacy?.sealedKey)continue;
        state=await decode(legacy,'coding-ai-'+file.id);
        if(state.keyError)return snapshot(); // retain the legacy encrypted record
        try{return await save(state.config,state.key);}catch(e){state.keyError='共用设置迁移未保存，原设置已保留：'+String(e.message||e);return snapshot();}
      }
      state=await decode(null,SCOPE);return snapshot();
    })().catch(e=>{ready=null;throw e;});}
    return {load,save,snapshot,get persisted(){return persisted;},subscribe:fn=>{listeners.add(fn);return()=>listeners.delete(fn);}};
  };
  root.SECMDCodingSettings={create,CACHE,SCOPE,WEBSITE_SCOPE};
  if(typeof module==='object'&&module.exports)module.exports=root.SECMDCodingSettings;
})(globalThis);
