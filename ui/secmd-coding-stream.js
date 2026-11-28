(function(root){
  'use strict';
  const fail=message=>{throw Error('AI 流式响应无效：'+message+'；本轮未执行任何工具');};
  function assemble(format,events){
    if(!Array.isArray(events)||!events.length||events.length>2000000)fail('事件数量无效');
    let model,usage,quota,websiteUsage;
    if(format==='openai'||format==='website'){
      let content='',finish=null,done=false;const calls=new Map();
      for(const row of events){
        if(row.done){if(done)fail('DONE重复');done=true;continue;}const d=row.data;if(!d||typeof d!=='object')fail('缺少事件数据');
        if(format==='website'&&done)fail('DONE之后仍有事件');
        if(d.error||row.event==='error')throw Error(d.error?.message||d.message||'服务商返回流式错误');
        if(format==='website'&&row.event==='secommand.quota'){if(d.success!==true||!d.quota||finish===null)fail('网站结算事件无效或早于模型结束');quota=d.quota;websiteUsage=d.usage;continue;}
        if(d.type?.startsWith('response.'))fail('服务商返回 Responses 协议，请使用 Chat Completions 接口');
        if(d.model)model=d.model;if(d.usage)usage=d.usage;
        if(row.event==='ping'||d.type==='ping')continue;
        if(!Array.isArray(d.choices))fail('OpenAI 事件缺少 choices');
        const choice=d.choices.find(c=>(c.index??0)===0);if(!choice)continue;
        const delta=choice.delta||choice.message;
        if(delta&&(done||finish!==null))fail('结束标记后仍有模型输出');
        if(delta){
          if(typeof delta.content==='string')content+=delta.content;
          else if(Array.isArray(delta.content))for(const b of delta.content)if(b.type==='text')content+=b.text||'';
          if(delta.refusal)fail('模型拒绝执行：'+delta.refusal);
          if(delta.function_call)fail('服务商返回过时 function_call，请启用原生 tool_calls');
          for(const [i,t]of (delta.tool_calls||[]).entries()){
            const index=t.index??(choice.message?i:null);if(!Number.isInteger(index)||index<0||index>63)fail('工具分片索引无效');
            let call=calls.get(index);if(!call){call={id:'',type:'function',function:{name:'',arguments:''}};calls.set(index,call);}
            if(t.type&&t.type!=='function')fail('不支持此工具类型');
            if(t.id){if(call.id&&call.id!==t.id)fail('工具ID在分片中发生变化');call.id=t.id;}
            if(t.function?.name)call.function.name+=t.function.name;
            if(t.function?.arguments!==undefined){if(typeof t.function.arguments!=='string')fail('工具参数分片不是字符串');call.function.arguments+=t.function.arguments;}
          }
        }
        if(choice.finish_reason!=null){if(finish!==null&&finish!==choice.finish_reason)fail('结束原因冲突');finish=choice.finish_reason;}
      }
      if(finish===null)fail('连接在完整 finish_reason 前结束');
      if(format==='website'&&(!done||!quota))fail('网站响应尚未完成结算和最终DONE');
      for(const call of calls.values()){
        if(!call.id||!call.function.name)fail('工具ID或名称不完整');
        let args;try{args=JSON.parse(call.function.arguments);}catch{fail('工具参数JSON不完整');}
        if(!args||Array.isArray(args)||typeof args!=='object')fail('工具参数必须为对象');
      }
      const completion={model,usage,choices:[{finish_reason:finish,message:{role:'assistant',content,tool_calls:[...calls].sort((a,b)=>a[0]-b[0]).map(v=>v[1])}}]};
      return format==='website'?{success:true,model,usage:websiteUsage||usage,quota,completion}:completion;
    }
    const blocks=new Map();let started=false,stopped=false,reason=null;
    for(const row of events){const d=row.data;if(row.done)continue;if(!d||typeof d!=='object')fail('Anthropic事件数据缺失');const type=d.type||row.event;
      if(type==='error'||d.error)throw Error(d.error?.message||'服务商返回流式错误');
      if(type==='ping')continue;if(stopped)fail('message_stop之后仍有输出');
      switch(type){
        case 'message_start':if(started)fail('message_start重复');started=true;model=d.message?.model;usage=d.message?.usage;break;
        case 'content_block_start':{if(!started||!Number.isInteger(d.index)||d.index<0||d.index>127||blocks.has(d.index))fail('内容块索引/顺序无效');const b=structuredClone(d.content_block);if(!b||!['text','tool_use','thinking','redacted_thinking'].includes(b.type))fail('不支持的内容块');blocks.set(d.index,{block:b,json:'',partial:false,closed:false});break;}
        case 'content_block_delta':{const state=blocks.get(d.index);if(!state||state.closed)fail('内容块不存在或已经关闭');const b=state.block,v=d.delta;
          if(v?.type==='text_delta'&&b.type==='text')b.text=(b.text||'')+(v.text||'');
          else if(v?.type==='input_json_delta'&&b.type==='tool_use'){state.partial=true;state.json+=v.partial_json||'';}
          else if(v?.type==='thinking_delta'&&b.type==='thinking')b.thinking=(b.thinking||'')+(v.thinking||'');
          else if(v?.type==='signature_delta'&&b.type==='thinking')b.signature=(b.signature||'')+(v.signature||'');
          else fail('内容块增量类型不匹配');break;}
        case 'content_block_stop':{const state=blocks.get(d.index);if(!state||state.closed)fail('内容块结束索引无效');if(state.partial)try{state.block.input=JSON.parse(state.json);}catch{fail('工具JSON未完整结束');}state.closed=true;break;}
        case 'message_delta':if(!started)fail('缺少message_start');if(d.delta?.stop_reason)reason=d.delta.stop_reason;if(d.usage)usage={...usage,...d.usage};break;
        case 'message_stop':if(!started||!reason||[...blocks.values()].some(v=>!v.closed))fail('消息尚未完整结束');stopped=true;break;
        default:fail('未识别的Anthropic事件');
      }
    }
    if(!stopped)fail('连接在message_stop前结束');
    const content=[...blocks].sort((a,b)=>a[0]-b[0]).map(v=>v[1].block);
    for(const block of content)if(block.type==='tool_use'&&(!block.id||!block.name||!block.input||Array.isArray(block.input)||typeof block.input!=='object'))fail('工具身份或参数不完整');
    return {model,usage,stop_reason:reason,content};
  }
  root.SECMDCodingStream={assemble};
  if(typeof module==='object'&&module.exports)module.exports=root.SECMDCodingStream;
})(globalThis);
