#include "backend.hpp"
#include "core/scoped_timer.hpp"
#include "intermediate/cinnabar_ast.hpp"
#include "lowering.hpp"

#include <llvm/ADT/SmallVector.h>
#if defined(_MSC_VER)
#include <lld/Common/Driver.h>
LLD_HAS_DRIVER(coff);
#endif

#include <llvm/Bitcode/BitcodeReader.h>
#include <llvm/Bitcode/BitcodeWriter.h>

#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBufferRef.h>
#include <llvm/Support/raw_ostream.h>
#if !defined(_MSC_VER)
#include <llvm/Support/Program.h>
#endif
#include <llvm/Support/TargetSelect.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/TargetParser/Triple.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace backend {

    namespace {
        core::Error unsupported(std::string message) {
            return core::Error(core::ErrorCode::UnsupportedFeature, core::SourceSpan(), std::move(message));
        }

        class TemporaryObjectCleanup {
          public:
            explicit TemporaryObjectCleanup(std::filesystem::path path) : path_(std::move(path)) {}

            ~TemporaryObjectCleanup() {
                std::error_code remove_error = std::error_code();
                std::filesystem::remove(path_, remove_error);
            }

          private:
            std::filesystem::path path_;
        };

        template <typename Module>
        void set_module_target_triple(Module& module, const llvm::Triple& target_triple) {
            if constexpr (requires { module.setTargetTriple(target_triple); }) {
                module.setTargetTriple(target_triple);
            } else {
                module.setTargetTriple(target_triple.str());
            }
        }

    } // namespace

    template <typename AST>
    core::Result<void> compile(const AST& ast, const intermediate::ir::Program& program, const frontend::TokenBuffer& tokens,
                               const std::filesystem::path& output, ArtifactKind artifact_kind, CompilationTimings& timings) {
        const bool bitcode_output = artifact_kind == ArtifactKind::bitcode;
        const bool llvm_ir_output = artifact_kind == ArtifactKind::llvm_ir;
        const bool object_output = artifact_kind == ArtifactKind::object;
        const bool assembly_output = artifact_kind == ArtifactKind::assembly;
        timings.linking_requested = artifact_kind == ArtifactKind::executable;
#if defined(_MSC_VER)
        timings.linker_runs_in_process = timings.linking_requested;
#endif
        std::unique_ptr<llvm::LLVMContext> context;
        std::unique_ptr<llvm::Module> module;
        std::unique_ptr<llvm::TargetMachine> target_machine;
        llvm::Triple target_triple = llvm::Triple(llvm::sys::getDefaultTargetTriple());
        {
            core::ScopedTimer timer{timings.llvm_initialization_ms};
            context = std::make_unique<llvm::LLVMContext>();
            module = std::make_unique<llvm::Module>("Cinnabar", *context);
            set_module_target_triple(*module, target_triple);

            if (llvm::InitializeNativeTarget()) {
                return std::unexpected(unsupported("Could not initialize the host LLVM target"));
            }

            if (llvm::InitializeNativeTargetAsmPrinter()) {
                return std::unexpected(unsupported("Could not initialize the host LLVM assembly printer"));
            }

            std::string target_error;
            const llvm::Target* target = llvm::TargetRegistry::lookupTarget(module->getTargetTriple(), target_error);
            if (target == nullptr) {
                return std::unexpected(unsupported("Could not find LLVM target: " + target_error));
            }

            const llvm::TargetOptions target_options = llvm::TargetOptions();
            target_machine.reset(
                target->createTargetMachine(module->getTargetTriple(), llvm::sys::getHostCPUName(), "", target_options, llvm::Reloc::PIC_));
            if (target_machine == nullptr) {
                return std::unexpected(unsupported("Could not create an LLVM target machine"));
            }
            module->setDataLayout(target_machine->createDataLayout());
        }

        core::Result<void> lowered;
        {
            core::ScopedTimer timer{timings.llvm_ir_generation_ms};
            lowered = lower_to_llvm(ast, program, tokens, *module);
        }
        if (!lowered) {
            return std::unexpected(lowered.error());
        }

        bool invalid_module = false;
        {
            core::ScopedTimer timer{timings.llvm_module_verification_ms};
            invalid_module = llvm::verifyModule(*module, &llvm::errs());
        }
        if (invalid_module) {
            return std::unexpected(unsupported("LLVM rejected the generated module"));
        }

        std::error_code filesystem_error = std::error_code();
        if (!output.parent_path().empty()) {
            std::filesystem::create_directories(output.parent_path(), filesystem_error);
        }
        if (filesystem_error) {
            return std::unexpected(unsupported("Could not create the output directory: " + filesystem_error.message()));
        }

        if (llvm_ir_output) {
            std::error_code output_error;
            llvm::raw_fd_ostream ir_output{output.string(), output_error, llvm::sys::fs::OF_Text};
            if (output_error) {
                return std::unexpected(unsupported("Could not open LLVM IR output: " + output_error.message()));
            }
            module->print(ir_output, nullptr);
            ir_output.flush();
            if (ir_output.has_error()) {
                return std::unexpected(unsupported("Failed while writing LLVM IR output"));
            }
            return core::Result<void>();
        }

        llvm::SmallVector<char, 0> bitcode_bytes = llvm::SmallVector<char, 0>();
        std::unique_ptr<llvm::Module> bitcode_module;
        {
            core::ScopedTimer timer{timings.llvm_bitcode_round_trip_ms};
            llvm::raw_svector_ostream bitcode_stream = llvm::raw_svector_ostream(bitcode_bytes);
            llvm::WriteBitcodeToFile(*module, bitcode_stream);

            const llvm::StringRef bitcode_data = llvm::StringRef(bitcode_bytes.data(), bitcode_bytes.size());
            const llvm::MemoryBufferRef bitcode_buffer = llvm::MemoryBufferRef(bitcode_data, "Cinnabar bitcode");
            auto bitcode_module_or_error = llvm::parseBitcodeFile(bitcode_buffer, *context);
            if (!bitcode_module_or_error) {
                return std::unexpected(unsupported("Could not read generated bitcode: " + llvm::toString(bitcode_module_or_error.takeError())));
            }
            bitcode_module = std::move(*bitcode_module_or_error);
        }

        if (bitcode_output) {
            std::error_code stream_error = std::error_code();
            {
                core::ScopedTimer timer{timings.bitcode_file_emission_ms};
                llvm::raw_fd_ostream bitcode_output{output.string(), stream_error, llvm::sys::fs::OF_None};
                if (stream_error) {
                    return std::unexpected(unsupported("Could not open bitcode output: " + stream_error.message()));
                }

                bitcode_output.write(bitcode_bytes.data(), bitcode_bytes.size());
                bitcode_output.flush();

                if (bitcode_output.has_error()) {
                    return std::unexpected(unsupported("Failed while writing bitcode output"));
                }
            }
            return core::Result<void>();
        }

        for (const llvm::Function& function : *bitcode_module) {
            timings.llvm_defined_function_count += !function.isDeclaration();
        }

        std::filesystem::path object_path = output;
        std::optional<TemporaryObjectCleanup> temporary_object = std::nullopt;
        llvm::SmallVector<char, 0> native_artifact_bytes;
        llvm::raw_svector_ostream native_artifact_buffer = llvm::raw_svector_ostream(native_artifact_bytes);
        llvm::legacy::PassManager code_generation = llvm::legacy::PassManager();
        bool code_generation_supported = false;
        {
            core::ScopedTimer timer{timings.llvm_codegen_pipeline_setup_ms};
            const llvm::CodeGenFileType file_type = assembly_output ? llvm::CodeGenFileType::AssemblyFile : llvm::CodeGenFileType::ObjectFile;
            code_generation_supported = !target_machine->addPassesToEmitFile(code_generation, native_artifact_buffer, nullptr, file_type);
        }
        if (!code_generation_supported) {
            return std::unexpected(unsupported(assembly_output ? "LLVM cannot emit assembly for the host target"
                                                               : "LLVM cannot emit an object file for the host target"));
        }
        {
            core::ScopedTimer timer{timings.llvm_machine_code_generation_ms};
            code_generation.run(*bitcode_module);
        }

        if (assembly_output) {
            core::ScopedTimer timer{timings.native_artifact_emission_ms};
            std::error_code output_error;
            llvm::raw_fd_ostream assembly_output_stream{output.string(), output_error, llvm::sys::fs::OF_Text};
            if (output_error) {
                return std::unexpected(unsupported("Could not open assembly output: " + output_error.message()));
            }
            assembly_output_stream.write(native_artifact_bytes.data(), native_artifact_bytes.size());
            assembly_output_stream.flush();
            if (assembly_output_stream.has_error()) {
                return std::unexpected(unsupported("Failed while writing assembly output"));
            }
            return core::Result<void>();
        }

        {
            core::ScopedTimer timer{timings.native_artifact_emission_ms};
            if (!object_output) {
                llvm::SmallVector<char, 128> temporary_path;

#if defined(_WIN32)
                const llvm::StringRef object_suffix = "obj";
#else
                const llvm::StringRef object_suffix = "o";
#endif

                const std::error_code temporary_error = llvm::sys::fs::createTemporaryFile("catalyst", object_suffix, temporary_path);
                if (temporary_error) {
                    return std::unexpected(unsupported("Could not create temporary object file: " + temporary_error.message()));
                }

                object_path = std::filesystem::path(std::string(temporary_path.begin(), temporary_path.end()));
                temporary_object.emplace(object_path);
            }

            std::error_code object_stream_error;
            llvm::raw_fd_ostream object_stream{object_path.string(), object_stream_error, llvm::sys::fs::OF_None};
            if (object_stream_error) {
                return std::unexpected(unsupported("Could not open object output: " + object_stream_error.message()));
            }

            object_stream.write(native_artifact_bytes.data(), native_artifact_bytes.size());
            object_stream.flush();
            object_stream.close();

            if (object_stream.has_error()) {
                return std::unexpected(unsupported("Failed while writing native object file"));
            }
        }

        if (!object_output) {
            std::string object_argument = object_path.string();
            std::string output_path_argument = output.string();

#if defined(_MSC_VER)
            timings.linker_runs_in_process = true;
            std::vector<std::string> linker_argument_storage = {"lld-link", "/nologo", "/out:" + output_path_argument, "/defaultlib:libcmt",
                                                                object_argument};

            llvm::SmallVector<const char*, 16> linker_arguments;
            for (const std::string& argument : linker_argument_storage) {
                linker_arguments.push_back(argument.c_str());
            }
            const lld::DriverDef linker_driver = {lld::WinLink, &lld::coff::link};
            lld::Result linker_result;
            {
                core::ScopedTimer timer{timings.linking_ms};
                linker_result = lld::lldMain(linker_arguments, llvm::outs(), llvm::errs(), linker_driver);
            }
            if (linker_result.retCode != 0) {
                return std::unexpected(unsupported("LLD failed to create the executable"));
            }
#else
            std::string linker = std::string(CATALYST_LINKER_DRIVER);
            std::vector<std::string> linker_argument_storage = {linker, object_argument, "-o", output_path_argument};
            llvm::SmallVector<llvm::StringRef, 16> linker_arguments = llvm::SmallVector<llvm::StringRef, 16>();
            for (const std::string& argument : linker_argument_storage) {
                linker_arguments.push_back(argument);
            }

            std::string linker_error;
            bool execution_failed = false;
            llvm::sys::ProcessInfo linker_process;
            {
                core::ScopedTimer timer{timings.linker_process_startup_ms};
                linker_process = llvm::sys::ExecuteNoWait(linker, linker_arguments, std::nullopt, {}, 0, &linker_error, &execution_failed);
            }
            if (execution_failed || linker_process.Pid == llvm::sys::ProcessInfo::InvalidPid) {
                return std::unexpected(unsupported("Could not start the system linker: " + linker_error));
            }

            llvm::sys::ProcessInfo linker_result;
            {
                core::ScopedTimer timer{timings.linking_ms};
                linker_result = llvm::sys::Wait(linker_process, std::nullopt, &linker_error);
            }
            if (!linker_error.empty() || linker_result.ReturnCode != 0) {
                return std::unexpected(unsupported("The system linker failed to create the executable"));
            }
#endif
        }
        return core::Result<void>();
    }

    template core::Result<void> compile(const intermediate::CinnabarAST&, const intermediate::ir::Program&, const frontend::TokenBuffer&,
                                        const std::filesystem::path&, ArtifactKind, CompilationTimings&);

} // namespace backend
