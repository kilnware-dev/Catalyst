#include "driver/daemon/daemon.hpp"
#include "driver/daemon/lsp/server.hpp"
#include "driver/daemon/lsp/semantic.hpp"
#include "driver/daemon/local_transport.hpp"
#include "driver/daemon/coordinator.hpp"
#include "driver/daemon/manifest.hpp"
#include "frontend/library/interface.hpp"
#include "frontend/source.hpp"
#include "frontend/source_registration.hpp"
#include <set>
#include <cerrno>
#include <limits>
#include <charconv>
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <sstream>
#include <thread>
#include <condition_variable>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <conio.h>
#include <io.h>
#include <fcntl.h>
#else
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#ifndef _WIN32
extern char** environ;
#endif

namespace driver::daemon {
namespace {
using namespace std::chrono_literals;
using Clock=std::chrono::steady_clock;
constexpr std::size_t max_projects=128, max_documents=128, max_editor_bytes=16*1024*1024;
std::uint64_t number(std::string_view text) {
    std::uint64_t value{};
    auto [end,error]=std::from_chars(text.data(),text.data()+text.size(),value);
    if(error!=std::errc{}||end!=text.data()+text.size())throw std::runtime_error("invalid numeric revision/version");
    return value;
}
std::filesystem::path from_utf8(std::string_view value) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(value.data()),value.size()));
}
std::filesystem::path path_field(std::string_view value) {
    if(value.empty()||value.find('\0')!=std::string_view::npos)throw std::runtime_error("invalid path");
    auto path=from_utf8(value);
    if(!path.is_absolute())throw std::runtime_error("daemon paths must be absolute");
    return frontend::SourceFileTable::canonicalize(path);
}
std::string path_text(const std::filesystem::path& path) {
    auto u8=path.u8string();return {reinterpret_cast<const char*>(u8.data()),u8.size()};
}
std::string absolute(std::string_view value) {return path_text(std::filesystem::absolute(from_utf8(value)));}
std::uint64_t random_id() {
    std::random_device random;
    return (static_cast<std::uint64_t>(random())<<32)^static_cast<std::uint64_t>(random());
}
std::optional<std::string> read_disk(const std::filesystem::path& path, std::size_t limit=std::numeric_limits<std::size_t>::max()) {
    std::error_code error;
    if(!std::filesystem::is_regular_file(path,error)||error)return {};
    // The full-pass compiler owns source size policy. Editor protocol input is
    // independently bounded and never reads an arbitrarily large client buffer.
    std::ifstream input(path,std::ios::binary);
    if(!input)return {};
    std::string contents;
    char data[16384];
    while(input) {
        input.read(data,sizeof(data));
        auto n=static_cast<std::size_t>(input.gcount());
        if(n>limit-contents.size())throw std::runtime_error("source buffer exceeds configured limit");
        contents.append(data,n);
    }
    if(input.bad())return {};
    return contents;
}
bool current_inputs(const std::vector<DocumentSnapshot>& inputs) {
    for(const auto& input:inputs) {
        if(input.origin==DocumentOrigin::editor||input.origin==DocumentOrigin::deleted)continue;
        if(input.origin==DocumentOrigin::directory){
            try{const bool exists=std::filesystem::is_directory(input.path);if(exists!=static_cast<bool>(input.contents)||(exists&&DocumentStore::directory_listing(input.path)!=*input.contents))return false;}catch(...){return false;}
            continue;
        }
        std::error_code ec;
        const bool regular=std::filesystem::is_regular_file(input.path,ec)&&!ec;
        std::ifstream disk;
        if(regular)disk.open(input.path,std::ios::binary);
        if(static_cast<bool>(disk.is_open())!=static_cast<bool>(input.contents))return false;
        if(!input.contents)continue;
        char data[16384];
        std::size_t offset=0;
        while(disk) {
            disk.read(data,sizeof(data));
            auto n=static_cast<std::size_t>(disk.gcount());
            if(n>input.contents->size()-offset||input.contents->compare(offset,n,data,n)!=0)return false;
            offset+=n;
        }
        if(disk.bad()||offset!=input.contents->size())return false;
    }
    return true;
}

struct Overlay {
    enum class Kind{closed,editor,deleted};
    Kind kind{Kind::closed};
    std::uint64_t version{};
    std::string contents;
};
struct Project {
    explicit Project(ProjectSettings settings,ArtifactEmitter emitter,std::uint64_t revision,backend::ArtifactKind kind)
        :settings(std::move(settings)),session(emitter),revision(revision),kind(kind){session.open_project(this->settings);}
    ProjectSettings settings;
    CompilationSession session;
    std::map<std::filesystem::path,Overlay> overlays;
    std::uint64_t revision;
    backend::ArtifactKind kind;
    std::string target_name;
    bool pending{true};
    bool cancelled{};
    Clock::time_point deadline{Clock::now()+100ms};
    // Keep only current validation and last successful executable.
    std::optional<CompilationResult> checked;
    std::optional<CompilationResult> last_build;
    std::vector<DocumentSnapshot> watched;
    std::filesystem::path last_good;
    std::uint64_t last_good_revision{};
    std::uint64_t validation_count{};
    std::uint64_t artifact_requests{};
    ~Project(){std::error_code error;if(!last_good.empty())std::filesystem::remove_all(last_good.parent_path(),error);}
};

} // namespace

