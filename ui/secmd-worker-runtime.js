(function(root){
  'use strict';
  // The host carries values and IPC, never interpreter closures or UE pointers.
  class WorkerRuntime {
    constructor(options={}){
      this.options=options;this.cancelled=false;this.owner=crypto.randomUUID();this.pending=new Map();this.nextId=0;this.hooks=new Map();this.ueFunctions=new Map();
      this.root={values:Object.create(null),get:name=>this.getGlobal(name),set:(name,value)=>this.setGlobal(name,value)};
      this.worker=new Worker(new URL('secmd-worker.js',document.baseURI));
      this.worker.onmessage=event=>this.receive(event.data);
      this.worker.onerror=event=>{event.preventDefault?.();this.fail(new Error(event.message||'SECOMMAND Worker failed'));};
      this.worker.onmessageerror=()=>this.fail(new Error('SECOMMAND Worker message cannot be decoded'));
      const V=root.SECMDService;
      // Catalog entries are data records. Strip the legacy widget trees before cloning.
      const entries=V.catalog.entries.map(e=>({...e,parameters:(e.parameters||[]).map(({control,...p})=>p)}));
      this.ready=this.send('init',{owner:this.owner,entries,reflection:V.catalog.reflection,maxSteps:options.maxSteps,callsPerSecond:options.callsPerSecond,trace:!!options.trace});
      this.ready.catch(()=>{});
    }
    send(operation,data={}){
      if(this.cancelled)return Promise.reject(new Error('Execution stopped'));
      if(this.pending.size>=64)return Promise.reject(new Error('SECOMMAND operation queue is full'));
      const id=++this.nextId;
      return new Promise((resolve,reject)=>{
        this.pending.set(id,{resolve,reject});
        try{this.worker.postMessage({kind:'operation',id,operation,data});}
        catch(error){this.pending.delete(id);reject(error);}
      });
    }
    async receive(message){
      if(this.cancelled)return;
      if(message.kind==='result'){
        const p=this.pending.get(message.id);if(!p)return;this.pending.delete(message.id);
        if(message.error)p.reject(new Error(message.error));else p.resolve(message.value);return;
      }
      if(message.kind==='runtime-stopped'){this.fail(new Error(message.error));return;}
      if(message.kind==='log'){this.options.log?.(message.value);return;}
      if(message.kind==='trace'){this.options.trace?.(message.value);return;}
      if(message.kind!=='rpc')return;
      try{
        let value;
        if(message.operation==='authorize')value=await root.SECMDService.requireGameConnection();
        else if(message.operation==='request')
          value=await (this.options.request||root.SECMDService.request)(message.command,message.params);
        else if(message.operation==='plugin-host' && this.options.pluginHost) value=await this.options.pluginHost(message.action,message.params||{});
        else throw Error('Unknown Worker RPC');
        if(!this.cancelled)this.worker.postMessage({kind:'rpc-result',id:message.id,value});
      }catch(error){if(!this.cancelled)this.worker.postMessage({kind:'rpc-result',id:message.id,error:root.SECMDService.errorText(error)});}
    }
    async operation(name,data){await this.ready;return this.send(name,data);}
    run(source){return this.operation('run',{source});}
    sequence(nodes){return this.operation('sequence',{nodes});}
    async initialize(source,disableGlobal=false){const values=await this.operation('initialize',{source,disableGlobal});this.root.values=values;return values;}
    getGlobals(names){return this.operation('get-many',{names});}
    getGlobal(name){return this.operation('get',{name});}
    setGlobal(name,value){return this.operation('set',{name,value});}
    callName(name,args={}){return this.operation('call',{name,args});}
    dispatchHotkeys(events){return this.operation('hotkey-events',{events});}
    checkpoint(){return this.options.authorize?this.options.authorize():root.SECMDService.requireGameConnection();}
    fail(error){this.close(error);}
    stop(){this.close(new Error('Execution stopped'));}
    close(error){
      if(this.cancelled)return;this.cancelled=true;this.worker.terminate();
      for(const p of this.pending.values())p.reject(error);this.pending.clear();
      // This request also tombstones the owner in the DLL, covering a racing registration.
      (this.options.request||root.SECMDService.request)('secommand.hook.clear',{owner_token:this.owner}).catch(()=>{});
      this.options.onStop?.(this);
    }
  }
  root.SECMDWorkerRuntime=WorkerRuntime;
})(globalThis);
