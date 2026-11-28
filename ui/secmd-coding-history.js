(function(root){
  'use strict';
  const id=()=>crypto.randomUUID();
  const visible=m=>m?.role==='user'||m?.role==='assistant'&&!m.calls?.length;
  const role=e=>e.kind==='user'||e.title==='收到编程要求'?'user':e.kind==='answer'||e.title==='AI 答复'?'assistant':null;
  function stamp(state){
    state.messages||=[];state.events||=[];state.images||={};
    for(const m of state.messages){m.history_id||=id();m.history_key||=m.history_id;}
    let cursor=0,anchor=0;
    for(const e of state.events){e.detail||={};const kind=role(e);let index=e.message_index;
      if(kind){if(!Number.isInteger(index)||!visible(state.messages[index])||state.messages[index].role!==kind){const text=e.detail[kind==='user'?'prompt':'answer'];index=state.messages.findIndex((m,i)=>i>=cursor&&visible(m)&&m.role===kind&&(text===undefined||m.content===text));if(index<0)index=state.messages.findIndex((m,i)=>i>=cursor&&visible(m)&&m.role===kind);}
        if(index>=0){e.message_index=index;e.kind=kind==='user'?'user':'answer';anchor=index;cursor=index+1;}
      }
      if(!Number.isInteger(e.history_index))e.history_index=anchor;
      if(kind&&index>=0)e.history_index=index;
    }
    return state;
  }
  // Old releases occasionally persisted messages without UI events. Rebuild
  // their visible rows without changing the archived protocol transcript.
  function timeline(state){stamp(state);const seen=new Set(state.events.filter(e=>role(e)&&Number.isInteger(e.message_index)).map(e=>e.message_index)),extra=[];
    state.messages.forEach((m,i)=>{if(visible(m)&&!seen.has(i))extra.push({id:'history-'+m.history_id,title:m.role==='user'?'收到编程要求':'AI 答复',kind:m.role==='user'?'user':'answer',message_index:i,history_index:i,status:'completed',detail:{}});});
    if(!extra.length)return state.events;return [...state.events,...extra].sort((a,b)=>a.history_index-b.history_index||(role(a)==='user'?-1:role(b)==='user'?1:0));
  }
  function sessionState(session){return stamp(session.state);}
  function active(session){const h=session.history,b=h?.branches.find(b=>b.id===h.active);if(h&&!b)throw Error('会话版本索引损坏，原记录未被覆盖');return b;}
  function sync(session){const state=sessionState(session),b=active(session);if(!b)return;
    b.messages=state.messages.slice(b.at);b.events=state.events.filter(e=>e.history_index>=b.at);b.active_image_message=state.active_image_message??null;
    const current=new Map(state.messages.map(m=>[m.history_key,m.history_id]));for(const group of session.history.groups){const value=group.versions.find(v=>v.message_id===current.get(group.key));if(value)value.branch_id=b.id;}
  }
  function initialize(session){sessionState(session);if(session.history){sync(session);return;}
    const branch={id:id(),parent:null,at:0,messages:[],events:[]};session.history={schema:1,active:branch.id,branches:[branch],groups:[]};sync(session);
  }
  function info(session,index){const m=session.state.messages[index],group=session.history?.groups.find(g=>g.key===m?.history_key);if(!group)return null;const current=group.versions.findIndex(v=>v.message_id===m.history_id);return {current,total:group.versions.length-1,versions:group.versions};}
  function validMessage(session,index){const m=session.state.messages[index];if(!Number.isInteger(index)||!visible(m))throw Error('只能编辑用户指令或AI最终回复，不能修改工具调用和结果');return m;}
  function fork(session,index,content){const old=validMessage(session,index);if(typeof content!=='string'||!content.trim()&&!old.images?.length)throw Error('对话内容不能为空');if(content===old.content)return false;
    initialize(session);const h=session.history,parent=active(session),state=session.state;
    let group=h.groups.find(g=>g.key===old.history_key);if(!group){group={key:old.history_key,versions:[{message_id:old.history_id,branch_id:parent.id}]};h.groups.push(group);}
    // Editing an answer creates plain assistant text. Never reuse an original
    // provider's signed thinking blocks or claim new text was model-generated.
    const message={role:old.role,content,history_id:id(),history_key:old.history_key,...(old.role==='assistant'?{calls:[]}:{...(old.images?.length?{images:[...old.images]}:{})})};
    const event={id:id(),title:old.role==='user'?'收到编程要求':'AI 答复',kind:old.role==='user'?'user':'answer',message_index:index,history_index:index,status:'completed',time:Date.now(),detail:{edited:true}};
    const messages=[...state.messages.slice(0,index),message],events=[...state.events.filter(e=>e.history_index<index),event],branch={id:id(),parent:parent.id,at:index,messages:[message],events:[event],active_image_message:messages.findLastIndex(m=>m.images?.length)};
    h.branches.push(branch);h.active=branch.id;group.versions.push({message_id:message.history_id,branch_id:branch.id});
    session.state={...state,messages,events,active_image_message:branch.active_image_message};sync(session);return true;
  }
  function materialize(session,branchId){const h=session.history,map=new Map(h.branches.map(b=>[b.id,b])),chain=[],seen=new Set();let branch=map.get(branchId);
    while(branch){if(seen.has(branch.id))throw Error('会话版本存在循环，原记录未被覆盖');seen.add(branch.id);chain.push(branch);if(!branch.parent)break;branch=map.get(branch.parent);if(!branch)throw Error('会话父版本不存在，原记录未被覆盖');}
    if(!chain.length)throw Error('会话版本不存在');let messages=[],events=[];
    for(const b of chain.reverse()){if(!Number.isInteger(b.at)||b.at<0||b.at>messages.length||!Array.isArray(b.messages)||!Array.isArray(b.events))throw Error('会话版本数据损坏，原记录未被覆盖');messages=[...messages.slice(0,b.at),...b.messages];events=[...events.filter(e=>e.history_index<b.at),...b.events];}
    let image=chain.at(-1).active_image_message;if(!Number.isInteger(image)||!messages[image]?.images?.length)image=messages.findLastIndex(m=>m.images?.length);
    return {...session.state,messages,events,active_image_message:image};
  }
  function select(session,index,version){sessionState(session);const m=validMessage(session,index),group=session.history?.groups.find(g=>g.key===m.history_key);if(!group||!Number.isInteger(version)||version<0||version>=group.versions.length)throw Error('对话版本无效');sync(session);
    const branchId=group.versions[version].branch_id,state=materialize(session,branchId);session.history.active=branchId;session.state=state;sync(session);return state;
  }
  // Repair interrupted exchanges in inactive branches as well, without ever
  // replaying calls. Prefix indices stay stable for version selection.
  function repair(state){const rows=[];for(let i=0;i<state.messages.length;i++){const m=state.messages[i];if(m.role==='tool')continue;rows.push(m);if(m.role==='assistant'&&m.calls?.length){let j=i+1;const results=new Map();while(state.messages[j]?.role==='tool'){results.set(state.messages[j].id,state.messages[j]);j++;}for(const c of m.calls)rows.push(results.get(c.id)||{role:'tool',id:c.id,name:c.name,content:'{"interrupted":true,"result_unknown":true}',error:true});i=j-1;}}
    state.messages=rows;state.events=(state.events||[]).map(e=>e.status==='running'?{...e,status:'stopped',detail:{...e.detail,interrupted:true}}:e);return stamp(state);
  }
  function restore(session){repair(session.state);if(session.history){
      if(session.history.schema!==1||!Array.isArray(session.history.branches)||!Array.isArray(session.history.groups))throw Error('会话版本格式无法读取，原记录未被覆盖');
      // The active transcript is saved atomically alongside its branch. It is
      // authoritative after a process interruption; don't restore a stale tail.
      sync(session);
    }return session;
  }
  root.SECMDCodingHistory={stamp,timeline,sync,info,fork,select,restore,materialize};
  if(typeof module==='object'&&module.exports)module.exports=root.SECMDCodingHistory;
})(globalThis);