class Coordinator::Impl {
    ArtifactEmitter emitter;
    std::filesystem::path root;
    std::filesystem::path installed_provider;
    std::map<std::string,std::unique_ptr<Project>> projects;
    std::uint64_t sequence{random_id() & 0x3fffffffffffffffULL};
    bool stopped{};
    core::DiagnosticOptions diagnostic_options;
    std::uint64_t next(){return ++sequence;}
    void dirty(Project& p) {
        p.revision=next();p.pending=true;p.cancelled=false;p.checked.reset();p.last_build.reset();p.deadline=Clock::now()+100ms;
    }
    void poll(Project& p) {
        if(!p.pending&&!current_inputs(p.watched))dirty(p);
    }
    bool check(Project& p) {
        p.pending=true;p.cancelled=false;p.checked.reset();p.last_build.reset();
        ++p.validation_count;
        auto result=p.session.validate(diagnostic_options);
        p.watched=result.inputs;
        if(!current_inputs(p.watched)) {
            dirty(p);return false;
        }
        p.checked=std::move(result);p.pending=false;return true;
    }
    bool build(Project& p) {
        // A no-change build can use the exact last successful revision.
        if(!p.pending && p.checked && p.checked->status==CompilationStatus::success &&
           p.last_good_revision==p.revision && std::filesystem::is_regular_file(p.last_good)) return true;
        if(!emitter&&p.kind!=backend::ArtifactKind::library_interface)throw std::runtime_error("native artifact emitter is unavailable");
        if(p.pending||!p.checked||p.cancelled)
            if(!check(p))return false;
        if(p.checked->status!=CompilationStatus::success)return true;
        auto candidate_dir=root/("artifact-"+std::to_string(random_id())+"-"+std::to_string(p.revision));
        if(!std::filesystem::create_directory(candidate_dir))throw std::runtime_error("cannot allocate build directory");
        // Preserve the actual filename: Windows import libraries encode DLL names.
        auto candidate=candidate_dir/("artifact"+artifact_extension(p.kind));
        if(frontend::library::is_library(p.kind)||p.kind==backend::ArtifactKind::library_interface)candidate=candidate_dir/(p.settings.library_name+artifact_extension(p.kind));
        ++p.artifact_requests;
        auto result=p.session.request_artifact(p.kind,candidate,diagnostic_options);
        const auto remove_candidate=[&]{std::error_code ec;std::filesystem::remove_all(candidate_dir,ec);};
        // Do not publish a result when any observed disk input changed during
        // validation/emission. Compare the build snapshot to the checked one
        // too: a file may have changed between the two separate passes.
        bool same_inputs=result.inputs.size()==p.watched.size();
        if(same_inputs)for(std::size_t i=0;i<result.inputs.size();++i) {
            const auto& a=result.inputs[i];const auto& b=p.watched[i];
            if(a.path!=b.path||a.origin!=b.origin||static_cast<bool>(a.contents)!=static_cast<bool>(b.contents)||
               (a.contents&&*a.contents!=*b.contents)){same_inputs=false;break;}
        }
        if(!same_inputs||!current_inputs(result.inputs)) {
            remove_candidate();p.watched=result.inputs;dirty(p);return false;
        }
        p.last_build=std::move(result);
        if(p.last_build->status==CompilationStatus::success && p.last_build->artifact &&
           std::filesystem::is_regular_file(candidate)) {
            if(!p.last_good.empty()){std::error_code ec;std::filesystem::remove_all(p.last_good.parent_path(),ec);}
            p.last_good=candidate;p.last_good_revision=p.revision;
        }else remove_candidate();
        return true;
    }
    Message describe(std::uint64_t id, Project& p, bool artifact=false) {
        // Poll again before any publication. A dirty state never returns old
        // diagnostics or a runnable artifact, even if a last-good file exists.
        poll(p);
        std::string state=p.cancelled?"cancelled":p.pending?"pending":"ready";
        const CompilationResult* selected=artifact&&p.last_build?&*p.last_build:p.checked?&*p.checked:nullptr;
        int code=p.cancelled?3:p.pending?3:selected?selected->exit_code():2;
        std::ostringstream stats;
        stats << "validation_count=" << p.validation_count
              << " artifact_requests=" << p.artifact_requests << '\n';
        std::string diagnostics,message,output;
        if(!p.pending&&!p.cancelled&&selected) {
            diagnostics=selected->diagnostics;message=selected->message;
            if(diagnostics.size()>max_frame-65536) {
                diagnostics.clear();message="diagnostics exceed daemon response limit";
            }
            stats << "Last completed pass (not work performed by this status request):\n";
            selected->timings.print(stats);
            if(artifact&&code==0&&p.last_good_revision==p.revision)output=path_text(p.last_good);
            if(artifact&&code==0&&output.empty()){code=2;message="no artifact published for this revision";}
        }
        return {id,{std::to_string(code),std::to_string(p.revision),state,
                    std::move(diagnostics),std::move(message),std::move(output),
                    std::to_string(p.last_good_revision),stats.str()}};
    }
    static void size_is(const Message& m,std::size_t n) {
        if(m.fields.size()!=n)throw std::runtime_error("wrong number of daemon request fields");
    }
    static void expect_revision(Project& p,const std::string& value) {
        if(number(value)!=p.revision)throw std::runtime_error("stale project revision; query status and resynchronize");
    }
public:
    Impl(ArtifactEmitter emitter,std::filesystem::path root,std::filesystem::path installed, core::DiagnosticOptions options):emitter(emitter),root(std::move(root)),installed_provider(std::move(installed)),diagnostic_options(options){}
    bool shutdown()const{return stopped;}
    std::unique_ptr<CompilationSession> editor_session(std::string_view target) const {
        const auto& project = *projects.at(std::string(target));
        // Snapshot the coordinator configuration and overlays on its owner thread.
        // The worker never touches the mutable build session or artifact emitter.
        auto session = std::make_unique<CompilationSession>();
        auto settings = project.settings;
        settings.editor_only = true;
        for (const auto& [name, dependency] : projects) {
            if (name == target || (!frontend::library::is_library(dependency->kind) &&
                dependency->kind != backend::ArtifactKind::library_interface)) continue;
            const auto& input = dependency->settings;
            settings.editor_projects.emplace(name, frontend::library::ProjectSource {
                input.entry, input.source_paths, input.sources, input.library_paths, input.provider_paths,
                input.providers, input.frontends, input.defines});
        }
        session->open_project(std::move(settings));
        for (const auto& [path, overlay] : project.overlays) {
            if (overlay.kind == Overlay::Kind::editor) session->update_document(path, overlay.contents);
            if (overlay.kind == Overlay::Kind::deleted) session->remove_document(path);
        }
        return session;
    }
    // Only the coordinator writes sessions and published state. During a
    // compile, new IPC requests wait in the OS accept queue.
    void tick(std::string_view only = {}) {
        for(auto& [name,p]:projects) {
            if(!only.empty()&&name!=only)continue;
            poll(*p);
            if(p->pending&&Clock::now()>=p->deadline) {
                try {
                    if(check(*p)&&(emitter||p->kind==backend::ArtifactKind::library_interface)&&p->checked&&p->checked->status==CompilationStatus::success)build(*p);
                }catch(const std::exception& e) {
                    CompilationResult error;error.message=e.what();p->checked=std::move(error);
                    p->pending=false;
                }
            }
        }
    }
    Message handle(const Message& m) {
        if(m.fields.empty())throw std::runtime_error("empty daemon request");
        const auto& f=m.fields;const auto& command=f[0];
        if(command=="stop"){size_is(m,1);stopped=true;return {m.id,{"0","0","stopped","","","","0",""}};}
        if(command=="status"&&f.size()==1) {
            std::string list;for(const auto& [name,p]:projects)list+=name+" "+std::to_string(p->revision)+"\n";
            return {m.id,{"0","0","running","",list,"","0",""}};
        }
        if(f.size()<2||f[1].empty()||f[1].size()>128||f[1].find_first_of("\r\n\0",0,3)!=std::string::npos)
            throw std::runtime_error("invalid project identifier");
        const auto& id=f[1];
        if(command=="open"||command=="open-target") {
            const std::size_t entry_index=command=="open-target"?3:2;
            if(f.size()<=entry_index||projects.size()>=max_projects||projects.contains(id))
                throw std::runtime_error("open requires a new project id, entry path, and available project slot");
            const auto kind=command=="open-target"?parse_artifact_kind(f[2]):backend::ArtifactKind::executable;
            ProjectSettings settings{.entry=path_field(f[entry_index])};
            bool library_paths=false,providers=false;
            for(std::size_t i=entry_index+1;i<f.size();++i) {
                if(f[i]=="--source"||f[i]=="--include-path"){
                    const bool source=f[i]=="--source";
                    if(++i>=f.size())throw std::runtime_error("missing source or include path");
                    (source?settings.sources:settings.include_paths).push_back(path_field(f[i]));continue;
                }
                if(f[i]=="--frontend"){
                    if(i+2>=f.size())throw std::runtime_error("missing frontend settings");
                    auto extension=f[++i];if(!frontend::valid_foreign_extension(extension)||!settings.frontends.emplace(extension,f[++i]).second)throw std::runtime_error("invalid frontend mapping");continue;
                }
                if(f[i]=="--trusted-frontends"){settings.external_frontends_authorized=true;continue;}
                if(f[i]=="--provider"){
                    if(i+2>=f.size())throw std::runtime_error("missing provider type/path");
                    auto type=f[++i];if(type!="directory"&&type!="vcpkg")throw std::runtime_error("invalid provider type");
                    settings.providers.push_back({type=="directory"?frontend::library::Provider::Kind::directory:frontend::library::Provider::Kind::vcpkg,path_field(f[++i])});continue;
                }
                if(f[i]=="--project-contract"){
                    if(i+2>=f.size())throw std::runtime_error("missing project contract name/path");
                    auto library=f[++i];if(!settings.project_contracts.emplace(library,path_field(f[++i])).second)throw std::runtime_error("duplicate project contract");continue;
                }
                if(f[i]=="--project-library"){
                    if(i+2>=f.size())throw std::runtime_error("missing project library name/path");
                    auto library=f[++i];if(!settings.project_libraries.emplace(library,path_field(f[++i])).second)throw std::runtime_error("duplicate project library");continue;
                }
                if(f[i]=="--target-type"){
                    if(++i>=f.size())throw std::runtime_error("missing target type");
                    settings.defines.insert(f[i]);continue;
                }
                if(f[i]=="--define"){
                    if(++i>=f.size()||!frontend::valid_define(f[i]))throw std::runtime_error("invalid global define");
                    settings.defines.insert(f[i]);continue;
                }
                if(f[i]=="--profile"){
                    if(i+2>=f.size())throw std::runtime_error("missing profile settings");
                    settings.build_variant=f[++i];settings.target.optimization=f[++i];continue;
                }
                if(f[i]=="--native-link"){if(++i>=f.size())throw std::runtime_error("missing native link path");settings.native_links.push_back(path_field(f[i]));continue;}
                if(f[i]=="--foreign-link"||f[i]=="--foreign-runtime") {
                    const bool link=f[i]=="--foreign-link";
                    if(++i>=f.size())throw std::runtime_error("missing foreign artifact path");
                    (link?settings.foreign_link:settings.foreign_runtime)=path_field(f[i]);continue;
                }
                if(f[i]=="--library-paths"){library_paths=true;providers=false;continue;}
                if(f[i]=="--providers"){providers=true;library_paths=false;continue;}
                if(providers)settings.provider_paths.push_back(path_field(f[i]));
                else if(library_paths)settings.library_paths.push_back(path_field(f[i]));
                else settings.source_paths.push_back(path_field(f[i]));
            }
            if(!installed_provider.empty())settings.provider_paths.push_back(installed_provider);
            if(frontend::library::is_library(kind)||kind==backend::ArtifactKind::library_interface) {
                if(!frontend::library::valid_library_name(id))throw std::runtime_error("library target name must be a Cinnabar identifier");
                settings.library_name=id;
            }
            auto p=std::make_unique<Project>(std::move(settings),emitter,next(),kind);
            auto& inserted=*projects.emplace(id,std::move(p)).first->second;
            auto reply=describe(m.id,inserted);reply.fields[0]="0";return reply;
        }
        auto found=projects.find(id);
        if(found==projects.end())throw std::runtime_error("unknown project");
        auto& p=*found->second;
        poll(p);
        if(command=="status"||command=="stats"){size_is(m,2);return describe(m.id,p,p.last_build.has_value());}
        if(command=="artifact"){size_is(m,2);return describe(m.id,p,true);}
        if(command=="check"||command=="build"||command=="run") {
            if(f.size()!=2&&f.size()!=3)throw std::runtime_error("expected project and optional exact revision");
            if(f.size()==3)expect_revision(p,f[2]);
            if(command=="run"&&p.kind!=backend::ArtifactKind::executable)
                throw std::runtime_error("run requires an executable target");
            if(command=="check"){if(p.pending||!p.checked||p.cancelled)check(p);}
            else if(command=="build")build(p);
            // run only selects the current published artifact; it never compiles.
            return describe(m.id,p,command!="check");
        }
        if(f.size()<3)throw std::runtime_error("mutation requires the current project revision");
        expect_revision(p,f[2]);
        if(command=="close"){size_is(m,3);projects.erase(found);return {m.id,{"0","0","closed","","","","0",""}};}
        if(command=="cancel") {
            size_is(m,3);p.pending=false;p.cancelled=true;p.checked.reset();p.last_build.reset();
            // Cancel this queued revision, not future changes. Keep a fresh
            // disk baseline for the next polling observation.
            if(p.watched.empty())p.watched.push_back(DocumentSnapshot{p.settings.entry,DocumentOrigin::missing,{}});
            for(auto& input:p.watched) {
                if(input.origin==DocumentOrigin::editor||input.origin==DocumentOrigin::deleted)continue;
                if(input.origin==DocumentOrigin::directory){
                    try{input.contents=std::make_shared<const std::string>(DocumentStore::directory_listing(input.path));continue;}
                    catch(...){input.contents.reset();continue;}
                }
                auto bytes=read_disk(input.path);
                input.origin=bytes?DocumentOrigin::disk:DocumentOrigin::missing;
                input.contents=bytes?std::make_shared<const std::string>(std::move(*bytes)):nullptr;
            }
            auto reply=describe(m.id,p);reply.fields[0]="0";return reply;
        }
        if(command=="update"||command=="delete"||command=="close-document") {
            size_is(m,command=="update"?6:5);
            auto path=path_field(f[3]);
            auto version=number(f[4]);
            auto old=p.overlays.find(path);
            auto previous=old==p.overlays.end()?0:old->second.version;
            if(previous==std::numeric_limits<std::uint64_t>::max() || version!=previous+1)
                throw std::runtime_error("stale or out-of-order document version");
            if(old==p.overlays.end()&&p.overlays.size()>=max_documents)throw std::runtime_error("too many document identities");
            std::size_t bytes=command=="update"?f[5].size():0;
            for(const auto& [key,overlay]:p.overlays)if(key!=path)bytes+=overlay.contents.size();
            if(bytes>max_editor_bytes)throw std::runtime_error("project editor buffer limit reached");
            Overlay overlay;overlay.version=version;
            if(command=="update"){overlay.kind=Overlay::Kind::editor;overlay.contents=f[5];p.session.update_document(path,overlay.contents);}
            else if(command=="delete"){overlay.kind=Overlay::Kind::deleted;p.session.remove_document(path);}
            else {p.session.close_document(path);}
            p.overlays.insert_or_assign(path,std::move(overlay));dirty(p);
            auto reply=describe(m.id,p);reply.fields[0]="0";return reply;
        }
        if(command=="config") {
            if(f.size()<4)throw std::runtime_error("config requires entry path");
            auto settings=p.settings;settings.entry=path_field(f[3]);settings.source_paths.clear();
            for(std::size_t i=4;i<f.size();++i)settings.source_paths.push_back(path_field(f[i]));
            p.session.open_project(settings);p.settings=std::move(settings);
            for(const auto& [path,overlay]:p.overlays) {
                if(overlay.kind==Overlay::Kind::editor)p.session.update_document(path,overlay.contents);
                if(overlay.kind==Overlay::Kind::deleted)p.session.remove_document(path);
            }
            dirty(p);auto reply=describe(m.id,p);reply.fields[0]="0";return reply;
        }
        throw std::runtime_error("unknown daemon command");
    }
};

