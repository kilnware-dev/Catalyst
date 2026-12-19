#include "frontend/library/interface.hpp"
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/TargetParser/Triple.h>
#endif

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
#ifdef _WIN32
namespace {
using Path = std::filesystem::path;

// Read both registry views: a 32-bit compiler can run on a 64-bit host.
Path registry_path(const wchar_t* key, const wchar_t* name) {
    for (DWORD view : {DWORD(RRF_SUBKEY_WOW6464KEY), DWORD(RRF_SUBKEY_WOW6432KEY)}) {
        DWORD size = 0;
        const DWORD flags = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | view;
        if (RegGetValueW(HKEY_LOCAL_MACHINE, key, name, flags, nullptr, nullptr, &size) != ERROR_SUCCESS)
            continue;
        std::wstring value(size / sizeof(wchar_t), L'\0');
        if (RegGetValueW(HKEY_LOCAL_MACHINE, key, name, flags, nullptr, value.data(), &size) == ERROR_SUCCESS) {
            value.resize(std::char_traits<wchar_t>::length(value.c_str()));
            if (!value.empty()) return Path(value);
        }
    }
    return {};
}

Path environment_path(const wchar_t* name) {
    const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    if (!size) return {};
    std::wstring value(size, L'\0');
    const DWORD length = GetEnvironmentVariableW(name, value.data(), size);
    if (!length || length >= size) return {};
    value.resize(length);
    return Path(value);
}

// Numeric ordering matters for SDK versions such as 10.0.9999 and 10.0.10000.
std::vector<unsigned long> version_parts(const Path& path) {
    std::vector<unsigned long> result;
    std::istringstream input(path.filename().string());
    std::string part;
    while (std::getline(input, part, '.')) {
        if (part.empty() || !std::all_of(part.begin(), part.end(), [](char c){return c >= '0' && c <= '9';})) return {};
        try { result.push_back(std::stoul(part)); } catch (const std::out_of_range&) { return {}; }
    }
    return result;
}

std::vector<Path> versions(const Path& root) {
    std::vector<Path> result;
    if (root.empty()) return result;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code status;
        if (it->is_directory(status) && !version_parts(it->path()).empty()) result.push_back(it->path());
    }
    std::sort(result.begin(), result.end(), [](const Path& a, const Path& b){return version_parts(a) > version_parts(b);});
    return result;
}

bool has_file(const Path& path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec);
}

// Match the backend's LLVM target, not the architecture of the compiler process.
const wchar_t* msvc_architecture() {
    switch (llvm::Triple(llvm::sys::getDefaultTargetTriple()).getArch()) {
    case llvm::Triple::x86: return L"x86";
    case llvm::Triple::x86_64: return L"x64";
    case llvm::Triple::aarch64: return L"arm64";
    default: throw std::runtime_error("unsupported Windows MSVC target architecture");
    }
}

bool target_library_directory(const Path& path) {
    auto normalized = path.lexically_normal();
    while (normalized.has_relative_path() && normalized.filename().empty())
        normalized = normalized.parent_path();
    return CompareStringOrdinal(normalized.filename().c_str(), -1,
                                msvc_architecture(), -1, TRUE) == CSTR_EQUAL;
}

void discover_sdk(std::vector<Path>& result, const Path& root) {
    if (root.empty()) return;
    for (const auto& version : versions(root / L"Lib")) {
        auto um = version / L"um" / msvc_architecture();
        auto ucrt = version / L"ucrt" / msvc_architecture();
        if (!has_file(um / L"kernel32.lib") || !has_file(um / L"user32.lib") || !has_file(ucrt / L"libucrt.lib")) continue;
        append_unique(result, um);
        append_unique(result, ucrt);
        break;
    }
}

void discover_msvc(std::vector<Path>& result, const Path& vc) {
    if (vc.empty()) return;
    for (const auto& version : versions(vc / L"Tools" / L"MSVC")) {
        auto lib = version / L"lib" / msvc_architecture();
        if (!has_file(lib / L"libcmt.lib")) continue;
        append_unique(result, lib);
        break;
    }
}

