(function(root){
  'use strict';
  const S=root.SECMD;
  const expressions=new Set(['literal','name','array','object','member','call','binary','assign','unary','update','conditional','lambda']);
  const literal=value=>({kind:'literal',value});
  const name=value=>({kind:'name',name:value});
  const templates={
    let:()=>({kind:'let',declaration:'let',name:'value',type:'any',value:literal(0)}),
    fn:()=>({kind:'fn',name:'MyFunction',params:[],type:'any',body:[]}),
    if:()=>({kind:'if',condition:literal(true),body:[],otherwise:[]}),
    while:()=>({kind:'while',condition:literal(true),body:[]}),
    do:()=>({kind:'do',condition:literal(false),body:[]}),
    for:()=>({kind:'for',init:{kind:'let',name:'i',type:'int',value:literal(0)},condition:{kind:'binary',op:'<',left:name('i'),right:literal(10)},update:{kind:'update',op:'++',value:name('i'),prefix:false},body:[]}),
    foreach:()=>({kind:'foreach',name:'item',keys:false,iterable:{kind:'array',items:[]},body:[]}),
    switch:()=>({kind:'switch',value:literal(0),cases:[{test:literal(0),body:[]},{test:null,body:[]}]}),
    try:()=>({kind:'try',name:'error',body:[],handler:[],finalizer:[],hasCatch:true,hasFinally:true}),
    block:()=>({kind:'block',body:[]}),expr:()=>({kind:'expr',evaluation:true,value:literal(null)}),return:()=>({kind:'return',value:literal(null)}),throw:()=>({kind:'throw',value:literal('Error')}),
    break:()=>({kind:'break',value:literal(null)}),continue:()=>({kind:'continue',value:literal(null)}),empty:()=>({kind:'empty'}),
    call:()=>({kind:'call',callee:name('Print'),args:[{name:'Value',value:literal('')}]}),literal:()=>literal(''),name:()=>name('value'),array:()=>({kind:'array',items:[literal('')]}),object:()=>({kind:'object',entries:[{name:'key',value:literal('')}]}),
    member:()=>({kind:'member',object:name('value'),key:literal('key'),computed:true}),
    binary:()=>({kind:'binary',op:'+',left:literal(0),right:literal(0)}),assign:()=>({kind:'assign',op:'=',left:name('value'),right:literal(0)}),
    unary:()=>({kind:'unary',op:'!',value:literal(false)}),update:()=>({kind:'update',op:'++',value:name('value'),prefix:false}),
    conditional:()=>({kind:'conditional',condition:literal(true),yes:literal(1),no:literal(0)}),lambda:()=>({kind:'lambda',params:[],body:[]})
  };
  const labels={let:'声明变量',fn:'自定义函数',if:'条件分支',while:'While 循环',do:'Do / While',for:'For 循环',foreach:'遍历',switch:'Switch 分支',try:'异常处理',block:'执行序列',return:'返回',throw:'抛出异常',break:'跳出循环',continue:'下一轮',empty:'空操作',literal:'值',name:'读取变量',array:'数组',object:'对象',member:'属性 / 下标',binary:'运算',assign:'赋值',unary:'一元运算',update:'递增 / 递减',conditional:'选择值',lambda:'回调函数',expr:'求值 / 保存本次结果',call:'调用'};
  function slots(node){
    const inputs=[],branches=[],fields=[];
    const input=(label,owner,key)=>{if(owner[key])inputs.push({label,owner,key,value:owner[key]});};
    const branch=(label,owner,key)=>branches.push({label,owner,key,body:owner[key]});
    const field=(label,key,type='text',options)=>fields.push({label,owner:node,key,type,options});
    switch(node.kind){
      case 'program':branch('主流程',node,'body');break;
      case 'literal':field('类型','value','literal');break;
      case 'name':field('变量','name','variable');break;
      case 'let':field('声明','declaration','select',['let','const','var']);field('名称','name','identifier');field('类型','type','type');input('初始值',node,'value');break;
      case 'fn':field('函数名','name','identifier');field('返回类型','type','type');
      case 'lambda':
        node.params.forEach((p,i)=>{fields.push({label:'参数 '+(i+1),owner:p,key:'name',type:'identifier'},{label:'类型',owner:p,key:'type',type:'type'});input('默认值 '+p.name,p,'value');});branch('函数体',node,'body');break;
      case 'if':input('条件',node,'condition');branch('成立',node,'body');branch('否则',node,'otherwise');break;
      case 'while':case 'do':input('条件',node,'condition');branch('循环体',node,'body');break;
      case 'for':input('初始化',node,'init');input('条件',node,'condition');input('递增',node,'update');branch('循环体',node,'body');break;
      case 'foreach':field('变量','name','identifier');field('枚举键','keys','boolean');input('集合',node,'iterable');branch('循环体',node,'body');break;
      case 'switch':input('选择值',node,'value');node.cases.forEach((c,i)=>{input('Case '+(i+1),c,'test');branch(c.test?'Case '+(i+1):'Default',c,'body');});break;
      case 'try':field('异常变量','name','identifier');branch('Try',node,'body');if(node.hasCatch||node.handler.length)branch('Catch',node,'handler');if(node.hasFinally||node.finalizer.length)branch('Finally',node,'finalizer');break;
      case 'block':branch('执行',node,'body');break;
      case 'expr':case 'return':case 'throw':input('值',node,'value');break;
      case 'array':node.items.forEach((v,i)=>input('['+i+']',node.items,i));break;
      case 'object':node.entries.forEach((e,i)=>{fields.push({label:'字段 '+(i+1),owner:e,key:'name',type:'text'});input(e.name,e,'value');});break;
      case 'member':input('对象',node,'object');input('键 / 下标',node,'key');break;
      case 'call':if(node.callee.kind==='name')fields.push({label:'函数',owner:node.callee,key:'name',type:'function'});else input('函数',node,'callee');node.args.forEach((a,i)=>{fields.push({label:'参数名 '+(i+1),owner:a,key:'name',type:'parameter'});input(a.name||'参数 '+(i+1),a,'value');});break;
      case 'binary':case 'assign':field('运算','op','select',node.kind==='assign'?['=','+=','-=','*=','/=','%=','**=']:['+','-','*','/','%','**','==','!=','===','!==','<','>','<=','>=','&&','||','??','and','or','&','|','^','<<','>>','>>>','in']);input('左',node,'left');input('右',node,'right');break;
      case 'unary':case 'update':field('运算','op','select',node.kind==='update'?['++','--']:['!','not','-','+','~','typeof']);if(node.kind==='update')field('前缀','prefix','boolean');input('输入',node,'value');break;
      case 'conditional':input('条件',node,'condition');input('成立',node,'yes');input('否则',node,'no');break;
    }
    return {inputs,branches,fields};
  }
  function isPureEntry(entry){return !!entry?.pure;}
  class Graph {
    constructor(ast){this.ast=ast;this.refs=new Map();this.refresh();}
    refresh(){this.refs.clear();let seq=0;const walk=(node,parent=null,owner=null,key=null,depth=0)=>{if(!node?.kind)return;node._id||='n'+seq;if(this.refs.has(node._id))node._id=crypto.randomUUID();const ref={node,id:node._id,parent,owner,key,depth,order:seq++,...slots(node)};this.refs.set(ref.id,ref);ref.inputs.forEach(s=>walk(s.value,ref,s.owner,s.key,depth+1));ref.branches.forEach(b=>b.body.forEach((n,i)=>walk(n,ref,b.body,i,depth+1)));};walk(this.ast);return this;}
    replace(id,value){const ref=this.refs.get(id);if(!ref?.owner)throw Error('Cannot replace root');ref.owner[ref.key]=value;this.refresh();}
    connect(outputId,owner,key){const source=this.refs.get(outputId);if(!source||!expressions.has(source.node.kind))throw Error('需要一个返回值积木');const target=[...this.refs.values()].find(r=>r.node===owner||r.inputs.some(s=>s.owner===owner&&s.key===key));for(let p=target;p;p=p.parent)if(p===source)throw Error('不能连接父节点到自己的输入');owner[key]=clone(source.node);this.refresh();}
    remove(id){const ref=this.refs.get(id);if(!ref?.owner)return;if(Array.isArray(ref.owner))ref.owner.splice(ref.key,1);else ref.owner[ref.key]=literal(null);this.refresh();}
    move(id,list,index=list.length){const ref=this.refs.get(id);if(!ref||!Array.isArray(ref.owner)||expressions.has(ref.node.kind))throw Error('需要一个执行积木');let parent=[...this.refs.values()].find(r=>r.branches.some(b=>b.body===list));for(;parent;parent=parent.parent)if(parent===ref)throw Error('不能把流程连接到自身');const current=ref.owner.indexOf(ref.node);ref.owner.splice(current,1);if(ref.owner===list&&current<index)index--;list.splice(index,0,ref.node);this.refresh();}
    add(kind,branch){const node=templates[kind]?.();if(!node)throw Error('Unknown block '+kind);const list=branch||this.ast.body;list.push(expressions.has(kind)?{kind:'expr',value:node}:node);this.refresh();return node;}
    call(entry,branch){const node=entry.kind==='constant'?name(entry.name):{kind:'call',callee:name(entry.name),pure:isPureEntry(entry),args:entry.parameters.map(p=>({name:p.name,value:defaultValue(p)}))};(branch||this.ast.body).push({kind:'expr',value:node});this.refresh();return node;}
    source(){return S.print(this.ast);}
  }
  function clone(node){const value=structuredClone(node);const clear=n=>{if(!n||typeof n!=='object')return;delete n._id;Object.values(n).forEach(v=>Array.isArray(v)?v.forEach(clear):clear(v));};clear(value);return value;}
  function defaultAST(value){if(Array.isArray(value))return {kind:'array',items:value.map(defaultAST)};if(value&&typeof value==='object')return {kind:'object',entries:Object.entries(value).map(([name,value])=>({name,value:defaultAST(value)}))};return literal(value);}
  function defaultValue(p){if(p.value?.kind)return clone(p.value);if(p.default!==undefined&&p.default!==null)return defaultAST(p.default);if(p.fields)return {kind:'object',entries:p.fields.map(f=>({name:f.name,value:defaultValue(f)}))};if(p.inner||/\[\]|TArray/.test(p.type))return {kind:'array',items:[]};if(p.enum_values?.length)return literal(p.enum_values[0].value);if(p.options?.length)return literal(p.options[0].value??p.options[0]);return literal(/bool/i.test(p.type)?false:/number|int|float|double|byte/i.test(p.type)?0:/object|actor|class|interface/i.test(p.type)?null:'');}
  // Match UE 4.27 FRotator::Quaternion / FQuat::Rotator and Euler's
  // X=Roll, Y=Pitch, Z=Yaw convention. Display conversion never rewrites data.
  function eulerToQuat({X,Y,Z}){
    const half=Math.PI/360,sp=Math.sin((Y%360)*half),cp=Math.cos((Y%360)*half),sy=Math.sin((Z%360)*half),cy=Math.cos((Z%360)*half),sr=Math.sin((X%360)*half),cr=Math.cos((X%360)*half);
    return {X:cr*sp*sy-sr*cp*cy,Y:-cr*sp*cy-sr*cp*sy,Z:cr*cp*sy-sr*sp*cy,W:cr*cp*cy+sr*sp*sy};
  }
  function quatToEuler({X,Y,Z,W}){
    const degrees=180/Math.PI,singularity=Z*X-W*Y,yaw=Math.atan2(2*(W*Z+X*Y),1-2*(Y*Y+Z*Z))*degrees;
    const normalize=a=>{a=((a%360)+360)%360;return a>180?a-360:a;};
    if(singularity<-.4999995)return {X:normalize(-yaw-2*Math.atan2(X,W)*degrees),Y:-90,Z:yaw};
    if(singularity>.4999995)return {X:normalize(yaw-2*Math.atan2(X,W)*degrees),Y:90,Z:yaw};
    return {X:Math.atan2(-2*(W*X+Y*Z),1-2*(X*X+Y*Y))*degrees,Y:Math.asin(Math.max(-1,Math.min(1,2*singularity)))*degrees,Z:yaw};
  }
  root.SECMDGraph={Graph,slots,templates,labels,expressions,literal,clone,defaultValue,isPureEntry,eulerToQuat,quatToEuler};
  if(typeof module!=='undefined')module.exports=root.SECMDGraph;
})(globalThis);
