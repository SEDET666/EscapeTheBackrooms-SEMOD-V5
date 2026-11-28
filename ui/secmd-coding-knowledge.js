(function(root){
  'use strict';
  const files={guide:'docs/SECOMMAND.md',language:'docs/SECOMMAND_LANGUAGE.md'},pending=new Map();
  function text(name='guide'){
    if(!Object.hasOwn(files,name))throw Error('只能读取内置 SECOMMAND 教程或语言参考');
    if(!pending.has(name))pending.set(name,fetch(files[name]).then(async r=>{if(!r.ok)throw Error('内置文档读取失败：'+files[name]);return r.text();}).catch(e=>{pending.delete(name);throw e;}));
    return pending.get(name);
  }
  function sections(source){return [...source.matchAll(/^#{1,4} .+$/gm)].map(m=>({title:m[0].replace(/^#+ /,''),offset:m.index}));}
  async function read(args){
    const name=args.document||'guide',source=await text(name),index=sections(source);
    if(args.index)return {document:name,total:source.length,sections:index};
    let start=Math.max(0,args.offset),matches;
    if(args.section){const heading=index.find(s=>s.title===args.section)||index.find(s=>s.title.includes(args.section));if(!heading)return {error:'章节不存在',sections:index};start=heading.offset+Math.max(0,args.offset);}
    if(args.query){matches=[];const q=args.query.toLocaleLowerCase(),lower=source.toLocaleLowerCase();let at=start;while(matches.length<30&&(at=lower.indexOf(q,at))>=0){matches.push({offset:at,preview:source.slice(Math.max(0,at-80),at+200)});at+=Math.max(1,q.length);}if(!matches.length)return {document:name,matches:[],total:source.length,done:true};start=Math.max(0,matches[0].offset-200);}
    const end=Math.min(source.length,start+Math.max(1,Math.min(24000,args.length)));
    return {document:name,offset:start,text:source.slice(start,end),next_offset:end,total:source.length,done:end>=source.length,...(matches?{matches}:{})};
  }
  async function build(entries=[]){
    const [language,guide]=await Promise.all([text('language'),text('guide')]);
    const groups=new Map();
    for(const e of entries){const category=e.category||'语言',list=groups.get(category)||[];
      const parameters=(e.parameters||[]).map(p=>typeof p==='string'?p:p.name+(p.type?':'+p.type:'')+(Object.hasOwn(p,'default')?'='+JSON.stringify(p.default):'')).join(', ');
      list.push(e.name+'('+parameters+')'+(e.returns?.length?' -> '+e.returns.map(v=>v.name+':'+v.type).join(', '):'')+' — '+e.description);groups.set(category,list);
    }
    return language+'\n\n# 当前版本内置命令完整索引（由实际 baseEntries 生成）\n'+[...groups].map(([k,v])=>'## '+k+'\n'+v.join('\n')).join('\n\n')+
      '\n\n# 完整开发教程章节索引\n用 read_documentation(index=true, offset=0, length=1) 获取精确章节；section 按标题定位，query 全文搜索，document="language" 读取语言参考；默认 guide 为完整教程。next_offset 是整份文档的绝对位置，续页时移除 section/query。\n'+sections(guide).map(s=>s.title+' @'+s.offset).join('\n')+
      '\n\n以上仅为宿主自带参考，不含用户源码/游戏扫描数据。SEMOD 功能、1517 项基础 UE 及当前游戏扫描目录用 search_catalog 查询，再以 get_function 实际参数为准。不要穷举巨大游戏目录或自动重新扫描。';
  }
  root.SECMDCodingKnowledge={build,read,sections};
  if(typeof module==='object'&&module.exports)module.exports=root.SECMDCodingKnowledge;
})(globalThis);
