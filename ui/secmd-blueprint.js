(function(root){
  'use strict';
  const S=root.SECMD,G=root.SECMDGraph,copy=value=>structuredClone(value);
  const marker=/\n\/\* @semod-blueprint-v1:([A-Za-z0-9+/=]+) \*\/\s*$/;
  function consistent(code,state,allowLegacy=false){
    const graph=new Workspace('',state),canonical=S.print(S.parse(code));if(graph.source()===canonical)return true;
    if(!allowLegacy)return false;
    // Older editors omitted definitions that had no main-flow connection.
    // Keep their complete saved cards when upgrading instead of dropping them.
    const detached=new Set((state.nodes||[]).filter(r=>r.node?.kind==='fn'&&!r.entryScope&&!(state.flows||[]).some(([,id])=>id===r.id)).map(r=>r.id));
    return detached.size>0&&graph.source({excludeDefinitions:detached})===canonical;
  }
  function pack(code,state){if(!consistent(code,state))throw Error('画布和代码不一致，请先修复引线再保存');return code+'\n/* @semod-blueprint-v1:'+btoa(unescape(encodeURIComponent(JSON.stringify({code,state}))))+' */';}
  function unpack(source){const match=source.match(marker);if(!match)return {source,state:null};const code=source.slice(0,match.index);try{const saved=JSON.parse(decodeURIComponent(escape(atob(match[1]))));if(saved.code!==code||!consistent(code,saved.state,true))return {source:code,state:null};let restored=code;const graph=new Workspace('',saved.state),canonical=S.print(S.parse(code)),detached=new Set((saved.state.nodes||[]).filter(r=>r.node?.kind==='fn'&&!r.entryScope&&!(saved.state.flows||[]).some(([,id])=>id===r.id)).map(r=>r.id));if(detached.size&&graph.source({excludeDefinitions:detached})===canonical)restored=graph.source();return {source:restored,state:saved.state};}catch{return {source:code,state:null};}}
  class Workspace{
    constructor(source='',state=null,resolver=null){this.nodes=new Map();this.values=new Map();this.projections=new Map();this.flows=new Map();this.pureResolver=typeof resolver==='function'?resolver:null;this.shadows=new Set();if(state){for(const n of state.nodes)this.nodes.set(n.id,copy(n));this.values=new Map(state.values);this.projections=new Map(state.projections||[]);this.flows=new Map(state.flows);this.root=state.root;this.refresh();this.markPure();this.validate();}else{const ast=S.parse(source);this.collectShadows(ast);this.root=this.import(ast);}this.normalizeEntries();}
    collectShadows(node){if(!node||typeof node!=='object')return;if(['fn','let','foreach','try'].includes(node.kind)&&node.name)this.shadows.add(node.name);for(const p of node.params||[])this.shadows.add(p.name);for(const value of Object.values(node)){if(Array.isArray(value))value.forEach(child=>this.collectShadows(child));else if(value&&typeof value==='object')this.collectShadows(value);}}
    entryFor(node){try{return this.pureResolver?.(node?.callee?.name||node?.name,node);}catch{return null;}}
    pureFor(node){if(node?.kind!=='call'||node.callee?.kind!=='name'||this.shadows.has(node.callee.name))return false;const entry=this.entryFor(node);if(entry===true)return true;if(entry&&typeof entry==='object')return entry.pure===true;return node?.pure===true;}
    import(ast,execute=false){let n=copy(ast);if(n.kind==='expr'){execute=true;if(!n.evaluation&&!this.pureFor(n.value)&&n.value.kind!=='lambda')n=n.value;else n.evaluation=true;}const entry=n.kind==='call'?this.entryFor(n):null,pure=n.kind==='call'&&this.pureFor(n);if(n.kind==='call'){n.pure=pure;if(entry?.scanned)n.scanned=true;}execute=execute&&!pure&&!['fn','lambda','program'].includes(n.kind);const id=crypto.randomUUID(),record={id,node:n,execute,inline:n.kind==='literal',position:null};this.nodes.set(id,record);n._id=id;const slot=G.slots(n);slot.inputs.forEach((s,i)=>{const child=this.import(s.value);this.values.set(id+':'+i,child);s.owner[s.key]=G.literal(null);});slot.branches.forEach((b,i)=>{let key=id+':branch:'+i;for(const child of b.body){const next=this.import(child,true);this.flows.set(key,next);key=next+':next';}b.owner[b.key]=[];});return id;}
    isEntry(id){return ['program','fn','lambda'].includes(this.nodes.get(id)?.node.kind);}
    definitions(scope){return [...this.nodes.values()].filter(r=>r.node.kind==='fn'&&r.entryScope===scope).sort((a,b)=>(a.entryOrder||0)-(b.entryOrder||0));}
    normalizeEntries(){
      // Definitions are declarations in a lexical scope, never execution
      // steps. Bypass legacy input / continuation wires while retaining the
      // original declaration position and every function-body connection.
      this.refresh();
      for(const ref of this.refs.values())for(let i=0;i<ref.branches.length;i++){
        const scope=ref.id+':branch:'+i,chain=[],seen=new Set();let id=this.flows.get(scope);
        while(id&&!seen.has(id)){seen.add(id);chain.push(id);id=this.flows.get(id+':next');}
        for(let j=0;j<chain.length;j++){
          const r=this.nodes.get(chain[j]);if(r?.node.kind!=='fn')continue;
          r.entryScope=scope;r.entryBefore=chain.slice(j+1).find(next=>this.nodes.get(next)?.node.kind!=='fn')||null;r.entryOrder=j;
        }
      }
      for(const r of this.nodes.values())if(r.node.kind==='fn'){
        const next=this.flows.get(r.id+':next');
        for(const [key,id]of [...this.flows])if(id===r.id){if(next)this.flows.set(key,next);else this.flows.delete(key);}
        this.flows.delete(r.id+':next');r.execute=false;
        r.entryScope||=this.root+':branch:0';
      }
      for(const r of [...this.nodes.values()])if(r.node.kind==='lambda'){
        const incoming=[...this.flows].filter(([,id])=>id===r.id),next=this.flows.get(r.id+':next');
        if(incoming.length||next){const evaluation=this.import({kind:'expr',evaluation:true,value:G.literal(null)},true),record=this.nodes.get(evaluation);record.position=r.position?{x:Math.max(0,r.position.x-330),y:r.position.y+50}:null;this.values.set(evaluation+':0',r.id);for(const [key]of incoming)this.flows.set(key,evaluation);if(next)this.flows.set(evaluation+':next',next);this.flows.delete(r.id+':next');}
        r.execute=false;
      }
      this.refresh();return this;
    }
    markPure(){
      this.normalizeEntries();
      this.shadows.clear();for(const r of this.nodes.values())this.collectShadows(r.node);
      // Old snapshots used execution pins for every call. Give an explicitly
      // sequenced pure call a separate evaluation card, preserving both its
      // position in the sequence and any outputs consumed after that step.
      for(const record of [...this.nodes.values()])if(record.node?.kind==='call'){
        const entry=this.entryFor(record.node),wasPure=record.node.pure,pure=this.pureFor(record.node);record.node.pure=pure;if(entry?.scanned)record.node.scanned=true;
        if(!pure){if(wasPure)record.execute=true;continue;}
        const incoming=[...this.flows].filter(([,target])=>target===record.id),next=this.flows.get(record.id+':next');
        if(incoming.length||next){
          const evaluation=this.import({kind:'expr',evaluation:true,value:G.literal(null)},true),r=this.nodes.get(evaluation);r.position=record.position?{x:Math.max(0,record.position.x-330),y:record.position.y+50}:null;
          for(const [key,target]of this.values)if(target===record.id)this.values.set(key,evaluation);
          this.values.set(evaluation+':0',record.id);
          for(const [key]of incoming)this.flows.set(key,evaluation);
          this.flows.delete(record.id+':next');if(next)this.flows.set(evaluation+':next',next);
        }
        record.execute=false;
      }
      this.refresh();return this;
    }
    refresh(){for(const key of this.projections.keys())if(!this.values.has(key))this.projections.delete(key);this.refs=new Map([...this.nodes].map(([id,r])=>[id,{...r,id,node:r.node,...G.slots(r.node)}]));return this;}
    // Return metadata travels with a value wire instead of being guessed by
    // the canvas. This is what makes OutHit.Actor, nested structs, arrays and
    // custom-function named returns behave like UE Blueprint pins.
    descriptorForNode(node, stack=new Set()){
      if(!node||typeof node!=='object')return {type:'any'};
      if(stack.has(node))return {type:'any'}; const next=new Set(stack);next.add(node);
      if(node.kind==='literal')return {type:node.value===null?'any':typeof node.value==='number'?'number':typeof node.value==='boolean'?'bool':'string'};
      if(node.kind==='array')return {type:'array',inner:this.descriptorForNode(node.items?.[0],next)};
      if(node.kind==='object')return {type:'object',fields:(node.entries||[]).map(e=>({name:e.name,...this.descriptorForNode(e.value,next)}))};
      if(node.kind==='binary'||node.kind==='unary'||node.kind==='update'||node.kind==='conditional')return {type:node.kind==='binary'&&['==','!=','===','!==','<','>','<=','>=','&&','||','and','or'].includes(node.op)?'bool':'number'};
      if(node.kind==='member'){
        const object=this.descriptorForNode(node.object,next),key=node.key?.value;
        const field=(object.fields||[]).find(f=>String(f.name)===String(key));
        return field?{...field}:object.inner&&/^(?:\d+|index)$/i.test(String(key))?{...object.inner}:{type:'any'};
      }
      if(node.kind==='expr')return this.descriptorForNode(node.value,next);
      if(node.kind==='fn'||node.kind==='lambda')return {type:'function',params:node.params||[]};
      if(node.kind==='call'){
        const entry=this.entryFor(node),returns=entry?.returns||entry?.metadata?.returns||[];
        const selected=returns.find(p=>p.name===node.__output)||returns.find(p=>p.is_return||p.direction==='return');
        // UE functions with out parameters are represented by an object at
        // runtime. Preserve every named output so callers can project
        // OutHit.Actor, OutHit.Distance, and other fields.
        if(returns.length>1&&!node.__output)return {type:'object',fields:returns.map(p=>({...p,project:true,fields:p.fields?.map(f=>({...f}))}))};
        if(selected)return {...selected,fields:selected.fields?.map(f=>({...f}))};
        return returns[0]?{...returns[0],fields:returns[0].fields?.map(f=>({...f}))}:{type:'any'};
      }
      if(node.kind==='name'){
        for(const [id,record] of [...this.nodes].reverse())if(record.node?.kind==='let'&&record.node.name===node.name)return this.inputDescriptor(id,0);
        for(const record of this.nodes.values())if(['fn','lambda'].includes(record.node?.kind)){const parameter=(record.node.params||[]).find(p=>p.name===node.name);if(parameter)return {type:parameter.type||'any',fields:parameter.fields};}
        const entry=this.entryFor(node);if(entry?.kind==='constant')return {type:entry.type||'string'};
        return {type:'any'};
      }
      return {type:'any'};
    }
    inputDescriptor(target,index){const source=this.values.get(target+':'+index);if(!source)return {type:'any'};return this.outputDescriptor(source,this.projections.get(target+':'+index));}
    outputDescriptor(id,output=null){const record=this.nodes.get(id);if(!record)return {type:'any'};const node=record.node;
      if(output!==null&&output!==undefined){
        if(['fn','lambda'].includes(node.kind)){const p=(node.params||[]).find(item=>item.name===String(output));return p?{type:p.type||'any',fields:p.fields}: {type:'any'};}
        const entry=this.entryFor(node),returns=entry?.returns||entry?.metadata?.returns||[];const p=returns.find(item=>item.name===String(output));return p?{...p,fields:p.fields?.map(f=>({...f}))}:{type:'any'};
      }
      if(node.kind==='member'){
        const object=this.inputDescriptor(id,0),key=this.nodes.get(this.values.get(id+':1'))?.node?.value??node.key?.value;const field=(object.fields||[]).find(f=>String(f.name)===String(key));return field?{...field}:object.inner?{...object.inner}:{type:'any'};
      }
      if(node.kind==='expr'){const source=this.values.get(id+':0');return source?this.outputDescriptor(source,this.projections.get(id+':0')):this.descriptorForNode(node.value);}
      if(node.kind==='let')return this.inputDescriptor(id,0);
      return this.descriptorForNode(node);
    }
    memberFields(id){const object=this.inputDescriptor(id,0);return (object.fields||[]).map(field=>({...field}));}
    edit(id,change){const ref=this.refs.get(id);if(!ref)throw Error('节点不存在');const parameters=(ref.node.params||[]).map(p=>({owner:p,name:p.name})),inputs=ref.inputs.map((s,i)=>({...s,source:this.values.get(id+':'+i),projection:this.projections.get(id+':'+i)})),branches=ref.branches.map((b,i)=>({...b,source:this.flows.get(id+':branch:'+i)}));change(ref.node);if(['fn','lambda'].includes(ref.node.kind))for(const [key,source]of [...this.values])if(source===id&&this.projections.has(key)){const output=this.projections.get(key),prior=parameters.find(p=>p.name===output),parameter=ref.node.params.find(p=>p===prior?.owner)||ref.node.params.find(p=>p.name===output);if(parameter)this.projections.set(key,parameter.name);else{this.values.delete(key);this.projections.delete(key);}}for(const input of inputs)if(input.source===id&&input.projection!==undefined){const prior=parameters.find(p=>p.name===input.projection),parameter=(ref.node.params||[]).find(p=>p===prior?.owner)||(ref.node.params||[]).find(p=>p.name===input.projection);if(parameter)input.projection=parameter.name;else input.source=null;}const after=G.slots(ref.node);for(const key of this.values.keys())if(key.startsWith(id+':'))this.values.delete(key);for(const key of this.flows.keys())if(key.startsWith(id+':branch:'))this.flows.delete(key);after.inputs.forEach((s,i)=>{const old=inputs.find(p=>p.owner===s.owner&&p.key===s.key),source=old?.source||(old?null:this.import(s.value));if(source){this.values.set(id+':'+i,source);if(old?.projection!==undefined)this.projections.set(id+':'+i,old.projection);else this.projections.delete(id+':'+i);}s.owner[s.key]=G.literal(null);});after.branches.forEach((b,i)=>{const old=branches.find(p=>p.owner===b.owner&&p.key===b.key);if(old?.source)this.flows.set(id+':branch:'+i,old.source);else{let key=id+':branch:'+i;for(const child of b.body){const source=this.import(child,true);this.flows.set(key,source);key=source+':next';}}b.owner[b.key]=[];});this.refresh();}
    snapshot(){return {root:this.root,nodes:[...this.nodes.values()].map(copy),values:[...this.values],projections:[...this.projections],flows:[...this.flows]};}
    copyNodes(ids){
      const selected=new Set([...ids].filter(id=>id!==this.root&&this.nodes.has(id)));
      const values=[...this.values].filter(([key,id])=>selected.has(key.split(':')[0])&&selected.has(id));
      return {format:'semod-blueprint-fragment',version:1,nodes:[...selected].map(id=>copy(this.nodes.get(id))),values,
        projections:[...this.projections].filter(([key])=>values.some(([k])=>k===key)),
        flows:[...this.flows].filter(([key,id])=>selected.has(key.split(':')[0])&&selected.has(id))};
    }
    pasteNodes(fragment,offset={x:40,y:40}){
      if(fragment?.format!=='semod-blueprint-fragment'||fragment.version!==1||!Array.isArray(fragment.nodes)||!fragment.nodes.length||fragment.nodes.length>2000)throw Error('剪贴板不是有效的积木副本（最多 2000 个节点）');
      const ids=new Set(),allowed=new Set([...Object.keys(G.templates),'program']);
      for(const r of fragment.nodes){if(!r||typeof r.id!=='string'||r.id.includes(':')||ids.has(r.id)||!allowed.has(r.node?.kind)||r.node.kind==='program')throw Error('积木副本包含无效节点');ids.add(r.id);}
      for(const name of ['values','projections','flows'])if(!Array.isArray(fragment[name])||fragment[name].length>10000||fragment[name].some(p=>!Array.isArray(p)||p.length!==2||typeof p[0]!=='string'||!ids.has(p[0].split(':')[0])||name!=='projections'&&!ids.has(p[1])))throw Error('积木副本包含无效引线');
      if(!Number.isFinite(offset.x)||!Number.isFinite(offset.y))throw Error('粘贴位置无效');
      const saved=this.snapshot(),mapping=new Map([...ids].map(id=>[id,crypto.randomUUID()])),key=k=>{const index=k.indexOf(':');return mapping.get(index<0?k:k.slice(0,index))+(index<0?'':k.slice(index));};
      const names=new Set([...this.nodes.values()].map(r=>r.node.name).filter(Boolean)),renamed=new Map();
      for(const r of fragment.nodes)if(r.node.kind==='fn'){
        let name=r.node.name,index=1;while(names.has(name))name=r.node.name+'_Copy'+index++;names.add(name);if(name!==r.node.name)renamed.set(r.node.name,name);
      }
      const shadows=new Set(fragment.nodes.flatMap(r=>[...(['let','foreach'].includes(r.node.kind)?[r.node.name]:[]),...(r.node.params||[]).map(p=>p.name)]));
      try{
        for(const original of fragment.nodes){
          const r=copy(original),n=r.node;r.id=mapping.get(original.id);n._id=r.id;
          r.position={x:Math.max(0,(Number.isFinite(r.position?.x)?r.position.x:50)+offset.x),y:Math.max(0,(Number.isFinite(r.position?.y)?r.position.y:50)+offset.y)};
          if(n.kind==='fn'){
            n.name=renamed.get(n.name)||n.name;
            r.entryScope=ids.has(r.entryScope?.split(':')[0])?key(r.entryScope):this.root+':branch:0';
            r.entryBefore=mapping.get(r.entryBefore)||null;
          }else if(n.kind==='call'&&n.callee.kind==='name'&&!shadows.has(n.callee.name))n.callee.name=renamed.get(n.callee.name)||n.callee.name;
          else if(n.kind==='name'&&!shadows.has(n.name))n.name=renamed.get(n.name)||n.name;
          this.nodes.set(r.id,r);
        }
        for(const [k,id]of fragment.values)this.values.set(key(k),mapping.get(id));
        for(const [k,output]of fragment.projections)this.projections.set(key(k),String(output));
        for(const [k,id]of fragment.flows)this.flows.set(key(k),mapping.get(id));
        this.refresh();
        for(const [k]of fragment.values){const split=k.split(':'),ref=this.refs.get(mapping.get(split[0]));if(split.length!==2||!/^\d+$/.test(split[1])||!ref.inputs[Number(split[1])])throw Error('积木副本参数引脚不存在');}
        for(const [k,id]of fragment.flows){const split=k.split(':'),ref=this.refs.get(mapping.get(split[0]));if(!(split.length===2&&split[1]==='next'&&ref.execute||split.length===3&&split[1]==='branch'&&/^\d+$/.test(split[2])&&ref.branches[Number(split[2])])||!this.nodes.get(mapping.get(id)).execute)throw Error('积木副本执行引脚不存在');}
        this.validate();this.normalizeEntries();
        // Also validate node shapes and pin names with the real serializer.
        for(const id of mapping.values())this.expressionAST(id);
        S.parse(this.source());return mapping;
      }catch(error){
        this.nodes=new Map(saved.nodes.map(r=>[r.id,r]));this.values=new Map(saved.values);this.projections=new Map(saved.projections);this.flows=new Map(saved.flows);this.root=saved.root;this.refresh();throw error;
      }
    }
    parameterValue(key,active){
      const source=this.values.get(key),record=this.nodes.get(source),output=this.projections.get(key);
      if(!['fn','lambda'].includes(record?.node.kind)||output===undefined)return null;
      if(!record.node.params.some(p=>p.name===output))throw Error('函数入口参数不存在：'+output);
      if(!active.has(source))throw Error('函数入口参数只能用于对应函数体 / 参数默认值：'+output);
      return {kind:'name',name:output};
    }
    expressionAST(id,active=new Set()){
      if(!active.size)this.normalizeEntries();
      if(active.has(id))throw Error('积木递归连接');const r=this.nodes.get(id);if(!r)return G.literal(null);const visited=new Set(active);visited.add(id);const n=copy(r.node),slot=G.slots(n);delete n._id;
      slot.inputs.forEach((s,i)=>{if(n.kind!=='call'||!s.owner.useDefault){const key=id+':'+i;s.owner[s.key]=this.parameterValue(key,visited)||this.project(key,this.expressionAST(this.values.get(key),visited));}});if(n.kind==='call')n.args=n.args.filter(a=>!a.useDefault);
      const statement=value=>G.expressions.has(value.kind)?{kind:'expr',value}:value;
      slot.branches.forEach((b,i)=>{
        const scope=id+':branch:'+i,definitions=this.definitions(scope),body=[],emitted=new Set(),emit=before=>{for(const definition of definitions)if(!emitted.has(definition.id)&&(definition.entryBefore===before||before===undefined&&definition.entryBefore===undefined)){emitted.add(definition.id);body.push(this.expressionAST(definition.id,visited));}};
        emit(undefined);const seen=new Set();let child=this.flows.get(scope);while(child){if(seen.has(child))throw Error('执行线循环');seen.add(child);emit(child);body.push(statement(this.expressionAST(child,visited)));child=this.flows.get(child+':next');}
        for(const definition of definitions)if(!emitted.has(definition.id))body.push(this.expressionAST(definition.id,visited));b.owner[b.key]=body;
      });return n.kind==='expr'?n.value:n;
    }
    project(key,node){const name=this.projections.get(key);return name===undefined?node:{kind:'member',object:node,key:G.literal(name),computed:true};}
    outputKey(id,key){const name=this.projections.get(key);return name===undefined?id:id+(['fn','lambda'].includes(this.nodes.get(id)?.node.kind)?':parameter:':':output:')+encodeURIComponent(name);}
    add(kind,position){const n=G.templates[kind]?.();if(!n)throw Error('未知积木');const id=this.import(n,!G.expressions.has(kind));this.nodes.get(id).inline=false;this.nodes.get(id).position=position;this.refresh();return id;}
    call(entry,position){if(entry.kind==='constant'){const id=this.import({kind:'name',name:entry.name});this.nodes.get(id).position=position;this.refresh();return id;}const pure=!!entry.pure,node={kind:'call',pure,scanned:!!entry.scanned,callee:{kind:'name',name:entry.name},args:entry.parameters.map(p=>({name:p.name,value:G.defaultValue(p),useDefault:entry.kind==='local'&&!!p.value}))};const id=this.import(node,!pure);this.nodes.get(id).position=position;this.refresh();return id;}
    isExpression(id){return G.expressions.has(this.nodes.get(id)?.node.kind);}
    isValueSource(id){const r=this.nodes.get(id);return this.isExpression(id)||r?.node.kind==='expr'||r?.node.kind==='fn'&&r.node.params.length>0||r&&!r.execute&&['let','empty'].includes(r.node.kind);}
    validate(){if(!this.nodes.has(this.root))throw Error('画布缺少入口');for(const [key,id]of [...this.values,...this.flows]){if(!this.nodes.has(key.split(':')[0])||!this.nodes.has(id))throw Error('引线指向不存在的节点');}const check=(edges,label)=>{const visiting=new Set(),done=new Set();const walk=id=>{if(visiting.has(id))throw Error(label+'不能形成环，请使用循环积木');if(done.has(id))return;visiting.add(id);for(const [key,next]of edges)if(key.startsWith(id+':')&&!(label==='参数线'&&['fn','lambda'].includes(this.nodes.get(next)?.node.kind)&&this.projections.has(key)))walk(next);visiting.delete(id);done.add(id);};for(const id of this.nodes.keys())walk(id);};check(this.values,'参数线');check(this.flows,'执行线');}
    connectValue(source,target,index,output=null){if(!this.isValueSource(source))throw Error('源节点没有返回值');if(!this.refs.get(target)?.inputs[index])throw Error('参数引脚不存在');const sourceKind=this.nodes.get(source)?.node.kind;if(sourceKind==='fn'&&output===null)throw Error('请选择函数入口的参数输出');if(['fn','lambda'].includes(sourceKind)&&output!==null&&!this.nodes.get(source).node.params.some(p=>p.name===String(output)))throw Error('函数入口参数不存在：'+output);if(!this.isExpression(source)&&!['expr','fn'].includes(sourceKind)&&!(this.refs.get(target)?.node.kind==='for'&&this.refs.get(target).inputs[index]?.key==='init'))throw Error('声明节点只能连接 For 初始化输入');const key=target+':'+index,old=this.values.get(key);const previousProjection=this.projections.get(key);this.values.set(key,source);if(output!==null)this.projections.set(key,String(output));else this.projections.delete(key);try{this.validate();}catch(e){old?this.values.set(key,old):this.values.delete(key);if(previousProjection===undefined)this.projections.delete(key);else this.projections.set(key,previousProjection);throw e;}if(this.refs.get(target)?.inputs[index]?.owner.useDefault)this.refs.get(target).inputs[index].owner.useDefault=false;this.refresh();}
    connectFlow(key,target){const source=key.split(':')[0],r=this.refs.get(source),t=this.nodes.get(target);if(!r||!t||!t.execute||target===this.root)throw Error('需要执行输入引脚');if(key.endsWith(':next')&&!this.nodes.get(source).execute||key.includes(':branch:')&&!r.branches[Number(key.split(':').pop())])throw Error('执行输出不存在');const backup=new Map(this.flows);for(const [k,v]of this.flows)if(v===target)this.flows.delete(k);this.flows.set(key,target);try{this.validate();}catch(e){this.flows=backup;throw e;}this.refresh();}
    disconnect(kind,key){(kind==='value'?this.values:this.flows).delete(key);this.refresh();}
    remove(id){return this.removeMany([id]);}
    removeMany(ids){
      this.normalizeEntries();
      const removed=new Set([...ids].filter(id=>id!==this.root&&this.nodes.has(id)));
      // Nested declarations belong to their containing entry / branch. Never
      // promote them to globals when that containing card is deleted.
      let expanded=true;while(expanded){expanded=false;for(const r of this.nodes.values())if(r.node.kind==='fn'&&removed.has(r.entryScope?.split(':')[0])&&!removed.has(r.id)){removed.add(r.id);expanded=true;}}
      // Delete unshared inline defaults with their owning cards. Visible or
      // shared value nodes remain available for reconnection.
      const owners=new Map(),uses=new Map(),queue=[...removed];
      for(const [key,id]of this.values){const owner=key.split(':')[0];if(!owners.has(owner))owners.set(owner,[]);owners.get(owner).push(id);uses.set(id,(uses.get(id)||0)+1);}
      for(let index=0;index<queue.length;index++)for(const id of owners.get(queue[index])||[]){
        const remaining=uses.get(id)-1;uses.set(id,remaining);
        if(!remaining&&!removed.has(id)&&id!==this.root&&this.nodes.get(id)?.inline){removed.add(id);queue.push(id);}
      }
      for(const id of removed)this.nodes.delete(id);
      for(const map of [this.values,this.flows])for(const [key,id]of map)if(removed.has(key.split(':')[0])||removed.has(id))map.delete(key);
      this.refresh();return removed;
    }
    source(options={}){this.markPure();this.validate();let counter=0;const names=new Set();for(const r of this.nodes.values()){if(r.node.name)names.add(r.node.name);for(const p of r.node.params||[])names.add(p.name);}const temporary=()=>{let name;do{name='__blueprintResult'+(++counter);}while(names.has(name));names.add(name);return name;};
      const name=value=>({kind:'name',name:value}),call=value=>({kind:'call',callee:name(value),args:[]}),declaration=(key,value)=>({kind:'let',declaration:'let',name:key,type:'any',value}),assign=(key,value)=>({kind:'expr',value:{kind:'assign',op:'=',left:name(key),right:value}});
      // A shared pure call (notably a multi-output query) is evaluated once for
      // each consuming expression. Lazy local getters preserve short-circuit
      // evaluation and start fresh on every loop condition / execution step.
      const sharedPure=(id,available)=>{
        const counts=new Map([[id,1]]),edges=new Map(),order=[],walk=key=>{
          if(!key||available.has(key)||edges.has(key))return;
          const r=this.nodes.get(key),children=[];edges.set(key,children);
          if(r&&!['fn','lambda'].includes(r.node.kind))G.slots(r.node).inputs.forEach((s,i)=>{const child=this.values.get(key+':'+i);if(!s.owner.useDefault&&child&&!available.has(child)){children.push(child);walk(child);}});
          order.push(key);
        };walk(id);
        for(const key of order.reverse())for(const child of edges.get(key))counts.set(child,Math.min(2,(counts.get(child)||0)+(counts.get(key)||0)));
        return new Map([...counts].filter(([key,count])=>count>1&&this.nodes.get(key)?.node.kind==='call'&&this.pureFor(this.nodes.get(key).node)).map(([key])=>[key,{getter:temporary(),ready:temporary(),result:temporary()}]));
      };
      const build=(id,available=new Map(),active=new Set(),memo=null,skip=null)=>{
        if(active.has(id))throw Error('积木递归连接');const r=this.nodes.get(id);if(!r)return G.literal(null);if(available.has(id))return name(available.get(id));
        if(!memo&&(G.expressions.has(r.node.kind)||r.node.kind==='expr')&&!['lambda'].includes(r.node.kind)){
          const shared=sharedPure(id,available);
          if(shared.size){
            const value=build(id,available,active,shared),body=[];
            for(const [key,item]of shared){body.push(declaration(item.ready,G.literal(false)),declaration(item.result,G.literal(null)),{kind:'fn',name:item.getter,params:[],type:'any',body:[{kind:'if',condition:{kind:'unary',op:'!',value:name(item.ready)},body:[assign(item.result,build(key,available,active,shared,key)),assign(item.ready,G.literal(true))],otherwise:[]},{kind:'return',value:name(item.result)}]});}
            body.push({kind:'return',value});return {kind:'call',callee:{kind:'lambda',params:[],body},args:[]};
          }
          memo=shared;
        }
        if(memo?.has(id)&&skip!==id)return call(memo.get(id).getter);
        const a=new Set(active);a.add(id);const n=copy(r.node),slot=G.slots(n);delete n._id;
        slot.inputs.forEach((s,i)=>{if(n.kind==='call'&&s.owner.useDefault)return;const key=id+':'+i,child=this.values.get(key),parameter=this.parameterValue(key,a);if(parameter){s.owner[s.key]=parameter;return;}if(child&&this.nodes.get(child)?.execute&&!available.has(child)&&[...this.flows.values()].includes(child))throw Error('返回值节点尚未接入当前执行流程');s.owner[s.key]=this.project(key,child?build(child,available,a,['lambda','fn'].includes(n.kind)?null:memo):G.literal(null));});
        if(n.kind==='call')n.args=n.args.filter(a=>!a.useDefault);slot.branches.forEach((b,i)=>b.owner[b.key]=sequence(id+':branch:'+i,new Map(available),a));return n.kind==='expr'?n.value:n;
      };
      const sequence=(key,available,active)=>{
        const result=[],seen=new Set(),emitted=new Set(),definitions=this.definitions(key).filter(r=>!options.excludeDefinitions?.has(r.id)),emit=before=>{for(const definition of definitions)if(!emitted.has(definition.id)&&definition.entryBefore===before){emitted.add(definition.id);result.push(build(definition.id,available,active));}};
        emit(undefined);let id=this.flows.get(key);while(id){if(seen.has(id)||active.has(id))throw Error('执行线循环');seen.add(id);emit(id);const n=build(id,available,active),value=n.kind==='expr'?n.value:n;if(G.expressions.has(value.kind)){if([...this.values.values()].includes(id)){const name=temporary();result.push({kind:'let',declaration:'let',name,type:'any',value});available.set(id,name);}else result.push({kind:'expr',value});}else result.push(n);id=this.flows.get(id+':next');}
        for(const definition of definitions)if(!emitted.has(definition.id))result.push(build(definition.id,available,active));return result;
      };
      return S.print({kind:'program',body:sequence(this.root+':branch:0',new Map(),new Set([this.root]))});
    }
  }
  root.SECMDBlueprint={Workspace,pack,unpack};if(typeof module!=='undefined')module.exports=root.SECMDBlueprint;
})(globalThis);
