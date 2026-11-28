(function(root){
  'use strict';
  const CN=/[\u3400-\u9fff]/,catalog=new Map(),templates=[],textState=new WeakMap(),attributeState=new WeakMap();
  const attributes=['title','placeholder','aria-label','aria-description','alt'];
  const opaque='[data-no-i18n],[data-runtime-value],.player-name,.server-name,.raw-runtime,.coding-ai-markdown,.coding-ai-step-body pre,#source,#gutter,#log';
  const excluded='script,style,textarea,code,'+opaque;
  let selected='system',observer,queued=false,applying=false,revision=0,configRevision=0;const dirty=new Set();
  const english=()=>selected==='en-US'||selected==='system'&&!/^zh(?:-|$)/i.test(root.navigator?.language||'');
  const escape=s=>s.replace(/[.*+?^${}()|[\]\\]/g,'\\$&');
  function merge(data){for(const [source,target]of Object.entries(data||{})){if(typeof target!=='string'||CN.test(target))continue;const key=source.trim(),value=target.trim();if(!key||!value)continue;catalog.set(key,value);}templates.length=0;
    for(const [source,target]of catalog){if(!/\{\d+\}/.test(source))continue;const slots=[];let at=0,pattern='^';for(const m of source.matchAll(/\{(\d+)\}/g)){pattern+=escape(source.slice(at,m.index))+'([\\s\\S]*?)';slots.push(m[1]);at=m.index+m[0].length;}pattern+=escape(source.slice(at))+'$';templates.push({source,target,slots,re:new RegExp(pattern),specificity:source.replace(/\{\d+\}/g,'').length});}
    templates.sort((a,b)=>b.specificity-a.specificity);revision++;schedule(document.documentElement);
  }
  function translate(value){const source=String(value??'');if(!english()||!CN.test(source))return source;const leading=source.match(/^\s*/)[0],trailing=source.match(/\s*$/)[0],core=source.trim();if(!core)return source;
    if(catalog.has(core))return leading+catalog.get(core)+trailing;
    for(const t of templates){const m=t.re.exec(core);if(m){const values=new Map(t.slots.map((key,i)=>[key,m[i+1]]));return leading+t.target.replace(/\{(\d+)\}/g,(_,key)=>values.get(key)??'{'+key+'}')+trailing;}}
    // Concatenated status lines consist of application literals plus opaque
    // runtime values. Translate catalogued literal spans only. Never delete
    // unknown text or rename objects, code identifiers, paths or input values.
    if(core.includes('\n'))return source.split('\n').map(line=>translate(line)).join('\n');
    if(/^(?:Class |Function |[A-Za-z]:[\\/]|\/(?:Game|Script|Engine)\/|https?:\/\/)/.test(core))return source;
    // Only whole catalogued CJK runs are translated here. They are the literal
    // fragments used by concatenated counters/status lines. Unknown spans are
    // retained; we never strip CJK or partially rewrite an unknown name.
    let changed=false;const result=source.replace(/[\u3400-\u9fff]+/g,part=>{const target=catalog.get(part);if(target){changed=true;return target;}return part;});
    return changed?result.replace(/：/g,': ').replace(/，/g,', ').replace(/。/g,'. '):source;
  }
  function skip(node){return !!node?.closest?.(excluded);}
  function resourceLabel(value){const source=String(value??'');if(!english())return source;const at=source.indexOf('　｜　');return at>=0?source.slice(0,at)+'　｜　'+translate(source.slice(at+3)):source;}
  function text(node){const parent=node.parentElement;if(!parent)return;if(parent.hasAttribute?.('data-i18n-resource')){const next=resourceLabel(parent.getAttribute('data-i18n-resource'));if(node.nodeValue!==next)node.nodeValue=next;return;}if(skip(parent))return;const current=node.nodeValue||'',old=textState.get(node),source=old&&current===old.last?old.source:current,next=translate(source);if(next!==current)node.nodeValue=next;textState.set(node,{source,last:next});}
  function attrs(node){if(!node?.getAttribute||node.closest?.(opaque+' ,script,style,code'))return;let saved=attributeState.get(node);for(const key of attributes){if(!node.hasAttribute(key))continue;const current=node.getAttribute(key)||'',old=saved?.[key],source=old&&current===old.last?old.source:current,next=translate(source);if(next!==current)node.setAttribute(key,next);(saved||={})[key]={source,last:next};}if(saved)attributeState.set(node,saved);}
  const observe=()=>observer?.observe(document.documentElement,{subtree:true,childList:true,characterData:true,attributes:true,attributeFilter:attributes});
  function translateDom(host=document.documentElement){if(!host)return;if(host.nodeType===3){text(host);return;}attrs(host);if(skip(host))return;const walker=document.createTreeWalker(host,4);while(walker.nextNode())text(walker.currentNode);host.querySelectorAll?.('[title],[placeholder],[aria-label],[aria-description],[alt]').forEach(attrs);}
  function flush(){queued=false;const roots=[...dirty];dirty.clear();observer?.disconnect();applying=true;try{for(const n of roots){if(n.isConnected!==false)translateDom(n);}}finally{applying=false;observe();}}
  function schedule(node){if(!node||applying)return;const parent=node.nodeType===3?node.parentElement:node;if(!parent||parent.closest?.(opaque+' ,script,style,code'))return;if(dirty.has(document.documentElement))return;for(const p of dirty)if(p===parent||p.contains?.(parent))return;for(const p of dirty)if(parent.contains?.(p))dirty.delete(p);dirty.add(parent);if(dirty.size>80){dirty.clear();dirty.add(document.documentElement);}if(!queued){queued=true;queueMicrotask(flush);}}
  function setLanguage(value,fromConfig=false){if(!fromConfig)configRevision++;const next=['zh-CN','en-US','system'].includes(value)?value:'system';const changed=selected!==next;selected=next;const resolved=english()?'en-US':'zh-CN',resolvedChanged=document.documentElement.lang!==resolved;document.documentElement.lang=resolved;if(changed||resolvedChanged)schedule(document.documentElement);if(changed||resolvedChanged)root.dispatchEvent?.(new CustomEvent('semod-language-updated',{detail:{language:selected,english:english(),revision}}));}
  async function reload(){const ticket=++configRevision;try{const invoke=root.__TAURI__?.core?.invoke;if(invoke){const c=await invoke('load_user_config');if(ticket===configRevision)setLanguage(c?.language,true);}}catch(_){}return selected;}
  function start(){if(typeof MutationObserver==='function'){observer=new MutationObserver(records=>{for(const r of records){if(r.type==='childList')for(const node of r.addedNodes)schedule(node);else schedule(r.target);}});observe();}schedule(document.documentElement);}
  const native={};for(const name of ['alert','confirm','prompt'])if(typeof root[name]==='function'){native[name]=root[name].bind(root);root[name]=(message,...args)=>native[name](translate(message),...args);}
  root.SEMODI18n={t:translate,resourceLabel,merge,setLanguage,reload,translateDom,english,get language(){return selected;},get size(){return catalog.size;},get revision(){return revision;}};
  if(document.readyState==='loading')document.addEventListener('DOMContentLoaded',start,{once:true});else start();
  root.SEMODI18n.ready=Promise.all([fetch('data/i18n_en.json').then(r=>{if(!r.ok)throw Error('translation_catalog_unavailable');return r.json();}).then(merge).catch(()=>{}),reload()]);
  root.__TAURI__?.event?.listen?.('config-updated',()=>reload()).catch?.(()=>{});
})(globalThis);
