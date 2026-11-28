(function(root) {
  'use strict';
  const fields=['map_list_source','map_order','map_dynamic_order'];
  const key=value=>String(value??'').toLowerCase();
  const leaf=value=>String(value??'').split('/').pop().replace(/\.umap$/i,'').split('.')[0];
  const source=config=>config?.map_list_source==='static'?'static':'dynamic';
  const unique=rows=>{
    const seen=new Set();
    return (Array.isArray(rows)?rows:[]).map(row=>typeof row==='object'&&row!==null?{...row}:{value:row,label:String(row)})
      .filter(row=>{const id=key(row.value);if(!id||seen.has(id))return false;seen.add(id);return true;});
  };
  function ordered(rows,saved=[]) {
    const byId=new Map(rows.map(row=>[key(row.value),row])),result=[];
    for(const id of Array.isArray(saved)?saved:[]){const row=byId.get(key(id));if(row){result.push(row);byId.delete(key(id));}}
    return [...result,...byId.values()];
  }
  function staticOptions(config,authored=[],original=[]) {
    return ordered(ordered(unique(authored),original),config?.map_order);
  }
  function defaultOptions(rows,authored,original,config={}) {
    const maps=unique(rows),legacy=staticOptions(config,authored,original);
    const rootMap=row=>/^\/Game\/Maps\/[^/]+$/i.test(String(row.value));
    const ranks=new Map(legacy.map((row,index)=>[key(leaf(row.value)),index]));
    // Only one package inherits a static entry. Prefer the canonical root map;
    // another folder may contain a different map with exactly the same name.
    const chosen=new Map();
    for(const row of maps){const name=key(leaf(row.value)),old=chosen.get(name);
      if(ranks.has(name)&&(!old||rootMap(row)&&!rootMap(old)||rootMap(row)===rootMap(old)&&key(row.value)<key(old.value)))chosen.set(name,row);
    }
    const group=row=>chosen.get(key(leaf(row.value)))===row?0:rootMap(row)?1:2;
    const compare=(a,b)=>{
      const ag=group(a),bg=group(b);if(ag!==bg)return ag-bg;
      if(ag===0)return ranks.get(key(leaf(a.value)))-ranks.get(key(leaf(b.value)));
      const an=key(a.name||leaf(a.value)),bn=key(b.name||leaf(b.value));
      return an<bn?-1:an>bn?1:key(a.value)<key(b.value)?-1:key(a.value)>key(b.value)?1:0;
    };
    return {rows:maps.sort(compare),group,compare};
  }
  function dynamicOptions(config={},rows=[],authored=[],original=[]) {
    const defaults=defaultOptions(rows,authored,original,config);
    if(!Array.isArray(config.map_dynamic_order)||!config.map_dynamic_order.length)return defaults.rows;
    const byId=new Map(defaults.rows.map(row=>[key(row.value),row])),result=[];
    for(const id of Array.isArray(config.map_dynamic_order)?config.map_dynamic_order:[]){const row=byId.get(key(id));if(row){result.push(row);byId.delete(key(id));}}
    // Insert new members without sorting existing members. In a custom order
    // there is no global alphabetic position: anchor within the same group at
    // the first greater name, or after that group's last surviving map.
    const alphabet=(a,b)=>{const an=key(a.name||leaf(a.value)),bn=key(b.name||leaf(b.value)),ap=key(a.value),bp=key(b.value);return an<bn?-1:an>bn?1:ap<bp?-1:ap>bp?1:0;};
    const additions=[...byId.values()].sort((a,b)=>defaults.group(a)-defaults.group(b)||alphabet(a,b));
    for(const row of additions){
      const group=defaults.group(row);let index=-1,last=-1;
      for(let i=0;i<result.length;i++)if(defaults.group(result[i])===group){last=i;if(alphabet(row,result[i])<0){index=i;break;}}
      if(index<0)index=last>=0?last+1:result.findIndex(other=>defaults.group(other)>group);
      result.splice(index<0?result.length:index,0,row);
    }
    return result;
  }
  function options(config,rows,authored,original) {
    return source(config)==='static'?staticOptions(config,authored,original):dynamicOptions(config,rows,authored,original);
  }
  function autoLoadOptions(rows) {
    return unique(rows.map(row=>({...row,value:row.name||leaf(row.value)})));
  }
  function preferences(config={}) {
    return {map_list_source:source(config),map_order:Array.isArray(config.map_order)?[...config.map_order]:[],map_dynamic_order:Array.isArray(config.map_dynamic_order)?[...config.map_dynamic_order]:[]};
  }
  function applyPreferences(config,update) {
    Object.assign(config,preferences({...config,...update}));return config;
  }
  // Used by both the main dialog and the auxiliary map-order window.
  function editor({getState,onSave,onScan}) {
    const doc=root.document,element=(tag,cls='',text='')=>{const node=doc.createElement(tag);node.className=cls;node.textContent=text;return node;};
    const host=element('div','map-catalog-editor'),bar=element('div','map-catalog-toolbar'),picker=element('select','fluent-select');
    for(const [value,label]of [['dynamic','动态扫描'],['static','原静态列表']]){const o=element('option','',label);o.value=value;picker.append(o);}
    const status=element('p','help-text'),list=element('ol','map-catalog-list');let draft=preferences(getState().config),selected='',dragged='',disposed=false,saving=false;
    const control=(label,action)=>{const b=element('button','fluent-button',label);b.type='button';b.onclick=action;return b;};
    const rows=()=>{const data=getState();return options(draft,data.rows,data.authored,data.original);};
    const remember=items=>{draft[source(draft)==='static'?'map_order':'map_dynamic_order']=items.map(row=>row.value);};
    const move=(from,to)=>{const items=rows();if(from<0||to<0||from>=items.length||to>=items.length||from===to)return;const [row]=items.splice(from,1);items.splice(to,0,row);remember(items);render();};
    const up=control('↑ 上移',()=>{const i=rows().findIndex(row=>key(row.value)===selected);move(i,i-1);});
    const down=control('↓ 下移',()=>{const i=rows().findIndex(row=>key(row.value)===selected);move(i,i+1);});
    const reset=control('恢复默认顺序',()=>{draft[source(draft)==='static'?'map_order':'map_dynamic_order']=[];render();});
    const scan=control('重新扫描',async()=>{scan.disabled=true;let failure;try{await onScan();}catch(error){failure=String(error.message||error);}finally{render();if(failure)status.textContent=failure;}});
    const save=control('保存来源与顺序',async()=>{
      if(saving)return;saving=true;render();
      try{remember(rows());await onSave(preferences(draft));status.textContent='地图来源与顺序已保存';}
      catch(error){status.textContent=String(error.message||error);}
      finally{saving=false;save.disabled=source(draft)==='dynamic'&&!getState().complete;}
    });
    const hint=element('p','help-text','可拖动地图或选中后上移／下移。动态默认：原列表顺序 → 根目录其他地图 → 子目录地图；新地图按所属组的名称插入，保留已有地图的相对顺序。');
    bar.append(picker,up,down,reset,scan,save);host.append(hint,bar,status,list);
    function render(){
      if(disposed)return;const data=getState(),items=rows(),dynamic=source(draft)==='dynamic',canEdit=!dynamic||data.complete;
      picker.value=source(draft);scan.hidden=!dynamic;scan.disabled=!!data.scanning;save.disabled=saving||!canEdit;
      reset.disabled=!canEdit;const at=items.findIndex(row=>key(row.value)===selected);up.disabled=!canEdit||at<=0;down.disabled=!canEdit||at<0||at>=items.length-1;
      status.textContent=`${items.length} 个地图`+(dynamic&&!data.complete?' · 等待完整扫描，完成后可保存顺序':dynamic&&data.scanning?' · 正在刷新，保留上次完整列表':'');
      list.replaceChildren();
      for(const row of items){const node=element('li','map-catalog-row'+(key(row.value)===selected?' selected':''));node.draggable=canEdit;node.tabIndex=0;
        node.append(element('span','map-catalog-label',String(row.label??row.value)),element('small','map-catalog-path',String(row.value)));
        node.onclick=()=>{selected=key(row.value);render();};node.onkeydown=e=>{if(e.key==='Enter'||e.key===' '){e.preventDefault();selected=key(row.value);render();}};
        node.ondragstart=e=>{dragged=key(row.value);selected=dragged;e.dataTransfer.setData('text/plain',dragged);e.dataTransfer.effectAllowed='move';};
        node.ondragover=e=>{if(dragged&&canEdit){e.preventDefault();e.dataTransfer.dropEffect='move';}};
        node.ondrop=e=>{e.preventDefault();if(!dragged||!canEdit)return;const all=rows();move(all.findIndex(item=>key(item.value)===dragged),all.findIndex(item=>key(item.value)===key(row.value)));dragged='';};
        node.ondragend=()=>{dragged='';};list.append(node);
      }
    }
    picker.onchange=()=>{draft.map_list_source=picker.value;selected='';render();};render();
    return {host,refresh:render,dispose:()=>{disposed=true;}};
  }
  const api={fields,source,leaf,options,staticOptions,dynamicOptions,autoLoadOptions,preferences,applyPreferences,editor};
  root.SEMapCatalog=api;if(typeof module!=='undefined'&&module.exports)module.exports=api;
})(globalThis);