Coordinator::Coordinator(ArtifactEmitter emitter, std::filesystem::path artifact_directory,std::filesystem::path installed_provider, core::DiagnosticOptions options)
    :impl(std::make_unique<Impl>(emitter,std::move(artifact_directory),std::move(installed_provider),options)){}
Coordinator::~Coordinator()=default;
bool Coordinator::shutdown()const{return impl->shutdown();}
void Coordinator::tick(std::string_view target){impl->tick(target);}
Message Coordinator::handle(const Message& request){return impl->handle(request);}
std::unique_ptr<CompilationSession> Coordinator::editor_session(std::string_view target) const { return impl->editor_session(target); }

namespace {
int serve(ArtifactEmitter emitter,const std::filesystem::path& installed_provider) {
    Listener listener;
    Coordinator coordinator(emitter,listener.artifact_directory(),installed_provider);
    std::cout<<"Crucible daemon ready (foreground). Stop with 'Crucible daemon stop'.\n"<<std::flush;
    while(!coordinator.shutdown()) {
        // Drain one queued request before running a due check; coalesce edits
        // with the 100 ms debounce. No compiler state is shared with clients.
        try {
            if(auto connection=listener.accept(25ms)) {
                auto request=connection->receive(2s);
                Message reply;
                try{reply=coordinator.handle(request);}catch(const std::exception& e){
                    reply={request.id,{"2","0","error","",e.what(),"","0",""}};
                }
                connection->send(reply,5s);
                connection->await_confirmation(2s);
            }
        } catch(const std::exception& e){std::cerr<<"daemon transport: "<<e.what()<<'\n';}
        if(!coordinator.shutdown())coordinator.tick();
    }
    return 0;
}
Message exchange(std::vector<std::string> fields) {
    auto connection=Connection::connect();
    Message request{random_id(),std::move(fields)};
    connection.send(request,5s);auto reply=connection.receive(180s);
    if(reply.id!=request.id||reply.fields.size()!=8)throw std::runtime_error("invalid daemon response");
    connection.confirm(2s);return reply;
}
int print(const Message& reply,bool detailed=false) {
    const auto& f=reply.fields;
    std::cout<<(f[2]=="ready"?(f[0]=="0"?"Build succeeded":"Build failed"):f[2])<<'\n';
    if(!f[4].empty())std::cout<<f[4]<<'\n';
    if(!f[3].empty())std::cout<<f[3]<<'\n';
    if(detailed&&!f[7].empty())std::cout<<f[7];
    std::cout<<std::flush;
    return static_cast<int>(number(f[0]));
}
int execute(const std::filesystem::path& path
#ifdef _WIN32
            , std::wstring_view arguments = {}
#endif
) {
#ifdef _WIN32
    STARTUPINFOW startup{};startup.cb=sizeof(startup);
    PROCESS_INFORMATION process{};
    auto cmd=L"\""+path.wstring()+L"\"";
    if (!arguments.empty()) { cmd += L" "; cmd += arguments; }
    if(!CreateProcessW(path.c_str(),cmd.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&startup,&process))
        throw std::runtime_error("could not launch requested executable");
    CloseHandle(process.hThread);WaitForSingleObject(process.hProcess,INFINITE);
    DWORD code{};GetExitCodeProcess(process.hProcess,&code);CloseHandle(process.hProcess);
    return static_cast<int>(code);
#else
    pid_t pid{};
    auto str=path.string();char* args[]={str.data(),nullptr};
    if(const int error=posix_spawn(&pid,str.c_str(),nullptr,nullptr,args,environ);error!=0)
        throw std::system_error(error,std::generic_category(),"could not launch requested executable");
    int status{};while(waitpid(pid,&status,0)<0){if(errno!=EINTR)throw std::runtime_error("waitpid failed");}
    return WIFEXITED(status)?WEXITSTATUS(status):128+WTERMSIG(status);
#endif
}

#ifdef _WIN32
void launch_console(const std::filesystem::path& path) {
    std::wstring self(32768,L'\0');
    const auto length=GetModuleFileNameW(nullptr,self.data(),static_cast<DWORD>(self.size()));
    if(!length||length>=self.size())throw std::runtime_error("cannot locate Crucible executable");
    self.resize(length);
    auto command=L"\""+self+L"\" --console-child \""+path.wstring()+L"\"";
    STARTUPINFOW startup{};startup.cb=sizeof(startup);
    PROCESS_INFORMATION process{};
    if(!CreateProcessW(self.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_NEW_CONSOLE,nullptr,nullptr,&startup,&process))
        throw std::runtime_error("could not open application console");
    CloseHandle(process.hThread);CloseHandle(process.hProcess);
}
#endif

struct ShellDirectory {
    std::filesystem::path path;
    ShellDirectory() {
        for(int i=0;i<20;++i) {
            path=std::filesystem::temp_directory_path()/("crucible-shell-"+std::to_string(random_id()));
            if(std::filesystem::create_directory(path)) {
#ifndef _WIN32
                std::filesystem::permissions(path,std::filesystem::perms::owner_all,std::filesystem::perm_options::replace);
#endif
                return;
            }
        }
        throw std::runtime_error("cannot create private shell scratch directory");
    }
    ~ShellDirectory(){std::error_code ec;std::filesystem::remove_all(path,ec);}
};
void publish_artifact(const std::filesystem::path& source,const std::filesystem::path& destination) {
    std::filesystem::create_directories(destination.parent_path());
    auto temp=destination;
    temp+=".tmp-"+std::to_string(random_id());
    try {
        std::filesystem::copy_file(source,temp);
#ifdef _WIN32
        if(!MoveFileExW(temp.c_str(),destination.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("could not publish build output (it may be in use)");
#else
        std::filesystem::rename(temp,destination);
#endif
    }catch(...){std::error_code ec;std::filesystem::remove(temp,ec);throw;}
}
int shell(const std::filesystem::path& file, ArtifactEmitter emitter,const std::filesystem::path& installed_provider, bool language_server=false) {
    auto manifest=read_manifest(file);
    std::string profile=manifest.default_profile, platform=manifest.default_platform;
    bool trusted_frontends=false;
    const auto build_root=[&]{
        auto root=manifest.output_directory/profile;
        return platform=="host" ? root : root/platform;
    };
    const auto safe_output=[&](const std::filesystem::path& path){
        const auto candidate=std::filesystem::weakly_canonical(path);
        const auto root=std::filesystem::weakly_canonical(manifest.output_directory);
        auto it=candidate.begin();
        for(auto part=root.begin();part!=root.end();++part,++it)
            if(it==candidate.end()||*it!=*part)throw std::runtime_error("build output escapes output directory");
        if(it==candidate.end())throw std::runtime_error("build output equals output directory");
        return path;
    };
    ShellDirectory scratch;
    core::DiagnosticOptions options;
#ifdef _WIN32
    DWORD mode{};
    auto output=GetStdHandle(STD_OUTPUT_HANDLE);
    if(GetConsoleMode(output,&mode)&&SetConsoleMode(output,mode|ENABLE_VIRTUAL_TERMINAL_PROCESSING))
        options.color_depth=core::DiagnosticColorDepth::ansi16;
#else
    if(isatty(STDOUT_FILENO))options.color_depth=core::DiagnosticColorDepth::ansi16;
#endif
    if(language_server) options={core::DiagnosticFormat::json};
    Coordinator coordinator(emitter,scratch.path,installed_provider,options);
    std::mutex mutex;
    bool inline_running=false;
    std::ostringstream deferred;
    std::map<std::string,std::string> active; // last announced ready revision
    const auto request=[&](std::vector<std::string> fields){return coordinator.handle({random_id(),std::move(fields)});};
    const auto open=[&](const std::string& name){
        if(!manifest.targets.contains(name))throw std::runtime_error("unknown target: "+name);
        if(active.contains(name))return;
        if(active.size()>=max_projects)throw std::runtime_error("too many active targets; close one first");
        const auto& target=manifest.targets.at(name);
        std::vector<std::string> fields{"open-target",name,artifact_kind_name(target.kind),path_text(target.entry)};
        for(const auto& path:target.source_paths)fields.push_back(path_text(path));
        for(const auto& path:target.sources){fields.push_back("--source");fields.push_back(path_text(path));}
        for(const auto& path:manifest.platforms.at(platform).sources){fields.push_back("--source");fields.push_back(path_text(path));}
        for(const auto& path:target.include_paths){fields.push_back("--include-path");fields.push_back(path_text(path));}
        fields.push_back("--library-paths");
        // Current project outputs are discovered automatically.
        for(const auto& [library,definition]:manifest.targets)if(frontend::library::is_library(definition.kind)||definition.kind==backend::ArtifactKind::library_interface){fields.push_back("--project-library");fields.push_back(library);fields.push_back(path_text(build_root()/library));}
        for(const auto& [library,definition]:manifest.targets)if(definition.kind==backend::ArtifactKind::library_interface&&definition.foreign_link.empty()&&definition.package.empty()&&definition.native_library.empty()){fields.push_back("--project-contract");fields.push_back(library);fields.push_back(path_text(definition.entry));}
        for(const auto& path:target.library_paths)fields.push_back(path_text(path));
        fields.push_back("--providers");
        const auto add_provider=[&](const auto& provider){fields.push_back("--provider");fields.push_back(provider.kind==frontend::library::Provider::Kind::directory?"directory":"vcpkg");fields.push_back(path_text(provider.path));};
        for(const auto& provider:manifest.platforms.at(platform).providers)add_provider(provider);
        for(const auto& provider:manifest.providers)add_provider(provider);
        for(const auto& [extension,compiler]:manifest.frontends){fields.push_back("--frontend");fields.push_back(extension);fields.push_back(compiler);}
        if(trusted_frontends)fields.push_back("--trusted-frontends");
        for(const auto& type:manifest.platforms.at(platform).types){fields.push_back("--target-type");fields.push_back(type);}
        for(const auto& define:manifest.platforms.at(platform).defines){fields.push_back("--define");fields.push_back(define);}
        fields.push_back("--profile");fields.push_back(profile+"/"+platform);fields.push_back(manifest.profiles.at(profile));
        for(const auto& link:target.link_targets){fields.push_back("--native-link");fields.push_back(path_text(build_root()/link/(link+artifact_extension(manifest.targets.at(link).kind))));}
        if(!target.foreign_link.empty()){fields.push_back("--foreign-link");fields.push_back(path_text(target.foreign_link));}
        if(!target.foreign_runtime.empty()){fields.push_back("--foreign-runtime");fields.push_back(path_text(target.foreign_runtime));}
        request(std::move(fields));active.emplace(name,"");
    };
    const auto list=[&](bool executable_only){
        for(const auto& [name,target]:manifest.targets) {
            if(executable_only&&target.kind!=backend::ArtifactKind::executable)continue;
            std::cout<<name<<"  "<<artifact_kind_name(target.kind)<<"  "<<path_text(target.entry)
                <<(name==manifest.default_target?"  [default]":"")<<'\n';
        }
    };
    // Executables are published as complete, immutable directories. Library
    // discovery still uses the legacy flat layout until it can resolve generations.
    std::map<std::filesystem::path,std::filesystem::path> executable_generations;
    const auto publish=[&](const std::string& target,const Message& result)->std::filesystem::path{
        if(result.fields[0]!="0"||result.fields[5].empty())return {};
        auto source=from_utf8(result.fields[5]);
        auto destination=build_root()/target/
            (target+artifact_extension(manifest.targets.at(target).kind));
        if(std::filesystem::weakly_canonical(destination)==manifest.targets.at(target).entry)
            throw std::runtime_error("build output would overwrite the target entry");
        if(manifest.targets.at(target).kind==backend::ArtifactKind::executable) {
            if(auto existing=executable_generations.find(source);existing!=executable_generations.end())
                return existing->second;
            const auto generations=safe_output(destination.parent_path()/".generations");
            std::filesystem::create_directories(generations);
            const auto generation=safe_output(generations/source.parent_path().filename());
            const auto staging=safe_output(generations/(".staging-"+std::to_string(random_id())));
            if(!std::filesystem::create_directory(staging))throw std::runtime_error("cannot allocate product staging directory");
            try {
                for(const auto& entry:std::filesystem::directory_iterator(source.parent_path())) {
                    if(!entry.is_regular_file()||entry.is_symlink())throw std::runtime_error("unexpected product entry");
                    const auto name=entry.path()==source?destination.filename():entry.path().filename();
                    std::filesystem::copy_file(entry.path(),staging/name);
                }
                // Both paths share a parent: no cross-filesystem publication.
                // Never replace an existing generation.
                if(std::filesystem::exists(generation))throw std::runtime_error("product generation already exists");
                std::filesystem::rename(staging,generation);
            }catch(...){std::error_code ec;std::filesystem::remove_all(staging,ec);throw;}
            auto executable=generation/destination.filename();
            executable_generations.emplace(source,executable);
            return executable;
        }
        publish_artifact(source,safe_output(destination));
        std::vector<std::filesystem::path> companions;
        for(const auto& entry:std::filesystem::directory_iterator(source.parent_path()))
            if(entry.is_regular_file()&&entry.path()!=source)companions.push_back(entry.path());
        std::stable_sort(companions.begin(),companions.end(),[](const auto& a,const auto& b){
            return (a.extension()==".cbi")<(b.extension()==".cbi");
        });
        for(const auto& companion:companions)publish_artifact(companion,safe_output(destination.parent_path()/companion.filename()));
        return destination;
    };
    const auto help=[]{
        std::cout<<"list | run list | info | status [target] | stats [target] | check [target] | build [target] | run [--inline] [target]\n"
                   "open <target> | close <target> | cancel [target] | profile [name] | platform [name] | trust frontends | help | exit\n";
    };
    if (!language_server) {
        std::cout<<"Crucible — "<<manifest.name<<" "<<manifest.version<<"\n";
        if(!manifest.description.empty())std::cout<<manifest.description<<"\n";
        std::cout<<"Manifest: "<<path_text(manifest.file)<<"\n";
    }
    const auto library_target=[&](const std::string& name){auto kind=manifest.targets.at(name).kind;return frontend::library::is_library(kind)||kind==backend::ArtifactKind::library_interface;};
    const auto invalidate_foreign=[&](const std::string& name){
        if(!library_target(name))return;
        auto destination=build_root()/name/(name+".cbi");
        if(std::filesystem::weakly_canonical(destination)==manifest.targets.at(name).entry)throw std::runtime_error("interface output would overwrite target entry");
        std::filesystem::remove(safe_output(destination));
    };
    std::vector<std::string> library_order;
    std::string last_graph_error;
    const auto refresh_order=[&]{
        std::map<std::string,std::vector<std::string>> edges;
        frontend::library::Search search;
        for(const auto& [name,target]:manifest.targets)if(library_target(name))search.project_libraries.emplace(name,build_root()/name);
        search.configured_providers=manifest.platforms.at(platform).providers;
        search.configured_providers.insert(search.configured_providers.end(),manifest.providers.begin(),manifest.providers.end());
        if(!installed_provider.empty())search.providers.push_back(installed_provider);
        auto read=[](const std::filesystem::path& path)->std::shared_ptr<const std::string>{auto bytes=read_disk(path);return bytes?std::make_shared<const std::string>(std::move(*bytes)):nullptr;};
        for(const auto& [name,target]:manifest.targets)if(library_target(name)){
            auto& dependencies=edges[name];
            for (const auto& link : target.link_targets) if (library_target(link)) dependencies.push_back(link);
            IdentifierTable identifiers;
            auto defines=frontend::native_defines();
            const auto& extra=manifest.platforms.at(platform).defines;defines.insert(extra.begin(),extra.end());
            const auto& types=manifest.platforms.at(platform).types;defines.insert(types.begin(),types.end());
            search.defines=defines;
            frontend::SourceFileTable files{identifiers,read,manifest.frontends,std::move(defines)};core::Diagnostics diagnostics;
            if(!files.source_exists(target.entry))continue;
            auto entry=files.load(target.entry);
            auto selected_sources=target.sources;
            const auto& platform_sources=manifest.platforms.at(platform).sources;
            selected_sources.insert(selected_sources.end(),platform_sources.begin(),platform_sources.end());
            for(const auto& path:selected_sources){
                if(path.extension()==".cb"&&files.source_exists(path))files.load(path);
                else if(std::filesystem::is_directory(path))for(auto it=std::filesystem::recursive_directory_iterator(path);it!=std::filesystem::recursive_directory_iterator();++it){
                    if(it->is_directory()&&(it->is_symlink()||it->path().filename().string().starts_with('.'))){it.disable_recursion_pending();continue;}
                    if(it->is_regular_file()&&!it->is_symlink()&&it->path().extension()==".cb")files.load(it->path());
                }
            }
            frontend::register_source_closure(files,entry,target.source_paths,diagnostics);
            search.library_paths=target.library_paths;
            frontend::library::discover_sources(search,read,files,entry,target.source_paths,diagnostics);
            for(const auto& library:files.library_dependencies())if(manifest.targets.contains(library)&&library_target(library))dependencies.push_back(library);
        }
        std::vector<std::string> sorted;std::set<std::string> visiting,visited;
        auto visit=[&](auto&& self,const std::string& name)->void {
            if(visited.contains(name))return;
            if(!visiting.insert(name).second){
                const auto& target=manifest.targets.at(name);
                if(target.kind==backend::ArtifactKind::library_interface&&target.foreign_link.empty()&&target.package.empty()&&target.native_library.empty())return;
                throw std::runtime_error("local native library dependency cycle involving "+name);
            }
            for(const auto& dependency:edges.at(name))self(self,dependency);
            visiting.erase(name);visited.insert(name);sorted.push_back(name);
        };
        try{for(const auto& [name,dependencies]:edges)if(manifest.targets.at(name).kind==backend::ArtifactKind::library_interface)visit(visit,name);for(const auto& [name,dependencies]:edges)visit(visit,name);library_order=std::move(sorted);last_graph_error.clear();}
        catch(const std::exception& e){if(last_graph_error!=e.what()){last_graph_error=e.what();std::cerr<<last_graph_error<<'\n';}library_order.clear();}
    };
    const auto start_profile=[&]{
        std::cout<<"Profile: "<<profile<<" | Platform: "<<platform<<" | Output: "<<path_text(build_root())<<std::endl;
        // Local library targets establish their interfaces before consumers.
        for(const auto& [name,target]:manifest.targets)if(library_target(name)) {
            std::cout<<"[startup] Opening "<<name<<std::endl;
            invalidate_foreign(name);open(name);
        }
        std::cout<<"[startup] Resolving library dependencies"<<std::endl;
        refresh_order();
        for(const auto& name:library_order) {
            const auto& target=manifest.targets.at(name);
            if(!emitter&&target.kind!=backend::ArtifactKind::library_interface)continue;
            std::cout<<"[startup] Building "<<name<<std::endl;
            auto result=request({"build",name});
            std::cout<<"[startup] Finished "<<name<<std::endl;
            if(result.fields[0]=="0")publish(name,result);
            else print(result);
            if(result.fields[2]=="ready")active.at(name)=result.fields[1];
        }
        std::cout<<"[startup] Opening default target "<<manifest.default_target<<std::endl;
        open(manifest.default_target);
    };
    if(language_server) {
        using lsp::Json;
        struct EditorDocument { std::string text; int version; };
        using Documents = std::map<std::string, EditorDocument>;
        Documents documents;
        std::map<std::filesystem::path, std::uint64_t> versions;
        std::set<std::string> published;
        std::string selected = manifest.default_target;
        bool shutdown = false;
        bool refresh_supported = false;
        bool visual_studio_tokens = false;
        const auto update = [&](const std::string& uri, const EditorDocument& doc, bool close) {
            const auto path = path_field(lsp::uri_path(uri));
            const auto version = versions[path] + 1;
            for (const auto& [name, unused] : active) {
                auto state = request({"status", name});
                std::vector<std::string> fields {close ? "close-document" : "update", name, state.fields[1],
                                                path_text(path), std::to_string(version)};
                if (!close) fields.push_back(doc.text);
                request(std::move(fields));
            }
            versions[path] = version;
        };
        struct Analysis {
            std::unique_ptr<CompilationSession> session;
            Documents documents;
            std::uint64_t revision{};
            bool refresh{};
            bool push_tokens{};
        };
        struct EditorRequest { Json id; std::string uri; std::optional<Json> range; std::string method; Json position; };
        std::map<std::string, frontend::LexicalCache> lexical_cache;
        frontend::SourceFileTable::LexicalCaches compiler_lexical_cache;
        std::mutex analysis_mutex;
        std::condition_variable analysis_ready;
        std::optional<Analysis> pending;
        std::optional<CompilationResult> cached;
        std::optional<Analysis> current;
        std::vector<EditorRequest> editor_requests;
        std::stop_source cancellation;
        std::uint64_t generation = 0;
        bool stopping = false;
        const auto error_reply = [](const Json& id, int code, const std::string& message) {
            lsp::send({ {"jsonrpc", "2.0"}, {"id", id}, {"error", { {"code", code}, {"message", message} }} });
        };
        const auto respond_editor_request = [&](const EditorRequest& token, const Analysis& analysis, const CompilationResult& result) {
            const auto path = path_field(lsp::uri_path(token.uri));
            std::string text;
            if (auto doc = analysis.documents.find(token.uri); doc != analysis.documents.end()) text = doc->second.text;
            else {
                for (const auto& input : result.inputs)
                    if (input.path == path && input.contents) { text = *input.contents; break; }
            }
            if (token.method == "textDocument/definition" || token.method == "textDocument/typeDefinition") {
                Json location = nullptr;
                if (auto it = result.navigation.find(path); it != result.navigation.end()) {
                    const auto offset = lsp::byte_offset(text, token.position);
                    const CompilationResult::Navigation* entry = nullptr;
                    for (const auto& candidate : it->second) {
                        if (offset >= candidate.offset && offset < candidate.offset + candidate.length) {
                            entry = &candidate;
                            break;
                        }
                        // Editors may send the caret at the end of a word.
                        // A token actually under the caret always takes precedence.
                        if (candidate.length && offset == candidate.offset + candidate.length) entry = &candidate;
                    }
                    if (entry) {
                        const auto& target = token.method == "textDocument/typeDefinition" ||
                            (!entry->definition && entry->allow_type_fallback) ? entry->type_definition : entry->definition;
                        if (target) for (const auto& input : result.inputs) {
                            if (input.path != target->path || !input.contents || input.origin == DocumentOrigin::directory) continue;
                            const auto& contents = *input.contents;
                            if (target->offset > contents.size() || target->length > contents.size() - target->offset) break;
                            location = {{"uri", lsp::file_uri(path_text(target->path))},
                                {"range", {{"start", lsp::position(contents, target->offset)},
                                           {"end", lsp::position(contents, target->offset + target->length)}}}};
                            break;
                        }
                    }
                }
                lsp::send({{"jsonrpc", "2.0"}, {"id", token.id}, {"result", std::move(location)}});
                return;
            }
            std::span<const core::SemanticHighlight> marks;
            if (auto it = result.semantic.find(path); it != result.semantic.end()) marks = it->second;
            lsp::send({ {"jsonrpc", "2.0"}, {"id", token.id}, {"result", lsp::semantic_tokens(text, marks, token.range, &lexical_cache[token.uri])} });
        };
        const auto push_semantic = [&](const Analysis& analysis, const CompilationResult& result) {
            for (auto it = lexical_cache.begin(); it != lexical_cache.end();) {
                if (!analysis.documents.contains(it->first)) it = lexical_cache.erase(it);
                else ++it;
            }
            if (!analysis.push_tokens) return;
            const auto legend = lsp::semantic_legend().at("tokenTypes");
            for (const auto& [uri, doc] : analysis.documents) {
                const auto path = path_field(lsp::uri_path(uri));
                std::span<const core::SemanticHighlight> marks;
                if (auto it = result.semantic.find(path); it != result.semantic.end()) marks = it->second;
                lsp::notify("cinnabar/semanticTokens", {
                    {"uri", uri}, {"version", doc.version}, {"revision", analysis.revision}, {"fingerprint", lsp::semantic_fingerprint(doc.text)},
                    {"legend", legend}, {"complete", result.status == CompilationStatus::success}, {"data", lsp::semantic_tokens(doc.text, marks, {}, &lexical_cache[uri]).at("data")} });
            }
        };
        std::string last_analysis_log;
        const auto publish_diagnostics = [&](const Analysis& analysis, const CompilationResult& result) {
            std::map<std::string, Json> grouped;
            if (!result.diagnostics.empty()) {
                const auto parsed_diagnostics = Json::parse(result.diagnostics);
                for (const auto& diagnostic : parsed_diagnostics.at("diagnostics")) {
                    if (!diagnostic.contains("location")) continue;
                    const auto& location = diagnostic.at("location");
                    auto path = path_field(location.at("path").get<std::string>());
                    auto uri = lsp::file_uri(path_text(path));
                    std::string_view text;
                    for (const auto& input : result.inputs)
                        if (input.path == path && input.contents) { text = *input.contents; break; }
                    auto severity = diagnostic.value("severity", "error");
                    if (!grouped.contains(uri)) grouped[uri] = Json::array();
                    grouped[uri].push_back({ {"range", { {"start", lsp::position(text, location.at("start_byte").get<std::size_t>())},
                                                         {"end", lsp::position(text, location.at("end_byte").get<std::size_t>())} }},
                                             {"severity", severity == "error" ? 1 : severity == "warning" ? 2 : 3},
                                             {"source", "Crucible"}, {"code", diagnostic.at("code")}, {"message", diagnostic.at("message")} });
                }
            }
            for (const auto& uri : published) if (!grouped.contains(uri)) grouped[uri] = Json::array();
            published.clear();
            for (const auto& [uri, items] : grouped) {
                Json params = { {"uri", uri}, {"diagnostics", items} };
                if (analysis.documents.contains(uri)) params["version"] = analysis.documents.at(uri).version;
                lsp::notify("textDocument/publishDiagnostics", params);
                if (!items.empty()) published.insert(uri);
            }
        };
        const auto schedule = [&] {
            std::lock_guard lock(analysis_mutex);
            cancellation.request_stop();
            auto session = coordinator.editor_session(selected);
            for (const auto& token : editor_requests) error_reply(token.id, -32801, "Document content changed");
            editor_requests.clear();
            cached.reset();
            pending = Analysis {std::move(session), documents, ++generation, refresh_supported, visual_studio_tokens};
            analysis_ready.notify_one();
        };
        // One compiler worker per LSP host. Parse/semantic storage belongs to its
        // snapshot session; the protocol reader remains responsive during a pass.
        std::jthread worker([&](std::stop_token stop) {
            std::unique_lock lock(analysis_mutex);
            while (!stop.stop_requested() && !stopping) {
                if (!pending) {
                    analysis_ready.wait_for(lock, 250ms, [&] { return stopping || pending.has_value() ||
                        (cached.has_value() && !editor_requests.empty()); });
                    if (stopping || stop.stop_requested()) break;
                    if (!pending && current && cached) {
                        auto inputs = cached->inputs;
                        const auto observed = generation;
                        lock.unlock();
                        const bool unchanged = current_inputs(inputs);
                        lock.lock();
                        if (stopping || stop.stop_requested()) break;
                        if (generation != observed) continue;
                        if (!unchanged) {
                            pending = std::move(current);
                            pending->revision = ++generation;
                            cached.reset();
                        } else {
                            for (const auto& item : editor_requests) {
                                try { respond_editor_request(item, *current, *cached); }
                                catch (const std::exception& e) { error_reply(item.id, -32603, e.what()); }
                            }
                            editor_requests.clear();
                        }
                    }
                }
                if (!pending) continue;
                // Coalesce bursts of edits without building a queue of obsolete passes.
                const auto revision = pending->revision;
                if (analysis_ready.wait_for(lock, 75ms, [&] { return stopping || pending->revision != revision; })) continue;
                Analysis job = std::move(*pending);
                pending.reset();
                cancellation = std::stop_source {};
                auto token = cancellation.get_token();
                lock.unlock();
                CompilationResult result;
                try {
                    if (compiler_lexical_cache.size() > 128) compiler_lexical_cache.clear();
                    result = job.session->compile(CompileRequest {.diagnostics = options, .cancellation = token,
                                                                  .validate_intermediate = true, .semantic_highlighting = true,
                                                                  .lexical_caches = &compiler_lexical_cache});
                } catch (const std::exception& e) { result.message = e.what(); }
                const bool inputs_current = current_inputs(result.inputs);
                lock.lock();
                if (stopping || stop.stop_requested()) break;
                if (job.revision != generation || token.stop_requested()) continue;
                if (!inputs_current) { pending = std::move(job); continue; }
                current = std::move(job);
                cached = std::move(result);
                try {
                    push_semantic(*current, *cached);
                    publish_diagnostics(*current, *cached);
                    const auto log = cached->message + (cached->diagnostics.empty() ? "" : "\n" + cached->diagnostics);
                    if (current->push_tokens && log != last_analysis_log) {
                        lsp::notify("cinnabar/log", {{"message", log.empty() ? "Analysis completed without diagnostics." : cached->message}, {"diagnostics", cached->diagnostics}});
                        last_analysis_log = log;
                    }
                    if (!cached->message.empty())
                        lsp::notify("window/logMessage", { {"type", 2}, {"message", cached->message} });
                } catch (const std::exception& e) {
                    lsp::notify("window/logMessage", { {"type", 1}, {"message", e.what()} });
                }
                for (const auto& item : editor_requests) {
                    try { respond_editor_request(item, *current, *cached); }
                    catch (const std::exception& e) { error_reply(item.id, -32603, e.what()); }
                }
                editor_requests.clear();
                if (current->refresh)
                    lsp::send({ {"jsonrpc", "2.0"}, {"id", "semantic-refresh-" + std::to_string(generation)},
                                {"method", "workspace/semanticTokens/refresh"} });
            }
        });
        // Join before captured state is destroyed, including exceptional exits.
        struct WorkerGuard {
            std::jthread& worker;
            std::mutex& mutex;
            std::condition_variable& ready;
            std::stop_source& cancellation;
            bool& stopping;
            ~WorkerGuard() {
                { std::lock_guard lock(mutex); stopping = true; cancellation.request_stop(); }
                ready.notify_all();
                worker.request_stop();
                worker.join();
            }
        } guard {worker, analysis_mutex, analysis_ready, cancellation, stopping};
        auto manifest_snapshot = read_disk(manifest.file, 1024 * 1024 + 1);
        std::string configuration_error;
        const auto configurations = [&] {
            Json result = {{"targets", Json::array()}, {"profiles", Json::array()}, {"platforms", Json::array()},
                           {"target", selected}, {"profile", profile}, {"platform", platform}, {"error", configuration_error}};
            for (const auto& [name, target] : manifest.targets) result["targets"].push_back(name);
            for (const auto& [name, value] : manifest.profiles) result["profiles"].push_back(name);
            for (const auto& [name, value] : manifest.platforms) result["platforms"].push_back(name);
            return result;
        };
        const auto reload_configuration = [&](Manifest candidate, std::string next_target, std::string next_profile, std::string next_platform) {
            select_platform(candidate, next_platform);
            // Do not discard overlays or change the current variant until the
            // candidate manifest and selections have been validated.
            if (!candidate.targets.contains(next_target) || !candidate.profiles.contains(next_profile))
                throw std::runtime_error("unknown configuration");
            for (const auto& [name, unused] : active) {
                auto state = request({"status", name}); request({"close", name, state.fields[1]});
            }
            active.clear(); versions.clear(); manifest = std::move(candidate);
            selected = std::move(next_target); profile = std::move(next_profile); platform = std::move(next_platform);
            for (const auto& [name, target] : manifest.targets) if (library_target(name)) open(name);
            open(selected);
            for (const auto& [uri, entry] : documents) update(uri, entry, false);
            configuration_error.clear();
            schedule();
            lsp::notify("cinnabar/configurationsChanged", configurations());
        };
        const auto reload_if_changed = [&] {
            try {
                auto bytes = read_disk(manifest.file, 1024 * 1024 + 1);
                if (bytes == manifest_snapshot && configuration_error.empty()) return false;
                manifest_snapshot = std::move(bytes);
                auto candidate = read_manifest(file);
                auto target = candidate.targets.contains(selected) ? selected : candidate.default_target;
                auto next_profile = candidate.profiles.contains(profile) ? profile : candidate.default_profile;
                auto next_platform = candidate.platforms.contains(platform) ? platform : candidate.default_platform;
                reload_configuration(std::move(candidate), target, next_profile, next_platform);
            } catch (const std::exception& e) {
                configuration_error = e.what();
                lsp::notify("cinnabar/configurationsChanged", configurations());
                lsp::notify("window/logMessage", {{"type", 1}, {"message", configuration_error}});
            }
            return true;
        };
        while(auto message = lsp::receive()) {
            if (!message->contains("method")) continue; // Responses to server refresh requests.
            const auto method = message->value("method", "");
            const auto params = message->value("params", Json::object());
            Json result = nullptr;
            try {
                if(method == "exit") return shutdown ? 0 : 1;
                if(method == "initialize") {
                    for (const auto& [name, target] : manifest.targets)
                        if (library_target(name)) open(name);
                    open(selected);
                    const auto initialization = params.value("initializationOptions", Json{});
                    visual_studio_tokens = initialization.is_object() && initialization.value("cinnabarVisualStudio", false);
                    auto capabilities = params.value("capabilities", Json::object());
                    refresh_supported = capabilities.value("workspace", Json::object())
                        .value("semanticTokens", Json::object()).value("refreshSupport", false);
                    result = {{"capabilities", {{"textDocumentSync", {{"openClose", true}, {"change", 2}, {"save", true}}}, {"positionEncoding", "utf-16"}, {"definitionProvider", true}, {"typeDefinitionProvider", true}, {"semanticTokensProvider", {{"legend", lsp::semantic_legend()}, {"full", true}, {"range", true}}}, {"experimental", {{"cinnabarBuild", true}, {"cinnabarConfigurations", true}}}}}, {"serverInfo", {{"name", "Crucible"}}}};
                    if (visual_studio_tokens) {
                        result["capabilities"].erase("semanticTokensProvider");
                        refresh_supported = false;
                    }
                } else if(method == "shutdown") {
                    shutdown = true;
                    { std::lock_guard lock(analysis_mutex);
                      stopping = true; cancellation.request_stop();
                      for (const auto& item : editor_requests) error_reply(item.id, -32800, "Server shutting down");
                      editor_requests.clear(); }
                    analysis_ready.notify_all();
                }
                else if (shutdown) { if (message->contains("id")) error_reply(message->at("id"), -32600, "Server has shut down"); continue; }
                else if(method == "initialized") schedule();
                else if(method == "textDocument/didOpen" || method == "textDocument/didChange") {
                    const auto& doc = params.at("textDocument");
                    auto uri = lsp::file_uri(path_text(path_field(lsp::uri_path(doc.at("uri").get<std::string>()))));
                    auto version = doc.at("version").get<int>();
                    if(method == "textDocument/didChange" && documents.contains(uri) && version <= documents.at(uri).version) continue;
                    std::string text;
                    if (method == "textDocument/didOpen") text = doc.at("text").get<std::string>();
                    else {
                        if (!documents.contains(uri)) throw std::runtime_error("change for an unopened document");
                        text = documents.at(uri).text;
                        lsp::apply_changes(text, params.at("contentChanges"));
                    }
                    EditorDocument entry {std::move(text), version};
                    update(uri, entry, false);
                    documents.insert_or_assign(uri, std::move(entry));
                    schedule();
                } else if(method == "textDocument/didClose") {
                    auto uri = lsp::file_uri(path_text(path_field(lsp::uri_path(params.at("textDocument").at("uri").get<std::string>()))));
                    if (documents.contains(uri)) { update(uri, documents.at(uri), true); documents.erase(uri); schedule(); }
                    if (visual_studio_tokens) lsp::notify("cinnabar/semanticTokens", {{"uri", uri}, {"closed", true}});
                } else if (method == "textDocument/semanticTokens/full" || method == "textDocument/semanticTokens/range" || method == "textDocument/definition" || method == "textDocument/typeDefinition") {
                    auto uri = lsp::file_uri(path_text(path_field(lsp::uri_path(params.at("textDocument").at("uri").get<std::string>()))));
                    EditorRequest item {message->at("id"), std::move(uri), {}, method, params.value("position", Json{})};
                    if (method == "textDocument/semanticTokens/range") item.range = params.at("range");
                    std::lock_guard lock(analysis_mutex);
                    if (editor_requests.size() >= 256)
                        error_reply(item.id, -32603, "Too many pending editor requests");
                    else {
                        editor_requests.push_back(std::move(item));
                        analysis_ready.notify_one();
                    }
                    continue;
                } else if (method == "workspace/didChangeWatchedFiles" || method == "textDocument/didSave") {
                    if (!reload_if_changed() && configuration_error.empty()) schedule();
                } else if(method == "cinnabar/configurations") {
                    reload_if_changed();
                    result = configurations();
                } else if(method == "cinnabar/configure") {
                    reload_if_changed();
                    if (!configuration_error.empty()) throw std::runtime_error(configuration_error);
                    auto next_target = params.value("target", selected), next_profile = params.value("profile", profile), next_platform = params.value("platform", platform);
                    reload_configuration(read_manifest(file), next_target, next_profile, next_platform);
                    result = configurations();
                } else if(method == "cinnabar/build") {
                    reload_if_changed();
                    if (!configuration_error.empty()) throw std::runtime_error(configuration_error);
                    // Build local library targets in dependency order before the selected target.
                    // The coordinator owns all editor overlays; no second compiler process is needed.
                    refresh_order();
                    if (!last_graph_error.empty()) throw std::runtime_error(last_graph_error);
                    for (const auto& name : library_order) {
                        if (name == selected) continue;
                        auto dependency = request({"build", name});
                        if (dependency.fields[0] != "0")
                            throw std::runtime_error("Library " + name + " build failed: " + dependency.fields[4] + "\n" + dependency.fields[3]);
                        publish(name, dependency);
                    }
                    auto state = request({"build", selected});
                    auto output = publish(selected, state);
                    result = {{"success", state.fields[0] == "0"}, {"executable", path_text(output)},
                              {"runnable", manifest.targets.at(selected).kind == backend::ArtifactKind::executable},
                              {"workingDirectory", path_text(manifest.file.parent_path())},
                              {"message", state.fields[4]}, {"diagnostics", state.fields[3]}};
                    lsp::notify("window/logMessage", {{"type", state.fields[0] == "0" ? 3 : 1}, {"message", state.fields[4]}});
                    schedule();
                } else if(method == "$/cancelRequest") {
                    std::lock_guard lock(analysis_mutex);
                    auto id = params.at("id");
                    for (auto it = editor_requests.begin(); it != editor_requests.end(); ++it) {
                        if (it->id == id) { error_reply(id, -32800, "Request cancelled"); editor_requests.erase(it); break; }
                    }
                    continue;
                }
                else {
                    if(message->contains("id")) lsp::send({{"jsonrpc", "2.0"}, {"id", message->at("id")}, {"error", {{"code", -32601}, {"message", "Method not supported"}}}});
                    continue;
                }
                if(message->contains("id")) lsp::send({{"jsonrpc", "2.0"}, {"id", message->at("id")}, {"result", result}});
            } catch(const std::exception& e) {
                if(message->contains("id")) lsp::send({{"jsonrpc", "2.0"}, {"id", message->at("id")}, {"error", {{"code", -32603}, {"message", e.what()}}}});
                else lsp::notify("window/logMessage", {{"type", 1}, {"message", e.what()}});
            }
        }
        return shutdown ? 0 : 1;
    }
    help();start_profile();
    // Interactive CLI is a local host of the same coordinator used by IPC.
    // The background worker and command reader serialize all state changes.
    std::jthread background([&](std::stop_token stop){
        while(!stop.stop_requested()) {
            {
                std::lock_guard lock(mutex);
                try {
                    bool graph_dirty=false;
                    for(const auto& [name,announced]:active)if(library_target(name)) {
                        auto state=request({"status",name});
                        if(state.fields[2]!="ready"||state.fields[0]!="0")invalidate_foreign(name);
                        if(state.fields[2]=="pending")graph_dirty=true;
                    }
                    if(graph_dirty)refresh_order();
                    auto order=library_order;for(const auto& [name,announced]:active)if(!library_target(name))order.push_back(name);
                    for(const auto& name:order) {
                        if(!active.contains(name))continue;
                        auto& announced=active.at(name);
                        coordinator.tick(name);
                        auto state=request({"status",name});
                        if(state.fields[2]=="ready"&&state.fields[1]!=announced) {
                            if(state.fields[0]=="0"&&!state.fields[5].empty())publish(name,state);
                            announced=state.fields[1];
                            auto& out=inline_running?static_cast<std::ostream&>(deferred):std::cout;
                            out<<"\n["<<name<<"] "
                               <<(state.fields[0]=="0"?(state.fields[5].empty()?"Check succeeded":"Build succeeded"):"Build failed")<<"\n";
                            if(!state.fields[4].empty())out<<state.fields[4]<<'\n';
                            if(!state.fields[3].empty())out<<state.fields[3]<<'\n';
                            if(!inline_running)out<<"crucible> "<<std::flush;
                        }
                    }
                }catch(const std::exception& e){(inline_running?static_cast<std::ostream&>(deferred):std::cerr)<<"\nbackground validation: "<<e.what()<<'\n';}
            }
            std::this_thread::sleep_for(50ms);
        }
    });
    for(;;) {
        {std::lock_guard lock(mutex);std::cout<<"crucible> "<<std::flush;}
        std::string line;if(!std::getline(std::cin,line))break;
        std::istringstream input(line);
        std::string command,target,extra;input>>command>>target>>extra;
        if(command.empty())continue;
        if(command=="exit"||command=="quit")break;
        std::filesystem::path run_path;
        bool inline_run=false;
        if(command=="run"&&target=="--inline"){inline_run=true;target=extra;extra.clear();}
#ifndef _WIN32
        inline_run=true;
#endif
        {
            std::lock_guard lock(mutex);
            try {
                if(!extra.empty())throw std::runtime_error("expected a command and optional target name");
                if(command=="help"){help();continue;}
                if(command=="profile") {
                    if(target.empty()||target=="list"){for(const auto& [name,opt]:manifest.profiles)std::cout<<name<<" "<<opt<<(name==profile?" [active]":"")<<'\n';continue;}
                    if(!manifest.profiles.contains(target))throw std::runtime_error("unknown profile: "+target);
                    if(target==profile)continue;
                    for(const auto& [name,announced]:active){auto state=request({"status",name});request({"close",name,state.fields[1]});}
                    active.clear();profile=target;start_profile();continue;
                }
                if(command=="trust"&&target=="frontends") {
                    if(trusted_frontends)continue;
                    if(manifest.frontends.empty()){std::cout<<"No external frontends configured\n";continue;}
                    for(const auto& [extension,compiler]:manifest.frontends)std::cout<<"Authorizing "<<extension<<" -> "<<compiler<<" for this session\n";
                    for(const auto& [name,announced]:active){auto state=request({"status",name});request({"close",name,state.fields[1]});}
                    active.clear();trusted_frontends=true;start_profile();continue;
                }
                if(command=="platform") {
                    if(target.empty()||target=="list"){for(const auto& [name,settings]:manifest.platforms)std::cout<<name<<" "<<settings.triple<<(name==platform?" [active]":"")<<'\n';continue;}
                    if(target==platform)continue;
                    // Validate and resolve the new platform before closing current sessions.
                    auto candidate=manifest;select_platform(candidate,target);
                    for(const auto& [name,announced]:active){auto state=request({"status",name});request({"close",name,state.fields[1]});}
                    active.clear();manifest=std::move(candidate);platform=target;start_profile();continue;
                }
                if(command=="info"){std::cout<<manifest.name<<" "<<manifest.version<<"\n"<<manifest.description<<"\n";continue;}
                if(command=="list"||((command=="run"||command=="build"||command=="check")&&target=="list")) {
                    list(command=="run");continue;
                }
                if(target.empty())target=manifest.default_target;
                if(command=="open"){open(target);continue;}
                if(command=="close"||command=="cancel") {
                    if(manifest.targets.contains(target)&&library_target(target))
                        throw std::runtime_error("library targets remain active for the current profile");
                    if(!active.contains(target))throw std::runtime_error("target is not active");
                    auto status=request({"status",target});
                    auto result=request({command,target,status.fields[1]});
                    print(result);
                    if(command=="close")active.erase(target);
                    continue;
                }
                if(command!="status"&&command!="stats"&&command!="check"&&command!="build"&&command!="run")
                    throw std::runtime_error("unknown command; type help");
                open(target);
                for(const auto& [name,announced]:active)if(library_target(name)) {
                    auto state=request({"status",name});
                    if(state.fields[2]!="ready"||state.fields[0]!="0")invalidate_foreign(name);
                }
                auto result=request({command,target});
                if(command!="run"||result.fields[0]!="0")print(result,command=="stats");
                if(command=="build"||command=="run") {
                    auto published=publish(target,result);
                    if(result.fields[2]=="ready")active.at(target)=result.fields[1];
                    if(command=="run")run_path=std::move(published);
                }
            }catch(const std::exception& e){std::cerr<<"Crucible: "<<e.what()<<'\n';}
        }
        if(!run_path.empty()) {
#ifdef _WIN32
            if(!inline_run){
                try{launch_console(run_path);}
                catch(const std::exception& e){std::lock_guard lock(mutex);std::cerr<<e.what()<<'\n';}
                continue;
            }
#endif
            {std::lock_guard lock(mutex);inline_running=true;std::cout<<"\n--- Running "<<target<<" ---\n"<<std::flush;}
            try{auto code=execute(run_path);std::lock_guard lock(mutex);std::cout<<"\n\n----------------------------------------\n[crucible] Process exited with code "<<code<<"\n\n";}
            catch(const std::exception& e){std::lock_guard lock(mutex);std::cerr<<"\n[crucible] "<<e.what()<<'\n';}
            {std::lock_guard lock(mutex);inline_running=false;std::cout<<deferred.str();deferred.str("");deferred.clear();}
        }
    }
    background.request_stop();background.join();
    return 0;
}

}
int dispatch(int argc,char** argv,ArtifactEmitter emitter) {
#ifdef _WIN32
    if(argc>=3&&std::string_view(argv[1])=="--console-child") {
        // Recover the Unicode argument without relying on the narrow CRT argv.
        int count{};
        auto args=CommandLineToArgvW(GetCommandLineW(),&count);
        if (!args || count < 3) { if (args) LocalFree(args); return 2; }
        std::filesystem::path path(args[2]);
        // Round-trip each parsed argument, escaping quotes and trailing backslashes.
        std::wstring arguments;
        for (int i = 3; i < count; ++i) {
            if (!arguments.empty()) arguments += L' ';
            arguments += L'"';
            usize slashes = 0;
            for (const wchar_t* c = args[i]; *c; ++c) {
                if (*c == L'\\') { ++slashes; continue; }
                arguments.append(*c == L'"' ? 2 * slashes + 1 : slashes, L'\\');
                slashes = 0; arguments += *c;
            }
            arguments.append(2 * slashes, L'\\'); arguments += L'"';
        }
        LocalFree(args);
        int code=2;
        try{code=execute(path, arguments);}catch(const std::exception& e){std::cerr<<e.what()<<'\n';}
        std::cout<<"\n\n----------------------------------------\n[crucible] Process exited with code "<<code
                 <<"\nPress any key to close this window . . ."<<std::flush;
        _getch();return code;
    }
#endif
    const bool language_server = argc >= 2 && std::string_view(argv[1]) == "--lsp";
    if(!language_server && (argc>2 || (argc==2 && (argv[1][0]=='-' || (from_utf8(argv[1]).extension()!=".yaml" && from_utf8(argv[1]).extension()!=".yml"))))) {
        std::cerr<<"Usage: crucible [cinnabar.yaml]\n";
        return 2;
    }
    auto installed=std::filesystem::absolute(from_utf8(argv[0])).parent_path()/"libraries";
#ifdef _WIN32
    std::wstring executable(32768,L'\0');
    DWORD length=GetModuleFileNameW(nullptr,executable.data(),static_cast<DWORD>(executable.size()));
    if(length&&length<executable.size()){executable.resize(length);installed=std::filesystem::path(executable).parent_path()/"libraries";}
#elif defined(__linux__)
    std::error_code ec;
    auto executable=std::filesystem::read_symlink("/proc/self/exe",ec);
    if(!ec)installed=executable.parent_path()/"libraries";
#endif
    if(language_server) {
        if(argc>3) return 2;
#ifdef _WIN32
        _setmode(_fileno(stdin), _O_BINARY);
        _setmode(_fileno(stdout), _O_BINARY);
#endif
        try {
            auto manifest_path = std::filesystem::current_path() / "cinnabar.yaml";
            if (argc == 3) {
#ifdef _WIN32
                int count{};
                auto args = CommandLineToArgvW(GetCommandLineW(), &count);
                if (!args || count != 3) { if (args) LocalFree(args); return 2; }
                manifest_path = args[2]; LocalFree(args);
#else
                manifest_path = from_utf8(argv[2]);
#endif
            }
            return shell(manifest_path, emitter, installed, true);
        }
        catch(const std::exception& e) { std::cerr << e.what() << '\n'; return 2; }
    }
    try{return shell(argc==2?from_utf8(argv[1]):std::filesystem::current_path()/"cinnabar.yaml",emitter,installed);}
    catch(const std::exception& e){std::cerr<<"Crucible manifest: "<<e.what()<<'\n';return 2;}
}
}
