(function(root){
  'use strict';
  const V=SECMDService;
  const el=(tag,cls='',text='')=>{const n=document.createElement(tag);n.className=cls;n.textContent=text;return n;};
  const allowed=new Set(['hotkey.register','hotkey.unregister','card.open','card.update','card.close','parameters.load','parameters.save','dialog.file','file.read','file.write','dialog.confirm','rules.load','rules.save','rules.restore']);
  class Plugin {
    constructor(bundle,options={}){
      this.bundle=bundle;this.options=options;this.controls=[];this.globals=Object.create(null);this.queue=Promise.resolve();this.jobs=[];this.pumping=false;this.closed=false;this.simulated=!!options.simulated;
      this.saved={parameters:{},rules:[]};this.simKeys=new Map();this.pendingEvents=[];this.saveQueue=Promise.resolve();
      this.worldEpoch=0;this.activeEpoch=0;this.transitioning=false;
      this.unload=()=>this.stop();root.addEventListener?.('beforeunload',this.unload);
      this.ready=this.initialize().catch(e=>{this.stop();throw e;});
      this.uiTimer=setInterval(()=>this.refresh().catch(e=>this.fail(e)),150);
    }
    async initialize(){
      await V.requireGameConnection();await V.catalog.load();if(this.closed||this.stopping)return this;
      if(!this.simulated){const scope=await V.invoke('plugin_host',{operation:'scope.open',pluginId:this.bundle.manifest?.plugin_id});this.token=scope.token;}
      if(this.closed||this.stopping){await this.release();return this;}
      let source=this.bundle.source;if(this.bundle.unreadable)source=await V.invoke('plugin_execution_source',{protectedSource:this.bundle.protected_source});
      const rate=this.bundle.manifest?.calls_per_second??60;if(!Number.isInteger(rate)||rate<0||rate>100000)throw Error("插件 calls_per_second 应为0～100000整数");
      this.engine=V.createRuntime({callsPerSecond:rate,log:v=>this.report(v),request:(command,params)=>this.request(command,params),maxSteps:this.options.maxSteps,denyExternalAuthorization:this.simulated,pluginHost:(op,p)=>this.host(op,p),onStop:()=>this.stop()});
      this.pollTimer=setInterval(()=>this.poll().catch(e=>this.fail(e)),100);
      this.globals=await this.engine.initialize(source,this.options.disableGlobal||this.bundle.manifest?.run_global_code===false);
      if(this.closed||this.stopping)return this;
      await this.restoreParameters();if(this.closed||this.stopping)return this;await this.callNow('OnLoaded');if(this.closed||this.stopping)return this;
      if(Object.hasOwn(this.globals,'Tick'))this.timer=setInterval(()=>{if(this.busy||this.closed||this.stopping||this.transitioning)return;this.busy=true;this.call('Tick',{},-2).catch(e=>this.fail(e)).finally(()=>this.busy=false);},16);
      return this;
    }
    async request(command,params){
      const cleanup=command==='secommand.hook.clear',epoch=this.activeEpoch;
      if(!cleanup&&(this.closed||this.transitioning||epoch!==this.worldEpoch))throw Error('plugin_world_changed');
      const result=await (this.options.request||V.request)(command,params);
      if(!cleanup&&(this.closed||this.transitioning||epoch!==this.worldEpoch))throw Error('plugin_world_changed');
      return result;
    }
    async host(operation,params={}){
      if(!allowed.has(operation))throw Error('不允许的插件宿主操作');if(this.closed)throw Error('插件已停止');
      const epoch=this.activeEpoch;
      const safe=['parameters.save','rules.save','hotkey.unregister','card.close'].includes(operation);
      if(!safe&&(this.transitioning||epoch!==this.worldEpoch))throw Error('plugin_world_changed');
      if(this.simulated){
        this.options.log?.('[模拟宿主] '+operation+' '+JSON.stringify(params));
        if(operation==='parameters.load')return structuredClone(this.saved.parameters);
        if(operation==='parameters.save'){this.saved.parameters=structuredClone(params.value);return true;}
        if(operation==='rules.load')return structuredClone(this.saved.rules);
        if(operation==='rules.save'){this.saved.rules=structuredClone(params.rules);return true;}
        if(operation==='rules.restore')return this.saved.rules.map((r,i)=>({...r,id:i+1}));
        if(operation==='hotkey.register'){const id=crypto.randomUUID();this.simKeys.set(id,params);return {id};}
        if(operation==='hotkey.unregister'){this.simKeys.delete(params.id);return true;}
        if(operation==='dialog.file')return this.options.simulateFile?.(params)??null;
        if(operation==='dialog.confirm')return this.options.simulateConfirm?.(params)??false;
        return true;
      }
      const result=await V.invoke('plugin_host',{operation,token:this.token,params});
      if(!safe&&(this.transitioning||epoch!==this.worldEpoch)){
        if(operation==='hotkey.register'&&result?.id)await V.invoke('plugin_host',{operation:'hotkey.unregister',token:this.token,params:{id:result.id}}).catch(()=>{});
        if(operation==='card.open'||operation==='card.update')await V.invoke('plugin_host',{operation:'card.close',token:this.token}).catch(()=>{});
        throw Error('plugin_world_changed');
      }
      if(operation==='parameters.load')this.parameterSnapshot=structuredClone(result||{});
      if(operation==='parameters.save'&&!this.parameterSaving)this.parameterSnapshot=structuredClone(params.value);
      return result;
    }
    async poll(){
      if(this.simulated||this.closed||this.stopping||this.transitioning||!this.token||this.polling)return;this.polling=true;const epoch=this.worldEpoch;
      try{const result=await V.invoke('plugin_host',{operation:'scope.poll',token:this.token});
        if(epoch!==this.worldEpoch||this.transitioning||this.stopping||this.closed)return;
        this.pendingEvents.push(...(result.events||[]));if(this.pendingEvents.length>256)throw Error('插件快捷键回调处理不及时，已释放资源');
        this.deliverEvents();
      }finally{this.polling=false;}
    }
    deliverEvents(){if(this.delivering||!this.engine||!this.pendingEvents.length||this.closed||this.stopping)return;
      this.delivering=true;const events=this.pendingEvents.splice(0);
      this.enqueue(()=>this.engine.dispatchHotkeys(events),2).catch(e=>this.fail(e)).finally(()=>{this.delivering=false;this.deliverEvents();});
    }
    async mapChanged(){
      if(this.closed||this.stopping)return;
      const epoch=++this.worldEpoch;this.transitioning=true;this.pendingEvents=[];
      for(const job of this.jobs.splice(0))job.resolve(undefined);
      const previous=this.queue;
      const scope=!this.simulated&&this.token?V.invoke('plugin_host',{operation:'scope.world',token:this.token}):Promise.resolve();
      this.mapChangePromise=(async()=>{
        await Promise.all([scope,previous.catch(()=>{})]);
        if(this.closed||this.stopping||epoch!==this.worldEpoch)return;
        this.activeEpoch=epoch;this.transitioning=false;
        // Queue with the new epoch only after the old callback has drained.
        // No old UI click, Tick, hotkey or IPC result is replayed into it.
        await this.call('OnMapChanged',{},3);
      })();
      return this.mapChangePromise;
    }
    report(value){this.options.log?.(value instanceof Error?value.message:String(value));}
    fail(error){
      if(/\bplugin_world_changed\b/.test(String(error?.message||error)))return;
      this.report(error);this.stop();
    }
    async callNow(name,args={},interactive=true){if(!name||!Object.hasOwn(this.globals,name))return;if(interactive)await V.requireGameConnection();return this.engine.callName(name,args);}
    enqueue(execute,priority=1){
      if(this.closed||this.stopping||this.transitioning)return Promise.resolve();if(this.jobs.length>=128)return Promise.reject(Error('插件操作过多，请等待当前操作完成'));
      const epoch=this.worldEpoch;
      const promise=new Promise((resolve,reject)=>this.jobs.push({execute,priority,resolve,reject,epoch}));
      if(!this.pumping){this.pumping=true;this.queue=(async()=>{try{await this.ready;while(this.jobs.length){let index=0;for(let i=1;i<this.jobs.length;i++)if(this.jobs[i].priority>this.jobs[index].priority)index=i;const job=this.jobs.splice(index,1)[0];try{this.activeEpoch=job.epoch;job.resolve(this.closed||this.stopping||this.transitioning||job.epoch!==this.worldEpoch?undefined:await job.execute());}catch(e){job.reject(e);}}}finally{this.pumping=false;}})().catch(e=>{for(const job of this.jobs.splice(0))job.reject(e);this.pumping=false;});}
      return promise;
    }
    call(name,args={},priority=1){const p=this.enqueue(()=>this.callNow(name,args,priority>=0),priority);p.catch(e=>this.fail(e));return p;}
    async interact(index,value){
      const entry=this.controls[index];if(!entry)throw Error('控件不存在');const {node,control,kind}=entry;
      if(control.readonly||['label','multiline_label'].includes(kind))return;
      const captured=value===undefined?(kind==='checkbox'?node.checked:node.value):value;
      this.uiRevision=(this.uiRevision||0)+1;entry.pending=(entry.pending||0)+1;node.setAttribute?.('aria-busy','true');
      try{return await this.enqueue(async()=>{
        await V.requireGameConnection();if(kind==='button'&&control.confirm&&!await this.host('dialog.confirm',{message:control.confirm}))return;
        const input=this.validate(control,captured),bind=['list','combo'].includes(kind)?control.selected_bind:control.bind;
        if(kind!=='button'&&bind)await this.engine.setGlobal(bind,input);
        // Persist the captured parameter, not a complete readback of every
        // widget before its callback. Do not replay game actions on restore.
        try{await this.callNow(control.callback,kind==='button'?{}:{value:input,index:input},false);}catch(e){this.fail(e);throw e;}
        finally{if(kind!=='button'&&control.persist&&bind)this.saveParameter(bind,input);}
      },1);}finally{entry.pending--;if(!entry.pending)node.removeAttribute?.('aria-busy');this.nextRefreshAt=0;this.refresh().catch(e=>this.report(e));}
    }
    saveParameter(name,value){
      this.parameterSnapshot={...(this.parameterSnapshot||this.saved.parameters||{}),[name]:value};this.parameterDirty=true;this.flushParameters();
    }
    flushParameters(){
      if(this.parameterSaving)return;this.parameterSaving=true;
      this.saveQueue=this.saveQueue.catch(()=>{}).then(async()=>{while(this.parameterDirty&&!this.closed){this.parameterDirty=false;const snapshot=structuredClone(this.parameterSnapshot);await this.host('parameters.save',{value:snapshot});}}).catch(e=>this.report('参数保存失败：'+V.errorText(e))).finally(()=>{this.parameterSaving=false;if(this.parameterDirty&&!this.closed)this.flushParameters();});
    }
    release(){if(!this.token)return Promise.resolve();const token=this.token;this.token=null;return V.invoke('plugin_host',{operation:'scope.close',token}).catch(e=>{if(!String(e.message||e).includes('plugin_scope_closed'))this.report(e);});}
    stop(){
      if(this.stopPromise)return this.stopPromise;if(this.closed)return Promise.resolve();this.stopping=true;
      for(const job of this.jobs.splice(0))job.resolve(undefined);
      root.removeEventListener?.('beforeunload',this.unload);clearInterval(this.timer);clearInterval(this.uiTimer);this.pendingEvents=[];
      let deadline;
      const cleanup=async()=>{await this.queue.catch(()=>{});await this.saveQueue.catch(()=>{});if(!this.engine)return;if(this.engine.cancelled){this.report('Worker 已异常结束，无法执行脚本恢复；宿主将回收 Hook、快捷键与租约');return;}
        for(const name of ['OnStopping','OnUnloaded']){if(this.closed)return;try{await this.callNow(name);}catch(e){this.report('清理 '+name+' 失败：'+V.errorText(e));}}
      };
      this.stopPromise=Promise.race([cleanup(),new Promise(resolve=>{deadline=setTimeout(()=>{this.report('插件清理超过2秒，强制回收资源；请检查恢复日志');resolve();},2000);})])
        .catch(e=>this.report(e)).finally(async()=>{clearTimeout(deadline);this.closed=true;clearInterval(this.pollTimer);this.simKeys.clear();this.engine?.stop();await this.release();});
      return this.stopPromise;
    }
    persistence(){
      const vars=new Map();for(const row of this.bundle.ui?.rows||[])for(const c of row.controls||[]){
        if(!c.persist||c.readonly)continue;const name=['combo','list'].includes(c.type)?c.selected_bind:c.bind;if(name)vars.set(name,c);
      }return vars;
    }
    validate(control,value){
      if(control.type==='checkbox')return !!value;
      if(control.type==='number'){
        if(value===''||value==null)throw Error('请输入数值');const n=Number(value);
        if(!Number.isFinite(n)||(control.number_type==='int'&&!Number.isInteger(n))||
          (control.min!=null&&n<Number(control.min))||(control.max!=null&&n>Number(control.max)))throw Error('数值无效或超出范围');
        return n;
      }
      if(['list','combo'].includes(control.type))return Number(value);
      return String(value??'');
    }
    async restoreParameters(){const values=await this.host('parameters.load');if(!values||typeof values!=='object')return;this.parameterSnapshot=structuredClone(values);
      for(const [name,control]of this.persistence())if(Object.hasOwn(values,name)&&Object.hasOwn(this.globals,name)){
        try{await this.engine.setGlobal(name,this.validate(control,values[name]));}catch(e){this.report('忽略无效保存参数 '+name+'：'+e.message);}
      }
    }
    saveParameters(){this.saveQueue=this.saveQueue.catch(()=>{}).then(async()=>{if(this.closed)return;const value={...(this.simulated?this.saved.parameters:this.parameterSnapshot||{})};
      for(const [name]of this.persistence())if(Object.hasOwn(this.globals,name))value[name]=await this.engine.getGlobal(name);
      return this.host('parameters.save',{value});});return this.saveQueue;
    }
    async value(c,bind='bind',getter='getter',fallback='preset'){if(c[bind])return this.engine.getGlobal(c[bind]);if(c[getter])return this.callNow(c[getter]);return c[fallback];}
    render(host){host.replaceChildren();this.controls=[];
      for(const row of this.bundle.ui?.rows||[]){const line=el('div','legacy-horizontal plugin-row');
        for(const control of row.controls||[]){const kind=control.type;let node,wrapper;
          if(kind==='button')node=el('button','fluent-button',control.text||'按钮');
          else if(['label','multiline_label'].includes(kind))node=el(kind==='label'?'span':'div','legacy-text',control.preset||'');
          else if(['list','combo'].includes(kind)){node=el('select','fluent-select');if(kind==='list'){node.size=Math.max(3,Math.round((control.height||120)/24));node.style.height=(control.height||120)+'px';}this.optionsFor(node,control.items||[]);node.value=String(control.selected??0);}
          else {node=el(kind==='multiline'?'textarea':'input',kind==='multiline'?'fluent-textarea':'fluent-input');
            if(kind==='number'){node.type='number';node.step=String(control.step??(control.number_type==='int'?1:'any'));if(control.min!=null)node.min=String(control.min);if(control.max!=null)node.max=String(control.max);}
            if(kind==='checkbox'){node.type='checkbox';node.className='';node.disabled=!!control.readonly;node.checked=!!control.preset;wrapper=el('label','check-control');wrapper.append(node,el('span','',control.text||''));}
            else node.value=String(control.preset??'');node.readOnly=!!control.readonly;if(kind==='multiline')node.style.height=(control.height||140)+'px';
            if(kind==='file'){wrapper=el('div','form-row');const choose=el('button','fluent-button','选择文件');choose.disabled=!!control.readonly;choose.addEventListener('click',async()=>{try{await this.ready;const path=await this.host('dialog.file',{kind:control.file_kind||'audio'});if(path!=null){node.value=path;await changed();}}catch(e){this.report(e);}});wrapper.append(node,choose);}
          }
          const index=this.controls.length,changed=()=>this.interact(index);
          node.addEventListener(kind==='button'?'click':'change',()=>changed().catch(e=>this.report(e)));
          const outer=wrapper||node;outer.style.flexGrow=String(Math.max(0,Number(control.stretch||0)));outer.style.minWidth='0';if(control.dynamic_height)node.style.height='auto';
          this.controls.push({node,control,kind});line.append(outer);
        }host.append(line);
      }this.ready.then(()=>this.refresh()).catch(e=>this.report(e));
    }
    optionsFor(node,items){const text=JSON.stringify(items);if(node.dataset.items===text)return;const top=node.scrollTop,left=node.scrollLeft,selected=node.value;node.dataset.items=text;node.replaceChildren();items.forEach((item,i)=>{const option=el('option','',String(item));option.value=String(i);node.append(option);});if(node.value!==selected)node.value=selected;node.scrollTop=top;node.scrollLeft=left;}
    syncChoices(node,items,selected){
      // Writing select.value, even to the same value, scrolls a native listbox
      // back to its selected option in WebView2. Polling must not fight wheel,
      // touchpad or scrollbar navigation. Preserve position on genuine updates.
      const top=node.scrollTop,left=node.scrollLeft,next=String(selected??0);
      this.optionsFor(node,items);if(node.value!==next)node.value=next;
      node.scrollTop=top;node.scrollLeft=left;
    }
    refresh(force=false){
      if(this.refreshPromise)return force?this.refreshPromise.then(()=>this.refresh(true)):this.refreshPromise;
      if(!this.engine||this.closed||this.stopping||!force&&Date.now()<(this.nextRefreshAt||0))return Promise.resolve();
      this.refreshPromise=this.refreshNow().finally(()=>{this.refreshPromise=null;});return this.refreshPromise;
    }
    async refreshNow(){const started=Date.now(),revision=this.uiRevision||0;
      try{
        const names=new Set();for(const {control:c}of this.controls)for(const k of ['bind','text_bind','items_bind','selected_bind'])if(c[k])names.add(c[k]);
        // One Worker round trip/permission check for all reflected UI values.
        // Getters retain their actual script semantics and original UE budget.
        const values=await this.enqueue(()=>this.engine.getGlobals([...names]),-1),getters=new Map();
        if(this.closed||this.stopping||this.transitioning||!values)return;
        const value=async(c,b='bind',g='getter',f='preset')=>{if(c[b])return values[c[b]];if(c[g]){if(!getters.has(c[g]))getters.set(c[g],this.enqueue(()=>this.callNow(c[g],{},false),-1));return getters.get(c[g]);}return c[f];};
        for(const entry of this.controls){const {node,control,kind}=entry;
          if(this.closed||this.stopping||revision!==(this.uiRevision||0)||this.jobs.some(j=>j.priority>0))break;
          if(!node.isConnected||document.activeElement===node||entry.pending)continue;
          if(kind==='button')node.textContent=String(await value(control,'text_bind','text_getter','text')??'按钮');
          else if(['list','combo'].includes(kind)){const items=await value(control,'items_bind','items_getter','items'),selected=await value(control,'selected_bind','selected_getter','selected');if(this.closed||this.stopping||this.transitioning||revision!==(this.uiRevision||0)||entry.pending||document.activeElement===node)continue;this.syncChoices(node,Array.isArray(items)?items:[],selected);}
          else{const v=await value(control)??'';if(['label','multiline_label'].includes(kind))node.textContent=String(v);else if(kind==='checkbox')node.checked=!!v;else node.value=String(v);}
        }
      }finally{this.nextRefreshAt=revision===(this.uiRevision||0)?Date.now()+Math.max(100,Date.now()-started):0;}
    }
  }
  root.SECMDPlugin={Plugin};
})(globalThis);
