(async function() {
  'use strict';
  const $=id=>document.getElementById(id),invoke=(command,args={})=>window.__TAURI__.core.invoke(command,args);
  let config={},rows=[],authored=[],original=[],complete=false,busy=false,editor;
  const theme=()=>{
    document.documentElement.dataset.theme=config.theme==='light'||((!config.theme||config.theme==='system')&&matchMedia('(prefers-color-scheme:light)').matches)?'light':'dark';
    if(/^#[0-9a-f]{6}$/i.test(config.accent_color))document.documentElement.style.setProperty('--accent',config.accent_color);
  };
  async function scan(restart=false) {
    if(busy)return;busy=true;editor?.refresh();
    try{let first=true;for(;;){
      const response=await invoke('native_request',{request:{command:'system.get_resource_catalog',params:first&&restart?{restart:true}:{}}});
      const data=response?.data??response;first=false;
      if(response?.success===false)throw Error(response.error||'扫描失败');
      if(!complete||data.done)rows=data.options_by_binding?.maps||[];
      if(data.done)complete=true;editor?.refresh();if(data.done)break;
      await new Promise(resolve=>setTimeout(resolve,50));
    }}finally{busy=false;editor?.refresh();}
  }
  $('close').onclick=()=>invoke('hide_window');
  $('minimize').onclick=()=>window.__TAURI__.window.getCurrentWindow().minimize();
  try{
    [config,authored,original]=await Promise.all([invoke('load_user_config'),fetch('data/source_options.json').then(r=>r.json()).then(data=>data.maps||[]),fetch('data/map_order.json').then(r=>r.json())]);
    theme();
    editor=SEMapCatalog.editor({getState:()=>({config,rows,authored,original,complete,scanning:busy}),onScan:()=>scan(true),onSave:async update=>{
      const latest=await invoke('load_user_config');SEMapCatalog.applyPreferences(latest,update);
      await invoke('save_user_config',{config:latest});config=latest;theme();
    }});
    $('editor').replaceChildren(editor.host);
    const refresh=()=>scan().catch(error=>$('status').textContent=String(error.message||error));
    refresh();
    await window.__TAURI__.event.listen('map-order-opened',refresh);
    await window.__TAURI__.event.listen('config-updated',async()=>{config=await invoke('load_user_config');theme();});
    matchMedia('(prefers-color-scheme:light)').addEventListener('change',theme);
  }catch(error){$('status').textContent=String(error.message||error);}
})();
