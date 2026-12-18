#include "driver/daemon/manifest.hpp"
#include <algorithm>
#include <fstream>
#include <set>
#include <cstdlib>
#include <stdexcept>
#include <string_view>

namespace driver::daemon {
namespace {
std::string_view trim(std::string_view value) {
    auto begin=value.find_first_not_of(" \r\n");
    if(begin==std::string_view::npos)return {};
    auto end=value.find_last_not_of(" \r\n");return value.substr(begin,end-begin+1);
}
std::string_view strip_comment(std::string_view value) {
    char quote{};
    for(std::size_t i=0;i<value.size();++i) {
        char c=value[i];
        if(quote) {
            if(c=='\\'&&quote=='"'){if(i+1<value.size())++i;continue;}
            if(c==quote) {
                if(quote=='\''&&i+1<value.size()&&value[i+1]=='\''){++i;continue;}
                quote=0;
            }
        } else if((c=='\''||c=='"')&&(i==0||value[i-1]==' '||value[i-1]==':')) quote=c;
        else if(c=='#'&&(i==0||value[i-1]==' '))return value.substr(0,i);
    }
    if(quote)throw std::runtime_error("unclosed quoted scalar");
    return value;
}
std::string scalar(std::string_view value) {
    value=trim(value);if(value.empty())throw std::runtime_error("expected scalar value");
    if(value.front()=='"'||value.front()=='\'') {
        char quote=value.front();std::string result;
        for(std::size_t i=1;i<value.size();++i) {
            char c=value[i];
            if(c==quote) {
                if(quote=='\''&&i+1<value.size()&&value[i+1]=='\''){result+='\'';++i;continue;}
                if(!trim(value.substr(i+1)).empty())throw std::runtime_error("trailing quoted scalar content");
                return result;
            }
            if(c=='\\'&&quote=='"') {
                if(++i>=value.size())throw std::runtime_error("invalid escape");
                switch(value[i]) {
                    case '"':result+='"';break;case '\\':result+='\\';break;
                    case 'n':result+='\n';break;case 't':result+='\t';break;
                    default:throw std::runtime_error("unsupported quoted YAML escape");
                }
            }else result+=c;
        }
        throw std::runtime_error("unterminated quoted scalar");
    }
    if(std::string_view("[]{}&*!|>@`%").find(value.front())!=std::string_view::npos||
       value.find(": ")!=std::string_view::npos||value=="null"||value=="~")
        throw std::runtime_error("unsupported YAML scalar; quote literal strings");
    return std::string(value);
}
bool valid_type_name(std::string_view value) {
    for (;;) {
        auto separator=value.find("::");
        if(!frontend::valid_define(value.substr(0,separator)))return false;
        if(separator==std::string_view::npos)return true;
        value.remove_prefix(separator+2);
    }
}
bool valid_id(std::string_view value) {
    if(value.empty()||value.size()>64||value=="."||value=="..")return false;
    return std::all_of(value.begin(),value.end(),[](unsigned char c){
        return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-'||c=='.';
    });
}
std::pair<std::string,std::string_view> mapping(std::string_view value) {
    auto colon=value.find(':');
    if(colon==std::string_view::npos)throw std::runtime_error("expected key: value");
    auto key=std::string(trim(value.substr(0,colon)));
    if(!valid_id(key))throw std::runtime_error("invalid YAML mapping key");
    return {key,trim(value.substr(colon+1))};
}
std::filesystem::path resolved(const std::filesystem::path& parent,std::string_view value) {
    if(value.empty()||value.find_first_of("\r\n\0",0,3)!=std::string_view::npos)throw std::runtime_error("invalid manifest path");
    std::filesystem::path path(std::u8string(reinterpret_cast<const char8_t*>(value.data()),value.size()));
    return std::filesystem::weakly_canonical(parent/path);
}
std::string host_triplet() {
#if defined(_M_ARM64) || defined(__aarch64__)
    std::string arch="arm64";
#elif defined(_M_IX86) || defined(__i386__)
    std::string arch="x86";
#else
    std::string arch="x64";
#endif
#ifdef _WIN32
    return arch+"-windows";
#elif defined(__APPLE__)
    return arch+"-osx";
#else
    return arch+"-linux";
#endif
}
// Probe a native provider. A package absent here is not an error: the
// next configured provider is tried. A found but ambiguous/broken package
// is an error, never silently replaced by a lower-priority provider.
bool resolve_native(const std::filesystem::path& root,const std::filesystem::path& installed,
                    const std::string& triplet,const std::string& name,ManifestTarget& target) {
    const auto port=target.package.empty()?name:target.package;
    if(!valid_id(port))throw std::runtime_error("invalid native package: "+port);
    const bool windows=triplet.find("-windows")!=std::string::npos;
    const bool osx=triplet.find("-osx")!=std::string::npos;
    std::set<std::filesystem::path> links,runtimes;
    std::error_code ec;
    auto info=installed/"vcpkg"/"info";
    const auto suffix="_"+triplet+".list";
    unsigned lists=0;
    if(!installed.empty()&&std::filesystem::is_directory(info,ec))for(const auto& item:std::filesystem::directory_iterator(info)) {
        auto filename=item.path().filename().string();
        if(!filename.starts_with(port+"_")||!filename.ends_with(suffix)||!item.is_regular_file())continue;
        if(++lists>1)throw std::runtime_error("multiple installed vcpkg package records for "+port);
        std::ifstream in(item.path());std::string line;
        while(std::getline(in,line)) {
            if(!line.empty()&&line.back()=='\r')line.pop_back();
            auto path=std::filesystem::path(line);
            auto ext=path.extension().string();
            if(path.parent_path()==std::filesystem::path(triplet)/"lib" && (ext==".lib"||ext==".a"||ext==".so"||ext==".dylib"))links.insert(installed/path);
            if(path.parent_path()==std::filesystem::path(triplet)/"bin"&&ext==".dll")runtimes.insert(installed/path);
        }
        if(in.bad())throw std::runtime_error("cannot read vcpkg package record for "+port);
    }
    auto choose=[&](const std::string& explicit_name,const std::filesystem::path& directory,const std::set<std::filesystem::path>& candidates,const char* field){
        if(!explicit_name.empty()) {
            if(!valid_id(explicit_name))throw std::runtime_error(std::string(field)+" must be a filename");
            return directory/explicit_name;
        }
        if(candidates.size()==1)return *candidates.begin();
        if(candidates.size()>1)throw std::runtime_error("native package "+port+" has multiple candidates; specify "+field+" in cinnabar.yaml");
        return std::filesystem::path{};
    };
    auto libdir=root/"lib";
    if(!std::filesystem::is_directory(libdir))libdir=root;
    auto bindir=root/"bin";
    if(!std::filesystem::is_directory(bindir))bindir=root;
    target.foreign_link=choose(target.native_library,libdir,links,"native-library");
    if(target.foreign_link.empty()) {
        auto prefix=windows?std::string{}:std::string("lib");
        auto extension=windows?".lib":".a";
        auto direct=libdir/(prefix+port+extension);
        if(!windows){auto shared=libdir/(prefix+port+(osx?".dylib":".so"));if(std::filesystem::is_regular_file(shared)){
            if(std::filesystem::is_regular_file(direct))throw std::runtime_error("both static and shared native libraries found; specify native-library");direct=shared;}}
        target.foreign_link=direct;
    }
    if(!std::filesystem::is_regular_file(target.foreign_link)) {
        if(lists)throw std::runtime_error("native package was registered but its library is missing: "+target.foreign_link.string());
        target.foreign_link.clear();return false;
    }
    target.foreign_runtime.clear();
    if(windows && target.runtime_library!="none") {
        target.foreign_runtime=choose(target.runtime_library,bindir,runtimes,"runtime-library");
        if(target.foreign_runtime.empty() && lists==0 && triplet.find("-static")==std::string::npos) {
            auto matching=bindir/(target.foreign_link.stem().string()+".dll");
            if(std::filesystem::is_regular_file(matching))target.foreign_runtime=matching;
            else if(!installed.empty())throw std::runtime_error("cannot infer runtime DLL for "+port+"; specify runtime-library or none");
        }
    }else if(!windows&&(target.foreign_link.extension()==".so"||target.foreign_link.extension()==".dylib"))target.foreign_runtime=target.foreign_link;
    if(!target.foreign_runtime.empty()&&!std::filesystem::is_regular_file(target.foreign_runtime))throw std::runtime_error("native runtime library not found: "+target.foreign_runtime.string());
    target.foreign_link=std::filesystem::weakly_canonical(target.foreign_link);
    if(!target.foreign_runtime.empty())target.foreign_runtime=std::filesystem::weakly_canonical(target.foreign_runtime);
    return true;
}
void resolve_provider(const std::vector<frontend::library::Provider>& providers,const std::string& name,ManifestTarget& target) {
    const auto host=host_triplet();
    for(const auto& configured:providers) {
        const auto& provider=configured.path;
        if(configured.kind==frontend::library::Provider::Kind::directory){if(resolve_native(provider,{},host,name,target))return;continue;}
        // Recognize a vcpkg triplet directory explicitly, without any YAML
        // package-manager type. Useful for e.g. x64-windows-static.
        const auto parent=provider.parent_path();
        if(std::filesystem::is_directory(parent/"vcpkg"/"info") && std::filesystem::is_directory(provider/"lib")) {
            if(resolve_native(provider,parent,provider.filename().string(),name,target))return;
            continue;
        }
        // Classic installation, manifest-mode installation, or its installed root.
        // Check the known layout only; never recursively crawl the filesystem.
        bool recognized=false;
        for(const auto& installed:{provider/"installed",provider/"vcpkg_installed",provider}) {
            if(!std::filesystem::is_directory(installed/"vcpkg"/"info") && !std::filesystem::is_directory(installed/host/"lib"))continue;
            recognized=true;
            if(resolve_native(installed/host,installed,host,name,target))return;
        }
        // Regular SDK/library directory: native files at the root or in lib/bin.
        static_cast<void>(recognized);
    }
    throw std::runtime_error("native library not found in configured providers: "+name);
}

bool supported_triple(const std::string& triple) {
    if(triple=="host")return true;
    auto host=host_triplet();
    const auto arch=host.starts_with("arm64-")?"aarch64":host.starts_with("x86-")?"i686":"x86_64";
#ifdef _WIN32
    return triple==std::string(arch)+"-pc-windows-msvc";
#elif defined(__APPLE__)
    return triple==std::string(arch)+"-apple-darwin";
#elif defined(__linux__)
    return triple==std::string(arch)+"-unknown-linux-gnu";
#else
    return false;
#endif
}
bool inside(const std::filesystem::path& child,const std::filesystem::path& directory) {
    auto relative=child.lexically_relative(directory);
    return !relative.empty()&&!relative.is_absolute()&&*relative.begin()!="..";
}

void add_provider(std::vector<frontend::library::Provider>& paths,std::string_view item,const std::filesystem::path& parent) {
    if(paths.size()>=64)throw std::runtime_error("too many providers");
    using Kind=frontend::library::Provider::Kind;
    if(item.starts_with("type:")) {
        auto type=scalar(item.substr(5));
        if(type!="directory"&&type!="vcpkg")throw std::runtime_error("unknown provider type: "+type);
        paths.push_back({type=="directory"?Kind::directory:Kind::vcpkg,{}});
    }else paths.push_back({Kind::directory,resolved(parent,scalar(item))});
}
void provider_field(std::vector<frontend::library::Provider>& paths,std::string_view value,const std::filesystem::path& parent) {
    auto [key,rest]=mapping(value);
    if(paths.empty()||key!="path"||!paths.back().path.empty())throw std::runtime_error("expected provider path field");
    paths.back().path=resolved(parent,scalar(rest));
}

}
std::string artifact_kind_name(backend::ArtifactKind kind) {
    switch(kind) {
    case backend::ArtifactKind::executable:return "executable";
    case backend::ArtifactKind::object:return "object";
    case backend::ArtifactKind::assembly:return "assembly";
    case backend::ArtifactKind::llvm_ir:return "llvm-ir";
    case backend::ArtifactKind::bitcode:return "bitcode";
    case backend::ArtifactKind::static_library:return "static";
    case backend::ArtifactKind::shared_library:return "shared";
    case backend::ArtifactKind::library_interface:return "interface";
    }
    throw std::runtime_error("invalid artifact kind");
}
backend::ArtifactKind parse_artifact_kind(std::string_view kind) {
    if(kind=="library-interface")return backend::ArtifactKind::library_interface;
    for(auto k:{backend::ArtifactKind::executable,backend::ArtifactKind::object,backend::ArtifactKind::assembly,
                backend::ArtifactKind::llvm_ir,backend::ArtifactKind::bitcode,backend::ArtifactKind::static_library,backend::ArtifactKind::shared_library,backend::ArtifactKind::library_interface})
        if(artifact_kind_name(k)==kind)return k;
    throw std::runtime_error("unknown target artifact kind");
}
std::string artifact_extension(backend::ArtifactKind kind) {
    switch(kind) {
    case backend::ArtifactKind::executable:
#ifdef _WIN32
        return ".exe";
#else
        return "";
#endif
    case backend::ArtifactKind::object:
#ifdef _WIN32
        return ".obj";
#else
        return ".o";
#endif
    case backend::ArtifactKind::assembly:return ".s";
    case backend::ArtifactKind::llvm_ir:return ".ll";
    case backend::ArtifactKind::bitcode:return ".bc";
    case backend::ArtifactKind::static_library:
#ifdef _WIN32
        return ".lib";
#else
        return ".a";
#endif
    case backend::ArtifactKind::shared_library:
#ifdef _WIN32
        return ".dll";
#else
        return ".so";
#endif
    case backend::ArtifactKind::library_interface:return ".cbi";
    }
    throw std::runtime_error("invalid artifact extension");
}
Manifest read_manifest(const std::filesystem::path& file) {
    Manifest manifest;manifest.file=std::filesystem::weakly_canonical(std::filesystem::absolute(file));
    std::ifstream input(manifest.file,std::ios::binary);
    if(!input)throw std::runtime_error("cannot open Cinnabar manifest");
    const auto parent=manifest.file.parent_path();
    manifest.output_directory=resolved(parent,".build");
    std::string section,target,sequence;
    std::set<std::string> top,metadata,defaults,profile_names,platform_names;
    std::map<std::string,std::set<std::string>> platform_fields;
    std::string profile,platform;
    std::map<std::string,std::set<std::string>> target_fields;
    std::string line;std::size_t number{},bytes{};
    while(std::getline(input,line)) {
        ++number;bytes+=line.size()+1;
        if(bytes>1024*1024)throw std::runtime_error("manifest exceeds 1 MiB");
        try{
            if(number==1&&line.starts_with("\xef\xbb\xbf"))line.erase(0,3);
            if(line.find('\t')!=std::string::npos)throw std::runtime_error("use spaces, not tabs");
            auto content=strip_comment(line);
            if(trim(content).empty())continue;
            auto indent=content.find_first_not_of(' ');
            auto value=trim(content.substr(indent));
            if(indent==0) {
                auto [key,rest]=mapping(value);
                if(!top.insert(key).second)throw std::runtime_error("duplicate top-level key");
                section=key;target.clear();sequence.clear();
                if(key=="schema"){if(scalar(rest)!="1")throw std::runtime_error("unsupported manifest schema");}
                else if(key=="version"){if(scalar(rest)!="2026.12"&&scalar(rest)!="12-2026")throw std::runtime_error("unsupported project format");}
                else if(key=="compiler"){(void)scalar(rest); /* temporary Crucible host does not launch another compiler */}
                else if(key=="default_target")manifest.default_target=scalar(rest);
                else if(key=="output-directory")manifest.output_directory=resolved(parent,scalar(rest));
                else if(key=="providers"){if(!rest.empty()&&rest!="[]")throw std::runtime_error("expected directory sequence");if(rest=="[]")section.clear();}
                else if(key=="defaults"||key=="profiles"||key=="platforms"||key=="frontends"){if(!rest.empty())throw std::runtime_error("expected nested mapping");if(key=="profiles")manifest.profiles.clear();if(key=="platforms")manifest.platforms.clear();}
                else if(key=="project"||key=="targets"){if(!rest.empty())throw std::runtime_error("expected nested mapping");}
                else throw std::runtime_error("unknown top-level key");
            } else if(indent==2&&section=="providers"&&value.starts_with("- ")) {
                add_provider(manifest.providers,value.substr(2),parent);
            } else if(indent==4&&section=="providers") {
                provider_field(manifest.providers,value,parent);
            } else if(indent==2&&section=="frontends") {
                auto [extension,rest]=mapping(value);
                if(!frontend::valid_foreign_extension(extension))throw std::runtime_error("invalid external frontend extension");
                auto compiler=scalar(rest);if(compiler.empty()||compiler.find_first_of("\r\n\0",0,3)!=std::string::npos)throw std::runtime_error("invalid frontend executable");
                auto path=std::filesystem::path(compiler);
                if(path.has_parent_path())compiler=resolved(parent,compiler).string();
                if(!manifest.frontends.emplace(extension,compiler).second)throw std::runtime_error("duplicate frontend extension");
            } else if(indent==2&&section=="defaults") {
                auto [key,rest]=mapping(value);if(!defaults.insert(key).second)throw std::runtime_error("duplicate default");
                if(key=="profile")manifest.default_profile=scalar(rest);
                else if(key=="platform")manifest.default_platform=scalar(rest);
                else throw std::runtime_error("unknown default");
            } else if(indent==2&&section=="platforms") {
                auto [key,rest]=mapping(value);if(!rest.empty()||!platform_names.insert(key).second)throw std::runtime_error("invalid or duplicate platform");
                platform=key;sequence.clear();manifest.platforms.emplace(key,ManifestPlatform{});
            } else if(indent==4&&section=="platforms"&&!platform.empty()) {
                auto [key,rest]=mapping(value);if(!platform_fields[platform].insert(key).second)throw std::runtime_error("duplicate platform field");
                auto& definition=manifest.platforms.at(platform);sequence.clear();
                if(key=="triple")definition.triple=scalar(rest);
                else if(key=="inherit-target-types"){
                    auto flag=scalar(rest);
                    if(flag!="true"&&flag!="false")throw std::runtime_error("expected boolean inherit-target-types");
                    definition.inherit_target_types=flag=="true";
                }
                else if(key=="types"){if(!rest.empty()&&rest!="[]")throw std::runtime_error("expected type sequence");if(rest.empty())sequence=key;}
                else if(key=="defines"){if(!rest.empty()&&rest!="[]")throw std::runtime_error("expected define sequence");if(rest.empty())sequence=key;}
                else if(key=="sources"){if(!rest.empty()&&rest!="[]")throw std::runtime_error("expected platform source sequence");if(rest.empty())sequence=key;}
                else if(key=="providers"){if(!rest.empty()&&rest!="[]")throw std::runtime_error("expected provider directory sequence");if(rest.empty())sequence=key;}
                else throw std::runtime_error("unknown platform field");
            } else if(indent==6&&section=="platforms"&&sequence=="types"&&value.starts_with("- ")) {
                auto name=scalar(value.substr(2));
                if(!valid_type_name(name)||!manifest.platforms.at(platform).types.insert(name).second)throw std::runtime_error("invalid or duplicate platform type: "+name);
            } else if(indent==6&&section=="platforms"&&sequence=="defines"&&value.starts_with("- ")) {
                auto name=scalar(value.substr(2));
                if(!frontend::valid_define(name)||!manifest.platforms.at(platform).defines.insert(name).second)throw std::runtime_error("invalid or duplicate define: "+name);
            } else if(indent==6&&section=="platforms"&&sequence=="sources"&&value.starts_with("- ")) {
                manifest.platforms.at(platform).sources.push_back(resolved(parent,scalar(value.substr(2))));
            } else if(indent==6&&section=="platforms"&&sequence=="providers"&&value.starts_with("- ")) {
                add_provider(manifest.platforms.at(platform).providers,value.substr(2),parent);
            } else if(indent==8&&section=="platforms"&&sequence=="providers") {
                provider_field(manifest.platforms.at(platform).providers,value,parent);
            } else if(indent==2&&section=="profiles") {
                auto [key,rest]=mapping(value);if(!rest.empty()||!profile_names.insert(key).second)throw std::runtime_error("invalid or duplicate profile");
                profile=key;manifest.profiles.emplace(key,"");
            } else if(indent==4&&section=="profiles"&&!profile.empty()) {
                auto [key,rest]=mapping(value);auto& optimization=manifest.profiles.at(profile);
                if(key!="optimization"||!optimization.empty())throw std::runtime_error("expected one optimization setting");
                optimization=scalar(rest);if(optimization!="O0"&&optimization!="O2")throw std::runtime_error("supported optimization levels: O0, O2");
            } else if(indent==2&&section=="project") {
                auto [key,rest]=mapping(value);
                if(!metadata.insert(key).second)throw std::runtime_error("duplicate project field");
                if(key=="name")manifest.name=scalar(rest);
                else if(key=="version")manifest.version=scalar(rest);
                else if(key=="description")manifest.description=scalar(rest);
                else throw std::runtime_error("unknown project field");
            } else if(indent==2&&section=="targets") {
                auto [key,rest]=mapping(value);
                if(!rest.empty())throw std::runtime_error("expected target mapping");
                if(!manifest.targets.emplace(key,ManifestTarget{}).second)throw std::runtime_error("duplicate target");
                if(manifest.targets.size()>128)throw std::runtime_error("too many targets");
                target=key;sequence.clear();
            } else if(indent==4&&section=="targets"&&!target.empty()) {
                auto [key,rest]=mapping(value);
                if(!target_fields[target].insert(key).second)throw std::runtime_error("duplicate target field");
                auto& definition=manifest.targets.at(target);sequence.clear();
                if(key=="entry")definition.entry=resolved(parent,scalar(rest));
                else if(key=="kind"||key=="type")definition.kind=parse_artifact_kind(scalar(rest));
                else if(key=="package")definition.package=scalar(rest);
                else if(key=="native-library")definition.native_library=scalar(rest);
                else if(key=="runtime-library")definition.runtime_library=scalar(rest);
                else if(key=="link-targets"||key=="source_paths"||key=="source-paths"||key=="library_paths"||key=="library-paths"||key=="sources"||key=="include-paths") {
                    if(rest=="[]")continue;
                    if(!rest.empty())throw std::runtime_error("expected block sequence or []");
                    sequence=key;
                }else throw std::runtime_error("unknown target field");
            } else if(indent==6&&section=="targets"&&!target.empty()&&!sequence.empty()&&value.starts_with("- ")) {
                auto& definition=manifest.targets.at(target);
                if(sequence=="link-targets"){definition.link_targets.push_back(scalar(value.substr(2)));continue;}
                auto& paths=sequence=="sources"?definition.sources:sequence=="include-paths"?definition.include_paths:(sequence=="library_paths"||sequence=="library-paths")?definition.library_paths:definition.source_paths;
                if(paths.size()>=1024)throw std::runtime_error("too many target paths");
                paths.push_back(resolved(parent,scalar(value.substr(2))));
            } else throw std::runtime_error("unexpected YAML structure or indentation");
        }catch(const std::exception& e){throw std::runtime_error("manifest line "+std::to_string(number)+": "+e.what());}
    }
    if(input.bad())throw std::runtime_error("error reading manifest");
    if((!top.contains("schema")&&!top.contains("version"))||manifest.targets.empty())
        throw std::runtime_error("project format version and targets are required");
    if(manifest.name.empty())manifest.name=manifest.file.parent_path().filename().string();
    for(auto& [name,target]:manifest.targets){
        for(const auto& link:target.link_targets){
            if(link==name||!manifest.targets.contains(link)||manifest.targets.at(link).kind!=backend::ArtifactKind::static_library)throw std::runtime_error("link-targets requires a distinct static library target: "+link);
            if(target.kind!=backend::ArtifactKind::executable)throw std::runtime_error("link-targets currently requires an executable consumer");
        }
        if(target.entry.empty())throw std::runtime_error("target "+name+" requires entry");
        if(target.kind!=backend::ArtifactKind::library_interface&&(!target.package.empty()||!target.native_library.empty()||!target.runtime_library.empty()))throw std::runtime_error("native package fields require an interface target");
    }
    if(inside(parent,manifest.output_directory))throw std::runtime_error("output directory must not contain project root");
    for(const auto& [name,target]:manifest.targets){
        if(inside(target.entry,manifest.output_directory))throw std::runtime_error("output directory contains source entry for "+name);
        for(const auto& source:target.sources)if(inside(source,manifest.output_directory)||inside(manifest.output_directory,source))throw std::runtime_error("source and output directories overlap: "+name);
    }
    for(const auto& provider:manifest.providers)if(provider.path.empty())throw std::runtime_error("provider requires path");
    for(const auto& [name,platform]:manifest.platforms){if(platform.triple.empty())throw std::runtime_error("platform "+name+" needs triple");for(const auto& provider:platform.providers)if(provider.path.empty())throw std::runtime_error("platform provider requires path");}
    for(auto& [name,platform]:manifest.platforms){
        if(!platform.inherit_target_types)continue;
        if(platform.triple!="host")throw std::runtime_error("inherit-target-types requires host triple: "+name);
        const ManifestPlatform* match=nullptr;
        for(const auto& [candidate,definition]:manifest.platforms){
            if(definition.triple=="host"||!supported_triple(definition.triple))continue;
            if(match)throw std::runtime_error("ambiguous host target types: "+name);
            match=&definition;
        }
        if(!match)throw std::runtime_error("no matching host target types: "+name);
        platform.types.insert(match->types.begin(),match->types.end());
    }
    select_platform(manifest,manifest.default_platform);
    if(!manifest.profiles.contains(manifest.default_profile))throw std::runtime_error("default profile does not exist");
    for(const auto& [name,opt]:manifest.profiles)if(opt.empty())throw std::runtime_error("profile "+name+" needs optimization");
    if(manifest.default_target.empty())manifest.default_target=manifest.targets.begin()->first;
    if(!manifest.targets.contains(manifest.default_target))throw std::runtime_error("default_target does not exist");
    return manifest;
}
void select_platform(Manifest& manifest,const std::string& platform) {
    auto found=manifest.platforms.find(platform);
    if(found==manifest.platforms.end())throw std::runtime_error("unknown platform: "+platform);
    if(!supported_triple(found->second.triple))throw std::runtime_error("unsupported platform triple: "+found->second.triple+" (bootstrap supports native builds only)");
    auto roots=found->second.providers;roots.insert(roots.end(),manifest.providers.begin(),manifest.providers.end());
    // Resolve in a copy so a failed selection leaves the current configuration intact.
    auto targets=manifest.targets;
    for(auto& [name,target]:targets)if(target.kind==backend::ArtifactKind::library_interface&&(!target.package.empty()||!target.native_library.empty()||!target.runtime_library.empty()))resolve_provider(roots,name,target);
    manifest.targets=std::move(targets);
}
}
