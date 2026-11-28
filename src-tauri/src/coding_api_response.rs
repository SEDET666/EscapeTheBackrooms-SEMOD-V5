//! Bounded wire decoding for the coding Agent only. It never extracts JSON
//! from arbitrary HTML or accepts a partial stream as an executable tool call.
use serde_json::{json, Value};

pub struct Decoded {
    pub data: Value,
    pub events: Option<Vec<Value>>,
}

const DEFAULT_BYTES: usize = 8 * 1024 * 1024;
const MAX_BYTES: usize = 256 * 1024 * 1024;
// Output token settings must not be accepted and then silently hit the old
// 8MiB transport ceiling. Keep a finite, request-specific wire/expansion bound.
pub fn response_budget(body: &str) -> usize {
    let tokens=serde_json::from_str::<Value>(body).ok().and_then(|v|
        v.get("max_completion_tokens").or_else(||v.get("max_tokens")).and_then(Value::as_u64));
    match tokens {
        Some(n) if (1024..=10_000_000).contains(&n) => (n as usize * 24 + 1024*1024).clamp(DEFAULT_BYTES,MAX_BYTES),
        _ => DEFAULT_BYTES,
    }
}

pub fn decode(bytes: &[u8], status: u32, content_type: &str, encoding: &str) -> Result<Decoded, String> {
    decode_bounded(bytes,status,content_type,encoding,DEFAULT_BYTES)
}
pub fn decode_bounded(bytes: &[u8], status: u32, content_type: &str, encoding: &str, budget: usize) -> Result<Decoded, String> {
    use std::io::Read;
    let budget=budget.clamp(DEFAULT_BYTES,MAX_BYTES);
    let mime: String = content_type.chars().filter(|c| c.is_ascii_graphic() || *c == ' ').take(100).collect();
    let error = |reason: &str| format!("AI API 响应无法使用（HTTP {status}，Content-Type: {}，{} 字节）：{reason}", if mime.is_empty(){"未提供"}else{&mime}, bytes.len());
    if bytes.len() > budget { return Err(error(&format!("响应超过本次{}字节上限",budget))); }
    if bytes.is_empty() { return Err(error("响应正文为空；请检查 API 路径及网关配置")); }
    let expand=|reader: &mut dyn Read| -> Result<Vec<u8>, ()> {let mut output=Vec::new();reader.take(budget as u64+1).read_to_end(&mut output).map_err(|_|())?;if output.len()>budget{return Err(());}Ok(output)};
    let expanded;
    let encoding=encoding.trim().to_ascii_lowercase();
    let bytes = match encoding.as_str() {
        "gzip" | "x-gzip" => {expanded=expand(&mut flate2::read::GzDecoder::new(bytes)).map_err(|_|error("gzip响应损坏、截断或解压后超过本次响应上限"))?;&expanded[..]},
        "deflate" => {expanded=expand(&mut flate2::read::ZlibDecoder::new(bytes)).or_else(|_|expand(&mut flate2::read::DeflateDecoder::new(bytes))).map_err(|_|error("deflate响应损坏、截断或解压后超过本次响应上限"))?;&expanded[..]},
        "" if bytes.starts_with(&[0x1f,0x8b]) => {expanded=expand(&mut flate2::read::GzDecoder::new(bytes)).map_err(|_|error("gzip响应损坏、截断或解压后超过本次响应上限"))?;&expanded[..]},
        "" | "identity" => bytes,
        _ => return Err(error("不支持此Content-Encoding；请求支持gzip/deflate，请检查网关压缩设置")),
    };
    let owned;
    let raw = if bytes.starts_with(&[0xff, 0xfe]) || bytes.starts_with(&[0xfe, 0xff]) {
        if bytes.len() % 2 != 0 { return Err(error("UTF-16 响应被截断")); }
        let le = bytes[0] == 0xff;
        let words: Vec<u16> = bytes[2..].chunks_exact(2).map(|b| if le {u16::from_le_bytes([b[0],b[1]])}else{u16::from_be_bytes([b[0],b[1]])}).collect();
        owned = String::from_utf16(&words).map_err(|_| error("UTF-16 编码无效"))?;
        owned.as_str()
    } else {
        std::str::from_utf8(bytes).map_err(|_| error(if bytes.starts_with(&[0x1f, 0x8b]) || !encoding.is_empty(){"收到未解码的压缩/二进制响应；请检查网关 Content-Encoding（支持 gzip/deflate）"}else{"不是 UTF-8 JSON/SSE 响应；请检查 API 路径和网关编码"}))?
    };
    let text = raw.trim_start_matches('\u{feff}').trim();
    if let Ok(data) = serde_json::from_str::<Value>(text) {
        if !data.is_object() { return Err(error("JSON 顶层必须为模型响应对象")); }
        return Ok(Decoded { data, events: None });
    }
    if text.starts_with('<') || content_type.to_ascii_lowercase().contains("text/html") {
        return Err(error("返回的是 HTML 网页，可能是网站首页、登录页或网关拦截页；OpenAI 根域名通常应请求 /v1/chat/completions，不能把网页当 API。未执行任何模型工具"));
    }
    if !(content_type.to_ascii_lowercase().contains("text/event-stream") || text.starts_with("data:") || text.starts_with("event:") || text.starts_with(':')) {
        return Err(error("既不是有效 JSON，也不是 SSE 流；请检查接口格式与地址。未执行任何模型工具"));
    }
    let normalized = text.replace("\r\n", "\n").replace('\r', "\n");
    let mut events = Vec::new();
    let mut name = String::new();
    let mut lines: Vec<&str> = Vec::new();
    let mut flush = |name: &mut String, lines: &mut Vec<&str>| -> Result<(), String> {
        if lines.is_empty() { name.clear(); return Ok(()); }
        if events.len() >= (budget/64).clamp(20000,2_000_000) { return Err(error("SSE 事件超过数量限制")); }
        let data = lines.join("\n");
        let item = if data.trim() == "[DONE]" { json!({"event":name,"done":true}) } else {
            let value: Value = serde_json::from_str(&data).map_err(|_| error("SSE 事件 JSON 损坏或被截断；未执行任何工具"))?;
            if !value.is_object() { return Err(error("SSE data 必须为对象")); }
            json!({"event":name,"data":value})
        };
        events.push(item); name.clear(); lines.clear(); Ok(())
    };
    for line in normalized.lines().chain(std::iter::once("")) {
        if line.is_empty() { flush(&mut name, &mut lines)?; continue; }
        if line.starts_with(':') { continue; }
        let (field, value) = line.split_once(':').unwrap_or((line, ""));
        let value = value.strip_prefix(' ').unwrap_or(value);
        match field { "event" => { if value.len()>128{return Err(error("SSE event 名称过长"));}name=value.to_owned(); }, "data" => lines.push(value), "id" | "retry" => (), _ => return Err(error("SSE 行格式无效")) }
    }
    if events.is_empty() { return Err(error("SSE 只包含心跳，未返回模型结果")); }
    Ok(Decoded { data: Value::Null, events: Some(events) })
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test] fn json_and_bom() { for s in ["{\"choices\":[]}","\u{feff}{\"choices\":[]}"] {assert!(decode(s.as_bytes(),200,"application/json","").unwrap().events.is_none());} }
    #[test] fn utf16() {for le in [true,false]{let mut b=if le{vec![255,254]}else{vec![254,255]};for w in "{\"message\":\"中文\"}".encode_utf16(){b.extend(if le{w.to_le_bytes()}else{w.to_be_bytes()});}assert_eq!(decode(&b,200,"application/json","").unwrap().data["message"],"中文");}}
    #[test] fn sse_crlf_and_multiline() {let r=decode(b": ping\r\nevent: delta\r\ndata: {\"choices\":\r\ndata: []}\r\n\r\ndata: [DONE]\r\n\r\n",200,"text/event-stream","").unwrap();let e=r.events.unwrap();assert_eq!(e.len(),2);assert_eq!(e[0]["event"],"delta");assert_eq!(e[1]["done"],true);}
    #[test] fn json_with_wrong_mime_still_works(){assert!(decode(b"{\"choices\":[]}",200,"text/html","").is_ok());}
    #[test] fn html_is_diagnostic_without_echoing_secrets(){let e=decode(b"<html>secret-api-key</html>",200,"text/html","").err().unwrap();assert!(e.contains("HTML")&&e.contains("/v1/chat/completions")&&!e.contains("secret-api-key"));}
    #[test] fn invalid_and_empty_rejected(){for s in ["", "not json", "null", "[]", "{\"x\":" ]{assert!(decode(s.as_bytes(),200,"application/json","").is_err());}}
    #[test] fn broken_stream_rejected(){for s in ["data: {\"broken\":\n\n", "event: ping\n\n", "data: {}\ninvalid-line\n\n", "data: []\n\n"]{assert!(decode(s.as_bytes(),200,"text/event-stream","").is_err());}}
    #[test] fn compression_error_is_clear(){assert!(decode(&[31,139,255],200,"application/json","gzip").err().unwrap().contains("gzip"));}
    #[test] fn oversized_rejected(){assert!(decode(&vec![b' ';8*1024*1024+1],200,"application/json","").is_err());}
    #[test] fn decompression_bomb_rejected(){use std::io::Write;let mut zip=flate2::write::GzEncoder::new(Vec::new(),flate2::Compression::fast());zip.write_all(&vec![b' ';8*1024*1024+1]).unwrap();assert!(decode(&zip.finish().unwrap(),200,"application/json","gzip").err().unwrap().contains("本次响应上限"));}
    #[test] fn large_token_setting_has_bounded_larger_transport_budget(){
        assert_eq!(response_budget("{}"),DEFAULT_BYTES);
        for key in ["max_tokens","max_completion_tokens"] {
            assert_eq!(response_budget(&json!({key:10_000_000}).to_string()),241_048_576);
            for v in [json!(10_000_001),json!(-1),json!(null),json!("10000000")] {assert_eq!(response_budget(&json!({key:v}).to_string()),DEFAULT_BYTES);}
        }
    }
    #[test] fn large_complete_json_and_gzip_no_longer_hit_eight_mib(){
        use std::io::Write;
        let raw=json!({"choices":[{"message":{"content":"x".repeat(9*1024*1024)}}]}).to_string();
        let budget=response_budget("{\"max_tokens\":1000000}");
        assert!(decode(raw.as_bytes(),200,"application/json","").is_err());
        assert_eq!(decode_bounded(raw.as_bytes(),200,"application/json","",budget).unwrap().data["choices"][0]["message"]["content"].as_str().unwrap().len(),9*1024*1024);
        let mut zip=flate2::write::GzEncoder::new(Vec::new(),flate2::Compression::fast());zip.write_all(raw.as_bytes()).unwrap();
        assert!(decode_bounded(&zip.finish().unwrap(),200,"application/json","gzip",budget).is_ok());
    }
    #[test] fn corrupt_gzip_rejected(){use std::io::Write;let mut zip=flate2::write::GzEncoder::new(Vec::new(),flate2::Compression::fast());zip.write_all(b"{\"choices\":[]}").unwrap();let mut data=zip.finish().unwrap();data.truncate(data.len()-3);assert!(decode(&data,200,"application/json","gzip").is_err());}
}