// Query the installer rather than assuming an edition or installation drive.
// No shell, developer prompt, or external linker is involved.
Path visual_studio_installation(const Path& installer) {
    auto executable = installer / L"vswhere.exe";
    if (!has_file(executable)) return {};
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE reader = nullptr, writer = nullptr;
    if (!CreatePipe(&reader, &writer, &security, 0)) return {};
    if (!SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0)) {
        CloseHandle(reader); CloseHandle(writer); return {};
    }
    HANDLE null_input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    &security, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (null_input == INVALID_HANDLE_VALUE) { CloseHandle(reader); CloseHandle(writer); return {}; }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = null_input;
    startup.hStdOutput = writer;
    startup.hStdError = writer;
    PROCESS_INFORMATION process{};
    std::wstring command = L"\"" + executable.wstring() + L"\" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath -utf8";
    BOOL started = CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
                                  CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    CloseHandle(writer);
    CloseHandle(null_input);
    if (!started) { CloseHandle(reader); return {}; }
    std::string output;
    char buffer[4096]; DWORD count = 0;
    while (ReadFile(reader, buffer, sizeof(buffer), &count, nullptr) && count) {
        if (output.size() < 65536) output.append(buffer, count);
    }
    CloseHandle(reader);
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
    if (code != 0) return {};
    if (output.starts_with("\xef\xbb\xbf")) output.erase(0, 3);
    auto end = output.find_first_of("\r\n");
    output = output.substr(0, end);
    if (output.empty()) return {};
    return std::filesystem::u8path(output);
}

std::vector<Path> installed_msvc_paths() {
    std::vector<Path> result;
    auto program_files = environment_path(L"ProgramFiles(x86)");
    if (program_files.empty()) program_files = environment_path(L"ProgramFiles");
    discover_sdk(result, environment_path(L"WindowsSdkDir"));
    discover_sdk(result, registry_path(L"SOFTWARE\\Microsoft\\Windows Kits\\Installed Roots", L"KitsRoot10"));
    if (!program_files.empty()) discover_sdk(result, program_files / L"Windows Kits" / L"10");
    discover_msvc(result, environment_path(L"VCINSTALLDIR"));
    if (!program_files.empty()) {
        auto installation = visual_studio_installation(program_files / L"Microsoft Visual Studio" / L"Installer");
        if (!installation.empty()) discover_msvc(result, installation / L"VC");
    }
    return result;
}
} // namespace
#endif


std::vector<std::filesystem::path> msvc_library_paths() {
    std::vector<std::filesystem::path> result;
#ifdef _WIN32
    auto add = [&](const char* value, char separator) {
        if (!value) return;
        std::istringstream input(value); std::string path;
        while (std::getline(input, path, separator)) {
            if (path.size() >= 2 && path.front() == '"' && path.back() == '"') path = path.substr(1, path.size()-2);
            std::error_code ec;
            if (!path.empty() && target_library_directory(Path(path)) &&
                std::filesystem::is_directory(path, ec)) append_unique(result, path);
        }
    };
    static const auto installed = installed_msvc_paths();
    for (const auto& path : installed) append_unique(result, path);
    add(std::getenv("LIB"), ';');
#ifdef CRUCIBLE_MSVC_LIBRARY_PATHS
    add(CRUCIBLE_MSVC_LIBRARY_PATHS, '|');
#endif
#endif
    return result;
}
std::optional<NativePackage> find_native_package(const Search& search,const std::string& name,const Read& read) {
    if(!valid_native_package_name(name))throw std::runtime_error("invalid native package identifier: "+name);
#ifdef _WIN32
    if (name == "kernel32" || name == "user32" || name == "windows-sdk") {
        const auto paths = msvc_library_paths();
        NativePackage result;
        for (const auto* library : {"kernel32.lib", "user32.lib"}) {
            if (name != "windows-sdk" && std::string(library) != name + ".lib") continue;
            bool found = false;
            for (const auto& directory : paths) {
                auto candidate = directory / library;
                if (!has_file(candidate)) continue;
                append_unique(result.links, candidate);
                found = true;
                break;
            }
            if (!found) throw std::runtime_error(std::string("Windows SDK import library not found: ") + library + "; install the Windows SDK for the host architecture");
        }
        // The system DLLs are supplied by Windows and must not be copied.
        return result;
    }
#endif
#if defined(__linux__)
    if (name == "X11") {
        for (const auto* directory : {"/usr/lib/x86_64-linux-gnu", "/lib/x86_64-linux-gnu", "/usr/lib64", "/usr/lib", "/lib64"}) {
            for (const auto* filename : {"libX11.so", "libX11.so.6"}) {
                auto candidate = std::filesystem::path(directory) / filename;
                if (!std::filesystem::is_regular_file(candidate)) continue;
                NativePackage result;
                append_unique(result.links, candidate);
                return result;
            }
        }
    }
#endif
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
