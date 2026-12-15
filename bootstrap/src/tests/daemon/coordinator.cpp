#include "driver/daemon/coordinator.hpp"
#include "driver/daemon/manifest.hpp"
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <fstream>
#include <random>
#include <thread>

namespace {
using namespace driver::daemon;
using namespace std::chrono_literals;
struct Fixture {
    std::filesystem::path root;
    Fixture(){
        std::random_device random;
        for(int i=0;i<20;++i){
            root=std::filesystem::temp_directory_path()/("catalyst-coordinator-"+std::to_string(random()));
            if(std::filesystem::create_directory(root))return;
        }
        throw std::runtime_error("cannot create fixture");
    }
    ~Fixture(){std::error_code ec;std::filesystem::remove_all(root,ec);}
    std::string path(std::string_view name) const {
        auto value=(root/name).u8string();return {reinterpret_cast<const char*>(value.data()),value.size()};
    }
    void write(std::string_view name,std::string_view data)const {
        std::ofstream out(root/name,std::ios::binary);out<<data;if(!out)throw std::runtime_error("cannot write fixture");
    }
};
Message request(Coordinator& coordinator,std::initializer_list<std::string> fields) {
    // Real encode/decode path is exercised on every coordinator request.
    auto response=coordinator.handle(decode(encode({42,fields})));
    auto decoded=decode(encode(response));
    REQUIRE(decoded.id==42);
    REQUIRE(decoded.fields.size()==8);
    return decoded;
}
void settle(Coordinator& coordinator){coordinator.tick();std::this_thread::sleep_for(125ms);coordinator.tick();}
bool rejected(Coordinator& coordinator,std::initializer_list<std::string> fields) {
    try{request(coordinator,fields);return false;}catch(const std::runtime_error&){return true;}
}
constexpr auto good="fn main() -> i32 { return 0; }";
constexpr auto bad="fn main() -> i32 { return 0 }";
std::size_t test_emissions{};
std::filesystem::path modify_during_emission;
core::Result<void> observer(const intermediate::Program& program,const std::filesystem::path& output,
                            backend::ArtifactKind,const IdentifierTable&,backend::CompilationTimings&) {
    // Test only: observes real intermediate lowering and writes a marker,
    // NEVER treated as a native executable or run by the tests.
    REQUIRE(!program.functions.empty());
    ++test_emissions;
    std::ofstream out(output);out<<"test marker";out.close();
    if(!modify_during_emission.empty()) {
        std::ofstream source(modify_during_emission);source<<bad;source.close();
        modify_during_emission.clear();
    }
    return {};
}
}

TEST_CASE("Daemon protocol rejects malformed and oversized messages") {
    Message binary{999,{"update",std::string("abc\0\xff",5)}};
    auto recovered=decode(encode(binary));
    REQUIRE(recovered.id==binary.id);
    REQUIRE(recovered.fields==binary.fields);
    auto malformed=encode(binary);malformed.pop_back();
    bool rejected_truncated=false;
    try{(void)decode(malformed);}catch(const std::runtime_error&){rejected_truncated=true;}
    REQUIRE(rejected_truncated);
    auto wrong_version=encode(binary);wrong_version[0]=2;
    bool rejected_version=false;
    try{(void)decode(wrong_version);}catch(const std::runtime_error&){rejected_version=true;}
    REQUIRE(rejected_version);
    bool rejected_large=false;
    try{(void)encode({1,{std::string(max_frame,'x')}});}catch(const std::runtime_error&){rejected_large=true;}
    REQUIRE(rejected_large);
}

