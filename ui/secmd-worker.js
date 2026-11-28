'use strict';
importScripts('secmd-language.js','amse-codec.js','map-catalog.js','secmd-service.js','secmd-hook-compiler.js');
let runtime=null,nextId=0,queue=Promise.resolve();
const pending=new Map();
// Trace arguments can include closures whose scopes contain native functions.
// Send descriptive values rather than trying to clone executable scope graphs.
function traceValue(value,seen=new Set(),depth=0){
  if(value?.kind==='closure')return {kind:'function',name:value.node.name||'callback',parameters:value.node.params.map(p=>p.name)};
  if(typeof value==='function')return {kind:'function'};
  if(!value||typeof value!=='object')return value;
  if(seen.has(value))return '[circular]';if(depth>=16)return '[depth limit]';
  seen.add(value);const result=Array.isArray(value)?value.map(v=>traceValue(v,seen,depth+1)):Object.fromEntries(Object.entries(value).map(([k,v])=>[k,traceValue(v,seen,depth+1)]));seen.delete(value);return result;
}
function rpc(operation,data={}){
  if(pending.size>=32)return Promise.reject(Error('SECOMMAND RPC queue is full'));
  const id=++nextId;return new Promise((resolve,reject)=>{pending.set(id,{resolve,reject});postMessage({kind:'rpc',id,operation,...data});});
}
globalThis.__TAURI__={core:{invoke:(command)=>command==='require_runtime_connection'?rpc('authorize'):Promise.reject(Error('Worker cannot access host command: '+command))}};
function valueSnapshot(value){
  if(value?.kind==='closure')return {kind:'remote-closure'};
  if(typeof value==='function')return undefined;
  return traceValue(value);
}
async function execute(operation,data){
  if(operation==='init'){
    for(const entry of data.entries)SECMDService.catalog.add(entry);
    SECMDService.catalog.loaded=true;SECMDService.catalog.reflection=data.reflection;
    runtime=SECMDService.createRuntime({owner:data.owner,maxSteps:data.maxSteps,callsPerSecond:data.callsPerSecond,onStop:(_,error)=>postMessage({kind:'runtime-stopped',error:error?.message||'Execution stopped'}),pluginHost:(action,params)=>rpc('plugin-host',{action,params}),request:(command,params)=>rpc('request',{command,params}),log:value=>postMessage({kind:'log',value}),trace:data.trace?value=>postMessage({kind:'trace',value:traceValue(value)}):undefined});return true;
  }
  if(!runtime)throw Error('Worker is not initialized');
  if(operation==='run')return runtime.run(data.source);
  if(operation==='sequence')return runtime.sequence(data.nodes);
  if(operation==='initialize'){
    const ast=SECMD.parse(data.source),nodes=data.disableGlobal?ast.body.filter(n=>n.kind==='fn'||n.kind==='let'):ast.body;
    await runtime.sequence(nodes);
    const values=Object.create(null);for(const [name,value]of Object.entries(runtime.root.values))values[name]=typeof value==='function'?{kind:'remote-native'}:valueSnapshot(value);return values;
  }
  await runtime.options.authorize();
  if(operation==='get-many'){if(!Array.isArray(data.names)||data.names.length>16384)throw Error('Too many UI variable bindings');const values=Object.create(null);for(const name of data.names)values[name]=valueSnapshot(runtime.root.get(name));return values;}
  if(operation==='get')return valueSnapshot(runtime.root.get(data.name));
  if(operation==='set')return runtime.root.set(data.name,data.value);
  if(operation==='call')return Object.hasOwn(runtime.root.values,data.name)?runtime.call(runtime.root.get(data.name),[],data.args):null;
  if(operation==='hotkey-events')return runtime.dispatchHotkeys(data.events);
  throw Error('Unknown Worker operation');
}
onmessage=event=>{
  const m=event.data;
  if(m.kind==='rpc-result'){const p=pending.get(m.id);if(p){pending.delete(m.id);m.error?p.reject(Error(m.error)):p.resolve(m.value);}return;}
  if(m.kind!=='operation')return;
  queue=queue.then(async()=>{
    try{const value=await execute(m.operation,m.data);postMessage({kind:'result',id:m.id,value:valueSnapshot(value)});}
    catch(error){postMessage({kind:'result',id:m.id,error:SECMDService.errorText(error)});}
  });
};
