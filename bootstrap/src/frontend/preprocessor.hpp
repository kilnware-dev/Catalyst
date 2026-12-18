#pragma once
#include <set>
#include <string>
#include <string_view>
#include <stdexcept>
#include <vector>
#include <algorithm>

namespace frontend {
using GlobalDefines = std::set<std::string>;
inline bool valid_define(std::string_view s) {
    auto alpha=[](char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_';};
    return !s.empty()&&alpha(s.front())&&std::all_of(s.begin()+1,s.end(),[&](char c){return alpha(c)||(c>='0'&&c<='9');});
}
inline GlobalDefines native_defines() {
#ifdef _WIN32
    return {"WINDOWS"};
#elif defined(__linux__)
    return {"LINUX"};
#elif defined(__APPLE__)
    return {"MACOS"};
#else
    return {};
#endif
}
// Preserve byte offsets and line endings, including in serialized interfaces.
inline std::string preprocess(std::string_view source, const GlobalDefines& defines) {
    struct Frame { bool parent, condition, seen_else; };
    std::vector<Frame> stack;
    std::string result(source), closing;
    bool active=true;
    std::size_t line=1;
    auto fail=[&](const char* message){throw std::runtime_error("preprocessor line "+std::to_string(line)+": "+message);};
    auto trim=[](std::string_view v){auto a=v.find_first_not_of(" \t");if(a==v.npos)return std::string_view{};return v.substr(a,v.find_last_not_of(" \t")-a+1);};
    for(std::size_t pos=0;pos<source.size();++line) {
        auto end=source.find_first_of("\r\n",pos);if(end==source.npos)end=source.size();
        auto text=source.substr(pos,end-pos);auto directive=trim(text);
        bool mask=!active;
        if(closing.empty()&&directive.starts_with('#') &&
           !directive.starts_with("#sizeof(") && !directive.starts_with("#alignof(") && !directive.starts_with("#countof(")) {
            mask=true;directive=trim(directive.substr(1));
            auto split=directive.find_first_of(" \t");auto op=directive.substr(0,split);
            auto arg=split==directive.npos?std::string_view{}:trim(directive.substr(split));
            if(op=="ifdef"||op=="ifndef") {
                if(!valid_define(arg))fail("expected one define identifier");
                bool condition=defines.contains(std::string(arg));if(op=="ifndef")condition=!condition;
                stack.push_back({active,condition,false});active=active&&condition;
            } else if(op=="else") {
                if(!arg.empty()||stack.empty()||stack.back().seen_else)fail("invalid #else");
                auto& f=stack.back();f.seen_else=true;active=f.parent&&!f.condition;
            } else if(op=="endif") {
                if(!arg.empty()||stack.empty())fail("invalid #endif");
                active=stack.back().parent;stack.pop_back();
            } else fail("unsupported directive");
        } else if(active) {
            // Track multiline comments and literal tokens so their contents are not directives.
            for(std::size_t i=0;i<text.size();) {
                auto tail=text.substr(i);
                if(!closing.empty()) {
                    auto at=text.find(closing,i);if(at==text.npos)break;
                    i=at+closing.size();closing.clear();continue;
                }
                if(tail.starts_with("//"))break;
                if(tail.starts_with("/*")){closing="*/";i+=2;continue;}
                if(tail.starts_with("\"\"\"")){closing="\"\"\"";i+=3;continue;}
                if(tail.starts_with("R\"")) {
                    auto at=tail.find('(');if(at!=tail.npos&&at<=18){closing=")"+std::string(tail.substr(2,at-2))+"\"";i+=at+1;continue;}
                }
                if(text[i]=='\"'||text[i]=='\'') {
                    auto quote=text[i++];while(i<text.size()){if(text[i]=='\\'){i=std::min(i+2,text.size());continue;}if(text[i++]==quote)break;}continue;
                }
                ++i;
            }
        }
        if(mask)std::fill(result.begin()+pos,result.begin()+end,' ');
        pos=end;if(pos<source.size()&&source[pos]=='\r')++pos;if(pos<source.size()&&source[pos]=='\n')++pos;
    }
    if(!stack.empty())fail("unterminated conditional");
    return result;
}
}
