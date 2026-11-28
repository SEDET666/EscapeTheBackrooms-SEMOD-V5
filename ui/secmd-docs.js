(async function(){
  'use strict';
  const $=id=>document.getElementById(id),el=(tag,text='',cls='')=>{const n=document.createElement(tag);n.textContent=text;n.className=cls;return n;};
  const escape=value=>String(value).replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
  const renderer=new marked.Renderer();renderer.html=()=>'';renderer.image=()=>'';
  renderer.link=function({text,tokens,href}){const label=tokens?this.parser.parseInline(tokens):escape(text);return /^https?:\/\/|^#[\w\p{L}\p{N}%-]+$/iu.test(href||'')?'<a href="'+escape(href)+'"'+(href[0]==='#'?'':' target="_blank" rel="noopener noreferrer"')+'>'+label+'</a>':label;};
  const content=$('content');
  let blocks=[],hits=[],hitIndex=-1,previous=null,guideRevision=0,referenceLimit=60;
  async function loadGuide(){const ticket=++guideRevision;try{const response=await fetch(globalThis.SEMODI18n?.english()?'docs/SECOMMAND.en.md':'docs/SECOMMAND.md');if(!response.ok)throw Error('教程文件读取失败');const source=await response.text();if(ticket!==guideRevision)return;content.innerHTML=marked.parse(source,{renderer});$('toc').replaceChildren();
    for(const [i,heading]of [...content.querySelectorAll('h1,h2,h3')].entries()){heading.id='section-'+i;const button=el('button',heading.textContent,'toc-'+heading.tagName.toLowerCase());button.onclick=()=>heading.scrollIntoView({block:'start'});$('toc').append(button);}
    blocks=[...content.querySelectorAll('h1,h2,h3,p,pre,table,li')];searchGuide();
  }catch(error){if(ticket===guideRevision)content.textContent=String(error.message||error);}}
  await globalThis.SEMODI18n?.ready;await loadGuide();
  window.addEventListener('semod-language-updated',()=>{loadGuide();references();});
  function moveHit(delta){if(!hits.length)return;hitIndex=(hitIndex+delta+hits.length)%hits.length;previous?.classList.remove('docs-hit');previous=hits[hitIndex];previous.classList.add('docs-hit');previous.scrollIntoView({block:'center'});$('findCount').textContent=(hitIndex+1)+' / '+hits.length;}
  function searchGuide(){previous?.classList.remove('docs-hit');previous=null;const q=$('find').value.trim().toLowerCase();hits=q?blocks.filter(n=>n.textContent.toLowerCase().includes(q)):[];hitIndex=-1;$('findCount').textContent=q?(hits.length?'0 / '+hits.length:'没有匹配内容'):'';$('findPrev').disabled=$('findNext').disabled=!hits.length;if(hits.length)moveHit(1);}
  $('find').oninput=searchGuide;$('find').onkeydown=e=>{if(e.key==='Enter'){e.preventDefault();moveHit(e.shiftKey?-1:1);}};$('findPrev').onclick=()=>moveHit(-1);$('findNext').onclick=()=>moveHit(1);
  const theme=async()=>{const c=await SECMDService.invoke('load_user_config').catch(()=>({theme:'system'}));document.documentElement.dataset.theme=c.theme==='system'||!c.theme?(matchMedia('(prefers-color-scheme:light)').matches?'light':'dark'):c.theme;};await theme();globalThis.__TAURI__?.event?.listen('config-updated',theme);matchMedia('(prefers-color-scheme:light)').addEventListener('change',theme);
  function references(){const catalog=SECMDService.catalog,query=$('refSearch').value.trim(),kind=$('refKind').value||'all';let entries=catalog.search(query,catalog.entries.length);entries=entries.filter(e=>kind==='all'||kind==='basic'&&e.category?.startsWith('UE / 基础')||kind==='native'&&e.kind==='native'||kind==='functions'&&e.kind==='ue'||kind==='properties'&&e.kind==='ue-property'||kind==='classes'&&e.kind==='ue-class'||kind==='language'&&e.kind==='builtin'&&!e.category?.startsWith('UE / 基础'));
    const r=catalog.reflection;$('refStatus').textContent='当前目录 '+catalog.entries.length+' 项 · 匹配 '+entries.length+' 项'+(r?.complete?' · 本次启动已保存 '+(r.classes?.length||0)+' 类 / '+(r.functions?.length||0)+' UE 函数':' · 本次启动尚未完成 UE 扫描');const host=$('refList');host.replaceChildren();
    for(const entry of entries.slice(0,referenceLimit)){const details=el('details','','reference-entry'),summary=el('summary'),name=el('strong',entry.title||entry.name),identity=el('code',entry.name),body=el('div');summary.append(name,identity,el('small',entry.category||''));details.append(summary,body);details.ontoggle=()=>{if(details.open&&!body.children.length){body.append(el('pre',SECMDCompletion.describe(entry)+(entry.command?'\n'+globalThis.SEMODI18n.t('原生命令：')+entry.command:'')+(entry.function?'\n'+globalThis.SEMODI18n.t('UE 函数：')+entry.function.full_name:'')+(entry.metadata?.callable===false?'\n'+globalThis.SEMODI18n.t('此项包含当前 DLL 不支持的参数类型，无法调用。'):''),'raw-runtime'));}};host.append(details);}
    if(!entries.length)host.append(el('p','没有匹配的目录项。扫描结果在 SECOMMAND 点击“扫描”后自动出现在这里。','muted'));
    $('refMore').hidden=entries.length<=referenceLimit;$('refMore').textContent='继续显示 60 项 · 剩余 '+Math.max(0,entries.length-referenceLimit);
  }
  $('refSearch').oninput=$('refKind').onchange=()=>{referenceLimit=60;references();};$('refMore').onclick=()=>{referenceLimit+=60;references();};$('referenceLink').onclick=()=>$('reference').scrollIntoView({block:'start'});
  window.addEventListener('secmd-catalog-updated',references);
  try{await SECMDService.catalog.load();references();}catch(error){$('refStatus').textContent='函数目录读取失败：'+String(error.message||error);}
})();
