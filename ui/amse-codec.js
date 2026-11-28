(function(root){
'use strict';
const clone=x=>structuredClone(x), identity=()=>[0,0,0,0,0,0,1,1,1];
const uid=()=>globalThis.crypto?.randomUUID?.()||'a'+Date.now().toString(36)+Math.random().toString(36).slice(2);
const quoted=x=>'"'+String(x).replace(/\\/g,'\\\\').replace(/"/g,'\\"')+'"';
function tokens(line){
  const result=[];let i=0;
  while(i<line.length){while(/\s/.test(line[i]||'')&&i<line.length)i++;if(i===line.length)break;
    let value='';if(line[i]==='"'){i++;let closed=false;while(i<line.length){const c=line[i++];if(c==='"'){closed=true;break;}if(c==='\\'){if(i>=line.length)throw Error('AMSE 转义不完整');value+=line[i++];}else value+=c;}if(!closed)throw Error('AMSE 字符串未闭合');if(i<line.length&&!/\s/.test(line[i]))throw Error('AMSE 字段缺少分隔符');}
    else{while(i<line.length&&!/\s/.test(line[i]))value+=line[i++];}result.push(value);
  }return result;
}
function finite(x,label='数值'){if(typeof x==='string'&&!x.trim()||x===null||typeof x==='boolean')throw Error(label+'无效');const n=Number(x);if(!Number.isFinite(n))throw Error(label+'必须为有限数值');return n;}
function float32(x,label='属性'){const n=finite(x,label);if(!Number.isFinite(Math.fround(n)))throw Error(label+'超出 UE float32 范围');return n;}
function coordinate(x,label='Transform'){const n=finite(x,label);if(Math.abs(n)>1e8)throw Error(label+'超出坐标范围 ±100000000');return n;}
function transform(values){if(values.length!==9)throw Error('AMSE Transform 需要 9 个值');return values.map((x,i)=>coordinate(x,['位置 X','位置 Y','位置 Z','旋转 Pitch','旋转 Yaw','旋转 Roll','缩放 X','缩放 Y','缩放 Z'][i]));}
function newActor(classPath,t=identity(),name=''){const id=uid();return {id,classPath,name:name||'AMSE_'+id,label:(name||classPath).split(/[ .:]/).pop(),t:transform(t),boundsTransform:transform(t),rows:[],folder:'',locked:false,editorHidden:false,live:null,extent:[50,50,50],boundsOffset:[0,0,0],sourcePath:'',sourceMap:'',protected:false};}
// FName paths are case insensitive. Strip only export/full-name wrappers;
// keep the package, level and subobject suffix (never use the class path).
function objectPath(value){
 let path=String(value||'').trim();const quoted=path.match(/^[^'\s]*'([^']+)'$/);if(quoted)path=quoted[1];
 const full=path.match(/^\S+\s+([^\r\n]+)$/);if(full&&(/^[\/]/.test(full[1])||/[.:]PersistentLevel\./i.test(full[1])))path=full[1];
 path=path.replace(/\.PersistentLevel\./i,':PersistentLevel.');
 return path.includes(':')&&(path.startsWith('/')||/^[^\s]+:PersistentLevel\./i.test(path))?path:'';
}
function objectKey(value){return objectPath(value).toLowerCase();}
function actorKey(a){return objectKey(a.sourcePath)||objectKey(a.name);}
function remapActorReferences(a,aliases){
 const resolve=value=>aliases.get(value)||aliases.get(objectKey(value))||value;
 if(a.parentPath)a.parentPath=resolve(a.parentPath);
 for(const row of a.rows){if(row.tag==='J')remapReflectedReferences(row,resolve,{original:true});
  else if(row.tag==='R')row.t[0]=resolve(row.t[0]);
  else if(row.tag==='S')for(const i of [16,17])row.t[i]=resolve(row.t[i]);
  else if(row.tag==='P'||row.tag==='Q'){const off=row.tag==='Q'?1:0;if(['ObjectProperty','ObjectPropertyBase'].includes(row.t[off+2]))row.t[off+3]=toHex(resolve(fromHex(row.t[off+3])));}
 }
}
function uniqueDocument(input){
 const actors=[],paths=new Map(),positions=new Map(),ids=new Map(),removed=new Map(),aliases=new Map();
 for(const a of input.actors){const key=actorKey(a),previous=key?paths.get(key):null;
  if(previous){removed.set(a.id,previous.id);if(a.name&&a.name!==previous.name)aliases.set(a.name,previous.name);if(a.sourcePath&&a.sourcePath!==previous.sourcePath){aliases.set(a.sourcePath,previous.sourcePath||previous.name);aliases.set(objectKey(a.sourcePath),previous.sourcePath||previous.name);}
   // A scene descriptor may precede its complete imported snapshot. Keep its
   // edited transform while taking the missing snapshot as one coherent unit.
   if(previous.lazySnapshot&&!a.lazySnapshot){const i=positions.get(previous.id),merged={...previous,rows:clone(a.rows),lazySnapshot:false};actors[i]=merged;paths.set(key,merged);ids.set(merged.id,merged);}continue;
  }
  let row=a;if(ids.has(a.id))row={...a,id:uid()};
  positions.set(row.id,actors.length);actors.push(row);ids.set(row.id,row);if(key)paths.set(key,row);
 }
 const output=aliases.size?actors.map(a=>{const b=clone(a);remapActorReferences(b,aliases);return b;}):actors;
 const distinct=list=>[...new Map(list.map(value=>[objectKey(value)||value,value])).values()];
 const value={...input,actors:output,deletes:distinct(input.deletes||[]),moves:[...new Map((input.moves||[]).map(m=>[objectKey(m.path)||m.path,m])).values()]};
 return {value,removed,count:input.actors.length-output.length};
}
function parse(text){
  if(typeof text!=='string'||text.length>64*1024*1024)throw Error('AMSE 文件过大');
  const lines=text.replace(/^\uFEFF/,'').split(/\r?\n/),header=lines.shift();
  if(!/^SEMOD_AMSE_NATIVE_V[234]$/.test(header))throw Error('不支持的 AMSE 格式，需要原生 AMSE V2 / V3 / V4');
  const version=Number(header.slice(-1)),doc={schema:1,actors:[],deletes:[],moves:[],extra:[],map:'',worldToken:'',path:''};
  for(let index=0;index<lines.length;index++){const line=lines[index];if(!line.trim())continue;
    try{const t=tokens(line),tag=t.shift();
      if(tag==='A'){if(t.length!==11)throw Error('Actor 字段数量错误');doc.actors.push(newActor(t[0],transform(t.slice(2)),t[1]));}
      else if(tag==='D'){if(t.length!==1)throw Error('删除记录无效');doc.deletes.push(t[0]);}
      else if(tag==='M'){if(t.length!==10&&!(version===2&&t.length===4))throw Error('移动记录无效');doc.moves.push({path:t[0],t:version===2?[...t.slice(1).map(finite),0,0,0,1,1,1]:transform(t.slice(1))});}
      else if(tag==='E'){const n=Number(t.shift());if(!Number.isSafeInteger(n)||n<0||n>=doc.actors.length)throw Error('编辑器元数据索引无效');const meta=JSON.parse(fromHex(t[0]));const a=doc.actors[n];if(typeof meta.id==='string'&&/^[a-zA-Z0-9_-]{1,80}$/.test(meta.id)){a.id=meta.id;a.savedIdentity=true;}a.label=String(meta.label||a.label);a.folder=String(meta.folder||'');a.locked=meta.locked===true;a.editorHidden=meta.hidden===true;a.sourcePath=String(meta.sourcePath||'');a.sourceMap=String(meta.sourceMap??meta.map??'');a.templatePath=String(meta.templatePath||'');if(Array.isArray(meta.extent)&&meta.extent.length===3)a.extent=meta.extent.map(finite);if(Array.isArray(meta.boundsOffset)&&meta.boundsOffset.length===3)a.boundsOffset=meta.boundsOffset.map(finite);if(typeof meta.parentPath==='string')a.parentPath=meta.parentPath;if(typeof meta.rootComponent==='string')a.rootComponent=meta.rootComponent;if(typeof meta.helper==='string')a.helper=meta.helper;for(const key of ['helperRadius','helperHeight','helperAngle','helperFov','helperAspect'])if(Number.isFinite(meta[key]))a[key]=meta[key];if(Array.isArray(meta.boundsTransform))a.boundsTransform=transform(meta.boundsTransform);if(typeof meta.map==='string')doc.map=meta.map;}
      else if(tag==='J'){const n=Number(t.shift());if(!Number.isSafeInteger(n)||n<0||n>=doc.actors.length||t.length!==8)throw Error('反射属性记录不完整');if(!Number.isSafeInteger(Number(t[4]))||Number(t[4])<0||Number(t[4])>65535)throw Error('反射属性下标无效');for(const hex of [t[5],t[6],t[7]])if(!/^(?:[0-9a-fA-F]{2})*$/.test(hex))throw Error('反射属性十六进制编码无效');doc.actors[n].rows.push({tag,t});
      }
      else if('SRTP C GQ'.replace(/ /g,'').includes(tag)&&tag.length===1){const n=Number(t.shift());if(!Number.isSafeInteger(n)||n<0||n>=doc.actors.length)throw Error('Actor 元数据索引越界');
        if(tag==='C'){if(t.length<(version===4?35:13))throw Error('组件记录不完整');if(version<4)t.push(...['0','1','1','1','0','0','0','0','0','1','0','0','0','0','0','0','0','0','0','0','','']);}
        if(tag==='P'||tag==='Q'){const offset=tag==='P'?3:4;if(t.length!==offset+1)throw Error('属性记录不完整');if(version<4)t[offset]=toHex(t[offset]);if(!/^(?:[0-9a-fA-F]{2})*$/.test(t[offset]))throw Error('属性十六进制编码无效');}
        doc.actors[n].rows.push({tag,t});
      }else doc.extra.push(line);
    }catch(e){throw Error(`AMSE 第 ${index+2} 行：${e.message}`);}
    if(doc.actors.length>100000)throw Error('Actor 数超过 100000');
  }for(const a of doc.actors)if(!a.sourcePath)a.sourcePath=objectPath(a.name);const unique=uniqueDocument(doc);unique.value.deduplicated=unique.count;return unique.value;
}
function serialize(doc,{single=null,metadata=true}={}){
  if(!single)doc=uniqueDocument(doc).value;
  const actors=single?[single]:doc.actors,lines=['SEMOD_AMSE_NATIVE_V4'];
  actors.forEach((a,i)=>{
    if(/[\r\n]/.test(a.classPath+a.name))throw Error('类或对象名称不可包含换行');
    lines.push(['A',quoted(a.classPath),quoted(a.name),...transform(a.t)].join('\t'));
    if(metadata)for(const row of a.rows){const isString=k=>row.tag==='S'?k>=16:row.tag==='C'?[1,2,33,34].includes(k):row.tag==='G'?k===1:row.tag==='Q'?k>0:row.tag==='J'?k!==4:true;lines.push([row.tag,i,...row.t.map((v,k)=>isString(k)?quoted(v):String(float32(v,`${a.label||a.name} · ${row.tag}[${k}]`)))].join('\t'));}
lines.push(['E',i,quoted(toHex(JSON.stringify({id:a.id,label:a.label,folder:a.folder,locked:a.locked,hidden:a.editorHidden,sourcePath:a.sourcePath,sourceMap:a.sourceMap,templatePath:a.templatePath||undefined,extent:a.extent,boundsOffset:a.boundsOffset,boundsTransform:a.boundsTransform,rootComponent:a.rootComponent,parentPath:a.parentPath,helper:a.helper,helperRadius:a.helperRadius,helperHeight:a.helperHeight,helperAngle:a.helperAngle,helperFov:a.helperFov,helperAspect:a.helperAspect,map:doc.map})))].join('\t'));
  });
  if(!single){for(const path of doc.deletes)lines.push('D\t'+quoted(path));for(const m of doc.moves)lines.push(['M',quoted(m.path),...transform(m.t)].join('\t'));lines.push(...doc.extra);}
  const text=lines.join('\n')+'\n';if(text.length>64*1024*1024)throw Error('AMSE 文档超过 64 MiB');return text;
}
function toHex(text){return Array.from(new TextEncoder().encode(String(text)),b=>b.toString(16).padStart(2,'0')).join('');}
function bytes(hex){if(!/^(?:[a-fA-F0-9]{2})*$/.test(hex))throw Error('属性字节编码错误');return Uint8Array.from(hex.match(/../g)||[],v=>parseInt(v,16));}
function fromHex(hex){return new TextDecoder('utf-8',{fatal:true}).decode(bytes(hex));}
function reflectedInfo(row){if(row?.tag!=='J')throw Error('反射属性记录无效');const [component,owner,name,type,arrayIndex,value,schema,original]=row.t;let parsed={};try{parsed=schema?JSON.parse(fromHex(schema)):{};}catch{}return {component,owner,name,type,arrayIndex:Number(arrayIndex),value:fromHex(value),original:fromHex(original),schema:parsed,row};}
function remapReflectedReferences(row,resolve,{original=false}={}){
 const info=reflectedInfo(row),reference=new Set(['ObjectProperty','ObjectPropertyBase','ClassProperty','InterfaceProperty']);
 const parse=text=>{let out='',quoted=false,escape=false;for(let i=0;i<text.length;){const c=text[i];if(quoted){out+=c;i++;if(escape)escape=false;else if(c==='\\')escape=true;else if(c==='"')quoted=false;continue;}if(c==='"'){quoted=true;out+=c;i++;continue;}const m=text.slice(i).match(/^-?\d+(?:\.\d+)?(?:[eE][+-]?\d+)?/);if(m){const n=m[0];out+=/^-?\d{16,}$/.test(n)?JSON.stringify(n):n;i+=n.length;}else{out+=c;i++;}}return JSON.parse(out);};
 const visit=(value,schema,depth=0)=>{if(depth>8)return value;if((schema.array_dim||1)>1&&Array.isArray(value))return value.map(v=>visit(v,{...schema,array_dim:1},depth+1));if(reference.has(schema.type)&&typeof value==='string')return resolve(value);if(schema.type==='ArrayProperty'&&Array.isArray(value))return value.map(v=>visit(v,schema.inner||{},depth+1));if(schema.type==='StructProperty'&&value&&typeof value==='object'&&!Array.isArray(value)){for(const field of schema.fields||[])if(Object.hasOwn(value,field.name))value[field.name]=visit(value[field.name],field,depth+1);}return value;};
 for(const index of original?[5,7]:[5]){const value=fromHex(row.t[index]);if(reference.has(info.type)){let text=value;try{if(text.startsWith('"'))text=JSON.parse(text);}catch{}row.t[index]=toHex(resolve(text));}else if(['ArrayProperty','StructProperty'].includes(info.type)){try{row.t[index]=toHex(JSON.stringify(visit(parse(value),{...info.schema,type:info.type,array_dim:1})));}catch{throw Error('反射对象引用结构无效：'+info.name);}}}
 return row;
}
const api = { parse, serialize };
if(typeof module==='object')module.exports=api;root.AMSE=api;
})(globalThis);
