#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace semod {
struct JsonRootMember { std::string key; std::size_t start; std::size_t end; std::string text; char type; };
// Only IPC validation uses this parser; legacy SDK/control readers retain
// their established semantics. Bounds and duplicate rejection prevent an
// authenticated header from disagreeing with its executing command/params.
class StrictJson final {
public:
    explicit StrictJson(std::string_view input) : input_(input) {}
    bool Object(std::vector<JsonRootMember>* root = nullptr) {
        Space();
        if (!Value(0, root)) return false;
        Space();
        return pos_ == input_.size() && !input_.empty() && input_[first_] == '{';
    }
private:
    void Space() { while (pos_ < input_.size() && (input_[pos_]==' ' || input_[pos_]=='\r' || input_[pos_]=='\n' || input_[pos_]=='\t')) ++pos_; }
    bool Eat(char c) { if (pos_ >= input_.size() || input_[pos_] != c) return false; ++pos_; return true; }
    bool Hex4(std::uint32_t* cp) {
        *cp=0;
        for(int i=0;i<4;++i) {
            if(pos_>=input_.size()) return false;
            char c=input_[pos_++]; unsigned v;
            if(c>='0'&&c<='9')v=c-'0';else if(c>='a'&&c<='f')v=c-'a'+10;
            else if(c>='A'&&c<='F')v=c-'A'+10;else return false;
            *cp=(*cp<<4)|v;
        }
        return true;
    }
    static void Utf8(std::uint32_t cp,std::string* out) {
        if(cp<0x80)out->push_back(static_cast<char>(cp));
        else if(cp<0x800){out->push_back(static_cast<char>(0xc0|(cp>>6)));out->push_back(static_cast<char>(0x80|(cp&63)));}
        else if(cp<0x10000){out->push_back(static_cast<char>(0xe0|(cp>>12)));out->push_back(static_cast<char>(0x80|((cp>>6)&63)));out->push_back(static_cast<char>(0x80|(cp&63)));}
        else {out->push_back(static_cast<char>(0xf0|(cp>>18)));out->push_back(static_cast<char>(0x80|((cp>>12)&63)));out->push_back(static_cast<char>(0x80|((cp>>6)&63)));out->push_back(static_cast<char>(0x80|(cp&63)));}
    }
    bool String(std::string* text) {
        if(!Eat('"'))return false;
        while(pos_<input_.size()) {
            const unsigned char c=input_[pos_++];
            if(c=='"')return true;
            if(c<0x20)return false;
            if(c!='\\'){if(text)text->push_back(static_cast<char>(c));continue;}
            if(pos_>=input_.size())return false;
            const char e=input_[pos_++]; char decoded;
            switch(e) {
            case '"': decoded='"';break;case '\\':decoded='\\';break;case '/':decoded='/';break;
            case 'b':decoded='\b';break;case 'f':decoded='\f';break;case 'n':decoded='\n';break;
            case 'r':decoded='\r';break;case 't':decoded='\t';break;
            case 'u': {
                std::uint32_t cp=0;
                if(!Hex4(&cp))return false;
                if(cp>=0xd800&&cp<=0xdbff) {
                    if(!Eat('\\')||!Eat('u'))return false;
                    std::uint32_t low=0;if(!Hex4(&low)||low<0xdc00||low>0xdfff)return false;
                    cp=0x10000+((cp-0xd800)<<10)+(low-0xdc00);
                } else if(cp>=0xdc00&&cp<=0xdfff)return false;
                if(text)Utf8(cp,text);continue;
            }
            default:return false;
            }
            if(text)text->push_back(decoded);
        }
        return false;
    }
    bool Number() {
        Eat('-');
        if(!Eat('0')) {
            if(pos_>=input_.size()||input_[pos_]<'1'||input_[pos_]>'9')return false;
            do{++pos_;}while(pos_<input_.size()&&input_[pos_]>='0'&&input_[pos_]<='9');
        }
        if(Eat('.')) {
            const auto start=pos_;while(pos_<input_.size()&&input_[pos_]>='0'&&input_[pos_]<='9')++pos_;
            if(start==pos_)return false;
        }
        if(Eat('e')||Eat('E')) {
            if(!Eat('+'))Eat('-');
            const auto start=pos_;while(pos_<input_.size()&&input_[pos_]>='0'&&input_[pos_]<='9')++pos_;
            if(start==pos_)return false;
        }
        return true;
    }
    bool Value(unsigned depth, std::vector<JsonRootMember>* root=nullptr) {
        if(depth>64||++tokens_>262144)return false;
        Space();if(pos_>=input_.size())return false;
        if(depth==0)first_=pos_;
        const char type=input_[pos_];
        if(type=='{') {
            ++pos_;Space();if(Eat('}'))return true;
            std::unordered_set<std::string> keys;
            do {
                Space();std::string key;if(!String(&key)||!keys.insert(key).second)return false;
                Space();if(!Eat(':'))return false;Space();const auto start=pos_;
                if(!Value(depth+1))return false;
                if(root) {
                    JsonRootMember member{key,start,pos_,{},input_[start]};
                    if(member.type=='"') {const auto end=pos_;pos_=start;if(!String(&member.text))return false;pos_=end;}
                    root->push_back(std::move(member));
                }
                Space();if(Eat('}'))return true;
                if(!Eat(','))return false;
            }while(true);
        }
        if(type=='[') {
            ++pos_;Space();if(Eat(']'))return true;
            do {if(!Value(depth+1))return false;Space();if(Eat(']'))return true;if(!Eat(','))return false;}while(true);
        }
        if(type=='"')return String(nullptr);
        for(const auto token:{"true","false","null"}) {
            const std::string_view value(token);
            if(input_.substr(pos_,value.size())==value){pos_+=value.size();return true;}
        }
        return Number();
    }
    std::string_view input_;std::size_t pos_=0,first_=0,tokens_=0;
};
inline bool IsStrictJsonObject(const std::string& json) {return StrictJson(json).Object();}
}