TEST_CASE("Daemon coordinator publishes background revisions and rejects stale edits") {
    Fixture fixture;fixture.write("main.cb",good);
    Coordinator coordinator(nullptr,fixture.root);
    auto open=request(coordinator,{"open","p",fixture.path("main.cb")});
    REQUIRE(open.fields[2]=="pending");
    settle(coordinator);
    auto initial=request(coordinator,{"status","p"});
    REQUIRE(initial.fields[0]=="0");
    auto revision=initial.fields[1];
    REQUIRE(initial.fields[7].find("validation_count=1")!=std::string::npos);
    auto warm=request(coordinator,{"check","p",revision});
    REQUIRE(warm.fields[7].find("validation_count=1")!=std::string::npos);
    fixture.write("main.cb",bad);
    auto pending=request(coordinator,{"status","p"});
    REQUIRE(pending.fields[2]=="pending");
    REQUIRE(pending.fields[3].empty());
    settle(coordinator);
    auto invalid=request(coordinator,{"status","p"});
    REQUIRE(invalid.fields[0]=="1");
    REQUIRE(invalid.fields[1]!=revision);
    REQUIRE(!invalid.fields[3].empty());
    auto edited=request(coordinator,{"update","p",invalid.fields[1],fixture.path("main.cb"),"1",good});
    REQUIRE(rejected(coordinator,{"update","p",invalid.fields[1],fixture.path("main.cb"),"2",bad}));
    REQUIRE(rejected(coordinator,{"update","p",edited.fields[1],fixture.path("main.cb"),"3",bad}));
    auto second=request(coordinator,{"update","p",edited.fields[1],fixture.path("main.cb"),"2",bad});
    auto third=request(coordinator,{"update","p",second.fields[1],fixture.path("main.cb"),"3",good});
    settle(coordinator);
    auto final=request(coordinator,{"status","p"});
    REQUIRE(final.fields[1]==third.fields[1]);
    REQUIRE(final.fields[0]=="0");
    REQUIRE(final.fields[3].empty());
    auto close=request(coordinator,{"close-document","p",final.fields[1],fixture.path("main.cb"),"4"});
    settle(coordinator);
    auto disk_invalid=request(coordinator,{"status","p"});
    REQUIRE(disk_invalid.fields[0]=="1");
    REQUIRE(disk_invalid.fields[1]==close.fields[1]);
    fixture.write("main.cb",std::string("include \"dependency.cb\"; ")+good);
    settle(coordinator);
    auto missing=request(coordinator,{"status","p"});
    REQUIRE(missing.fields[0]=="1");
    fixture.write("dependency.cb","fn helper() -> i32 { return 1; }");
    settle(coordinator);
    auto present=request(coordinator,{"status","p"});
    REQUIRE(present.fields[0]=="0");
    REQUIRE(present.fields[7].find("files parsed: 2")!=std::string::npos);
    std::filesystem::remove(fixture.root/"dependency.cb");
    settle(coordinator);
    REQUIRE(request(coordinator,{"status","p"}).fields[0]=="1");
    request(coordinator,{"stop"});REQUIRE(coordinator.shutdown());
}

TEST_CASE("Daemon artifact boundary only returns current revision and reuses an unchanged build") {
    Fixture fixture;fixture.write("main.cb",good);test_emissions=0;
    Coordinator coordinator(&observer,fixture.root);
    auto opened=request(coordinator,{"open","p",fixture.path("main.cb")});
    auto built=request(coordinator,{"build","p",opened.fields[1]});
    REQUIRE(built.fields[0]=="0");
    REQUIRE(built.fields[5].size()>0);
    REQUIRE(test_emissions==1);
    auto same=request(coordinator,{"build","p",built.fields[1]});
    REQUIRE(same.fields[5]==built.fields[5]);
    REQUIRE(test_emissions==1);
    REQUIRE(same.fields[7].find("artifact_requests=1")!=std::string::npos);
    auto edited=request(coordinator,{"update","p",built.fields[1],fixture.path("main.cb"),"1",bad});
    auto pending_run=request(coordinator,{"run","p",edited.fields[1]});
    REQUIRE(pending_run.fields[5].empty());
    REQUIRE(test_emissions==1);
    request(coordinator,{"check","p",edited.fields[1]});
    auto invalid=request(coordinator,{"run","p",edited.fields[1]});
    REQUIRE(invalid.fields[0]=="1");
    REQUIRE(invalid.fields[5].empty());
    REQUIRE(invalid.fields[6]==built.fields[1]);
    REQUIRE(test_emissions==1);
    auto restored=request(coordinator,{"close-document","p",edited.fields[1],fixture.path("main.cb"),"2"});
    modify_during_emission=fixture.root/"main.cb";
    auto stale=request(coordinator,{"build","p",restored.fields[1]});
    REQUIRE(stale.fields[2]=="pending");
    REQUIRE(stale.fields[5].empty());
    REQUIRE(stale.fields[6]==built.fields[1]);
    REQUIRE(test_emissions==2);
    settle(coordinator);
    REQUIRE(request(coordinator,{"status","p"}).fields[0]=="1");
}


