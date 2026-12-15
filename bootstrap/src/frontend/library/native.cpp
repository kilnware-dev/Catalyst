#include "frontend/library/interface.hpp"
#include <algorithm>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>

namespace frontend::library {

static std::string native_triplet() {
#if defined(_M_ARM64)||defined(__aarch64__)
    std::string arch="arm64";
#elif defined(_M_IX86)||defined(__i386__)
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
bool valid_native_package_name(std::string_view value) {
    return !value.empty()&&value.size()<=128&&std::all_of(value.begin(),value.end(),[](char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_';});
}
static void append_unique(std::vector<std::filesystem::path>& paths,const std::filesystem::path& path) {
    auto canonical=SourceFileTable::canonicalize(path);
    if(std::find(paths.begin(),paths.end(),canonical)==paths.end())paths.push_back(std::move(canonical));
}
static std::string_view trimmed(std::string_view value) {
    auto pos=value.find_first_not_of(" \t\r");if(pos==std::string_view::npos)return {};
    return value.substr(pos,value.find_last_not_of(" \t\r")-pos+1);
}
static bool link_extension(const std::filesystem::path& p) {
    auto ext=p.extension();return ext==".lib"||ext==".a"||ext==".so"||ext==".dylib";
}
// vcpkg's installed status and file lists are data, not executable package scripts.
static std::optional<NativePackage> vcpkg_package(const std::filesystem::path& installed,const std::string& triplet,const std::string& name,const Read& read) {
    auto info=installed/"vcpkg"/"info";
    const auto status_path=SourceFileTable::canonicalize(installed/"vcpkg"/"status");
    const auto status=read(status_path); // watch package installation/removal, even when absent
    if(!std::filesystem::is_directory(info))return {};
    std::map<std::string,std::filesystem::path> records;
    auto suffix="_"+triplet+".list";
    for(const auto& item:std::filesystem::directory_iterator(info)){
        auto filename=item.path().filename().string();if(!item.is_regular_file()||!filename.ends_with(suffix))continue;
        auto split=filename.find('_');if(split==std::string::npos)continue;
        auto port=filename.substr(0,split);if(!valid_native_package_name(port))continue;
        if(!records.emplace(port,item.path()).second)records[port].clear();
    }
    if(!records.contains(name))return {};
    std::map<std::string,std::set<std::string>> dependencies;
    if(status){
        std::istringstream input(*status);std::string line,port,arch,depends,state;
        auto finish=[&]{
            if(arch==triplet&&valid_native_package_name(port)&&state=="install ok installed"){
                std::size_t offset=0;int brackets=0;
                for(std::size_t i=0;i<=depends.size();++i){
                    if(i<depends.size()&&depends[i]=='[')++brackets;
                    if(i<depends.size()&&depends[i]==']')--brackets;
                    if(i==depends.size()||(depends[i]==','&&!brackets)){
                        auto dependency=trimmed(std::string_view(depends).substr(offset,i-offset));offset=i+1;
                        auto end=dependency.find_first_of("[: (");auto key=std::string(dependency.substr(0,end));
                        // Host/tool dependencies have a different triplet and do not link into target binaries.
                        if(auto colon=dependency.find(':');colon!=std::string_view::npos&&trimmed(dependency.substr(colon+1))!=triplet)continue;
                        if(valid_native_package_name(key)&&key!=port)dependencies[port].insert(std::move(key));
                    }
                }
            }
            port.clear();arch.clear();depends.clear();state.clear();
        };
        while(std::getline(input,line)){
            auto value=trimmed(line);if(value.empty()){finish();continue;}
            auto colon=value.find(':');if(colon==std::string_view::npos)continue;auto key=value.substr(0,colon);auto field=std::string(trimmed(value.substr(colon+1)));
            if(key=="Package")port=field;else if(key=="Architecture")arch=field;else if(key=="Depends")depends=field;else if(key=="Status")state=field;
        }
        finish();
    }
    std::vector<std::string> order;std::set<std::string> visiting,visited;
    auto visit=[&](auto&& self,const std::string& port)->void {
        if(visited.contains(port))return;
        if(!visiting.insert(port).second)throw std::runtime_error("cyclic native package dependency: "+port);
        if(visiting.size()+visited.size()>512)throw std::runtime_error("native package graph too large");
        if(!records.contains(port)||records.at(port).empty())throw std::runtime_error("missing or ambiguous vcpkg package: "+port);
        for(const auto& dependency:dependencies[port])self(self,dependency);
        visiting.erase(port);visited.insert(port);order.push_back(port);
    };
    visit(visit,name);
    NativePackage result;
    for(auto at=order.rbegin();at!=order.rend();++at){
        auto record=SourceFileTable::canonicalize(records.at(*at));auto data=read(record);
        if(!data)throw std::runtime_error("missing vcpkg package record: "+record.string());
        std::istringstream input(*data);std::string line;
        while(std::getline(input,line)){
            auto path=std::filesystem::path(trimmed(line));
            if(path.parent_path()==std::filesystem::path(triplet)/"lib"&&link_extension(path)){
                auto artifact=installed/path;if(!std::filesystem::is_regular_file(artifact))throw std::runtime_error("missing vcpkg library: "+artifact.string());
                append_unique(result.links,artifact);
                if(path.extension()==".so"||path.extension()==".dylib")append_unique(result.runtimes,artifact);
            }else if(path.parent_path()==std::filesystem::path(triplet)/"bin"&&path.extension()==".dll"){
                auto artifact=installed/path;if(!std::filesystem::is_regular_file(artifact))throw std::runtime_error("missing vcpkg runtime: "+artifact.string());append_unique(result.runtimes,artifact);
            }
        }
    }
    if(result.links.empty())throw std::runtime_error("vcpkg package has no linkable native artifacts: "+name);
    auto include=installed/triplet/"include";if(std::filesystem::is_directory(include))append_unique(result.include_paths,include);
    return result;
}
static std::optional<NativePackage> directory_package(const std::filesystem::path& root,const std::string& name) {
    for(const auto& dir:{root/name/"lib",root/name,root/"lib",root}){
        NativePackage result;std::vector<std::filesystem::path> candidates;
        for(const auto& base:{name,"lib"+name})for(auto ext:{".lib",".a",".so",".dylib"}){
            auto path=dir/(base+ext);if(std::filesystem::is_regular_file(path))append_unique(candidates,path);
        }
        if(candidates.size()>1)throw std::runtime_error("ambiguous native artifacts for "+name+" in "+dir.string());
        if(candidates.empty())continue;
        result.links=candidates;auto link=candidates.front();
        if(link.extension()==".so"||link.extension()==".dylib")result.runtimes.push_back(link);
        for(const auto& bin:{dir,dir.parent_path()/"bin",root/"bin"}){
            auto dll=bin/(link.stem().string()+".dll");if(std::filesystem::is_regular_file(dll))append_unique(result.runtimes,dll);
        }
        for(const auto& include:{root/name/"include",root/"include"})if(std::filesystem::is_directory(include))append_unique(result.include_paths,include);
        return result;
    }
    return {};
}
std::optional<NativePackage> find_native_package(const Search& search,const std::string& name,const Read& read) {
    if(!valid_native_package_name(name))throw std::runtime_error("invalid native package identifier: "+name);
    for(const auto& path:search.library_paths)if(auto result=directory_package(path,name))return result;
    for(const auto& provider:search.configured_providers){
        if(provider.kind==Provider::Kind::directory){if(auto result=directory_package(provider.path,name))return result;continue;}
        auto path=provider.path;
        if(std::filesystem::is_directory(path.parent_path()/"vcpkg"/"info")){
            if(auto result=vcpkg_package(path.parent_path(),path.filename().string(),name,read))return result;
        }else for(const auto& installed:{path/"installed",path/"vcpkg_installed",path})if(auto result=vcpkg_package(installed,native_triplet(),name,read))return result;
    }
    for(const auto& path:search.providers)if(auto result=directory_package(path,name))return result;
    return {};
}
} // namespace frontend::library
