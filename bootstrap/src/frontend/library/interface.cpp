#include "intermediate/native_symbol.hpp"
#include "frontend/library/interface.hpp"
#include "frontend/source_registration.hpp"
#include "frontend/token_name.hpp"
#include <algorithm>
#include <charconv>
#include <fstream>
#include <iomanip>
#include <set>
#include <sstream>
#include <stdexcept>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace frontend::library {
namespace {
constexpr std::size_t max_interface=4*1024*1024, max_records=16384;
auto fail(std::string message,SourceSpan span={}) {
    return std::unexpected(core::Error(core::ErrorCode::UnsupportedFeature,span,std::move(message)));
}
bool supported(Token::Kind kind) {
    using K=Token::Kind;
    switch(kind){
    case K::kw_void:case K::kw_bool:case K::kw_i08:case K::kw_i16:case K::kw_i32:case K::kw_i64:case K::kw_i128:
    case K::kw_u08:case K::kw_u16:case K::kw_u32:case K::kw_u64:case K::kw_u128:
    case K::kw_ptrdiff:case K::kw_usize:case K::kw_f32:case K::kw_f64:case K::kw_char:case K::kw_wchar:case K::kw_wwchar:
        return true;
    default:return false;
    }
}
void require(bool condition,const char* message){if(!condition)throw std::runtime_error(message);}
bool file_name(std::string_view name) {
    return !name.empty()&&name!="."&&name!=".."&&name.find_first_of("/\\:\r\n\0",0,6)==std::string_view::npos;
}
void put_type(std::ostream& out,Type value){out<<static_cast<unsigned>(value.builtin)<<' '<<value.pointers<<' ';}
Type get_type(std::istream& in) {
    unsigned code{};u32 pointers{};require(static_cast<bool>(in>>code>>pointers),"invalid interface type");
    auto kind=static_cast<Token::Kind>(code);require(supported(kind)&&pointers<=32,"unsupported interface type");
    return {kind,pointers};
}
std::string type_key(Type type){
    return std::string(token_name(type.builtin).substr(3)) + std::string(type.pointers, '*');
}
std::string mangle(std::string_view library,const Function& function) {
    std::string result=std::string(library)+"::"+function.name+"(";
    for(usize i=0;i<function.parameters.size();++i){if(i)result+=";";result+=type_key(function.parameters[i]);}
    return result+")->"+type_key(function.result);
}
bool valid_native_symbol(std::string_view symbol) {
    return !symbol.empty() && symbol.size() <= 16384 && std::all_of(symbol.begin(), symbol.end(),
        [](unsigned char c){return c >= 32 && c != 127;});
}
std::optional<Type> native_type(const intermediate::Program& program,intermediate::Type type) {
    auto definition=program.find(type.class_type);
    if(!definition||definition->scoped_enum||!supported(definition->builtin_type)||type.pointer_depth>32||type.reference_access)return {};
    return Type{definition->builtin_type,type.pointer_depth};
}
ast::Type::ID materialize(ast::ast_context& context, Type type, SourceSpan span) {
    if(type.pointers==0)return context.types.builtin_id(type.builtin);
    auto syntax=context.type_syntax.add(ast::TypeSyntax{.kind=ast::TypeSyntax::Kind::Named,.span=span,
        .builtin=type.builtin,.pointer_depth=type.pointers});
    return context.types.add_dependent({syntax});
}
struct LocatedLibrary {
    std::filesystem::path path;
    std::shared_ptr<const std::string> data;
    bool source{},native_binding{};
};
std::optional<LocatedLibrary> locate(const Search& search,const Read& read,const std::string& name) {
    if(!valid_library_name(name))throw std::runtime_error("invalid library identifier");
    auto tier=[&](const std::vector<std::filesystem::path>& roots,bool sources_allowed)->std::optional<LocatedLibrary>{
        std::vector<LocatedLibrary> binary,source;
        auto probe=[&](const std::filesystem::path& candidate,bool is_source,bool native_binding=false){
            auto path=SourceFileTable::canonicalize(candidate);auto data=read(path);auto& list=is_source?source:binary;
            if(data&&std::none_of(list.begin(),list.end(),[&](const auto& c){return c.path==path;}))list.push_back({path,std::move(data),is_source,native_binding});
        };
        for(const auto& root:roots){
            probe(root/(name+".cbi"),false);probe(root/name/(name+".cbi"),false);
            if(sources_allowed){probe(root/(name+".cb"),true);probe(root/name/"main.cb",true);probe(root/name/(name+".cb"),true);probe(root/name/"binding.cb",true,true);}
        }
        auto& candidates=binary.empty()?source:binary;
        if(candidates.size()>1)throw std::runtime_error("ambiguous library provider: "+name);
        if(candidates.empty())return {};
        return candidates.front();
    };
    if(auto at=search.project_libraries.find(name);at!=search.project_libraries.end())return tier({at->second},false);
    if(auto found=tier(search.library_paths,true))return found;
    for(const auto& provider:search.configured_providers)if(provider.kind==Provider::Kind::directory)if(auto found=tier({provider.path},true))return found;
    for(const auto& provider:search.providers)if(auto found=tier({provider},true))return found;
    return {};
}

}
bool valid_library_name(std::string_view name) {
    auto alpha=[](char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_';};
    if(name.empty()||name.size()>128||!alpha(name.front()))return false;
    return std::all_of(name.begin(),name.end(),[&](char c){return alpha(c)||(c>='0'&&c<='9');});
}
static bool valid_module_name(std::string_view name) {
    for (;;) {
        auto separator=name.find("::");
        if(!valid_library_name(name.substr(0,separator)))return false;
        if(separator==std::string_view::npos)return true;
        name.remove_prefix(separator+2);
    }
}
std::string artifact_fingerprint(std::string_view contents) {
    // Pairing check, not a cryptographic signature or trust mechanism.
    std::uint64_t hash=14695981039346656037ULL;
    for(unsigned char c:contents){hash^=c;hash*=1099511628211ULL;}
    return std::to_string(contents.size())+":"+std::to_string(hash);
}
std::string file_fingerprint(const std::filesystem::path& file) {
    std::ifstream input(file,std::ios::binary);
    require(static_cast<bool>(input),"cannot read native artifact");
    std::uint64_t hash=14695981039346656037ULL,size=0;char buffer[65536];
    while(input){input.read(buffer,sizeof(buffer));auto n=input.gcount();size+=n;
        for(std::streamsize i=0;i<n;++i){hash^=static_cast<unsigned char>(buffer[i]);hash*=1099511628211ULL;}}
    require(!input.bad(),"cannot read native artifact");
    return std::to_string(size)+":"+std::to_string(hash);
}
std::string host_abi() {
#if defined(_WIN32)
    std::string os="windows";
#elif defined(__linux__)
    std::string os="linux";
#elif defined(__APPLE__)
    std::string os="darwin";
#else
    std::string os="unsupported";
#endif
#if defined(_M_X64)||defined(__x86_64__)
    const char* arch="x86_64";
#elif defined(_M_ARM64)||defined(__aarch64__)
    const char* arch="aarch64";
#elif defined(_M_IX86)||defined(__i386__)
    const char* arch="x86";
#else
    const char* arch="unsupported";
#endif
    return "cinnabar-abi-2-"+os+"-"+arch+"-"+std::to_string(sizeof(void*)*8);
}
std::filesystem::path interface_path(const std::filesystem::path& output,std::string_view name) {
    return output.parent_path()/(std::string(name)+".cbi");
}
std::filesystem::path link_path(const std::filesystem::path& output,backend::ArtifactKind kind) {
#ifdef _WIN32
    if(kind==backend::ArtifactKind::shared_library){auto path=output;path.replace_extension(".lib");return path;}
#endif
    return output;
}
std::string encode(const Interface& value) {
    std::ostringstream out;
    const bool abi = true; // Schema selection is independent of native symbol spelling.
    const bool marked=std::any_of(value.functions.begin(),value.functions.end(),
        [](const Function& fn){return fn.discardable;});
    out<<(abi?"CINNABAR-CBI-5\n":marked?"CINNABAR-CBI-4\n":!value.native_packages.empty()?"CINNABAR-CBI-3\n":value.sources.empty()?"CINNABAR-CBI-1\n":"CINNABAR-CBI-2\n")<<std::quoted(value.name)<<' '<<std::quoted(value.abi)<<' '
       <<std::quoted(value.link_file)<<' '<<std::quoted(value.runtime_file)<<' '
       <<value.foreign<<' '<<std::quoted(value.link_fingerprint)<<' '<<std::quoted(value.runtime_fingerprint)<<'\n';
    out<<value.dependencies.size()<<'\n';
    for(const auto& name:value.dependencies)out<<std::quoted(name)<<'\n';
    out<<value.functions.size()<<'\n';
    for(const auto& fn:value.functions) {
        out<<std::quoted(fn.name)<<' '<<std::quoted(fn.symbol)<<' ';put_type(out,fn.result);
        out<<fn.parameters.size()<<' ';for(auto type:fn.parameters)put_type(out,type);if(marked||abi)out<<fn.discardable; if(abi)out<<' '<<std::quoted(fn.function_abi);out<<'\n';
    }
    out<<value.modules.size()<<'\n';
    for(const auto& [name,ids]:value.modules){out<<std::quoted(name)<<' '<<ids.size();for(auto id:ids)out<<' '<<id;out<<'\n';}
    if(abi||marked||!value.native_packages.empty())out<<!value.sources.empty()<<'\n';
    if(!value.sources.empty()){
        out<<value.sources.size()<<'\n';
        for(const auto& src:value.sources){
            out<<std::quoted(src.contents)<<'\n'<<src.imports.size()<<'\n';
            for(const auto& edge:src.imports)out<<edge.file<<' '<<edge.offset<<' '<<edge.exported<<'\n';
            out<<src.module_imports.size()<<'\n';
            for(const auto& edge:src.module_imports)out<<std::quoted(edge.name)<<' '<<edge.offset<<' '<<edge.exported<<'\n';
            out<<src.symbols.size()<<'\n';for(const auto& [ordinal,symbol]:src.symbols)out<<ordinal<<' '<<std::quoted(symbol)<<'\n';
        }
        out<<value.source_modules.size()<<'\n';
        for(const auto& [name,ids]:value.source_modules){out<<std::quoted(name)<<' '<<ids.size();for(auto id:ids)out<<' '<<id;out<<'\n';}
    }
    if(abi||marked||!value.native_packages.empty()){out<<value.native_packages.size()<<'\n';for(const auto& package:value.native_packages)out<<std::quoted(package)<<'\n';}
    auto bytes=out.str();require(bytes.size()<=max_interface,"interface exceeds size limit");return bytes;
}
Interface decode(std::string_view bytes) {
    require(bytes.size()<=max_interface,"interface exceeds size limit");
    std::istringstream in{std::string(bytes)};std::string magic;std::getline(in,magic);
    require(magic=="CINNABAR-CBI-1"||magic=="CINNABAR-CBI-2"||magic=="CINNABAR-CBI-3"||(magic=="CINNABAR-CBI-4"||magic=="CINNABAR-CBI-5"),"unknown Cinnabar interface schema");
    Interface value;
    require(static_cast<bool>(in>>std::quoted(value.name)>>std::quoted(value.abi)>>std::quoted(value.link_file)>>std::quoted(value.runtime_file)>>value.foreign>>std::quoted(value.link_fingerprint)>>std::quoted(value.runtime_fingerprint)),"malformed interface header");
    auto valid_path=[&](std::string_view path){return !path.empty()&&path.find_first_of("\r\n\0",0,3)==std::string_view::npos&&
        (value.foreign||file_name(path));};
    require(valid_library_name(value.name)&&(valid_path(value.link_file)||(!value.foreign&&value.link_file.empty()&&value.link_fingerprint.empty()&&value.runtime_file.empty()))&&(value.runtime_file.empty()||valid_path(value.runtime_file)),"invalid interface identity or artifact path");
    require(value.abi==host_abi()&&value.abi.find("unsupported")==std::string::npos,"incompatible Cinnabar library ABI");
    auto count=[&](){usize size{};require(static_cast<bool>(in>>size)&&size<=max_records,"invalid record count");return size;};
    std::set<std::string> names;
    for(usize i=0,n=count();i<n;++i){
        std::string name;require(static_cast<bool>(in>>std::quoted(name))&&valid_library_name(name)&&names.insert(name).second,"invalid dependency name");
        value.dependencies.push_back(std::move(name));
    }
    names.clear();
    for(usize i=0,n=count();i<n;++i) {
        Function fn;require(static_cast<bool>(in>>std::quoted(fn.name)>>std::quoted(fn.symbol))&&!fn.name.empty()&&fn.name.size()<1024,"invalid function name");
        fn.result=get_type(in);
        for(usize j=0,p=count();j<p;++j){auto type=get_type(in);require(type.builtin!=Token::Kind::kw_void||type.pointers,"invalid void parameter");fn.parameters.push_back(type);}
        if((magic=="CINNABAR-CBI-4"||magic=="CINNABAR-CBI-5"))require(static_cast<bool>(in>>fn.discardable),"invalid discard marker");
        if(magic=="CINNABAR-CBI-5")require(static_cast<bool>(in>>std::quoted(fn.function_abi))&&(fn.function_abi.empty()||fn.function_abi=="\"C\""||fn.function_abi=="\"system\""),"invalid function ABI");
        if(value.foreign&&fn.function_abi.empty())fn.function_abi="\"C\"";
        auto separator=fn.name.rfind("::");
        const auto foreign_symbol=separator==std::string::npos?fn.name:fn.name.substr(separator+2);
        require((value.foreign?fn.symbol==foreign_symbol&&valid_library_name(fn.symbol):fn.symbol==mangle(value.name,fn))&&names.insert(fn.symbol).second,"invalid or duplicate native symbol");
        value.functions.push_back(std::move(fn));
    }
    for(usize i=0,n=count();i<n;++i) {
        std::string name;require(static_cast<bool>(in>>std::quoted(name))&&valid_module_name(name),"invalid module name");
        auto [it,inserted]=value.modules.emplace(name,std::vector<usize>{});require(inserted,"duplicate module");
        std::set<usize> seen;
        for(usize j=0,m=count();j<m;++j){usize index{};require(static_cast<bool>(in>>index)&&index<value.functions.size()&&seen.insert(index).second,"invalid module member");it->second.push_back(index);}
    }
    bool rich=magic=="CINNABAR-CBI-2";
    if(magic=="CINNABAR-CBI-3"||(magic=="CINNABAR-CBI-4"||magic=="CINNABAR-CBI-5"))require(static_cast<bool>(in>>rich),"missing source records flag");
    if(rich){
        require(value.functions.empty()&&value.modules.empty(),"invalid source-backed interface");
        const auto n=count();require(n>0,"empty source interface");value.sources.resize(n);
        for(usize i=0;i<n;++i){auto& src=value.sources[i];
            require(static_cast<bool>(in>>std::quoted(src.contents)),"invalid source record");
            for(usize j=0,m=count();j<m;++j){SourceRecord::Import e{};require(static_cast<bool>(in>>e.file>>e.offset>>e.exported)&&e.file<n&&e.offset<=src.contents.size(),"invalid source import");src.imports.push_back(e);}
            for(usize j=0,m=count();j<m;++j){SourceRecord::ModuleImport e{};require(static_cast<bool>(in>>std::quoted(e.name)>>e.offset>>e.exported)&&valid_module_name(e.name)&&e.offset<=src.contents.size(),"invalid module import");src.module_imports.push_back(std::move(e));}
            for(usize j=0,m=count();j<m;++j){usize ordinal{};std::string symbol;require(static_cast<bool>(in>>ordinal>>std::quoted(symbol))&&ordinal<max_records&&(magic=="CINNABAR-CBI-5"&&valid_native_symbol(symbol))&&src.symbols.emplace(ordinal,symbol).second,"invalid source symbol");}
        }
        for(usize j=0,m=count();j<m;++j){std::string name;require(static_cast<bool>(in>>std::quoted(name))&&valid_module_name(name),"invalid source module");auto [it,ok]=value.source_modules.emplace(name,std::vector<usize>{});require(ok,"duplicate source module");std::set<usize> seen;for(usize k=0,p=count();k<p;++k){usize id{};require(static_cast<bool>(in>>id)&&id<n&&seen.insert(id).second,"invalid source module member");it->second.push_back(id);}}
        require(!value.source_modules.empty(),"missing source modules");
    }
    if(magic=="CINNABAR-CBI-3"||(magic=="CINNABAR-CBI-4"||magic=="CINNABAR-CBI-5")){
        std::set<std::string> seen;
        for(usize i=0,n=count();i<n;++i){std::string package;require(static_cast<bool>(in>>std::quoted(package))&&valid_native_package_name(package)&&seen.insert(package).second,"invalid native package requirement");value.native_packages.push_back(std::move(package));}
    }
    in>>std::ws;require(in.eof(),"unexpected trailing interface data");return value;
}
core::Result<void> discover_sources(const Search& search,const Read& read,SourceFileTable& sources,
                                    SourceFile::ID entry,std::span<const std::filesystem::path> source_paths,
                                    core::Diagnostics& diagnostics) {
    try {
        std::set<std::string> checked;
        // Each newly registered source library can itself register other libraries.
        for(usize i=0;i<sources.library_dependencies().size();++i){
            auto name=sources.library_dependencies()[i];
            if(!checked.insert(name).second)continue;
            if(checked.size()>256)throw std::runtime_error("library dependency limit exceeded");
            if (name == search.current_library || search.project_contracts.contains(name) || search.editor_projects.contains(name)) continue;
            auto candidate=locate(search,read,name);
            if(!candidate||!candidate->source)continue;
            sources.add(candidate->path,*candidate->data);sources.add_source_library(name);
            if (sources.collect_semantic) sources.library_navigation_paths[name] = candidate->path;
            if(candidate->native_binding){
                require(valid_native_package_name(name),"invalid native package name");
                sources.add_native_binding(name);
            }
            register_source_closure(sources,entry,source_paths,diagnostics);
            if(diagnostics.has_errors())return {};
        }
        return {};
    }catch(const std::exception& e){return fail(e.what());}
}
core::Result<void> load(const Search& search,const Read& read,SourceFileTable& sources,
                        ast::ast_context& context,intermediate::Program& program) {
    try {
        struct Resolved{Interface value;std::filesystem::path descriptor,link,runtime;};
        std::map<std::string,Resolved> resolved;
        std::vector<std::string> order;
        // A source-only contract has no native artifact to wait for. Snapshot its
        // registered sources in memory; the normal parser and lowerer still validate them.
        std::map<std::string, std::vector<std::filesystem::path>> contract_paths;
        std::map<std::string, std::vector<std::vector<SourceFile::Directive>>> contract_directives;
        std::map<std::string, std::map<std::string, SourceFile::EditorLocation>> contract_modules;
        auto contract_interface=[&](const std::string& name,const std::filesystem::path& entry,
                                    const ProjectSource* project, const Search& scope){
            SourceFileTable files{sources.identifier_table(), read,
                project ? project->frontends : std::map<std::string, std::string>{},
                project ? project->defines : scope.defines};
            core::Diagnostics diagnostics;
            files.collect_semantic = sources.collect_semantic;
            files.lexical_caches = sources.lexical_caches;
            auto root=files.load(entry);
            if (project) {
                require(static_cast<bool>(search.read_directory), "missing editor directory snapshot reader");
                const auto header = [](const auto& path) {
                    const auto ext = path.extension();
                    return ext == ".h" || ext == ".hh" || ext == ".hpp" ||
                           ext == ".hxx" || ext == ".inc" || ext == ".inl";
                };
                std::set<std::filesystem::path> scanned;
                auto collect = [&](auto&& self, const std::filesystem::path& path) -> void {
                    if (!scanned.insert(path).second) return;
                    require(scanned.size() <= 16384, "too many editor project source inputs");
                    if (std::filesystem::is_directory(path)) {
                        const auto listing = search.read_directory(path);
                        for (usize offset = 0; offset < listing.size();) {
                            const auto end = listing.find('\0', offset);
                            require(end != std::string::npos, "invalid source directory snapshot");
                            const auto child = path / listing.substr(offset + 1, end - offset - 1);
                            if (listing[offset] == 'd' || child.extension() == ".cb" ||
                                header(child) || files.has_foreign_frontend(child)) self(self, child);
                            offset = end + 1;
                        }
                    } else if (path.extension() == ".cb" || files.has_foreign_frontend(path)) {
                        files.load(path);
                    } else if (header(path)) {
                        if (!read(path)) throw std::runtime_error("missing native header: " + path.string());
                    } else if (!std::filesystem::exists(path) && path.extension().empty()) {
                        search.read_directory(path);
                        throw std::runtime_error("missing source directory: " + path.string());
                    } else {
                        throw std::runtime_error("no frontend configured for " + path.string());
                    }
                };
                for (const auto& path : project->sources) collect(collect, path);
            }
            const auto paths = project ? std::span<const std::filesystem::path>{project->source_paths} :
                                         std::span<const std::filesystem::path>{};
            register_source_closure(files,root,paths,diagnostics);
            if (project && !diagnostics.has_errors()) {
                auto discovered = discover_sources(scope, read, files, root, paths, diagnostics);
                if (!discovered) throw std::runtime_error("could not discover editor project dependencies: " + name);
            }
            if (diagnostics.has_errors()) throw std::runtime_error("could not register project sources: " + name);
            Interface value;value.name=name;value.abi=host_abi();
            for (const auto& dependency : files.library_dependencies())
                if (!files.is_source_library(dependency)) value.dependencies.push_back(dependency);
            value.native_packages=files.native_binding_names();
            std::map<usize,usize> indices;
            for(const auto& file:files.all()){
                if (file->foreign_source) continue;
                indices.emplace(file->id.index(),value.sources.size());
                if (sources.collect_semantic) {
                    contract_paths[name].push_back(file->canonical_path);
                    contract_directives[name].push_back(file->directives);
                }
                value.sources.push_back(SourceRecord{.contents=file->contents});
            }
            for(const auto& file:files.all()){
                if (file->foreign_source) continue;
                auto& record=value.sources.at(indices.at(file->id.index()));
                for(const auto& edge:file->imports)record.imports.push_back({indices.at(edge.target.index()),edge.offset,edge.exported});
                for(const auto& edge:file->module_imports)record.module_imports.push_back({edge.name,edge.offset,edge.exported});
                for(const auto& module:file->modules){
                    require(!value.source_modules.contains(module.name),"ambiguous project contract module");
                    if (sources.collect_semantic)
                        contract_modules[name][module.name] = module_declaration_location(*file, module);
                    auto& members=value.source_modules[module.name];
                    for(auto id:module_source_files(files,module.name))members.push_back(indices.at(id.index()));
                }
            }
            if (!project) require(!value.source_modules.empty(),"project contract has no modules");
            return value;
        };
        std::set<std::string> native_only;
        auto resolve=[&](auto&& self,const std::string& name,const Search& scope)->void {
            if(name==search.current_library||resolved.contains(name)||native_only.contains(name))return;
            require(valid_library_name(name),"invalid library identifier");
            require(resolved.size()<256,"library dependency limit exceeded");
            // Project contracts are source interfaces, not artifact prerequisites.
            // Do not observe their published CBI: publication must not invalidate
            // a consumer that participates in the same semantic dependency cycle.
            if (auto source = search.editor_projects.find(name); source != search.editor_projects.end()) {
                const auto& input = source->second;
                auto own_scope = search;
                own_scope.current_library = name;
                own_scope.library_paths = input.library_paths;
                own_scope.providers = input.providers;
                own_scope.configured_providers = input.configured_providers;
                own_scope.defines = input.defines;
                auto value = contract_interface(name, input.entry, &input, own_scope);
                resolved.emplace(name, Resolved{value, input.entry, {}, {}});
                sources.library_navigation_paths[name] = input.entry;
                for (const auto& dep : value.dependencies) self(self, dep, own_scope);
                order.push_back(name);
                return;
            }
            if (auto contract = scope.project_contracts.find(name); contract != scope.project_contracts.end()) {
                auto value=contract_interface(name,contract->second,nullptr,scope);
                resolved.emplace(name,Resolved{value,contract->second,{},{}});
                if (sources.collect_semantic) sources.library_navigation_paths[name] = contract->second;
                for(const auto& dep:value.dependencies)self(self,dep,scope);
                order.push_back(name);return;
            }
            auto candidate=locate(scope,read,name);
            if (!candidate) {
                if(search.project_libraries.contains(name))throw std::runtime_error("project library has no built interface: "+name);
                native_only.insert(name);
                return;
            }
            if(candidate->source)throw std::runtime_error("source library used as a precompiled dependency: "+name);
            auto descriptor=candidate->path;auto data=candidate->data;
            auto value=decode(*data);
            require(value.name==name,"library interface identifier mismatch");
            std::filesystem::path link;
            if(!search.editor_only && !value.link_file.empty()){
            link=SourceFileTable::canonicalize(descriptor.parent_path()/value.link_file);
            auto native=read(link);
            if(!native)throw std::runtime_error("missing native library: "+link.string());
            require(artifact_fingerprint(*native)==value.link_fingerprint,"native library does not match its Cinnabar interface");
            }
            std::filesystem::path runtime;
            if(!search.editor_only && !value.runtime_file.empty()){
                runtime=SourceFileTable::canonicalize(descriptor.parent_path()/value.runtime_file);
                auto native_runtime=read(runtime);
                if(!native_runtime)throw std::runtime_error("missing runtime library: "+runtime.string());
                require(artifact_fingerprint(*native_runtime)==value.runtime_fingerprint,"runtime library does not match its Cinnabar interface");
            }
            resolved.emplace(name,Resolved{value,descriptor,link,runtime});
            if (sources.collect_semantic) sources.library_navigation_paths[name] = descriptor;
            for(const auto& dep:value.dependencies)self(self,dep,scope);
            order.push_back(name);
        };
        for(const auto& name:sources.library_dependencies())if(!sources.is_source_library(name))resolve(resolve,name,search);
        for(auto it=order.rbegin();it!=order.rend();++it) {
            const auto& dep=resolved.at(*it);
            if(!dep.link.empty())program.native_links.push_back(dep.link);
            if(!dep.runtime.empty()&&std::find(program.runtime_libraries.begin(),program.runtime_libraries.end(),dep.runtime)==program.runtime_libraries.end())
                program.runtime_libraries.push_back(dep.runtime);
        }
        // Source bindings and recorded CBI requirements query providers by name.
        // Never link a same-named native package for an ordinary source-only library.
        std::set<std::string> bound;
        auto bind=[&](const std::string& name){
            if(!bound.insert(name).second)return;
            auto native=find_native_package(search,name,read);
            if(!native)throw std::runtime_error("native package not found for Cinnabar binding: "+name);
            for(const auto& link:native->links){if(!read(link))throw std::runtime_error("missing native artifact: "+link.string());if(std::find(program.native_links.begin(),program.native_links.end(),link)==program.native_links.end())program.native_links.push_back(link);}
            for(const auto& runtime:native->runtimes){if(!read(runtime))throw std::runtime_error("missing native runtime: "+runtime.string());if(std::find(program.runtime_libraries.begin(),program.runtime_libraries.end(),runtime)==program.runtime_libraries.end())program.runtime_libraries.push_back(runtime);}
            for(const auto& path:native->include_paths)if(std::find(program.native_include_paths.begin(),program.native_include_paths.end(),path)==program.native_include_paths.end())program.native_include_paths.push_back(path);
        };
        // Native artifacts are a build concern. Their absence cannot hide
        // source declarations in an unbuilt editor workspace.
        if (!search.editor_only) {
            for(auto it=order.rbegin();it!=order.rend();++it)for(const auto& package:resolved.at(*it).value.native_packages)bind(package);
            for(const auto& package:sources.native_binding_names())bind(package);
            for(const auto& name:native_only)bind(name);
        }
        // Materialize the entire interface graph, but keep transitive modules
        // in each imported library's own scope. Only direct modules are public.
        std::map<std::string,SourceFileTable::ModuleMap> exports;
        std::map<std::string, SourceFileTable::ModuleLocations> editor_exports;
        const auto module_location = [&](const std::string& library, const std::string& module,
                                         const std::filesystem::path& descriptor) {
            if (!sources.collect_semantic) return;
            SourceFile::EditorLocation location {descriptor};
            if (auto provider = contract_modules.find(library); provider != contract_modules.end()) {
                if (auto found = provider->second.find(module); found != provider->second.end()) location = found->second;
            }
            editor_exports[library][module].push_back(std::move(location));
        };
        for(const auto& name:order) {
            const auto& dep=resolved.at(name);
            std::vector<SourceFile::ID> ids;
            if(!dep.value.sources.empty()){
                for(usize i=0;i<dep.value.sources.size();++i){auto path=dep.descriptor;path+=".source-"+std::to_string(i)+".cb";
                    auto id=sources.add(path,dep.value.sources[i].contents,true);auto& file=sources.get(id);file.imported_library_source=true;file.library_owner=name;file.library_dynamic=!dep.runtime.empty();file.library_symbols=dep.value.sources[i].symbols;ids.push_back(id);
                    if (auto paths = contract_paths.find(name); paths != contract_paths.end()) {
                        file.editor_source_path = paths->second.at(i);
                        file.directives = contract_directives.at(name).at(i);
                    }
                }
                for(usize i=0;i<ids.size();++i){auto& file=sources.get(ids[i]);for(const auto& edge:dep.value.sources[i].imports)file.imports.push_back({ids.at(edge.file),edge.offset,edge.exported});for(const auto& edge:dep.value.sources[i].module_imports)file.module_imports.push_back({edge.name,edge.offset,edge.exported});}
                for(const auto& [module,indices]:dep.value.source_modules){SourceFileTable::ModuleMembers members;for(auto id:indices)members.push_back(ids.at(id));exports[name][module].push_back(std::move(members));
                    module_location(name, module, dep.descriptor);
                }
                continue;
            }
            for(usize i=0;i<dep.value.functions.size();++i) {
                const auto& fn=dep.value.functions[i];
                auto virtual_path=dep.descriptor;
                virtual_path+=".declaration-"+std::to_string(i);
                auto id=sources.add(virtual_path,"");sources.get(id).interface_only=true;ids.push_back(id);
                const SourceSpan span{0,0,id};
                ast::ParameterList params;
                for(usize j=0;j<fn.parameters.size();++j){
                    params.types.push_back(materialize(context,fn.parameters[j],span));
                    params.names.push_back(sources.identifier_table().intern("arg"+std::to_string(j)));
                }
                context.parameter_lists.push_back(std::move(params));
                context.template_parameter_lists.emplace_back();
                ast::decl::Function payload;
                payload.name=sources.identifier_table().intern(fn.name);
                payload.return_type=materialize(context,fn.result,span);
                payload.return_alternatives.push_back(payload.return_type);
                payload.parameters=ast::ParameterList::ID{static_cast<u32>(context.parameter_lists.size())};
                payload.template_parameters=ast::TemplateParameterList::ID{static_cast<u32>(context.template_parameter_lists.size())};
                payload.exported=true;payload.external=true;payload.function_abi=fn.function_abi;payload.discardable=fn.discardable;payload.native_symbol=fn.symbol;payload.dynamic_import=!dep.runtime.empty();payload.span=span;
                auto declaration=context.declarations.emplace<ast::decl::Function>(span,std::move(payload));
                context.declarations.get<ast::decl::Function>(declaration).id=ast::decl::Function::ID{static_cast<u32>(declaration.index.index()+1)};
            }
            for(const auto& [module,indices]:dep.value.modules){
                SourceFileTable::ModuleMembers members;
                for(auto index:indices)members.push_back(ids.at(index));
                exports[name][module].push_back(std::move(members));
                module_location(name, module, dep.descriptor);
            }
        }
        auto merge=[](auto& into,const auto& from){for(const auto& [module,groups]:from)for(const auto& group:groups)into[module].push_back(group);};
        if(!search.current_library.empty())for(const auto& file:sources.all())for(const auto& module:file->modules) {
            exports[search.current_library][module.name].push_back(module_source_files(sources,module.name));
            if (sources.collect_semantic)
                editor_exports[search.current_library][module.name].push_back(module_declaration_location(*file, module));
        }
        for(const auto& name:order) {
            auto& scope=sources.library_scopes[name];
            merge(scope,exports[name]);
            if (sources.collect_semantic) merge(sources.library_scope_locations[name], editor_exports[name]);
            for(const auto& dependency:resolved.at(name).value.dependencies) {
                merge(scope,exports[dependency]);
                if (sources.collect_semantic) merge(sources.library_scope_locations[name], editor_exports[dependency]);
            }
        }
        for(const auto& name:sources.library_dependencies())if(!sources.is_source_library(name)&&name!=search.current_library) {
            merge(sources.library_modules,exports[name]);
            if (sources.collect_semantic) merge(sources.library_module_locations, editor_exports[name]);
        }
        return {};
    } catch(const std::exception& e){return fail(e.what());}
}
core::Result<Interface> build(std::string name,backend::ArtifactKind kind,const std::filesystem::path& output,
                              const SourceFileTable& sources,const ast::ast_context& context,intermediate::Program& program,
                              const std::filesystem::path& foreign_link,const std::filesystem::path& foreign_runtime) {
    if(!valid_library_name(name))return fail("library name must be a Cinnabar identifier");
    Interface value;value.native_packages=sources.native_binding_names();value.name=name;value.abi=host_abi();value.link_file=link_path(output,kind).filename().string();
    if(kind==backend::ArtifactKind::shared_library)value.runtime_file=output.filename().string();
    for(const auto& dep:sources.library_dependencies())if(dep!=name&&!sources.is_source_library(dep))value.dependencies.push_back(dep);
    const bool contract=kind==backend::ArtifactKind::library_interface&&foreign_link.empty();
    value.foreign=kind==backend::ArtifactKind::library_interface&&!contract;
    if(contract)value.link_file.clear();
    if(value.foreign) {
        if(foreign_link.empty())return fail("foreign interface requires a native link file");
        value.link_file=foreign_link.string();
        value.runtime_file=foreign_runtime.string();
    }else if(!contract)program.library_name=name;
    const auto& declarations=context.declarations.pool<ast::decl::Function>();
    // Rich interface: retain declaration/layout/template syntax and resolved
    // file import edges. Concrete non-template instances use native symbols;
    // generic instances are instantiated in the consumer as usual.
    const auto deduced_mutability = [&](const ast::decl::Function& fn) {
        if (fn.receiver_deduced) return true;
        const auto& types = context.parameter_lists.at(fn.parameters.index()).types;
        return std::any_of(types.begin(), types.end(), [&](auto id) {
            return context.types.get(id).kind == ast::TypeKind::Dependent &&
                context.type_syntax.get(context.types.dependent(id).syntax).qualifier == Token::Kind::kw_auto;
        });
    };
    bool rich=contract;
    // Native implementation modules may expose only type completions or extern definitions.
    if (is_library(kind)) for (const auto& fn : declarations)
        if (fn.native_extern && !sources.get(fn.span.file).imported_library_source) rich=true;
    // Native-only archives need no public module or exported CBI declarations.
    bool has_module=false;
    for(const auto& file:sources.all())if(!file->imported_library_source&&!file->modules.empty())has_module=true;
    if(is_library(kind)&&!has_module)return value;
    for(const auto& file:sources.all())for(const auto& module:file->modules){
        auto members=module_source_files(sources,module.name);
        auto member=[&](SourceFile::ID id){return std::find(members.begin(),members.end(),id)!=members.end();};
        for(const auto& cls:context.declarations.pool<ast::decl::Class>())if(cls.exported&&member(cls.span.file))rich=true;
        for(const auto& alias:context.type_aliases)if(alias.exported&&member(alias.span.file))rich=true;
        for(const auto& entry:context.concepts)if(entry.exported&&member(entry.span.file))rich=true;
        for(const auto& fn:declarations)if(fn.exported&&member(fn.span.file)&&((!value.foreign&&fn.external)||(!value.foreign&&!fn.function_abi.empty())||fn.owner_class||fn.explicit_constraint||!context.template_parameter_lists.at(fn.template_parameters.index()).parameters.empty()||fn.return_alternatives.size()>1||!fn.failure_types.empty()||deduced_mutability(fn)))rich=true;
        for(const auto& fn:program.functions)if(fn.exported&&member(fn.span.file)){
            if(!native_type(program,fn.return_type))rich=true;
            for(const auto& parameter:fn.parameters)if(!native_type(program,parameter.type))rich=true;
        }
    }
    if(rich){
        if (value.foreign) {
            for (const auto& decl : declarations)
                if (!decl.external && decl.exported) return fail("foreign interface contains a function definition", decl.span);
        }
        // Import edges resolve against the producer's dependency scope.
        // Re-exporting whole external modules still needs explicit provenance.
        std::unordered_map<SourceFile::ID,usize,SourceFile::ID::Hash> indices;
        for(const auto& file:sources.all())if(!file->interface_only&&!file->imported_library_source&&!file->foreign_source){indices.emplace(file->id,value.sources.size());value.sources.push_back(SourceRecord{.contents=file->contents});}
        for(const auto& file:sources.all())if(indices.contains(file->id)){
            auto& record=value.sources[indices.at(file->id)];
            for(const auto& edge:file->imports){if(!indices.contains(edge.target))return fail("rich interface imports an external source");record.imports.push_back({indices.at(edge.target),edge.offset,edge.exported});}
            for(const auto& edge:file->module_imports)record.module_imports.push_back({edge.name,edge.offset,edge.exported});
            for(const auto& module:file->modules){if(value.source_modules.contains(module.name))return fail("ambiguous exported module: "+module.name);auto& list=value.source_modules[module.name];for(auto member:module_source_files(sources,module.name)){if(!indices.contains(member))return fail("rich interface reexports external library");list.push_back(indices.at(member));}}
        }

        std::unordered_map<SourceFile::ID,usize,SourceFile::ID::Hash> ordinals;
        std::vector<usize> ordinal;for(const auto& decl:declarations)ordinal.push_back(ordinals[decl.span.file]++);
        const auto& classes=context.declarations.pool<ast::decl::Class>();
        for(auto& fn:program.functions){
            if((contract && fn.native_symbol.empty()) || (fn.external && fn.native_symbol.empty()) || fn.declaration.kind!=context.declarations.kind<ast::decl::Function>())continue;
            const auto idx=fn.declaration.index.index();const auto& decl=declarations.at(idx);
            if(!indices.contains(decl.span.file)||deduced_mutability(decl)||!context.template_parameter_lists.at(decl.template_parameters.index()).parameters.empty())continue;
            if(decl.owner_class&&!context.template_parameter_lists.at(classes.at(decl.owner_class.index()).template_parameters.index()).parameters.empty())continue;
            auto file=indices.at(decl.span.file);auto symbol=std::string(name)+"::"+intermediate::NativeMangler(program,sources.identifier_table()).function(fn);
            if (!fn.native_symbol.empty()) symbol=fn.native_symbol;
            else if (!decl.function_abi.empty()) {
                const std::string source_name{sources.identifier_table().find(decl.name)};
                const auto separator = source_name.rfind("::");
                symbol = separator == std::string::npos ? source_name : source_name.substr(separator + 2);
            }
            if(!value.sources[file].symbols.emplace(ordinal[idx],symbol).second)return fail("multiple concrete instances for one declaration",decl.span);
            fn.native_symbol=std::move(symbol);
        }
        return value;
    }

    std::map<usize,usize> function_records;std::set<std::string> symbols;
    std::set<std::string> seen_modules;
    for(const auto& file:sources.all())for(const auto& module:file->modules) {
        if(!seen_modules.insert(module.name).second||sources.library_modules.contains(module.name))
            return fail("ambiguous exported module: "+module.name,SourceSpan{module.offset,0,file->id});
        auto members=module_source_files(sources,module.name);
        auto& ids=value.modules[module.name];
        auto member=[&](SourceFile::ID id){return std::find(members.begin(),members.end(),id)!=members.end();};
        for(const auto& type:context.declarations.pool<ast::decl::Class>())
            if(type.exported&&member(type.span.file))return fail("CBI v1 does not yet support exported classes",type.span);
        for(const auto& alias:context.type_aliases)
            if(alias.exported&&member(alias.span.file))return fail("CBI v1 does not yet support exported aliases",alias.span);
        for(usize i=0;i<declarations.size();++i) {
            const auto& declaration=declarations[i];
            if(!declaration.exported||!member(declaration.span.file))continue;
            if(declaration.external!=value.foreign||!declaration.native_symbol.empty()||declaration.owner_class||declaration.explicit_constraint||
               !context.template_parameter_lists.at(declaration.template_parameters.index()).parameters.empty()||
               declaration.return_alternatives.size()>1||!declaration.failure_types.empty())
                return fail("CBI v1 supports only defined, non-template free functions with builtin signatures",declaration.span);
            if(auto existing=function_records.find(i);existing!=function_records.end()){ids.push_back(existing->second);continue;}
            auto fn=std::find_if(program.functions.begin(),program.functions.end(),[&](const intermediate::Function& fn){
                return fn.declaration.kind==context.declarations.kind<ast::decl::Function>()&&fn.declaration.index.index()==i;
            });
            if(fn==program.functions.end())return fail("exported function not lowered",declaration.span);
            Function record;record.name=std::string(sources.identifier_table().find(declaration.name));
            auto result=native_type(program,fn->return_type);if(!result)return fail("unsupported exported return type",declaration.span);
            record.result=*result;
            record.discardable=declaration.discardable;record.function_abi=declaration.function_abi;
            for(const auto& param:fn->parameters){auto type=native_type(program,param.type);if(!type)return fail("unsupported exported parameter type",declaration.span);record.parameters.push_back(*type);}
            auto separator=record.name.rfind("::");
            record.symbol=value.foreign?(separator==std::string::npos?record.name:record.name.substr(separator+2)):mangle(name,record);
            if(!symbols.insert(record.symbol).second)return fail("duplicate exported native symbol",declaration.span);
            fn->native_symbol=record.symbol;
            auto index=value.functions.size();function_records.emplace(i,index);ids.push_back(index);value.functions.push_back(std::move(record));
        }
    }
    if(value.modules.empty())return fail("library must declare at least one module");
    return value;
}
void write_interface(const std::filesystem::path& file,const Interface& value) {
    auto bytes=encode(value);
    // Write via a sibling temporary file and publish only a complete descriptor.
    auto temp=file;temp+=".tmp";
    try{
        std::ofstream out(temp,std::ios::binary|std::ios::trunc);out.write(bytes.data(),static_cast<std::streamsize>(bytes.size()));out.close();
        require(static_cast<bool>(out),"could not write Cinnabar interface");
#ifdef _WIN32
        if(!MoveFileExW(temp.c_str(),file.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("could not publish Cinnabar interface");
#else
        std::filesystem::rename(temp,file);
#endif
    }catch(...){std::error_code ec;std::filesystem::remove(temp,ec);throw;}
}
}