TEST_CASE("Manifest resolves named targets and rejects invalid schema or duplicate fields") {
    Fixture fixture;fixture.write("main.cb",good);
    fixture.write("cinnabar.yaml",
        "schema: 1\nproject:\n  name: Example\n  version: \"0.1.0\"\n"
        "  description: 'name # tag'\ndefault_target: app\ntargets:\n"
        "  app:\n    kind: executable\n    entry: main.cb\n    source_paths:\n      - src\n"
        "  ir:\n    entry: main.cb\n    kind: llvm-ir\n");
    auto manifest=read_manifest(fixture.root/"cinnabar.yaml");
    REQUIRE(manifest.targets.size()==2);
    REQUIRE(manifest.default_target=="app");
    REQUIRE(manifest.description=="name # tag");
    REQUIRE(manifest.targets.at("ir").kind==backend::ArtifactKind::llvm_ir);
    REQUIRE(manifest.targets.at("app").entry==std::filesystem::weakly_canonical(fixture.root/"main.cb"));
    REQUIRE(manifest.targets.at("app").source_paths.size()==1);
    fixture.write("bad.yaml","schema: 1\nschema: 1\n");
    bool ignored_duplicate=false;
    try{(void)read_manifest(fixture.root/"bad.yaml");ignored_duplicate=true;}catch(const std::runtime_error&){}
    REQUIRE(!ignored_duplicate);
    Coordinator coordinator(&observer,fixture.root);
    auto opened=request(coordinator,{"open-target","ir","llvm-ir",fixture.path("main.cb")});
    REQUIRE(rejected(coordinator,{"run","ir",opened.fields[1]}));
    auto built=request(coordinator,{"build","ir",opened.fields[1]});
    REQUIRE(built.fields[0]=="0");
    REQUIRE(built.fields[5].ends_with(".ll"));
}

