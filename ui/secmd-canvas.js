(function(root){
  'use strict';
  const G=root.SECMDGraph,$=id=>document.getElementById(id),el=(tag,cls='',text='')=>{const n=document.createElement(tag);n.className=cls;n.textContent=text;return n;};
  class Canvas{
    constructor(options){
      this.options=options;this.selected=new Set();this.pending=null;this.marquee=null;this.wires=[];
      const scroll=$('graphScroll');scroll.tabIndex=0;
      scroll.addEventListener('dragover',e=>{if(e.dataTransfer.types.includes('application/semod-block')){e.preventDefault();e.dataTransfer.dropEffect='copy';}});
      scroll.addEventListener('drop',e=>{const raw=e.dataTransfer.getData('application/semod-block');if(!raw)return;e.preventDefault();try{options.drop(JSON.parse(raw),this.point(e));scroll.focus({preventScroll:true});}catch(err){options.status(err.message);}});
      scroll.addEventListener('pointerdown',e=>{
        if(e.button===1||(e.button===2&&!e.target.closest('.graph-node,.wire'))){
          e.preventDefault();scroll.focus({preventScroll:true});const x=e.clientX,y=e.clientY,left=scroll.scrollLeft,top=scroll.scrollTop;
          const move=p=>{scroll.scrollLeft=left+x-p.clientX;scroll.scrollTop=top+y-p.clientY;};
          const up=()=>{window.removeEventListener('pointermove',move);window.removeEventListener('pointerup',up);window.removeEventListener('pointercancel',up);};
          window.addEventListener('pointermove',move);window.addEventListener('pointerup',up);window.addEventListener('pointercancel',up);
        }else if(e.button===0&&!e.target.closest('.graph-node,.wire,input,select,textarea,button'))this.startMarquee(e);
      });
      scroll.addEventListener('contextmenu',e=>e.preventDefault());
      scroll.addEventListener('keydown',e=>{
        if(e.target.matches('input,select,textarea')||e.target.isContentEditable)return;
        if((e.ctrlKey||e.metaKey)&&!e.altKey&&['c','v'].includes(e.key.toLowerCase())){
          e.preventDefault();if(e.repeat)return;e.key.toLowerCase()==='c'?this.copySelection():void this.pasteSelection();return;
        }
        if(e.key==='Escape'){this.pending=null;this.marquee?.cancel();this.draw();}
        if(['Delete','Backspace'].includes(e.key)&&this.selected.size){e.preventDefault();this.deleteSelection();}
        if((e.ctrlKey||e.metaKey)&&e.key.toLowerCase()==='a'){e.preventDefault();this.selected=new Set([...$('nodes').children].map(n=>n.dataset.node));this.mark();}
      });
      scroll.addEventListener('wheel',e=>{if(!e.ctrlKey)return;e.preventDefault();const old=this.file.zoom;this.file.zoom=Math.max(40,Math.min(150,old+(e.deltaY<0?10:-10)));$('zoom').value=this.file.zoom;$('graphCanvas').style.transform='scale('+this.file.zoom/100+')';this.draw();options.persist();},{passive:false});
      window.addEventListener('pointermove',e=>{if(this.pending){this.pending.point=this.point(e);this.draw();}});
      window.addEventListener('pointerup',e=>{if(!this.pending)return;const port=document.elementFromPoint(e.clientX,e.clientY)?.closest('[data-port]');if(port){this.finish(port);return;}this.pending=null;this.draw();});
      window.addEventListener('pointercancel',()=>{this.pending=null;this.draw();});
    }
    startMarquee(event){
      if(!this.model||this.marquee)return;event.preventDefault();$('graphScroll').focus({preventScroll:true});
      const start=this.point(event),original=new Set(this.selected),additive=event.shiftKey||event.ctrlKey||event.metaKey;
      const box=el('div','graph-selection-box');box.setAttribute('aria-hidden','true');$('graphCanvas').append(box);
      if(!additive)this.selected.clear();this.mark();
      const move=e=>{
        const p=this.point(e),left=Math.min(start.x,p.x),top=Math.min(start.y,p.y),right=Math.max(start.x,p.x),bottom=Math.max(start.y,p.y);
        Object.assign(box.style,{left:left+'px',top:top+'px',width:(right-left)+'px',height:(bottom-top)+'px'});
        const selection=additive?new Set(original):new Set();
        if(Math.abs(e.clientX-event.clientX)+Math.abs(e.clientY-event.clientY)>3)for(const card of $('nodes').children){
          const pos=this.file.positions[card.dataset.node];
          if(pos&&pos.x<=right&&pos.x+card.offsetWidth>=left&&pos.y<=bottom&&pos.y+card.offsetHeight>=top)selection.add(card.dataset.node);
        }
        this.selected=selection;this.mark();
      };
      const finish=()=>{box.remove();window.removeEventListener('pointermove',move);window.removeEventListener('pointerup',up);window.removeEventListener('pointercancel',cancel);this.marquee=null;this.options.persist();};
      const up=e=>{move(e);finish();},cancel=()=>{this.selected=original;this.mark();finish();};
      this.marquee={cancel};window.addEventListener('pointermove',move);window.addEventListener('pointerup',up);window.addEventListener('pointercancel',cancel);
    }
    selectCard(id,event,drag=false){
      if(event.button!==0)return;
      const modifier=event.shiftKey||event.ctrlKey||event.metaKey;
      if(modifier){this.selected.has(id)?this.selected.delete(id):this.selected.add(id);}
      else if(!drag||!this.selected.has(id))this.selected=new Set([id]);
      this.mark();
      if(!event.target.closest('input,select,textarea,button'))$('graphScroll').focus({preventScroll:true});
    }
    dragCards(id,event){
      if(event.button!==0||event.target.closest('button,input,select'))return;
      event.stopPropagation();event.preventDefault();this.selectCard(id,event,true);
      if(!this.selected.has(id))return;
      const start={x:event.clientX,y:event.clientY},initial=new Map([...this.selected].map(key=>[key,{...this.file.positions[key]}]));
      const minX=Math.min(...[...initial.values()].map(p=>p.x)),minY=Math.min(...[...initial.values()].map(p=>p.y));let changed=false;
      const move=e=>{
        let dx=(e.clientX-start.x)/(this.file.zoom/100),dy=(e.clientY-start.y)/(this.file.zoom/100);
        if(!changed&&Math.abs(dx)+Math.abs(dy)<3)return;
        if(!changed){this.options.before();changed=true;}
        dx=Math.max(-minX,dx);dy=Math.max(-minY,dy);
        for(const [key,p]of initial){const pos=this.file.positions[key];pos.x=p.x+dx;pos.y=p.y+dy;const card=[...$('nodes').children].find(n=>n.dataset.node===key);if(card){card.style.left=pos.x+'px';card.style.top=pos.y+'px';}}
        this.extent();this.draw();
      };
      const finish=()=>{window.removeEventListener('pointermove',move);window.removeEventListener('pointerup',up);window.removeEventListener('pointercancel',up);if(changed)this.options.change();else this.options.persist();};
      const up=()=>finish();window.addEventListener('pointermove',move);window.addEventListener('pointerup',up);window.addEventListener('pointercancel',up);
    }
    deleteSelection(){
      const ids=[...this.selected].filter(id=>id!==this.model.root&&this.model.nodes.has(id));if(!ids.length)return;
      this.action(()=>{this.removeCards(ids);this.selected.clear();this.mark();});
    }
    point(e){const r=$('graphCanvas').getBoundingClientRect(),scale=this.file.zoom/100;return {x:Math.max(0,(e.clientX-r.left)/scale),y:Math.max(0,(e.clientY-r.top)/scale)};}
    mark(){for(const n of $('nodes').children){const selected=this.selected.has(n.dataset.node);n.classList.toggle('selected',selected);n.setAttribute('aria-selected',selected);}if(this.file)this.file.selectedNodes=[...this.selected];}
    action(fn){try{this.options.before();fn();this.options.change();}catch(e){this.options.status(e.message);this.render(this.model,this.file);}}
    port(kind,direction,id,key,label){const p=el('button','pin '+(kind==='exec'?'exec':'value')+' '+direction);p.dataset.port=kind;p.dataset.direction=direction;p.dataset.id=id;p.dataset.key=key;p.title=label+' · 拖动连接，Alt+点击或右键断开';p.setAttribute('aria-label',p.title);p.onpointerdown=e=>{e.stopPropagation();e.preventDefault();if(e.altKey||e.button===2){this.action(()=>this.disconnect(p));return;}if(e.button!==0)return;this.pending={port:p,point:this.point(e)};this.draw();};p.oncontextmenu=e=>{e.preventDefault();e.stopPropagation();};return p;}
    disconnect(p){const kind=p.dataset.port==='value'?'value':'exec',direction=p.dataset.direction,key=p.dataset.key,id=p.dataset.id,map=kind==='value'?this.model.values:this.model.flows;if(direction==='input'&&kind==='value')map.delete(key);else if(direction==='output'&&kind==='exec')map.delete(key);else for(const [k,v]of map)if(v===id&&(kind!=='value'||this.model.outputKey(id,k)===key))map.delete(k);this.model.refresh();}
    finish(p){const a=this.pending.port;this.pending=null;if(a===p){this.draw();return;}let out=a,input=p;if(out.dataset.direction==='input')[out,input]=[input,out];if(out.dataset.direction!=='output'||input.dataset.direction!=='input'||out.dataset.port!==input.dataset.port){this.options.status('请连接同类的输出和输入引脚');this.draw();return;}this.action(()=>{if(out.dataset.port==='value')this.model.connectValue(out.dataset.id,input.dataset.id,Number(input.dataset.key.split(':').pop()),out.dataset.output??null);else this.model.connectFlow(out.dataset.key,input.dataset.id);});}
    row(body,label,...controls){const row=el('div','node-field');row.dataset.fieldLabel=label;row.append(el('span','',label),...controls);body.append(row);return row;}
    parameterLabel(input,field){
      const label=el('button','parameter-label',String(input.label));label.title='修改'+(field.type==='parameter'?'参数名':'字段名');
      label.onclick=()=>{
        const editor=el('input','parameter-name-editor');editor.value=field.owner[field.key]??'';editor.setAttribute('aria-label',label.title);label.replaceWith(editor);editor.focus();editor.select?.();let done=false;
        const finish=commit=>{if(done)return;done=true;if(!commit){editor.replaceWith(label);return;}const value=editor.value.trim();if(field.type!=='parameter'&&!value){this.options.status('字段名不能为空');editor.replaceWith(label);return;}this.action(()=>field.owner[field.key]=value||null);};
        editor.onkeydown=e=>{if(e.key==='Enter'){e.preventDefault();finish(true);}if(e.key==='Escape'){e.preventDefault();e.stopPropagation();finish(false);}};editor.onblur=()=>finish(true);
      };return label;
    }
    control(field){let input;const current=field.owner[field.key];if(field.type==='boolean'){input=el('input');input.type='checkbox';input.checked=!!current;}else if(field.type==='function'){input=el('input');input.value=current??'';input.setAttribute('list','blueprint-functions');input.oninput=input.onfocus=()=>this.suggestList(input,$('blueprint-functions'),()=>this.options.entries().filter(e=>e.kind!=='constant').map(e=>({name:e.name,title:e.title})));}else if(['select','type','variable'].includes(field.type)){input=el('select');let options=field.options;if(field.type==='type')options=['any','string','bool','int','float','actor','class','object','string[]','int[]','object[]'];if(field.type==='variable')options=[...this.model.nodes.values()].flatMap(r=>['let','foreach','fn'].includes(r.node.kind)?[r.node.name]:['fn','lambda'].includes(r.node.kind)?r.node.params.map(p=>p.name):[]);if(field.type==='function')options=[...this.options.entries().map(e=>e.name),...this.model.nodes.values()].filter(e=>typeof e==='string'||e.node?.kind==='fn').map(e=>typeof e==='string'?e:e.node.name);for(const value of new Set([current,...(options||[])].filter(v=>v!==undefined))){const o=el('option','',value);o.value=value;input.append(o);}input.value=current;}else{input=el('input');input.value=current??'';input.type='text';}input.onchange=()=>{const value=field.type==='boolean'?input.checked:input.value;if(['identifier','function'].includes(field.type)&&!/^[\p{L}_$][\p{L}\p{N}_$]*$/u.test(value)){this.options.status('请输入有效名称');return;}this.action(()=>{if(field.key==='name'){const definition=[...this.model.nodes.values()].find(r=>['fn','lambda'].includes(r.node.kind)&&r.node.params.includes(field.owner));if(definition)for(const [key,source]of this.model.values)if(source===definition.id&&this.model.projections.get(key)===field.owner.name)this.model.projections.set(key,value);}field.owner[field.key]=value;if(field.type==='function'){const record=[...this.model.nodes.values()].find(r=>r.node.callee===field.owner),entry=this.options.entries().find(e=>e.name===value);if(record&&entry)this.model.edit(record.id,n=>{n.pure=!!entry.pure;n.scanned=!!entry.scanned;n.args=entry.parameters.map(p=>{const existing=n.args.find(a=>a.name===p.name);if(existing){if(entry.kind!=='local'||!p.value)existing.useDefault=false;return existing;}return {name:p.name,value:G.defaultValue(p),useDefault:entry.kind==='local'&&!!p.value};});});this.model.markPure();}});};return input;}
    suggestList(input,list,provider){if(!list)return;const query=String(input.value||'').toLowerCase();list.replaceChildren();let count=0;for(const entry of provider()){if(query&&!((entry.name+' '+entry.title).toLowerCase().includes(query)))continue;const option=el('option', '',entry.title||entry.name);option.value=entry.name;list.append(option);if(++count>=120)break;}}
    outputs(entry,node){
      if(!entry)return [{name:node.kind==='call'?'返回值':node.kind==='lambda'?'回调函数':'值',project:false}];
      if(!Array.isArray(entry.returns))return [{name:'返回值',type:'any',project:false}];
      const returns=entry.returns||[];
      if(!returns.length)return [{name:entry.kind==='native'?'执行结果':'返回值',type:'any',project:false}];
      const objectResult=['ue','ue-base'].includes(entry.kind)&&(returns.length>1||returns.some(p=>p.direction==='out'||p.direction==='inout'||p.is_out&&!p.is_return));
      const outputs=returns.map(p=>({...p,project:!!p.project||objectResult}));
      if(outputs.some(p=>p.project))outputs.push({name:'完整结果',type:'object',project:false});
      return outputs;
    }
    layout(model,file,visible){
      const visibleIds=new Set(visible.map(ref=>ref.id)),positions=file.positions||{};
      const occupied=()=>new Set(Object.entries(positions).filter(([id])=>visibleIds.has(id)).map(([,p])=>`${Math.round(p.x/20)}:${Math.round(p.y/20)}`));
      const put=(id,x,y)=>{if(!visibleIds.has(id)||positions[id])return;const used=occupied();let px=Math.max(30,Math.round(x/20)*20),py=Math.max(30,Math.round(y/20)*20);while(used.has(`${px/20}:${py/20}`))py+=220;positions[id]={x:px,y:py};const record=model.nodes.get(id);if(record)record.position=positions[id];};
      const walk=(id,x,y,seen=new Set())=>{if(!id||seen.has(id))return;seen.add(id);put(id,x,y);const ref=model.refs.get(id);if(!ref)return;
        ref.inputs.forEach((s,i)=>{const child=model.values.get(id+':'+i);if(child)walk(child,x-380,y+i*150,seen);});
        ref.branches.forEach((b,i)=>{let child=model.flows.get(id+':branch:'+i),row=0;while(child&&!seen.has(child)){walk(child,x+430,y+i*300+row*210,seen);child=model.flows.get(child+':next');row++;}});
      };
      walk(model.root,80,80);
      let index=0;for(const ref of model.refs.values())if(!positions[ref.id]){const column=index%4,row=Math.floor(index/4);put(ref.id,80+column*430,80+row*260);index++;}
      file.positions=positions;
    }
    literal(node,parameter,onEdit){const choices=parameter?.enum_values||parameter?.options;if(choices?.length){const input=el('select');for(const c of choices){const v=c.value??c,o=el('option','',c.label||c.name||String(v));o.value=JSON.stringify(v);input.append(o);}input.value=JSON.stringify(node.value);input.onchange=()=>this.action(()=>{node.value=JSON.parse(input.value);onEdit?.();});return input;}const input=el('input');input.type=typeof node.value==='boolean'?'checkbox':typeof node.value==='number'?'number':'text';input.step='any';if(input.type==='checkbox')input.checked=node.value;else input.value=node.value??'';input.placeholder=node.value===null?'null / 可连接返回值':'';input.onchange=()=>this.action(()=>{node.value=input.type==='checkbox'?input.checked:input.type==='number'?Number(input.value):input.value;onEdit?.();});if(parameter&&/actor|class|object/i.test(parameter.type||'')&&this.options.developer()){const list=el('datalist');list.id='classes-'+crypto.randomUUID();input.oninput=input.onfocus=()=>this.suggestList(input,list,()=>this.options.classes().map(c=>({name:c.full_name,title:c.name})));this.suggestList(input,list,()=>this.options.classes().map(c=>({name:c.full_name,title:c.name})));input.setAttribute('list',list.id);const wrap=el('div','node-value');wrap.append(input,list);return wrap;}return input;}

    parameterFor(ref,input,index){
      if(ref.node.kind!=='call'||ref.node.callee.kind!=='name')return null;
      const entry=this.entriesByName.get(ref.node.callee.name);
      return entry?.parameters?.find((p,j)=>input.owner.name?p.name===input.owner.name:j===index);
    }
    structView(model){
      const uses=new Map(),embedded=new Map(),hidden=new Set();
      this.entriesByName=new Map();for(const entry of this.options.entries())if(!this.entriesByName.has(entry.name))this.entriesByName.set(entry.name,entry);
      for(const id of model.values.values())uses.set(id,(uses.get(id)||0)+1);
      const scalar=(key,depth=0)=>{
        const id=model.values.get(key),r=model.nodes.get(id);
        if(!r||model.projections.has(key)||r.execute||depth>8)return null;
        if(r.inline&&(uses.get(id)||0)===1&&r.node.kind==='literal'&&typeof r.node.value==='number'&&Number.isFinite(r.node.value))return {id,value:r.node.value};
        if(r.node.kind==='unary'&&['+','-'].includes(r.node.op)&&(uses.get(id)||0)===1){const v=scalar(id+':0',depth+1);if(v)return {id,value:r.node.op==='-'?-v.value:v.value,signed:true};}
        return null;
      };
      const visit=(ref,index,parameter,depth=0)=>{
        const key=ref.id+':'+index,id=model.values.get(key),child=model.refs.get(id);
        if(depth>12||!parameter?.fields?.length||!child||child.execute||model.projections.has(key)||(uses.get(id)||0)!==1)return;
        if(child.node.kind==='call'){
          const name=child.node.callee?.name,entry=this.entriesByName.get(name);
          // Only the language's pure constructors can be folded into a
          // parameter. Never hide a game query or a shadowing user function.
          if(!['Vector','Rotator','Quat','Transform'].includes(name)||entry?.kind!=='builtin'||model.shadows.has(name)||!child.node.pure||child.inputs.length!==entry.parameters.length)return;
          const fields=entry.parameters.map((p,i)=>({...p,name:child.inputs[i].owner.name||p.name}));
          parameter={...parameter,type:'F'+name,fields};
        }else if(child.node.kind!=='object')return;
        const info={key,ref:child,parameter,separate:!!model.nodes.get(ref.id).separateStructs?.[index]};
        embedded.set(key,info);if(info.separate)return;hidden.add(id);
        child.inputs.forEach((input,i)=>{
          const field=parameter.fields.find(f=>f.name===input.owner.name)||parameter.fields[i];
          visit(child,i,field,depth+1);
          const v=scalar(id+':'+i);if(v?.signed)hidden.add(v.id);
        });
      };
      for(const ref of model.refs.values())if(ref.node.kind==='call')ref.inputs.forEach((input,i)=>visit(ref,i,this.parameterFor(ref,input,i)));
      return {uses,embedded,hidden,scalar};
    }
    visibleRefs(model){
      this.structs=this.structView(model);
      return [...model.refs.values()].filter(r=>!this.structs.hidden.has(r.id)&&(!r.inline||(this.structs.uses.get(r.id)||0)>1));
    }
    removeCards(ids){
      const removed=new Set(ids),view=this.structView(this.model);let changed=true;
      while(changed){changed=false;for(const [key,id]of this.model.values)if(view.hidden.has(id)&&removed.has(key.split(':')[0])&&!removed.has(id)){removed.add(id);changed=true;}}
      const result=this.model.removeMany(removed);for(const id of result)delete this.file.positions[id];return result;
    }
    copySelection(){
      const selected=[...this.selected].filter(id=>id!==this.model.root&&this.model.nodes.has(id));if(!selected.length){this.options.status('请先选中要复制的积木');return;}
      const ids=new Set(selected),view=this.structView(this.model);let changed=true;
      while(changed){changed=false;for(const [key,id]of this.model.values)if(ids.has(key.split(':')[0])&&!ids.has(id)&&!this.model.projections.has(key)&&(view.hidden.has(id)||this.model.nodes.get(id)?.inline&&(view.uses.get(id)||0)===1)){ids.add(id);changed=true;}}
      const fragment=this.model.copyNodes(ids);fragment.selection=selected;fragment.sourceFile=this.file.id;
      this.clipboard=fragment;this.clipboardPasteCount=0;
      const text='SEMOD_BLUEPRINT_CLIPBOARD_V1\n'+JSON.stringify(fragment);
      // The in-memory copy also works when WebView clipboard access is denied.
      this.clipboardWrite=Promise.resolve().then(()=>globalThis.navigator?.clipboard?.writeText(text)).catch(()=>{});
      this.options.status('已复制 '+selected.length+' 个积木（包含节点内参数与内部引线）');
    }
    async pasteSelection(){
      if(this.pasting)return;this.pasting=true;const file=this.file;
      try{
        await this.clipboardWrite;let fragment=this.clipboard;
        let text;try{text=await globalThis.navigator?.clipboard?.readText();}catch(error){if(!fragment)throw error;}
        if(typeof text==='string'){if(text.length>8*1024*1024||!text.startsWith('SEMOD_BLUEPRINT_CLIPBOARD_V1\n'))throw Error('剪贴板没有积木副本');fragment=JSON.parse(text.slice('SEMOD_BLUEPRINT_CLIPBOARD_V1\n'.length));}
        if(!fragment)throw Error('请先复制积木');if(this.file!==file)throw Error('文件已切换，请在目标文件重新粘贴');
        const count=(this.clipboardPasteCount||0)+1,scroll=$('graphScroll'),zoom=this.file.zoom/100;
        const positions=fragment.nodes.map(r=>r.position).filter(p=>Number.isFinite(p?.x)&&Number.isFinite(p?.y));
        const offset=fragment.sourceFile===file.id?{x:40*count,y:40*count}:{x:scroll.scrollLeft/zoom+80-(positions.length?Math.min(...positions.map(p=>p.x)):50),y:scroll.scrollTop/zoom+80-(positions.length?Math.min(...positions.map(p=>p.y)):50)};
        this.action(()=>{
          const map=this.model.pasteNodes(fragment,offset);for(const id of map.values())this.file.positions[id]={...this.model.nodes.get(id).position};
          const selection=Array.isArray(fragment.selection)?fragment.selection:fragment.nodes.map(r=>r.id);this.selected=new Set(selection.map(id=>map.get(id)).filter(Boolean));this.file.selectedNodes=[...this.selected];
          this.clipboardPasteCount=count;
        });
        $('graphScroll').focus({preventScroll:true});
      }catch(error){this.options.status(error.message||'无法粘贴积木');}finally{this.pasting=false;}
    }
    structToggle(ref,index,info){
      const b=el('button','struct-toggle',info.separate?'合并到节点':'独立节点');
      b.title=info.separate?'把此结构体的参数放回当前节点编辑，保持原有引线':'把结构体显示为独立积木，保持原有引线';
      b.onclick=()=>this.action(()=>{const r=this.model.nodes.get(ref.id);r.separateStructs||={};r.separateStructs[index]=!info.separate;});return b;
    }
    initializeStruct(ref,index,parameter){
      this.action(()=>{const id=this.model.import(G.defaultValue(parameter));this.model.values.set(ref.id+':'+index,id);this.model.projections.delete(ref.id+':'+index);if(ref.node.kind==='call')ref.inputs[index].owner.useDefault=false;this.model.refresh();});
    }
    numericEditor(value,write,label){
      const input=el('input');input.type='number';input.step='any';input.value=value??'';input.placeholder='未连接';input.setAttribute('aria-label',label);
      input.onchange=()=>{const number=Number(input.value);if(!String(input.value).trim()||!Number.isFinite(number)||input.validity?.badInput){this.options.status('请输入有限数值');input.value=value??'';return;}this.action(()=>write(number));};return input;
    }
    writeScalar(key,value){
      const current=this.model.nodes.get(this.model.values.get(key)),number=value<0?{kind:'unary',op:'-',value:G.literal(-value)}:G.literal(value);
      if(current&&(this.structs.uses.get(current.id)||0)===1&&!this.model.projections.has(key)){
        // edit() preserves connected slots. Remove an old unary slot before
        // changing its magnitude, otherwise it would retain the old operand.
        const obsolete=[];let previous=current;
        while(previous?.node.kind==='unary'){
          const next=this.model.nodes.get(this.model.values.get(previous.id+':0'));
          if(!next||(this.structs.uses.get(next.id)||0)!==1)break;
          obsolete.push(next.id);previous=next;
        }
        if(current.node.kind==='unary')this.model.edit(current.id,n=>{for(const k of Object.keys(n))delete n[k];Object.assign(n,G.literal(0));});
        this.model.edit(current.id,n=>{for(const k of Object.keys(n))delete n[k];Object.assign(n,number);});current.inline=number.kind==='literal';
        if(obsolete.length)this.model.removeMany(obsolete);
      }else{this.model.values.set(key,this.model.import(number));this.model.projections.delete(key);this.model.refresh();}
    }
    quaternionValues(info){
      if(!/\bF?Quat\b/i.test(info.parameter.type||'')||info.ref.inputs.length!==4)return null;
      const result={};for(const [i,input]of info.ref.inputs.entries()){
        const name=info.parameter.fields[i]?.name||input.label;if(!['X','Y','Z','W'].includes(name))return null;
        const v=this.structs.scalar(info.ref.id+':'+i);if(!v)return null;result[name]=v.value;
      }
      return Math.abs(Object.values(result).reduce((s,n)=>s+n*n,0)-1)<.0001?result:null;
    }
    renderStruct(body,info,onEdit){
      const wrap=el('div','node-struct');wrap.dataset.structSource=info.ref.id;body.append(wrap);
      const q=this.quaternionValues(info),record=this.model.nodes.get(info.ref.id);
      if(q){
        const toggle=el('button','struct-toggle rotation-format',record.rawQuaternion?'三轴角度':'四元数引脚');
        toggle.title='三轴角度：X=Roll、Y=Pitch、Z=Yaw，单位度；四元数保留 X/Y/Z/W 原始输入及引脚';
        toggle.onclick=()=>this.action(()=>record.rawQuaternion=!record.rawQuaternion);wrap.append(toggle);
        if(!record.rawQuaternion){
          const angles=G.quatToEuler(q),grid=el('div','node-struct-grid');grid.dataset.rotation='euler';
          for(const axis of ['X','Y','Z']){
            const cell=el('label','struct-component axis-'+axis.toLowerCase()),label=el('span','struct-axis',axis);cell.title=axis+' / '+({X:'Roll',Y:'Pitch',Z:'Yaw'}[axis])+'（度）';
            const input=this.numericEditor(Number(angles[axis].toFixed(8)),value=>{
              // Read the unrounded angles; change only the edited axis.
              const next=G.eulerToQuat({...angles,[axis]:value});
              info.ref.inputs.forEach((field,i)=>this.writeScalar(info.ref.id+':'+i,next[info.parameter.fields[i]?.name||field.label]));onEdit?.();
            },cell.title);cell.append(label,input);grid.append(cell);
          }
          wrap.append(grid);return;
        }
      }
      let grid=null;
      info.ref.inputs.forEach((input,i)=>{
        const key=info.ref.id+':'+i,parameter=info.parameter.fields.find(f=>f.name===input.owner.name)||info.parameter.fields[i],fieldName=parameter?.name||input.label;
        if(parameter?.fields?.length){grid=null;this.renderInput(wrap,info.ref,input,i,parameter,onEdit,true);return;}
        if(!grid){const axes=info.parameter.fields.every(p=>/^(?:X|Y|Z|W|Pitch|Yaw|Roll|R|G|B|A)$/.test(p.name));grid=el('div','node-struct-grid'+(axes?'':' struct-fields'));wrap.append(grid);}
        const cell=el('div','struct-component axis-'+String(fieldName).toLowerCase()),pin=this.port('value','input',info.ref.id,key,fieldName),label=el('span','struct-axis',fieldName);
        cell.append(pin,label);const child=this.model.nodes.get(this.model.values.get(key)),number=this.structs.scalar(key);
        if(number||!child&&/^(?:number|float|double|int\d*)$/i.test(parameter?.type||''))cell.append(this.numericEditor(number?.value,value=>{this.writeScalar(key,value);onEdit?.();},fieldName));
        else if(child?.inline&&(this.structs.uses.get(child.id)||0)===1&&!this.model.projections.has(key))cell.append(this.literal(child.node,parameter,onEdit));
        else cell.append(el('small','',child?'已连接':'未连接'));
        grid.append(cell);
      });
    }
    renderInput(body,ref,input,index,parameter,onEdit,structured=false){
      const key=ref.id+':'+index,child=this.model.nodes.get(this.model.values.get(key)),info=this.structs.embedded.get(key),pin=this.port('value','input',ref.id,key,input.label);
      if(this.model.isEntry(ref.id))pin.classList.add('entry-default');
      const field=ref.fields.find(f=>f.owner===input.owner&&f.key==='name'),knownCall=ref.node.kind==='call'&&ref.node.callee.kind==='name'&&this.entriesByName.has(ref.node.callee.name);
      const label=!structured&&(ref.node.kind==='object'||ref.node.kind==='call'&&!knownCall)&&field?this.parameterLabel(input,field):input.label;
      const row=typeof label==='string'?this.row(body,label,pin):el('div','node-field');
      if(typeof label!=='string'){row.append(label,pin);body.append(row);}
      if(info){row.classList.add('struct-header');row.append(this.structToggle(ref,index,info));if(!info.separate)this.renderStruct(body,info,onEdit);else row.append(el('small','','已连接'));}
      else if(parameter?.fields?.length&&(!child||child.node.kind==='literal'&&child.node.value===null)){
        const b=el('button','struct-toggle','设置结构体');b.onclick=()=>this.initializeStruct(ref,index,parameter);row.append(b);
      }else if(child?.inline&&(this.structs.uses.get(child.id)||0)===1&&!this.model.projections.has(key))row.append(this.literal(child.node,parameter,onEdit));
      else row.append(el('small','',child?'已连接':'未连接'));
      return row;
    }

    memberKey(node,child,fields){
      const current=child?.node?.value??node.key?.value??'';
      if(!fields?.length)return child?this.literal(child.node,null,()=>{node.key=child.node;}):this.literal(node.key||G.literal(''),null,()=>{});
      const input=el('select','member-field-select');for(const field of fields){const option=el('option','',field.name+' · '+(field.display_type||field.type||'any'));option.value=field.name;input.append(option);}if(!fields.some(field=>String(field.name)===String(current))){const option=el('option','',String(current));option.value=String(current);input.prepend(option);}input.value=String(current);input.title='选择结构体字段';input.onchange=()=>this.action(()=>{if(child)child.node.value=input.value;else node.key=G.literal(input.value);});return input;
    }
    render(model,file){this.marquee?.cancel();this.model=model;this.file=file;this.selected=new Set((file.selectedNodes||[]).filter(id=>model.nodes.has(id)));this.pending=null;const host=$('nodes');host.replaceChildren();model.markPure();model.refresh();let functions=$('blueprint-functions');if(!functions){functions=el('datalist');functions.id='blueprint-functions';$('graphPanel').append(functions);}functions.replaceChildren();let count=0,width=1400,height=900;const columns=[50,50,50];const visible=this.visibleRefs(model),uses=this.structs.uses;for(const ref of visible){const n=ref.node,record=model.nodes.get(ref.id);const pos=file.positions[ref.id]||record.position||{x:50+(count%3)*340,y:columns[count%3]};const column=count%3;file.positions[ref.id]=pos;record.position=pos;count++;const card=el('article','graph-node'+(this.selected.has(ref.id)?' selected':''));card.dataset.node=ref.id;card.style.left=pos.x+'px';card.style.top=pos.y+'px';card.onpointerdown=e=>{e.stopPropagation();this.selectCard(ref.id,e);};const title=el('header','node-title');if(record.execute)title.append(this.port('exec','input',ref.id,ref.id,'执行输入'));title.append(el('span','node-caption',n.kind==='program'?'开始 / 主流程':n.kind==='call'?(this.options.entries().find(e=>e.name===n.callee.name)?.title||n.callee.name||'函数值调用'):n.kind==='name'&&this.options.entries().some(e=>e.kind==='constant'&&e.name===n.name)?'常量 · '+n.name:n.kind==='fn'?'函数入口 · '+n.name:n.kind==='lambda'?'回调入口':G.labels[n.kind]||n.kind));if(model.isEntry(ref.id)){const next=this.port('exec','output',ref.id,ref.id+':branch:0',n.kind==='program'?'进入主流程':'进入函数体');next.classList.add('node-next');title.append(next);}else if(record.execute){const next=this.port('exec','output',ref.id,ref.id+':next','继续执行');next.classList.add('node-next');title.append(next);}title.onpointerdown=e=>this.dragCards(ref.id,e);card.append(title);const body=el('div','node-body');card.append(body);if(ref.inputs.some((_,i)=>{const info=this.structs.embedded.get(ref.id+':'+i);return info&&!info.separate;}))card.classList.add('has-inline-struct');const outputNode=n.kind==='expr'?model.nodes.get(model.values.get(ref.id+':0'))?.node:n,entry=outputNode?.kind==='name'?this.options.entries().find(e=>e.kind==='constant'&&e.name===outputNode.name):outputNode?.kind==='call'&&this.options.entries().find(e=>e.name===outputNode.callee.name);if(entry)this.options.info(title,entry);if(n.kind==='literal'){const type=el('select');for(const t of ['string','number','boolean','null']){const o=el('option','',t);o.value=t;type.append(o);}type.value=n.value===null?'null':typeof n.value;type.onchange=()=>this.action(()=>n.value={string:'',number:0,boolean:false,null:null}[type.value]);this.row(body,'类型',type);this.row(body,'值',this.literal(n));}else for(const field of ref.fields){if(entry?.kind==='constant')continue;if(n.kind==='object'||n.kind==='call'&&field.type==='parameter'||entry&&n.kind==='call'&&field.type==='function')continue;this.row(body,field.label,this.control(field));}
      ref.inputs.forEach((input,i)=>{const parameter=this.parameterFor(ref,input,i),row=this.renderInput(body,ref,input,i,parameter,()=>{if(n.kind==='call')input.owner.useDefault=false;});if(n.kind==='call'&&parameter?.value){const toggle=el('input');toggle.type='checkbox';toggle.checked=!!input.owner.useDefault;toggle.title='使用自定义函数默认值（在函数内部求值）';toggle.onchange=()=>this.action(()=>input.owner.useDefault=toggle.checked);const label=el('label','default-option','默认');label.prepend?label.prepend(toggle):label.append(toggle);row.append(label);row.classList.toggle('using-default',!!input.owner.useDefault);}});ref.branches.forEach((b,i)=>{if(!model.isEntry(ref.id)||i!==0)this.row(body,b.label,this.port('exec','output',ref.id,ref.id+':branch:'+i,b.label));});if(['fn','lambda'].includes(n.kind)&&n.params.length){const parameters=el('div','node-outputs entry-parameters');for(const parameter of n.params){const pin=this.port('value','output',ref.id,ref.id+':parameter:'+encodeURIComponent(parameter.name),parameter.name);pin.dataset.output=parameter.name;pin.dataset.parameter='true';const row=this.row(parameters,parameter.name,pin);row.classList.add('node-output');pin.title=parameter.name+': '+(parameter.type||'any')+' · 本次函数调用传入的参数';}body.append(parameters);}if(model.isValueSource(ref.id)&&n.kind!=='fn'){const returns=this.outputs(entry,outputNode||n),outputs=el('div','node-outputs');for(const result of returns){const key=result.project?ref.id+':output:'+encodeURIComponent(result.name):ref.id,p=this.port('value','output',ref.id,key,result.name);if(result.project)p.dataset.output=result.name;const row=this.row(outputs,result.name,p);row.classList.add('node-output');if(entry)this.options.info(row,{...entry,title:result.name,description:(result.display_type||result.type||'any')+' · '+(entry.description||'')});}body.append(outputs);}const actions=el('div','node-actions');if(n.kind==='return'){const multi=el('button','','命名多返回值');multi.title='连接一个对象积木，每个字段成为自定义函数的返回引脚';multi.onclick=()=>this.action(()=>{const key=ref.id+':0',source=model.nodes.get(model.values.get(key));if(source?.node.kind==='object')return;const object=model.add('object',{x:pos.x+330,y:pos.y+80});model.edit(object,node=>{node.entries=[{name:'Result1',value:G.literal(null)},{name:'Result2',value:G.literal(null)}];});model.connectValue(object,ref.id,0);});actions.append(multi);}if(n.kind==='call'&&n.callee.kind==='name'){const b=el('button','','函数引脚');b.title='通过返回值引线提供被调用函数';b.onclick=()=>this.action(()=>model.edit(ref.id,()=>n.callee=G.literal(null)));actions.append(b);}if(['fn','lambda'].includes(n.kind)){for(const [text,remove]of [['+ 参数',false],['− 参数',true]]){const b=el('button','',text);b.disabled=remove&&!n.params.length;b.onclick=()=>this.action(()=>model.edit(ref.id,()=>{if(remove)n.params.pop();else n.params.push({name:'arg'+(n.params.length+1),type:'any',value:null});}));actions.append(b);}const defaults=el('button','','默认值');defaults.title='为尚未设置默认值的参数添加默认值';defaults.onclick=()=>this.action(()=>model.edit(ref.id,()=>{for(const p of n.params)if(!p.value)p.value=G.literal(null);}));actions.append(defaults);}
      if(['array','object','switch'].includes(n.kind)||n.kind==='call'&&!entry){for(const [label,remove]of [['+',false],['−',true]]){const b=el('button','',label);b.title=remove?'移除末尾元素 / 参数 / 分支':'添加元素 / 参数 / 分支';b.onclick=()=>this.action(()=>model.edit(ref.id,()=>{if(remove){(n.items||n.entries||n.cases||n.args).pop();}else{if(n.kind==='array')n.items.push(G.literal(null));if(n.kind==='object')n.entries.push({name:'key'+n.entries.length,value:G.literal(null)});if(n.kind==='switch')n.cases.push({test:G.literal(null),body:[]});if(n.kind==='call')n.args.push({name:null,value:G.literal(null)});}}));actions.append(b);}}
      if(n.kind!=='program'){if(G.expressions.has(n.kind)&&!record.execute&&!n.pure&&!model.isEntry(ref.id)){const b=el('button','','执行引脚');b.title='允许把此表达式接入执行流程';b.onclick=()=>this.action(()=>record.execute=true);actions.append(b);}const b=el('button','danger','删除');b.onclick=()=>this.action(()=>this.removeCards([ref.id]));actions.append(b);}card.append(actions);host.append(card);if(n.kind==='member'){const fields=model.memberFields(ref.id),keyChild=model.nodes.get(model.values.get(ref.id+':1'));if(fields.length&&keyChild?.inline){const row=[...body.children].find(item=>item.dataset.fieldLabel==='键 / 下标');const old=row?.querySelector('input');if(old)old.replaceWith(this.memberKey(n,keyChild,fields));}}columns[column]=Math.max(columns[column],pos.y+card.offsetHeight+50);width=Math.max(width,pos.x+350);height=Math.max(height,pos.y+400);}
      $('graphCanvas').style.width=width+'px';$('graphCanvas').style.height=height+'px';$('graphCanvas').style.transform='scale('+file.zoom/100+')';requestAnimationFrame(()=>{this.extent();this.draw();});this.options.persist();}
    extent(){const visible=this.visibleRefs(this.model);const defaults=new Set([50,390,730]);const auto=visible.length>2&&visible.every(ref=>defaults.has(Number(this.file.positions[ref.id]?.x)));if(auto){for(const ref of visible){delete this.file.positions[ref.id];const record=this.model.nodes.get(ref.id);if(record)record.position=null;}}this.layout(this.model,this.file,visible);for(const card of $('nodes').children){const p=this.file.positions[card.dataset.node];if(p){card.style.left=p.x+'px';card.style.top=p.y+'px';}}let width=1400,height=900;for(const n of $('nodes').children){const p=this.file.positions[n.dataset.node];width=Math.max(width,p.x+n.offsetWidth+100);height=Math.max(height,p.y+n.offsetHeight+100);}$('graphCanvas').style.width=width+'px';$('graphCanvas').style.height=height+'px';}
    draw(){if(!this.model)return;const svg=$('wires');svg.replaceChildren();const ports=[...$('nodes').querySelectorAll('[data-port]')];for(const p of ports){p.classList.toggle('connected',false);p.dataset.connected='false';}const connect=(a,b)=>{if(!a||!b)return;for(const p of [a,b]){p.classList.toggle('connected',true);p.dataset.connected='true';}};const find=(kind,dir,key)=>ports.find(p=>p.dataset.port===kind&&p.dataset.direction===dir&&(dir==='input'&&kind==='exec'?p.dataset.id:p.dataset.key)===key);const position=p=>{const r=p.getBoundingClientRect(),c=$('graphCanvas').getBoundingClientRect(),scale=this.file.zoom/100;return {x:(r.left+r.width/2-c.left)/scale,y:(r.top+r.height/2-c.top)/scale};};const path=(a,b,kind,key,pending=false)=>{if(!a||!b)return;const p=document.createElementNS('http://www.w3.org/2000/svg','path'),bend=Math.max(65,Math.abs(a.x-b.x)*.45);p.setAttribute('d',`M ${a.x} ${a.y} C ${a.x+bend} ${a.y}, ${b.x-bend} ${b.y}, ${b.x} ${b.y}`);p.setAttribute('class','wire '+kind+(pending?' pending':''));p.setAttribute('tabindex','0');p.setAttribute('aria-label','双击或右键断开引线');const remove=e=>{e.preventDefault();e.stopPropagation();this.action(()=>this.model.disconnect(kind==='value'?'value':'exec',key));};p.ondblclick=remove;p.oncontextmenu=remove;p.onkeydown=e=>{if(['Delete','Backspace'].includes(e.key))remove(e);};svg.append(p);};for(const [key,id]of this.model.values){const a=find('value','output',this.model.outputKey(id,key)),b=find('value','input',key);connect(a,b);path(a&&position(a),b&&position(b),'value',key);}for(const [key,id]of this.model.flows){const a=find('exec','output',key),b=find('exec','input',id);connect(a,b);path(a&&position(a),b&&position(b),'exec',key);}if(this.pending){const a=position(this.pending.port),b=this.pending.point;this.pending.port.dataset.direction==='output'?path(a,b,this.pending.port.dataset.port,'',true):path(b,a,this.pending.port.dataset.port,'',true);}}
  }
  root.SECMDBlueprintCanvas=Canvas;
})(globalThis);
