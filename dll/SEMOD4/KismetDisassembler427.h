#pragma once
// UE 4.27 Script.h / ScriptDisassembler.cpp format, decoded from a bounded
// COPY of Script. Resolvers receive operands, never dereference them here.
#include <cstdint>
#include <cstring>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
namespace semod::kismet427 {
class Reader {
public:
    const std::vector<std::uint8_t>& bytes;
    std::size_t cursor=0,ops=0;
    std::function<void()> checkpoint;
    std::function<std::string(std::uint64_t,bool)> reference;
    std::function<std::string(std::uint32_t,std::uint32_t)> name;
    explicit Reader(const std::vector<std::uint8_t>& b):bytes(b){}
    template<class T>T read(){if(cursor>bytes.size()||sizeof(T)>bytes.size()-cursor)throw std::runtime_error("truncated_operand");T v{};std::memcpy(&v,bytes.data()+cursor,sizeof(v));cursor+=sizeof(v);return v;}
    static std::string label(std::uint32_t n){std::ostringstream s;s<<"L_"<<std::hex<<n;return s.str();}
    static std::string quote(const std::string& v){std::string s="\"";for(unsigned char c:v){if(c=='"'||c=='\\'){s+='\\';s+=c;}else if(c=='\n')s+="\\n";else if(c=='\r')s+="\\r";else if(c<32)s+='?';else s+=c;}return s+'"';}
    std::string ref(bool field=false){const auto v=read<std::uint64_t>();return !v?"null":reference?reference(v,field):field?"<property>":"<object>";}
    std::string fname(){const auto comparison=read<std::uint32_t>();read<std::uint32_t>();const auto number=read<std::uint32_t>();return name?name(comparison,number):"Name("+std::to_string(comparison)+","+std::to_string(number)+")";}
    std::string str(bool unicode){std::string s;for(std::size_t i=0;i<16384;i++){
        if((i&127)==0&&checkpoint)checkpoint();std::uint32_t c=unicode?read<std::uint16_t>():read<std::uint8_t>();if(!c)return quote(s);
        if(unicode&&c>=0xd800&&c<=0xdbff){const auto low=read<std::uint16_t>();if(low<0xdc00||low>0xdfff)throw std::runtime_error("unicode_surrogate_invalid");c=0x10000+((c-0xd800)<<10)+(low-0xdc00);}else if(unicode&&c>=0xdc00&&c<=0xdfff)throw std::runtime_error("unicode_surrogate_invalid");
        if(c<0x80)s+=char(c);else if(c<0x800){s+=char(0xc0|(c>>6));s+=char(0x80|(c&63));}else if(c<0x10000){s+=char(0xe0|(c>>12));s+=char(0x80|((c>>6)&63));s+=char(0x80|(c&63));}else{s+=char(0xf0|(c>>18));s+=char(0x80|((c>>12)&63));s+=char(0x80|((c>>6)&63));s+=char(0x80|(c&63));}
    }throw std::runtime_error("string_limit");}
    std::string list(std::uint8_t end,unsigned depth){std::string s;unsigned count=0;while(cursor<bytes.size()&&bytes[cursor]!=end){if(++count>2048)throw std::runtime_error("container_limit");const auto v=expr(depth+1);if(s.size()+v.size()>48000)throw std::runtime_error("statement_text_limit");if(count>1)s+=", ";s+=v;}if(read<std::uint8_t>()!=end)throw std::runtime_error("terminator_missing");return s;}
    std::string expr(unsigned depth=0){
        if(checkpoint)checkpoint();
        if(depth>64||++ops>4096)throw std::runtime_error("expression_budget");
        const auto at=cursor;const auto op=read<std::uint8_t>();
        auto e=[&](){return expr(depth+1);};auto call=[&](std::string f){return f+"("+list(0x16,depth)+")";};
        auto pair=[&](const char* symbol){auto a=e();auto b=e();return a+symbol+b;};
        switch(op){
        case 0x00:return "local."+ref(true);case 0x01:return "self."+ref(true);case 0x02:return "default."+ref(true);case 0x48:return "out."+ref(true);case 0x6c:return "sparse."+ref(true);
        case 0x04:return "return "+e();
        case 0x06:return "goto "+label(read<std::uint32_t>());
        case 0x07:{const auto dest=read<std::uint32_t>();return "if (!("+e()+")) goto "+label(dest);}
        case 0x09:{const auto line=read<std::uint16_t>();read<std::uint8_t>();return "assert("+e()+") /* line "+std::to_string(line)+" */";}
        case 0x0b:return "nothing";case 0x0f:{const auto p=ref(true);return pair(" = ")+" /* "+p+" */";}
        case 0x12:case 0x19:case 0x1a:{const auto ctx=e();const auto skip=read<std::uint32_t>();const auto field=ref(true);return "context("+ctx+").{"+e()+"} /* null skips "+std::to_string(skip)+", "+field+" */";}
        case 0x13:case 0x2e:case 0x52:case 0x54:case 0x55:{const auto type=ref();return "cast<"+type+">("+e()+")";}
        case 0x14:case 0x43:case 0x44:case 0x5f:case 0x60:return pair(" = ");
        case 0x17:return "self";case 0x18:{const auto skip=read<std::uint32_t>();return "skip("+std::to_string(skip)+", "+e()+")";}
        case 0x1b:case 0x45:{auto f=fname();return call(f);}case 0x1c:case 0x46:case 0x68:{auto f=ref();return call(f);}
        case 0x1d:return std::to_string(read<std::int32_t>());case 0x1e:return std::to_string(read<float>());case 0x1f:return str(false);case 0x20:return ref();case 0x21:return "name"+quote(fname());
        case 0x22:case 0x23:case 0x2b:{std::string s=op==0x22?"Rotator(":op==0x23?"Vector(":"Transform(quatXYZW,locXYZ,scaleXYZ: ";for(unsigned i=0;i<(op==0x2b?10u:3u);i++){if(i)s+=", ";s+=std::to_string(read<float>());}return s+")";}
        case 0x24:case 0x2c:return std::to_string(read<std::uint8_t>());case 0x25:return "0";case 0x26:return "1";case 0x27:return "true";case 0x28:return "false";
        case 0x29:{const auto kind=read<std::uint8_t>();if(kind==0)return "Text(\"\")";if(kind==1){auto a=e(),b=e(),c=e();return "LocalizedText("+a+", "+b+", "+c+")";}if(kind==2||kind==3)return "Text("+e()+")";if(kind==4){auto table=ref(),id=e(),key=e();return "StringTableText("+table+", "+id+", "+key+")";}throw std::runtime_error("unknown_text_subtype");}
        case 0x2a:case 0x2d:return "null";
        case 0x2f:{auto type=ref();auto size=read<std::int32_t>();return type+"{"+list(0x30,depth)+"} /* size "+std::to_string(size)+" */";}
        case 0x31:{auto array=e();return array+" = ["+list(0x32,depth)+"]";}
        case 0x33:return "property("+ref(true)+")";case 0x34:return str(true);case 0x35:return std::to_string(read<std::int64_t>());case 0x36:return std::to_string(read<std::uint64_t>());
        case 0x38:{const auto kind=read<std::uint8_t>();return "primitive_cast_"+std::to_string(kind)+"("+e()+")";}
        case 0x39:case 0x3b:{auto target=e();auto count=read<std::int32_t>();return target+" = {"+list(op==0x39?0x3a:0x3c,depth)+"} /* count "+std::to_string(count)+" */";}
        case 0x3d:case 0x3f:case 0x65:{auto type=ref(true);if(op==0x3f)type+=", "+ref(true);const auto count=read<std::int32_t>();return (op==0x65?"Array<":op==0x3f?"Map<":"Set<")+type+">{"+list(op==0x65?0x66:op==0x3f?0x40:0x3e,depth)+"} /* count "+std::to_string(count)+" */";}
        case 0x42:{const auto field=ref(true);return "("+e()+")."+field;}
        case 0x4a:case 0x50:case 0x5a:case 0x5e:return "/* debug marker */";
        case 0x4b:return "delegate("+quote(fname())+")";
        case 0x4c:return "push_flow("+label(read<std::uint32_t>())+")";case 0x4d:return "goto pop_flow()";case 0x4e:return "goto computed("+e()+")";case 0x4f:return "if (!("+e()+")) goto pop_flow()";
        case 0x51:return "interface_context("+e()+")";case 0x53:return "end_script";case 0x5b:return label(read<std::uint32_t>());
        case 0x5c:return pair(" += ");case 0x5d:return "clear_delegate("+e()+")";
        case 0x61:{auto f=fname(),target=e(),value=e();return "bind("+quote(f)+", "+target+", "+value+")";}case 0x62:return pair(" -= ");
        case 0x63:{auto sig=ref();auto target=e();return call(target)+" /* signature "+sig+" */";}
        case 0x64:{auto field=ref(true);return "persistent_frame."+field+" = "+e();}
        case 0x67:return "soft_object("+e()+")";
        case 0x69:{const auto count=read<std::uint16_t>();const auto end=read<std::uint32_t>();if(count>256)throw std::runtime_error("switch_limit");std::string s="switch("+e()+"){ ";for(unsigned i=0;i<count;i++){auto test=e();const auto next=read<std::uint32_t>();auto result=e();s+="case "+test+": "+result+"; /* next "+label(next)+" */ ";if(s.size()>48000)throw std::runtime_error("statement_text_limit");}return s+"default: "+e()+" } /* end "+label(end)+" */";}
        case 0x6a:return "/* instrumentation "+std::to_string(read<std::uint8_t>())+" */";
        case 0x6b:{auto array=e(),index=e();return array+"["+index+"]";}
        case 0x6d:return "field_path("+e()+")";
        default:throw std::runtime_error("unsupported_opcode_"+std::to_string(op)+"_at_"+std::to_string(at));
        }
    }
};
}
