(function(root){
  'use strict';
  // Build an allowlisted DOM directly from Marked tokens. No model text is
  // assigned to innerHTML; raw HTML/images cannot run or send network requests.
  function render(host,text){
    host.replaceChildren();const doc=host.ownerDocument||document;
    const element=(tag,parent,value)=>{const n=doc.createElement(tag);if(value!==undefined)n.textContent=value;parent.append(n);return n;};
    const literal=(parent,value)=>parent.append(doc.createTextNode(String(value||'')));
    const decode=value=>String(value||'').replace(/&(#x[\da-f]+|#\d+|amp|lt|gt|quot|apos);/gi,(m,k)=>{if(k[0]==='#'){const v=k[1].toLowerCase()==='x'?parseInt(k.slice(2),16):parseInt(k.slice(1),10);return v>0&&v<=0x10ffff?String.fromCodePoint(v):'\uFFFD';}return {amp:'&',lt:'<',gt:'>',quot:'"',apos:"'"}[k.toLowerCase()]||m;});
    const link=value=>{try{const u=new URL(value);return ['https:','http:'].includes(u.protocol)&&!u.username&&!u.password?u.href:null;}catch{return null;}};
    function walk(tokens,parent,depth=0){
      if(depth>64){literal(parent,'[内容嵌套过深]');return;}
      for(const t of tokens||[]){const child=(tag,ts=t.tokens)=>{const n=element(tag,parent);walk(ts,n,depth+1);return n;};
        switch(t.type){
          case 'space':break;
          case 'heading':child('h'+Math.max(1,Math.min(6,t.depth)));break;
          case 'paragraph':child('p');break;
          case 'text':if(t.tokens)walk(t.tokens,parent,depth+1);else literal(parent,decode(t.text));break;
          case 'escape':literal(parent,decode(t.text));break;
          case 'strong':child('strong');break;
          case 'em':child('em');break;
          case 'del':child('del');break;
          case 'br':element('br',parent);break;
          case 'hr':element('hr',parent);break;
          case 'codespan':element('code',parent,decode(t.text));break;
          case 'code':{const pre=element('pre',parent);element('code',pre,t.text);break;}
          case 'blockquote':child('blockquote');break;
          case 'list':{const list=element(t.ordered?'ol':'ul',parent);if(t.ordered&&Number.isInteger(t.start))list.setAttribute('start',String(t.start));for(const item of t.items){const li=element('li',list);if(item.task)literal(li,item.checked?'☑ ':'☐ ');walk(item.tokens,li,depth+1);}break;}
          case 'link':{const href=link(t.href);const target=href?element('a',parent):parent;if(href){target.setAttribute('href',href);target.setAttribute('target','_blank');target.setAttribute('rel','noopener noreferrer');}walk(t.tokens,target,depth+1);break;}
          case 'image':literal(parent,'[图片：'+(t.text||'未加载')+']');break;
          case 'html':literal(parent,t.text);break;
          case 'table':{const wrap=element('div',parent);wrap.className='coding-ai-table';const table=element('table',wrap),head=element('tr',element('thead',table));for(const cell of t.header)walk(cell.tokens,element('th',head),depth+1);const body=element('tbody',table);for(const row of t.rows){const tr=element('tr',body);for(const cell of row)walk(cell.tokens,element('td',tr),depth+1);}break;}
          default:literal(parent,t.raw||t.text);
        }
      }
    }
    try{if(!root.marked?.lexer)throw Error('Markdown unavailable');walk(root.marked.lexer(String(text),{gfm:true,breaks:true}),host);}catch{host.replaceChildren();element('p',host,String(text));}
  }
  root.SECMDCodingMarkdown={render};
  if(typeof module==='object'&&module.exports)module.exports=root.SECMDCodingMarkdown;
})(globalThis);
