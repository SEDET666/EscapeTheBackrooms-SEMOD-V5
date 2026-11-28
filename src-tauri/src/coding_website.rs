//! First-party Coding Agent V12 request boundary. Credentials never choose a URL.
use serde::Deserialize;
use serde_json::{json, Value};
use super::ApiRequest;

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub struct WebsiteCodingRequest {
    account: String,
    password: String,
    model_name: String,
    messages: Vec<Value>,
    tools: Vec<Value>,
    #[serde(default)]
    parallel_tool_calls: bool,
    #[serde(default)]
    reasoning_effort: Option<String>,
    max_completion_tokens: u32,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub struct WebsiteModelsRequest {
    account: String,
    password: String,
}

fn credentials(account:&str,password:&str)->Result<(),String> {
    if account.trim().is_empty() || account.chars().count()>100 || password.is_empty() || password.chars().count()>256 {
        Err("请输入有效网站账号和密码".into())
    } else { Ok(()) }
}

impl WebsiteModelsRequest {
    pub(super) fn into_api(self)->Result<ApiRequest,String> {
        credentials(&self.account,&self.password)?;
        Ok(ApiRequest {
            url:"https://vip.sedet.top/api/get_secommand_coding_agent_available_models.php".into(),
            headers:std::collections::HashMap::from([("Content-Type".into(),"application/json".into()),("Accept".into(),"application/json".into())]),
            body:json!({"account":self.account.trim(),"password":self.password}).to_string(),method:Some("POST".into()),
        })
    }
}

impl WebsiteCodingRequest {
    pub(super) fn into_api(self) -> Result<ApiRequest, String> {
        let account = self.account.trim();
        credentials(account,&self.password)?;
        let model=self.model_name.trim();
        if model.is_empty() || model.chars().count()>256 || model.chars().any(char::is_control) {return Err("请选择有效网站模型".into());}
        if self.messages.is_empty() || self.messages.len() > 256 || self.tools.len() > 128 || !(1024..=10_000_000).contains(&self.max_completion_tokens) {
            return Err("网站 AI 请求的消息、工具或输出参数超出范围".into());
        }
        for message in &self.messages {
            if !message.is_object() || !matches!(message["role"].as_str(),Some("system"|"developer"|"user"|"assistant"|"tool")) ||
                (message["role"] == "tool" && message["tool_call_id"].as_str().map_or(true, str::is_empty)) {
                return Err("网站 AI 消息格式无效".into());
            }
        }
        for tool in &self.tools {
            let name=tool["function"]["name"].as_str().ok_or("网站 AI 工具名称缺失")?;
            if tool["type"] != "function" || name.is_empty() || name.len()>64 || !name.bytes().all(|b|b.is_ascii_alphanumeric()||matches!(b,b'_'|b'-')) {
                return Err("网站 AI 工具格式无效".into());
            }
        }
        if self.reasoning_effort.as_deref().map_or(false, |v| !matches!(v,"none"|"minimal"|"low"|"medium"|"high"|"xhigh")) {
            return Err("网站 AI 不支持此思考强度".into());
        }
        let mut body=json!({"account":account,"password":self.password,"model_name":model,"mode":"openai","messages":self.messages,
            "tools":self.tools,"tool_choice":"auto","parallel_tool_calls":self.parallel_tool_calls,"stream":false,"max_completion_tokens":self.max_completion_tokens});
        if let Some(effort)=self.reasoning_effort { body["reasoning_effort"]=Value::String(effort); }
        let body=serde_json::to_string(&body).map_err(|_|"网站 AI 请求编码失败")?;
        if body.len()>2*1024*1024 { return Err("网站 AI 请求超过客户端 2MiB 上限，请减少图片或历史".into()); }
        Ok(ApiRequest {
            url:"https://vip.sedet.top/api/secommand_coding_agent.php".into(),
            headers:std::collections::HashMap::from([("Content-Type".into(),"application/json".into()),("Accept".into(),"application/json, text/event-stream".into())]),
            body, method:Some("POST".into()),
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn fixture()->Value {json!({"account":" user@example.com ","password":" pass with spaces ","model_name":"vendor/model-1","messages":[{"role":"user","content":"要求"}],"tools":[],"max_completion_tokens":4096})}
    #[test] fn fixed_endpoint_credentials_and_server_selected_model() {
        let r=serde_json::from_value::<WebsiteCodingRequest>(fixture()).unwrap().into_api().unwrap();
        assert_eq!(r.url,"https://vip.sedet.top/api/secommand_coding_agent.php");assert_eq!(r.method.as_deref(),Some("POST"));
        assert!(!r.headers.contains_key("Authorization"));let b:Value=serde_json::from_str(&r.body).unwrap();
        assert_eq!(b["account"],"user@example.com");assert_eq!(b["password"]," pass with spaces ");assert_eq!(b["mode"],"openai");assert_eq!(b["stream"],false);
        assert_eq!(b["model_name"],"vendor/model-1");
        for key in ["model","endpoint","api_key","reasoning_effort"] {assert!(b.get(key).is_none());}
    }
    #[test] fn rejects_caller_endpoint_key_model_and_unknown_fields() {
        for key in ["url","endpoint","headers","model","apiKey","systemPreset"] {let mut v=fixture();v[key]=json!("untrusted");assert!(serde_json::from_value::<WebsiteCodingRequest>(v).is_err());}
    }
    #[test] fn ptc_multiple_calls_are_opt_in_and_preserved() {
        for enabled in [false,true] {let mut v=fixture();v["parallel_tool_calls"]=json!(enabled);
            let r=serde_json::from_value::<WebsiteCodingRequest>(v).unwrap().into_api().unwrap();
            assert_eq!(serde_json::from_str::<Value>(&r.body).unwrap()["parallel_tool_calls"],enabled);
        }
        let r=serde_json::from_value::<WebsiteCodingRequest>(fixture()).unwrap().into_api().unwrap();
        assert_eq!(serde_json::from_str::<Value>(&r.body).unwrap()["parallel_tool_calls"],false);
        let mut v=fixture();v["parallel_tool_calls"]=json!("true");assert!(serde_json::from_value::<WebsiteCodingRequest>(v).is_err());
    }
    #[test] fn supported_effort_only() {
        for effort in ["none","minimal","low","medium","high","xhigh"] {let mut v=fixture();v["reasoning_effort"]=json!(effort);let r=serde_json::from_value::<WebsiteCodingRequest>(v).unwrap().into_api().unwrap();assert_eq!(serde_json::from_str::<Value>(&r.body).unwrap()["reasoning_effort"],effort);}
        let mut v=fixture();v["reasoning_effort"]=json!("max");assert!(serde_json::from_value::<WebsiteCodingRequest>(v).unwrap().into_api().is_err());
    }
    #[test] fn tools_images_and_tool_ids_preserved() {
        let mut v=fixture();v["tools"]=json!([{"type":"function","function":{"name":"trace_actor","parameters":{"type":"object","properties":{}}}}]);
        v["messages"]=json!([{"role":"user","content":[{"type":"image_url","image_url":{"url":"data:image/png;base64,AAAA"}}]},
            {"role":"assistant","content":null,"tool_calls":[{"id":"one","type":"function","function":{"name":"trace_actor","arguments":"{}"}}]},
            {"role":"tool","tool_call_id":"one","content":"{}"}]);
        let r=serde_json::from_value::<WebsiteCodingRequest>(v.clone()).unwrap().into_api().unwrap();let b:Value=serde_json::from_str(&r.body).unwrap();
        assert_eq!(b["messages"],v["messages"]);assert_eq!(b["tools"],v["tools"]);
    }
    #[test] fn rejects_missing_credentials_invalid_messages_and_limits() {
        for (key,value) in [("account",json!("")),("password",json!("")),("model_name",json!("")),("model_name",json!("bad\nmodel")),("messages",json!([])),("messages",json!([{"role":"tool","content":"x"}])),("messages",json!([{"role":"other","content":"x"}])),("max_completion_tokens",json!(0)),("max_completion_tokens",json!(10_000_001))] {
            let mut v=fixture();v[key]=value;assert!(serde_json::from_value::<WebsiteCodingRequest>(v).unwrap().into_api().is_err());
        }
        let mut v=fixture();v["messages"]=json!([{"role":"user","content":"x".repeat(2*1024*1024)}]);assert!(serde_json::from_value::<WebsiteCodingRequest>(v).unwrap().into_api().is_err());
    }
    #[test] fn accepts_ten_million_output_tokens_without_clamping() {
        for tokens in [65537,1_000_000,10_000_000] {
            let mut v=fixture();v["max_completion_tokens"]=json!(tokens);
            let r=serde_json::from_value::<WebsiteCodingRequest>(v).unwrap().into_api().unwrap();
            let b:Value=serde_json::from_str(&r.body).unwrap();assert_eq!(b["max_completion_tokens"],tokens);
        }
    }
    #[test] fn models_request_is_fixed_post_with_only_credentials() {
        let v=json!({"account":" me ","password":" secret "});
        let r=serde_json::from_value::<WebsiteModelsRequest>(v).unwrap().into_api().unwrap();assert_eq!(r.url,"https://vip.sedet.top/api/get_secommand_coding_agent_available_models.php");
        assert_eq!(r.method.as_deref(),Some("POST"));let b:Value=serde_json::from_str(&r.body).unwrap();assert_eq!(b,json!({"account":"me","password":" secret "}));
        for v in [json!({"account":"me","password":"p","url":"https://other.invalid"}),json!({"account":"me","password":"p","model_name":"m"})] {assert!(serde_json::from_value::<WebsiteModelsRequest>(v).is_err());}
    }
}
