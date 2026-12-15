#include "backend/llvm/backend.hpp"
#include "backend/llvm/lowering.hpp"

#if defined(_MSC_VER)
#include <lld/Common/Driver.h>
LLD_HAS_DRIVER(coff);
#endif

#include <llvm/ADT/SmallVector.h>
#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>

#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace backend {

core::Result<void> compile(const intermediate::Program& program, const std::filesystem::path& output,
                           ArtifactKind artifact, const IdentifierTable& identifiers, CompilationTimings& timings) {
    const auto fail = [](std::string message) {
        return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, {}, std::move(message)});
    };
    const auto begin = std::chrono::steady_clock::now();
    llvm::InitializeNativeTarget();
    llvm::InitializeNativeTargetAsmPrinter();
    llvm::InitializeNativeTargetAsmParser();

    auto context = std::make_unique<llvm::LLVMContext>();
    auto module = std::make_unique<llvm::Module>("Cinnabar", *context);
    const std::string triple = llvm::sys::getDefaultTargetTriple();
    module->setTargetTriple(triple);
    std::string target_error;
    const llvm::Target* target = llvm::TargetRegistry::lookupTarget(triple, target_error);
    if (target == nullptr) {
        return fail("could not find LLVM target: " + target_error);
    }

    llvm::TargetOptions options{};
    std::unique_ptr<llvm::TargetMachine> target_machine{
        target->createTargetMachine(triple, llvm::sys::getHostCPUName(), "", options, llvm::Reloc::PIC_)};
    if (!target_machine) {
        return fail("could not create an LLVM target machine");
    }

    module->setDataLayout(target_machine->createDataLayout());
    timings.llvm_setup = std::chrono::steady_clock::now() - begin;

    const auto lowering_begin = std::chrono::steady_clock::now();
    auto lowered = lower_to_llvm(program, *module, *context, identifiers);
    timings.ir_lowering = std::chrono::steady_clock::now() - lowering_begin;
    if (!lowered) {
        return std::unexpected(lowered.error());
    }


    const auto verification_begin = std::chrono::steady_clock::now();
    const bool invalid = llvm::verifyModule(*module, &llvm::errs());
    timings.verification = std::chrono::steady_clock::now() - verification_begin;
    if (invalid) {
        return fail("LLVM rejected the generated module");
    }


    std::error_code filesystem_error{};
    if (!output.parent_path().empty()) {
        std::filesystem::create_directories(output.parent_path(), filesystem_error);
    }

    if (filesystem_error) {
        return fail("could not create output directory: " + filesystem_error.message());
    }

    const auto emission_begin = std::chrono::steady_clock::now();

    if (artifact == ArtifactKind::llvm_ir) {
        std::error_code output_error{};
        llvm::raw_fd_ostream stream{output.string(), output_error, llvm::sys::fs::OF_Text};
        if (output_error) {
            return fail("could not open LLVM IR output: " + output_error.message());
        }

        module->print(stream, nullptr);
        stream.flush();
        if (stream.has_error()) {
            return fail("failed while writing LLVM IR output");
        }

        timings.artifact_emission = std::chrono::steady_clock::now() - emission_begin;
        return {};
    }

    if (artifact == ArtifactKind::bitcode) {
        std::error_code output_error{};
        llvm::raw_fd_ostream stream{output.string(), output_error, llvm::sys::fs::OF_None};
        if (output_error) {
            return fail("could not open bitcode output: " + output_error.message());
        }

        llvm::WriteBitcodeToFile(*module, stream);
        stream.flush();
        if (stream.has_error()) {
            return fail("failed while writing bitcode output");
        }

        timings.artifact_emission = std::chrono::steady_clock::now() - emission_begin;
        return {};
    }

    std::filesystem::path object_path = output;
    if (artifact == ArtifactKind::executable) {
        llvm::SmallVector<char, 128> temporary_path;
        const llvm::StringRef suffix = "obj";
        const std::error_code temporary_error = llvm::sys::fs::createTemporaryFile("catalyst", suffix, temporary_path);
        if (temporary_error) {
            return fail("could not create temporary object file: " + temporary_error.message());
        }

        object_path = std::filesystem::path{std::string{temporary_path.begin(), temporary_path.end()}};
    }

    std::error_code object_error{};
    llvm::raw_fd_ostream native_output{object_path.string(), object_error, llvm::sys::fs::OF_None};
    if (object_error) {
        return fail("could not open native artifact output: " + object_error.message());
    }

    llvm::legacy::PassManager pipeline{};
    const llvm::CodeGenFileType file_type = artifact == ArtifactKind::assembly
        ? llvm::CodeGenFileType::AssemblyFile : llvm::CodeGenFileType::ObjectFile;
    if (target_machine->addPassesToEmitFile(pipeline, native_output, nullptr, file_type)) {
        return fail("LLVM cannot emit the requested native artifact for this target");
    }

    pipeline.run(*module);
    native_output.flush();
    if (native_output.has_error()) {
        return fail("failed while writing native artifact");
    }

    native_output.close();
    timings.artifact_emission = std::chrono::steady_clock::now() - emission_begin;
    if (artifact != ArtifactKind::executable) {
        return {};
    }

