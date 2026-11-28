(function(root){
  'use strict';
  function functionDependencies(closure){const names=new Set(),visited=new Set();const collect=node=>{if(!node||typeof node!=='object')return;if(node.kind==='name')names.add(node.name);Object.values(node).forEach(v=>Array.isArray(v)?v.forEach(collect):collect(v));};collect(closure.node);let size=-1;while(size!==names.size){size=names.size;for(let scope=closure.scope;scope;scope=scope.parent)for(const [name,value]of Object.entries(scope.values))if(names.has(name)&&value?.kind==='closure'&&!visited.has(value)){visited.add(value);collect(value.node);}}if(names.has('SpawnActorClass')){names.add('BeginDeferredActorSpawnFromClass');names.add('FinishSpawningActor');}return root.SECMDService.catalog.entries.filter(e=>e.function&&names.has(e.name));}
  function compile(closure,runtime,options={}){
    const snapshots=new Map(),helpers=new Map(),constants=new Set();
    for(let scope=closure.scope;scope;scope=scope.parent)for(const [name,value]of Object.entries(scope.values)){
      if(snapshots.has(name)||helpers.has(name)||typeof value==='function')continue;
      if(value?.kind==='closure'){if(value!==closure)helpers.set(name,value.node);}else{try{snapshots.set(name,JSON.stringify(value));if(scope.constants.has(name))constants.add(name);}catch{throw Error('Hook 捕获值无法序列化：'+name);}}
    }
    const referenced=new Set();function collect(node){if(!node||typeof node!=='object')return;if(node.kind==='name')referenced.add(node.name);Object.values(node).forEach(v=>Array.isArray(v)?v.forEach(collect):collect(v));}collect(closure.node);let previous=-1;while(previous!==referenced.size){previous=referenced.size;for(const [name,node]of helpers)if(referenced.has(name))collect(node);}for(const name of helpers.keys())if(!referenced.has(name))helpers.delete(name);for(const name of snapshots.keys())if(!referenced.has(name))snapshots.delete(name);
    const step='__step();';
    const body=nodes=>'{'+step+nodes.filter(n=>n.kind==='fn').map(statement).join('\n')+nodes.filter(n=>n.kind!=='fn').map(statement).join('\n')+'}';
    function expression(n){switch(n.kind){
      case 'literal':return JSON.stringify(n.value);case 'name':return n.name==='JSON'?'__JSONEncode':n.name;
      case 'array':return '['+n.items.map(expression).join(',')+']';case 'object':return '{'+n.entries.map(e=>JSON.stringify(e.name)+':'+expression(e.value)).join(',')+'}';
      case 'member':return '__get('+expression(n.object)+','+expression(n.key)+')';
      case 'call':return '__call('+expression(n.callee)+',['+n.args.filter(a=>!a.name).map(a=>expression(a.value)).join(',')+'],{'+n.args.filter(a=>a.name).map(a=>JSON.stringify(a.name)+':'+expression(a.value)).join(',')+'})';
      case 'binary':if(n.op==='**')return 'Math.pow('+expression(n.left)+','+expression(n.right)+')';if(n.op==='??')return '__coalesce('+expression(n.left)+',function(){return '+expression(n.right)+';})';return '('+expression(n.left)+' '+({and:'&&',or:'||'}[n.op]||n.op)+' '+expression(n.right)+')';
      case 'assign':if(n.op==='**=')return '('+target(n.left)+'=Math.pow('+target(n.left)+','+expression(n.right)+'))';return '('+target(n.left)+' '+n.op+' '+expression(n.right)+')';
      case 'unary':return '('+(n.op==='not'?'!':n.op)+' '+expression(n.value)+')';
      case 'update':return '('+(n.prefix?n.op:'')+target(n.value)+(!n.prefix?n.op:'')+')';
      case 'conditional':return '('+expression(n.condition)+'?'+expression(n.yes)+':'+expression(n.no)+')';
      case 'lambda':return fn(n);
      default:throw Error('Unsupported synchronous Hook expression: '+n.kind);
    }}
    function target(n){if(n.kind==='name')return n.name;if(n.kind==='member')return '('+expression(n.object)+')[__key('+expression(n.key)+')]';throw Error('Invalid Hook assignment');}
    function fn(n){return '__closure(function('+n.params.map(p=>p.name).join(',')+')'+body(n.body)+','+JSON.stringify(n.params.map(p=>p.name))+',['+n.params.map(p=>p.value?'function(){return '+expression(p.value)+';}':'null').join(',')+'])';}
    function statement(n){switch(n.kind){
      case 'empty':return ';';case 'program':return n.body.map(statement).join('\n');case 'block':return body(n.body);
      case 'let':return (n.declaration==='const'?'const':'let')+' '+n.name+'='+expression(n.value)+';';case 'expr':return '('+expression(n.value)+');';case 'fn':return 'var '+n.name+'='+fn(n)+';';
      case 'if':return 'if('+expression(n.condition)+')'+body(n.body)+'else'+body(n.otherwise);
      case 'while':return 'while('+expression(n.condition)+')'+body(n.body);case 'do':return 'do'+body(n.body)+'while('+expression(n.condition)+');';
      case 'for':return 'for('+statement(n.init)+expression(n.condition)+';'+expression(n.update)+')'+body(n.body);
      case 'foreach':return 'for(let '+n.name+' of '+(n.keys?'Object.keys('+expression(n.iterable)+')':expression(n.iterable))+')'+body(n.body);
      case 'switch':return 'switch('+expression(n.value)+'){'+n.cases.map(c=>(c.test?'case '+expression(c.test):'default')+':'+c.body.map(statement).join('\n')).join('\n')+'}';
      case 'try':return 'try'+body(n.body)+(n.hasCatch||n.handler.length?'catch('+n.name+')'+body(n.handler):'')+(n.hasFinally||n.finalizer.length?'finally'+body(n.finalizer):'');
      case 'return':case 'throw':return n.kind+' '+expression(n.value)+';';case 'break':case 'continue':return n.kind+';';
      default:throw Error('Unsupported synchronous Hook statement: '+n.kind);
    }}
    const nativeNames=new Set([...root.SECMDService.baseEntries.filter(e=>(e.category==='SEPLUG / 宿主'||e.category==='UE / 物理任务'||e.category==='UE / 通用基础')).map(e=>e.name),'RunNative','World','Class','DefaultObject','Instances','Actor','UE','SpawnActorClass','DetectActorInFront','GetProperty','SetProperty','Hook','HookAsync','Unhook','Sleep',...root.SECMDService.catalog.entries.filter(e=>e.kind!=='builtin').map(e=>e.name)]);
    for(const name of referenced)if(!(options.physics&&name==='FrameOp')&&nativeNames.has(name)&&!helpers.has(name)&&!snapshots.has(name))throw Error('同步 Hook 只能使用事件快照和纯计算；'+name+' 请使用 HookAsync 在独立线程中执行。');
    if(referenced.has('SpawnActorClass')){referenced.add('BeginDeferredActorSpawnFromClass');referenced.add('FinishSpawningActor');}
    const functions=[];
    for(const original of root.SECMDService.catalog.entries.filter(e=>referenced.has(e.name))){const e={...original,function:runtime.ueFunctions?.get(original.function?.full_name)||original.function};if(e.kind==='native')functions.push('var '+e.name+'=__named(function(a,k){return __request('+JSON.stringify(e.command)+',__nativeParameters('+JSON.stringify({parameters:e.parameters.map(({control,...p})=>p)})+',a,k));});');
      if(e.kind==='ue'||e.kind==='ue-base')functions.push('var '+e.name+'=__named(function(a,k){var v={},t=null;'+e.parameters.map((p,i)=>'var x=Object.prototype.hasOwnProperty.call(k,'+JSON.stringify(p.name)+')?k['+JSON.stringify(p.name)+']:a['+i+']===undefined?'+(JSON.stringify(root.SECMDService.parameterDefault(p))??'undefined')+':a['+i+'];'+(p.receiver||!e.function.static&&p.name==='Target'?'t=x;':'if(x!==undefined)v['+JSON.stringify(p.name)+']=x;')).join('')+'return __ue('+JSON.stringify(e.function)+',t,v);});');
      if(e.kind==='ue-class')functions.push('var '+e.name+'=function(){return Class('+JSON.stringify(e.class.full_name)+');};');
      if(e.kind==='ue-property')functions.push('var '+e.name+'=__named(function(a,k){var t=Object.prototype.hasOwnProperty.call(k,"Target")?k.Target:a[0],v=Object.prototype.hasOwnProperty.call(k,"Value")?k.Value:a[1],p=__object(t);p.class_index='+e.ownerIndex+';p.class_full_name='+JSON.stringify(e.ownerFullName)+';p.property_name='+JSON.stringify(e.property.name)+';'+(e.write?'p.value=typeof v==="string"?v:JSON.stringify(__normalize(v));return __request("secommand.dev.write_property",p);':'var r=__request("secommand.dev.read_property",p);return r.json_value===undefined?r.value:r.json_value;')+'});');}
    const source=`(function(){
      var __steps=0,__started=0;function __step(){if(++__steps>4096||(__steps%32===0&&Date.now()-__started>${options.physics?6:2}))throw new Error('Hook execution budget exceeded');}function __coalesce(v,f){return v===null||v===undefined?f():v;}
      function __key(k){k=String(k);if(k==='__proto__'||k==='prototype'||k==='constructor')throw new Error('Reserved member');return k;}
      function __get(o,k){var v=o[__key(k)];return typeof v==='function'?v.bind(o):v;}
      function __closure(f,n,d){f.__names=n;f.__defaults=d;return f;}function __named(f){f.__named=true;return f;}
      function __call(f,a,k){__step();if(f.__named)return f(a,k);if(f.__names)a=f.__names.map(function(n,i){return Object.prototype.hasOwnProperty.call(k,n)?k[n]:i<a.length?a[i]:f.__defaults[i]?f.__defaults[i]():null;});return f.apply(null,a);}
      function __request(c,p){var r=JSON.parse(__native(c,JSON.stringify(p||{})));if(r.ok===false)throw new Error(r.error);return r.data;}
      var FrameOp=__closure(function(operation,target,args){var r=__request('__secmd_frame_op',{operation:operation,target:target,arguments:args||{}});return r;},['Operation','Target','Arguments'],[]);
      var __nativeParameters=${root.SECMDService.nativeParameters.toString()};
      function __object(t){return typeof t==='object'&&t?{object_index:t.object_index===undefined?-1:t.object_index,object_full_name:t.full_name||'',object_path:t.object_path||''}:{object_index:-1,object_path:t||''};}
      var __normalize=${root.SECMDService.normalizeObjects.toString()};
      var __ueCache={};function __ue(f,t,a){f=__ueCache[f.full_name]||f;var p=__object(t);p.class_index=f.owner_class_index===undefined?-1:f.owner_class_index;p.class_full_name=f.owner_full_name;p.function_index=f.object_index===undefined?-1:f.object_index;p.function_full_name=f.full_name;p.args=__normalize(a);var r=__request('secommand.dev.invoke_function',p);if(r.class_index!==undefined)f.owner_class_index=r.class_index;if(r.function_index!==undefined)f.object_index=r.function_index;__ueCache[f.full_name]=f;return Object.keys(r.out||{}).length?Object.assign({ReturnValue:r.return},r.out):r.return;}
      var RunNative=__named(function(a,k){var p=Object.assign({},k.Params||a[1]||{},k);if(k.Player!==undefined)p.player_index=k.Player;return __request(k.Command||a[0],p);});
      var World=function(){return __request('secommand.dev.get_world_context',{});};
      var Class=function(p){return __request('secommand.dev.resolve_class',{class_name:p.full_name||p});};
      var DefaultObject=function(p){return __request('secommand.dev.get_default_object',{class_name:p.full_name||p});};
      var Instances=function(p){var t=typeof p==='object'?p:Class(p),items=[],page={cursor:0,scan_limit:-1,done:false};do{__step();page=__request('secommand.dev.scan_instances',{class_index:t.object_index,class_full_name:t.full_name,current_world:true,cursor:page.cursor,scan_limit:page.scan_limit,limit:256,budget_us:100});items=items.concat(page.instances||[]);}while(!page.done);return items;};
      var Actor=function(p){var items=Instances(p);for(var i=0;i<items.length;i++)if(items[i].is_actor&&!items[i].is_default_object)return items[i];throw new Error('Actor not found');};
      var UE=function(n,t,a){var functions=${JSON.stringify(referenced.has('UE')?root.SECMDService.catalog.entries.filter(e=>e.function).map(e=>({...e.function,call_name:e.name})):[])};for(var i=0;i<functions.length;i++)if(functions[i].full_name===n||functions[i].call_name===n)return __ue(functions[i],t,a||{});var m=typeof n==='string'&&n.match(/^Function (.+)\\.([^\\.]+)$/);if(m)return __ue({owner_full_name:'Class '+m[1],full_name:n},t,a||{});throw new Error('Function absent from catalog');};
      var Hook=function(){throw new Error('Register Hook outside the synchronous callback');};
      var GetProperty=function(t,n){var p=__object(t);p.class_index=t.class_index===undefined?-1:t.class_index;p.class_full_name=t.class_full_name||'';p.property_name=n;var r=__request('secommand.dev.read_property',p);return r.json_value===undefined?r.value:r.json_value;};
      var SetProperty=function(t,n,v){var p=__object(t);p.class_index=t.class_index===undefined?-1:t.class_index;p.class_full_name=t.class_full_name||'';p.property_name=n;p.value=typeof v==='string'?v:JSON.stringify(v);return __request('secommand.dev.write_property',p);};
      var Unhook=function(id){return __request('secommand.hook.destroy',{owner_token:${JSON.stringify(runtime.owner)},hook_id:id});};
      var Print=function(v){__request('__secmd_log',{message:String(v)});return v;},Sleep=function(){throw new Error('Sleep is unavailable in a synchronous Hook');};
      var Vector=function(X,Y,Z){return {X:X||0,Y:Y||0,Z:Z||0};},Rotator=function(Pitch,Yaw,Roll){return {Pitch:Pitch||0,Yaw:Yaw||0,Roll:Roll||0};},Quat=function(X,Y,Z,W){return {X:X||0,Y:Y||0,Z:Z||0,W:W==null?1:W};},Transform=${root.SECMDService.makeTransform.toString()};
      var SpawnActorClass=__named(function(a,k){var type=k.ActorClass===undefined?a[0]:k.ActorClass,transform=k.SpawnTransform===undefined?a[1]:k.SpawnTransform,collision=k.CollisionHandlingOverride===undefined?a[2]:k.CollisionHandlingOverride,owner=k.Owner===undefined?a[3]:k.Owner;if(transform===undefined)transform=Transform();var actor=__call(BeginDeferredActorSpawnFromClass,[],{ActorClass:type,SpawnTransform:transform,CollisionHandlingOverride:collision===undefined?1:collision,Owner:owner||null});if(actor&&Object.prototype.hasOwnProperty.call(actor,'ReturnValue'))actor=actor.ReturnValue;if(!actor)throw new Error('Actor spawn returned null');var result=__call(FinishSpawningActor,[],{Actor:actor,SpawnTransform:transform});return result&&Object.prototype.hasOwnProperty.call(result,'ReturnValue')?result.ReturnValue:result;});
      var Length=function(v){return v.length===undefined?Object.keys(v).length:v.length;},Keys=Object.keys,Values=function(v){return Object.keys(v).map(function(k){return v[k];});},ParseJSON=JSON.parse,__JSONEncode=JSON.stringify,Now=Date.now,Random=Math.random,Bool=Boolean;
      var String=function(v){return ''+v;},Number=function(v){return +v;};
      __JSONEncode=__closure(__JSONEncode,['Value'],[]);
      ${['Abs','Min','Max','Floor','Ceil','Round','Sqrt','Pow','Sin','Cos','Tan','Atan2','Log','Exp'].map(n=>'var '+n+'=Math.'+n.toLowerCase()+';').join('\n')}
      Min=function(A,B){return B==null?Math.min(A):Math.min(A,B);};Max=function(A,B){return B==null?Math.max(A):Math.max(A,B);};
      ${root.SECMDService.baseEntries.filter(e=>['World','Class','DefaultObject','Instances','Actor','UE','GetProperty','SetProperty','Unhook','Print','Sleep','Vector','Rotator','Quat','Transform','Length','Keys','Values','String','Number','Bool','ParseJSON','Now','Random','Abs','Min','Max','Floor','Ceil','Round','Sqrt','Pow','Sin','Cos','Tan','Atan2','Log','Exp'].includes(e.name)).map(e=>'var '+e.name+'=__closure('+e.name+','+JSON.stringify(e.parameters)+',[]);').join('\n')}
      ${functions.join('\n')}
      ${[...snapshots].map(([n,v])=>(constants.has(n)?'const ':'var ')+n+'='+v+';').join('\n')}
      ${[...helpers].map(([n,f])=>'var '+n+'='+fn(f)+';').join('\n')}
      var __callback=${fn(closure.node)};return function(event){__steps=0;__started=Date.now();var r=__call(__callback,[JSON.parse(event)],{});return JSON.stringify(r===undefined?null:r);};
    })()`;
    if(source.length>2*1024*1024)throw Error('Hook program exceeds limit');return source;
  }
  root.SECMDHookCompiler={compile,functionDependencies};
})(globalThis);
