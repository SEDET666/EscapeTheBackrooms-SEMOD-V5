/* SECOMMAND 5: shared syntax tree for the editor, plugins and Agent tasks. */
(function (root) {
  "use strict";
  const precedence = {"=":1,"+=":1,"-=":1,"*=":1,"/=":1,"%=":1,"**=":1,"??":2,"||":3,"or":3,"&&":4,"and":4,"|":5,"^":6,"&":7,"==":8,"!=":8,"===":8,"!==":8,"<":9,">":9,"<=":9,">=":9,"in":9,"<<":10,">>":10,">>>":10,"+":11,"-":11,"*":12,"/":12,"%":12,"**":13};
  const blockedKeys = new Set(["__proto__","prototype","constructor"]);
  function propertyKey(key) { key = String(key); if (blockedKeys.has(key)) throw new Error("Reserved member: " + key); return key; }
  class Lexer {
    constructor(source) { this.source = source; this.position = 0; this.line = 1; this.tokens = []; this.scan(); }
    fail(message) { throw new SyntaxError(message + " at line " + this.line); }
    scan() {
      const s = this.source;
      while (this.position < s.length) {
        const start = this.position, line = this.line, c = s[start];
        if (/\s/.test(c)) { if (c === "\n") this.line++; this.position++; continue; }
        if (c === "#" || s.startsWith("//", start)) { while (this.position < s.length && s[this.position] !== "\n") this.position++; continue; }
        if (s.startsWith("/*",start)) { const end = s.indexOf("*/",start+2); if (end < 0) this.fail("Unclosed comment"); this.line += (s.slice(start,end).match(/\n/g)||[]).length; this.position = end+2; continue; }
        let value, kind;
        if (c === '"' || c === "'") {
          kind = "literal"; value = ""; this.position++;
          let closed = false;
          while (this.position < s.length) {
            let ch = s[this.position++];
            if (ch === c) { closed = true; break; }
            if (ch === "\n") this.line++;
            if (ch === "\\") {
              ch = s[this.position++];
              if (ch === "u") { const hex = s.slice(this.position,this.position+4); if (!/^[0-9a-f]{4}$/i.test(hex)) this.fail("Invalid unicode escape"); value += String.fromCharCode(parseInt(hex,16)); this.position += 4; }
              else value += ({n:"\n",r:"\r",t:"\t",b:"\b",f:"\f","0":"\0"})[ch] ?? ch;
            } else value += ch;
          }
          if (!closed) this.fail("Unclosed string");
        } else if (/\d/.test(c) || c === "." && /\d/.test(s[start+1] || "")) {
          const raw = s.slice(start).match(/^(?:0[xX][0-9a-fA-F]+|0[bB][01]+|(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?)/)?.[0];
          if (!raw) this.fail("Invalid number"); kind = "literal"; value = Number(raw); this.position += raw.length;
        } else if (/[\p{L}_$]/u.test(c)) {
          value = s.slice(start).match(/^[\p{L}\p{N}_$]+/u)[0]; this.position += value.length; kind = "name";
        } else {
          value = [">>>","===","!==","**=","=>","->","++","--","+=","-=","*=","/=","%=","==","!=","<=",">=","&&","||","??","<<",">>","**"].find(op => s.startsWith(op,start)) || c;
          if (!"{}[]();:,.?+-*/%=!~<>|&^".includes(c)) this.fail("Unexpected character " + c);
          kind = "symbol"; this.position += value.length;
        }
        this.tokens.push({kind,value,start,end:this.position,line});
      }
      this.tokens.push({kind:"eof",value:"EOF",start:s.length,end:s.length,line:this.line});
    }
  }
  class Parser {
    constructor(source) { this.tokens = new Lexer(source).tokens; this.i = 0; }
    peek(value) { return value === undefined ? this.tokens[this.i] : this.tokens[this.i].value === value; }
    take(value) { if (value !== undefined && !this.peek(value)) this.fail("Expected " + value); return this.tokens[this.i++]; }
    match(value) { if (!this.peek(value)) return false; this.i++; return true; }
    fail(message) { const token = this.peek(); throw new SyntaxError(message + " at line " + token.line); }
    name() { if (this.peek().kind !== "name") this.fail("Expected identifier"); return this.take().value; }
    typeName() { let type = this.name(); while (this.match("[")) { this.take("]"); type += "[]"; } return type; }
    program() { const body = []; while (!this.peek("EOF")) body.push(this.statement()); return {kind:"program",body}; }
    body() { if (!this.match("{")) return [this.statement()]; const out = []; while (!this.match("}")) { if (this.peek("EOF")) this.fail("Unclosed block"); out.push(this.statement()); } return out; }
    condition() { const paren = this.match("("); const value = this.expression(); if (paren) this.take(")"); return value; }
    statement() {
      const line = this.peek().line;
      if (this.match(";")) return {kind:"empty",line};
      if (this.peek("{")) return {kind:"block",body:this.body(),line};
      if (["let","const","var"].includes(this.peek().value)) {
        const declaration=this.take().value;
        const name = this.name(), type = this.match(":") ? this.typeName() : "any";
        const value = this.match("=") ? this.expression() : {kind:"literal",value:null}; this.match(";"); return {kind:"let",declaration,name,type,value,line};
      }
      if (this.match("function") || this.match("def") || this.match("fn")) {
        const name = this.name(), params = this.parameters(), type = this.match("->") || this.match(":") ? this.typeName() : "any";
        return {kind:"fn",name,params,type,body:this.body(),line};
      }
      if (this.match("if")) { const condition = this.condition(), body = this.body(), otherwise = this.match("else") ? this.body() : []; return {kind:"if",condition,body,otherwise,line}; }
      if (this.match("while")) return {kind:"while",condition:this.condition(),body:this.body(),line};
      if (this.match("do")) { const body = this.body(); this.take("while"); const condition = this.condition(); this.match(";"); return {kind:"do",body,condition,line}; }
      if (this.match("for")) {
        this.take("(");
        const saved = this.i; this.match("let") || this.match("var");
        if (this.peek().kind === "name" && ["of","in"].includes(this.tokens[this.i+1]?.value)) {
          const name = this.name(), keys = this.take().value === "in", iterable = this.expression(); this.take(")"); return {kind:"foreach",name,keys,iterable,body:this.body(),line};
        }
        this.i = saved; const init = this.peek(";") ? (this.take(),{kind:"empty"}) : this.statement();
        const condition = this.peek(";") ? {kind:"literal",value:true} : this.expression(); this.take(";");
        const update = this.peek(")") ? {kind:"literal",value:null} : this.expression(); this.take(")"); return {kind:"for",init,condition,update,body:this.body(),line};
      }
      if (this.match("foreach")) { this.take("("); const name = this.name(); this.take("in"); const iterable = this.expression(); this.take(")"); return {kind:"foreach",name,keys:false,iterable,body:this.body(),line}; }
      if (this.match("switch")) {
        const value = this.condition(), cases = []; this.take("{");
        while (!this.match("}")) {
          const test = this.match("case") ? this.expression() : (this.take("default"),null); this.take(":"); const body = [];
          while (!this.peek("case") && !this.peek("default") && !this.peek("}")) body.push(this.statement()); cases.push({test,body});
        } return {kind:"switch",value,cases,line};
      }
      if (this.match("try")) {
        const body = this.body(); let name = "error", handler = [], finalizer = [], hasCatch=false, hasFinally=false;
        if (this.match("catch")) { hasCatch=true; if (this.match("(")) { name = this.name(); this.take(")"); } handler = this.body(); }
        if (this.match("finally")) { hasFinally=true; finalizer = this.body(); }
        if(!hasCatch && !hasFinally) this.fail("Expected catch or finally");
        return {kind:"try",body,name,handler,finalizer,hasCatch,hasFinally,line};
      }
      for (const kind of ["return","throw","break","continue"]) if (this.match(kind)) {
        const value = ["break","continue"].includes(kind) || this.peek(";") || this.peek("}") || this.peek("EOF") ? {kind:"literal",value:null} : this.expression(); this.match(";"); return {kind,value,line};
      }
      const value = this.expression(); this.match(";"); return {kind:"expr",value,line};
    }
    parameters() {
      this.take("("); const params = [];
      if (!this.match(")")) do {
        const name = this.name(), type = this.match(":") ? this.typeName() : "any";
        const value = this.match("=") ? this.expression(2) : null; params.push({name,type,value});
        if (this.match(")")) break; this.take(",");
      } while (true); return params;
    }
    expression(min = 1) {
      let left = this.primary();
      while (true) {
        if (this.match("(")) {
          const args = [];
          if (!this.match(")")) do {
            let name = null;
            if (this.peek().kind === "name" && this.tokens[this.i+1].value === "=") { name = this.take().value; this.take("="); }
            args.push({name,value:this.expression()}); if (this.match(")")) break; this.take(",");
          } while (true);
          left = {kind:"call",callee:left,args}; continue;
        }
        if (this.match(".")) { left = {kind:"member",object:left,key:{kind:"literal",value:this.name()},computed:false}; continue; }
        if (this.match("[")) { const key = this.expression(); this.take("]"); left = {kind:"member",object:left,key,computed:true}; continue; }
        if (this.peek("++") || this.peek("--")) { left = {kind:"update",op:this.take().value,value:left,prefix:false}; continue; }
        if (min <= 2 && this.match("?")) { const yes = this.expression(); this.take(":"); left = {kind:"conditional",condition:left,yes,no:this.expression(2)}; continue; }
        const op = this.peek().value, level = precedence[op]; if (!level || level < min) break;
        this.take(); const right = this.expression(level + (level === 1 || op === "**" ? 0 : 1)); left = {kind:level === 1 ? "assign" : "binary",op,left,right};
      } return left;
    }
    primary() {
      const token = this.take();
      if (token.kind === "literal") return {kind:"literal",value:token.value};
      if (["true","false","null"].includes(token.value)) return {kind:"literal",value:{true:true,false:false,null:null}[token.value]};
      if (["!","not","-","+","~","typeof","++","--"].includes(token.value)) return {kind:["++","--"].includes(token.value) ? "update" : "unary",op:token.value,value:this.expression(14),prefix:true};
      if (token.value === "function" || token.value === "fn") { const params = this.parameters(); return {kind:"lambda",params,body:this.body()}; }
      if (token.value === "(") { const value = this.expression(); this.take(")"); return value; }
      if (token.value === "[") { const items = []; if (!this.match("]")) do { items.push(this.expression()); if (this.match("]")) break; this.take(","); if (this.match("]")) break; } while(true); return {kind:"array",items}; }
      if (token.value === "{") {
        const entries = [];
        if (!this.match("}")) do { const key = this.take(); if (!["literal","name"].includes(key.kind)) this.fail("Expected object key"); this.take(":"); entries.push({name:String(key.value),value:this.expression()}); if (this.match("}")) break; this.take(","); if (this.match("}")) break; } while(true);
        return {kind:"object",entries};
      }
      if (token.kind === "name") return {kind:"name",name:token.value}; this.fail("Expected expression");
    }
  }
  const q = value => JSON.stringify(value);
  function expression(node) {
    if (!node) return "null";
    switch(node.kind) {
      case "literal": return q(node.value);
      case "name": return node.name;
      case "array": return "[" + node.items.map(expression).join(", ") + "]";
      case "object": return "{" + node.entries.map(e=>q(e.name)+": "+expression(e.value)).join(", ") + "}";
      case "member": {
        const key=node.key?.kind==='literal'?node.key.value:null, safe=typeof key==='string'&&/^[\p{L}_$][\p{L}\p{N}_$]*$/u.test(key);
        if(safe){const object=node.object?.kind==='binary'||node.object?.kind==='conditional'||node.object?.kind==='assign'?'('+expression(node.object)+')':expression(node.object);return object+'.'+key;}
        return "(" + expression(node.object) + ")[" + expression(node.key) + "]";
      }
      case "call": return (node.callee.kind==='lambda'?'('+expression(node.callee)+')':expression(node.callee))+"("+node.args.map(a=>(a.name ? a.name+"=" : "")+expression(a.value)).join(", ")+")";
      case "binary": case "assign": return "("+expression(node.left)+" "+node.op+" "+expression(node.right)+")";
      case "unary": return "("+node.op+" "+expression(node.value)+")";
      case "update": return node.prefix ? "("+node.op+expression(node.value)+")" : "("+expression(node.value)+node.op+")";
      case "conditional": return "("+expression(node.condition)+" ? "+expression(node.yes)+" : "+expression(node.no)+")";
      case "lambda": return "function("+node.params.map(p=>p.name+(p.type && p.type!=="any"?":"+p.type:"")+(p.value?"="+expression(p.value):"")).join(", ")+") "+body(node.body,0);
      default: throw new Error("Unknown expression " + node.kind);
    }
  }
  function body(nodes,depth) { return "{\n"+nodes.map(n=>statement(n,depth+1)).join("\n")+"\n"+"  ".repeat(depth)+"}"; }
  function statement(n,d=0) {
    const pad="  ".repeat(d), e=expression; let s;
    switch(n.kind) {
      case "program": return n.body.map(n=>statement(n,d)).join("\n");
      case "empty": s=";"; break;
      case "block": s=body(n.body,d); break;
      case "let": s=(n.declaration||"let")+" "+n.name+(n.type && n.type!=="any"?":"+n.type:"")+" = "+e(n.value)+";"; break;
      case "fn": s="def "+n.name+"("+n.params.map(p=>p.name+(p.type && p.type!=="any"?":"+p.type:"")+(p.value?"="+e(p.value):"")).join(", ")+")"+(n.type&&n.type!=="any"?"->"+n.type:"")+" "+body(n.body,d); break;
      case "if": s="if ("+e(n.condition)+") "+body(n.body,d)+(n.otherwise.length?" else "+body(n.otherwise,d):""); break;
      case "while": s="while ("+e(n.condition)+") "+body(n.body,d); break;
      case "do": s="do "+body(n.body,d)+" while ("+e(n.condition)+");"; break;
      case "for": s="for ("+statement(n.init).trim()+" "+e(n.condition)+"; "+e(n.update)+") "+body(n.body,d); break;
      case "foreach": s="for (let "+n.name+" "+(n.keys?"in":"of")+" "+e(n.iterable)+") "+body(n.body,d); break;
      case "switch": s="switch ("+e(n.value)+") {\n"+n.cases.map(c=>pad+"  "+(c.test?"case "+e(c.test):"default")+":\n"+c.body.map(n=>statement(n,d+2)).join("\n")).join("\n")+"\n"+pad+"}"; break;
      case "try": s="try "+body(n.body,d)+(n.hasCatch||n.handler.length?" catch ("+n.name+") "+body(n.handler,d):"")+(n.hasFinally||n.finalizer.length?" finally "+body(n.finalizer,d):""); break;
      case "return": case "throw": s=n.kind+" "+e(n.value)+";"; break;
      case "break": case "continue": s=n.kind+";"; break;
      case "expr": s=(["object","lambda"].includes(n.value.kind)?"("+e(n.value)+")":e(n.value))+";"; break;
      default: throw new Error("Unknown statement " + n.kind);
    } return pad+s;
  }
  class Scope {
    constructor(parent=null) { this.parent=parent; this.values=Object.create(null); this.constants=new Set(); }
    define(name,value,constant=false) { propertyKey(name); if (Object.hasOwn(this.values,name)) throw new Error("Already declared: "+name); this.values[name]=value; if(constant) this.constants.add(name); return value; }
    get(name) { propertyKey(name); if (Object.hasOwn(this.values,name)) return this.values[name]; if(this.parent) return this.parent.get(name); throw new Error("Unknown variable: "+name); }
    set(name,value) { propertyKey(name); if (Object.hasOwn(this.values,name)) { if(this.constants.has(name)) throw new Error("Cannot assign constant: "+name); this.values[name]=value; return value; } if(this.parent) return this.parent.set(name,value); throw new Error("Unknown variable: "+name); }
  }
  class Flow { constructor(kind,value) { this.kind=kind; this.value=value; } }
  class Runtime {
    constructor(builtins={},options={}) {
      this.root=new Scope(); this.options=options; this.steps=0; this.depth=0; this.cancelled=false; this.hooks=new Map(); this.owner=options.owner || globalThis.crypto?.randomUUID?.() || "secmd-"+Date.now()+"-"+Math.random();
      Object.entries(builtins).forEach(([k,v])=>this.root.define(k,v));
    }
    stop(error) { if(this.cancelled)return;this.cancelled=true; this.options.onStop?.(this,error); }
    async initialize(source,disableGlobal=false){const ast=parse(source);await this.sequence(disableGlobal?ast.body.filter(n=>n.kind==='fn'||n.kind==='let'):ast.body);return this.root.values;}
    async getGlobal(name){await this.options.authorize?.();return this.root.get(name);}
    async setGlobal(name,value){await this.options.authorize?.();return this.root.set(name,value);}
    async callName(name,args={}){await this.options.authorize?.();return Object.hasOwn(this.root.values,name)?this.call(this.root.get(name),[],args):null;}
    async checkpoint() { await this.options.authorize?.(); if(this.cancelled) throw new Error("Execution stopped"); if(++this.steps%256===0) { await new Promise(r=>setTimeout(r,0)); if(this.cancelled) throw new Error("Execution stopped"); } if(this.options.maxSteps && this.steps>this.options.maxSteps) throw new Error("Instruction limit exceeded"); }
    async call(fn,args,kwargs={}) {
      await this.checkpoint();
      if (typeof fn === "function") return fn.secmdNamed ? fn(...args,kwargs) : fn(...args);
      if (!fn || fn.kind!=="closure") throw new Error("Value is not callable");
      if (++this.depth>128) { --this.depth; throw new Error("Call depth exceeded"); }
      try { const env=new Scope(fn.scope); for(let i=0;i<fn.node.params.length;i++) { const p=fn.node.params[i]; env.define(p.name,Object.hasOwn(kwargs,p.name)?kwargs[p.name]:i<args.length?args[i]:p.value?await this.eval(p.value,env):null); } try { await this.sequence(fn.node.body,env); } catch(flow) { if(flow instanceof Flow && flow.kind==="return") return flow.value; throw flow; } return null; } finally { --this.depth; }
    }
    async target(n,env) { if(n.kind==="name") return {get:()=>env.get(n.name),set:v=>env.set(n.name,v)}; if(n.kind==="member") { const obj=await this.eval(n.object,env), key=propertyKey(await this.eval(n.key,env)); if(obj==null) throw new Error("Null member target"); return {get:()=>obj[key],set:v=>(obj[key]=v)}; } throw new Error("Invalid assignment target"); }
    async eval(n,env=this.root) {
      await this.checkpoint();
      const e=x=>this.eval(x,env);
      switch(n.kind) {
        case "literal": return n.value;
        case "name": return env.get(n.name);
        case "array": { const result=[]; for(const item of n.items) result.push(await e(item)); return result; }
        case "object": { const result=Object.create(null); for(const entry of n.entries) result[propertyKey(entry.name)]=await e(entry.value); return result; }
        case "lambda": return {kind:"closure",node:n,scope:env};
        case "member": { const obj=await e(n.object),key=propertyKey(await e(n.key)); if(obj==null) throw new Error("Null member target"); if(Array.isArray(obj)&&["map","filter","reduce","find","some","every"].includes(key))return async(callback,initial)=>{const result=[],length=obj.length;let accumulator=initial,hasAccumulator=initial!==undefined;for(let i=0;i<length;i++){await this.checkpoint();if(!(i in obj))continue;if(key==="reduce"&&!hasAccumulator){accumulator=obj[i];hasAccumulator=true;continue;}const value=await this.call(callback,key==="reduce"?[accumulator,obj[i],i,obj]:[obj[i],i,obj]);if(key==="map")result.push(value);if(key==="filter"&&value)result.push(obj[i]);if(key==="reduce")accumulator=value;if(key==="find"&&value)return obj[i];if(key==="some"&&value)return true;if(key==="every"&&!value)return false;}if(key==="reduce"){if(!hasAccumulator)throw Error("Empty reduce without initial value");return accumulator;}return key==="some"?false:key==="every"?true:key==="find"?null:result;};const value=obj[key]; return typeof value==="function" ? value.bind(obj) : value; }
        case "call": { const fn=await e(n.callee), args=[], kwargs={}; for(const arg of n.args) { const value=await e(arg.value); if(arg.name) kwargs[propertyKey(arg.name)]=value; else args.push(value); } return this.call(fn,args,kwargs); }
        case "unary": { const v=await e(n.value); switch(n.op) { case "!":case "not":return !v;case "-":return -v;case "+":return +v;case "~":return ~v;case "typeof":return typeof v; } break; }
        case "update": { const ref=await this.target(n.value,env), value=Number(ref.get()); ref.set(value+(n.op==="++"?1:-1)); return n.prefix?ref.get():value; }
        case "conditional": return await e(n.condition)?e(n.yes):e(n.no);
        case "assign": { const ref=await this.target(n.left,env),right=await e(n.right); return ref.set(n.op==="="?right:binary(n.op.slice(0,-1),ref.get(),right)); }
        case "binary": { const left=await e(n.left); if(n.op==="&&"||n.op==="and") return left && e(n.right); if(n.op==="||"||n.op==="or") return left || e(n.right); if(n.op==="??") return left ?? e(n.right); return binary(n.op,left,await e(n.right)); }
      } throw new Error("Unsupported expression: "+n.kind);
    }
    async sequence(nodes,env=this.root) {
      await this.options.authorize?.();
      for (const n of nodes) if(n.kind==="fn" && !Object.hasOwn(env.values,n.name)) env.define(n.name,{kind:"closure",node:n,scope:env});
      for(const n of nodes) await this.execute(n,env);
    }
    async execute(n,env=this.root) {
      await this.checkpoint(); const e=x=>this.eval(x,env), seq=nodes=>this.sequence(nodes,new Scope(env));
      switch(n.kind) {
        case "program": return this.sequence(n.body,env);
        case "empty": case "fn": return;
        case "let": env.define(n.name,await e(n.value),n.declaration==="const"); return;
        case "expr": return e(n.value);
        case "block": return seq(n.body);
        case "if": return seq(await e(n.condition)?n.body:n.otherwise);
        case "return":case "break":case "continue": throw new Flow(n.kind,await e(n.value));
        case "throw": throw new Error(String(await e(n.value)));
        case "try": { try { await seq(n.body); } catch(error) { if(error instanceof Flow || this.cancelled || !(n.hasCatch||n.handler.length)) throw error; const scope=new Scope(env); scope.define(n.name,String(error.message||error)); await this.sequence(n.handler,scope); } finally { await seq(n.finalizer); } return; }
        case "switch": { const value=await e(n.value); let start=-1,otherwise=-1; for(let i=0;i<n.cases.length;i++) { const c=n.cases[i]; if(!c.test) otherwise=i; else if(value===await e(c.test)) { start=i; break; } } if(start<0) start=otherwise; try { if(start>=0) for(let i=start;i<n.cases.length;i++) await seq(n.cases[i].body); } catch(flow) { if(!(flow instanceof Flow && flow.kind==="break")) throw flow; } return; }
        case "foreach": { const iterable=await e(n.iterable); const values=n.keys?Object.keys(iterable):iterable; if(!values || typeof values[Symbol.iterator]!=="function") throw new Error("Not iterable"); for(const value of values) { const scope=new Scope(env); scope.define(n.name,value); try { await this.sequence(n.body,scope); } catch(flow) { if(flow instanceof Flow && flow.kind==="break") break; if(!(flow instanceof Flow && flow.kind==="continue")) throw flow; } } return; }
        case "for":case "while":case "do": {
          const scope=new Scope(env); if(n.init) await this.execute(n.init,scope); let first=true;
          while(n.kind==="do"&&first || await this.eval(n.condition,scope)) {
            first=false; try { await this.sequence(n.body,new Scope(scope)); } catch(flow) { if(flow instanceof Flow && flow.kind==="break") break; if(!(flow instanceof Flow && flow.kind==="continue")) throw flow; }
            if(n.update) await this.eval(n.update,scope); await this.checkpoint();
          } return;
        }
      } throw new Error("Unsupported statement: "+n.kind);
    }
    async run(source) { await this.options.authorize?.(true); const ast=typeof source==="string"?parse(source):source; try { return await this.execute(ast); } catch(flow) { if(flow instanceof Flow && flow.kind==="return") return flow.value; throw flow; } }
  }
  function binary(op,a,b) {
    switch(op) { case "+":return a+b;case "-":return a-b;case "*":return a*b;case "/":if(b===0) throw new Error("Division by zero");return a/b;case "%":if(b===0)throw new Error("Modulo by zero");return a%b;case "**":return a**b;
      case "==":case "===":return a===b;case "!=":case "!==":return a!==b;case "<":return a<b;case ">":return a>b;case "<=":return a<=b;case ">=":return a>=b;case "&":return a&b;case "|":return a|b;case "^":return a^b;case "<<":return a<<b;case ">>":return a>>b;case ">>>":return a>>>b;case "in":return Object.hasOwn(b,propertyKey(a));default:throw new Error("Unsupported operator "+op); }
  }
  function functionReturns(node) {
    const variables=new Map(),returns=[];
    const info=(n,seen=new Set())=>{
      if(!n)return {type:'any'};
      if(n.kind==='literal')return {type:n.value===null?'any':typeof n.value};
      if(n.kind==='object')return {type:'object',fields:n.entries.map(e=>({name:e.name,...info(e.value,seen)}))};
      if(n.kind==='array')return {type:'array'};
      if(n.kind==='name'&&variables.has(n.name)&&!seen.has(n.name)){const next=new Set(seen);next.add(n.name);return info(variables.get(n.name),next);}
      return {type:'any'};
    };
    const walk=n=>{if(!n||typeof n!=='object'||['fn','lambda'].includes(n.kind))return;if(n.kind==='let')variables.set(n.name,n.value);if(n.kind==='return'){returns.push(info(n.value));return;}for(const v of Object.values(n))if(Array.isArray(v))v.forEach(walk);else if(v&&typeof v==='object')walk(v);};
    (node.body||[]).forEach(walk);
    if(returns.length&&returns.every(r=>r.fields)){
      const fields=new Map();for(const r of returns)for(const field of r.fields)fields.set(field.name,{...field,project:true});return [...fields.values()];
    }
    return [{name:'返回值',type:node.type||returns[0]?.type||'any',project:false}];
  }
  function parse(source) { return new Parser(String(source)).program(); }
  function named(fn) { fn.secmdNamed=true; return fn; }
  const api={parse,functionReturns,print:statement,expression,Lexer,Runtime,Scope,Flow,binary,named}; root.SECMD=api; if(typeof module!=="undefined") module.exports=api;
})(globalThis);