#if defined(_MSC_VER)
    std::vector<std::string> argument_storage{
        "lld-link", "/nologo", "/subsystem:console", "/out:" + output.string(),
        "/defaultlib:libcmt", "/defaultlib:oldnames", object_path.string()};
    std::string library_paths{CATALYST_MSVC_LIBRARY_PATHS};
    usize path_begin = 0;
    while (path_begin < library_paths.size()) {
        const usize path_end = library_paths.find('|', path_begin);
        const usize path_length = (path_end == std::string::npos ? library_paths.size() : path_end) - path_begin;
        if (path_length != 0) {
            argument_storage.push_back("/libpath:" + library_paths.substr(path_begin, path_length));
        }

        if (path_end == std::string::npos) {
            break;
        }

        path_begin = path_end + 1;
    }

    llvm::SmallVector<const char*, 16> linker_arguments;
    for (const std::string& argument : argument_storage) {
        linker_arguments.push_back(argument.c_str());
    }

    const lld::DriverDef linker_driver{lld::WinLink, &lld::coff::link};
    const auto linking_begin = std::chrono::steady_clock::now();
    const lld::Result linker_result{lld::lldMain(linker_arguments, llvm::outs(), llvm::errs(), linker_driver)};
    timings.linking = std::chrono::steady_clock::now() - linking_begin;
    std::error_code remove_error{};
    std::filesystem::remove(object_path, remove_error);
    if (linker_result.retCode != 0) {
        return fail("LLD failed to create the executable");
    }

    return {};
#elif defined(CATALYST_LINKER_DRIVER)
    std::string linker{CATALYST_LINKER_DRIVER};
    std::vector<std::string> argument_storage{linker};
    argument_storage.push_back(object_path.string());
    argument_storage.push_back("-o");
    argument_storage.push_back(output.string());
    std::vector<llvm::StringRef> arguments;
    arguments.reserve(argument_storage.size());
    for (const std::string& argument : argument_storage) {
        arguments.emplace_back(argument);
    }
    const auto linking_begin = std::chrono::steady_clock::now();
    std::string linker_error;
    bool execution_failed = false;
    const int linker_result =
        llvm::sys::ExecuteAndWait(linker, arguments, std::nullopt, {}, 0, 0, &linker_error, &execution_failed);
    timings.linking = std::chrono::steady_clock::now() - linking_begin;
    std::error_code remove_error{};
    std::filesystem::remove(object_path, remove_error);
    if (execution_failed || linker_result != 0) {
        return fail(linker_error.empty() ? "system linker failed to create the executable" : "could not invoke system linker: " + linker_error);
    }

    return {};
#else
    std::error_code remove_error{};
    std::filesystem::remove(object_path, remove_error);
    return fail("executable linking requires a configured system linker driver");
#endif
}

} // namespace backend