TEST_CASE("Manifest vcpkg provider discovers installed package artifacts without CLI flags") {
    Fixture fixture;
    for(auto directory:{"vcpkg/installed/vcpkg/info","vcpkg/installed/x64-windows/lib","vcpkg/installed/x64-windows/bin"})std::filesystem::create_directories(fixture.root/directory);
    fixture.write("vcpkg/installed/vcpkg/info/zlib_1.3_x64-windows.list",
                  "x64-windows/lib/zlib.lib\nx64-windows/bin/zlib1.dll\nx64-windows/debug/lib/zlibd.lib\n");
    fixture.write("vcpkg/installed/x64-windows/lib/zlib.lib","link");
    fixture.write("vcpkg/installed/x64-windows/bin/zlib1.dll","runtime");
    std::filesystem::create_directories(fixture.root/"fallback");
    fixture.write("fallback/zlib.lib","different library");
    fixture.write("zlib.cb","module compression { include \"api.cb\"; import \"api.cb\"; }");
    fixture.write("api.cb","export extern \"C\" fn compressBound(u32 length) -> u32;");
    fixture.write("cinnabar.yaml","version: \"12-2026\"\nproviders:\n  - missing\n  - type: vcpkg\n    path: vcpkg/installed/x64-windows\n  - fallback\ntargets:\n  zlib:\n    type: library-interface\n    entry: zlib.cb\n");
    auto manifest=read_manifest(fixture.root/"cinnabar.yaml");
    const auto& target=manifest.targets.at("zlib");
    REQUIRE(target.foreign_link==std::filesystem::weakly_canonical(fixture.root/"vcpkg/installed/x64-windows/lib/zlib.lib"));
    REQUIRE(target.foreign_runtime.filename()=="zlib1.dll");
    Coordinator coordinator(nullptr,fixture.root);
    request(coordinator,{"open-target","zlib","library-interface",fixture.path("zlib.cb"),"--foreign-link",target.foreign_link.string(),"--foreign-runtime",target.foreign_runtime.string()});
    auto first=request(coordinator,{"build","zlib"});
    REQUIRE(first.fields[0]=="0");
    REQUIRE(std::filesystem::is_regular_file(first.fields[5]));
    fixture.write("vcpkg/installed/x64-windows/bin/zlib1.dll","new runtime");
    REQUIRE(request(coordinator,{"status","zlib"}).fields[2]=="pending");
    settle(coordinator);
    auto second=request(coordinator,{"status","zlib"});
    REQUIRE(second.fields[0]=="0");
    REQUIRE(second.fields[1]!=first.fields[1]);
    REQUIRE(second.fields[5]!=first.fields[5]);
    fixture.write("vcpkg/installed/vcpkg/info/zlib_1.3_x64-windows.list",
                  "x64-windows/lib/zlib.lib\nx64-windows/lib/extra.lib\nx64-windows/bin/zlib1.dll\n");
    bool ambiguous=false;
    try{(void)read_manifest(fixture.root/"cinnabar.yaml");}catch(const std::runtime_error&){ambiguous=true;}
    REQUIRE(ambiguous);
}

TEST_CASE("Providers recognize a vcpkg root and ordinary native directories") {
    Fixture fixture;
#if defined(_M_ARM64) || defined(__aarch64__)
    const std::string arch="arm64";
#elif defined(_M_IX86) || defined(__i386__)
    const std::string arch="x86";
#else
    const std::string arch="x64";
#endif
#ifdef _WIN32
    const auto triplet=arch+"-windows";
    const std::string filename="example.lib";
#elif defined(__APPLE__)
    const auto triplet=arch+"-osx";
    const std::string filename="libexample.a";
#else
    const auto triplet=arch+"-linux";
    const std::string filename="libexample.a";
#endif
    const auto install=std::string("packages/installed/");
    const auto native=install+triplet+"/lib/"+filename;
    std::filesystem::create_directories(fixture.root/install/"vcpkg/info");
    std::filesystem::create_directories((fixture.root/native).parent_path());
    std::filesystem::create_directories(fixture.root/"sdk/lib");
    fixture.write(install+"vcpkg/info/example_1_"+triplet+".list",triplet+"/lib/"+filename+"\n");
    fixture.write(native,"package library");
    fixture.write("sdk/lib/"+filename,"sdk library");
    const std::string tail="\ntargets:\n  example:\n    type: library-interface\n    entry: example.cb\n";
    fixture.write("cinnabar.yaml","version: \"12-2026\"\nproviders:\n  - type: vcpkg\n    path: packages\n  - sdk"+tail);
    auto manifest=read_manifest(fixture.root/"cinnabar.yaml");
    REQUIRE(manifest.targets.at("example").foreign_link==std::filesystem::weakly_canonical(fixture.root/native));
    fixture.write("cinnabar.yaml","version: \"12-2026\"\nproviders:\n  - sdk\n  - type: vcpkg\n    path: packages"+tail);
    manifest=read_manifest(fixture.root/"cinnabar.yaml");
    REQUIRE(manifest.targets.at("example").foreign_link==std::filesystem::weakly_canonical(fixture.root/"sdk/lib"/filename));
}
