#include "llvm_backend.hpp"

#include "core/integer_type.hpp"
#include "intermediate/ast.hpp"
#include "intermediate/expr/function.hpp"
#include "intermediate/expr/integer.hpp"
#include "intermediate/expr/name.hpp"
#include "intermediate/expr/return.hpp"
#include "intermediate/expr/variable.hpp"

#include <llvm/ADT/SmallVector.h>

#include <llvm/Bitcode/BitcodeReader.h>
#include <llvm/Bitcode/BitcodeWriter.h>

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/GlobalValue.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBufferRef.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/raw_ostream.h>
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
#include <unordered_map>
#include <utility>
#include <vector>

namespace backend {

    namespace {
        core::Error unsupported(std::string message) {
            return core::Error(core::ErrorCode::UnsupportedFeature, core::SourceSpan(), std::move(message));
        }

        struct LocalValue {
            llvm::AllocaInst* slot;
            core::IntegerType type;
        };

        class TemporaryFile {
        public:
            explicit TemporaryFile(std::filesystem::path path) : path_(std::move(path)) {}

            ~TemporaryFile() {
                std::error_code remove_error = std::error_code();
                std::filesystem::remove(path_, remove_error);
            }

            const std::filesystem::path& path() const {
                return path_;
            }

        private:
            std::filesystem::path path_;
        };

        template<typename Module>
        void set_module_target_triple(Module& module, const llvm::Triple& target_triple) {
            if constexpr (requires { module.setTargetTriple(target_triple); }) {
                module.setTargetTriple(target_triple);
            } else {
                module.setTargetTriple(target_triple.str());
            }
        }

        llvm::IntegerType* lower_type(const core::IntegerType& type, llvm::LLVMContext& context) {
            return llvm::IntegerType::get(context, type.bit_width);
        }

        template<typename AST>
        core::Result<void> lower(const AST& ast,
                                 const frontend::TokenBuffer& tokens,
                                 llvm::Module& module) {
            auto& context = module.getContext();
            llvm::IRBuilder<> builder = llvm::IRBuilder<>(context);

            for (const auto& function : ast.template pool<intermediate::FunctionDecl>()) {
                const auto name = tokens.string_interner().find(function.name);
                const auto return_name = tokens.string_interner().find(function.return_type);
                const auto return_type = core::find_integer_type(return_name);
                if (!return_type) {
                    return std::unexpected(unsupported("Unsupported integer return type: " + std::string(return_name)));
                }

                if (module.getFunction(std::string(name))) {
                    return std::unexpected(unsupported("Duplicate function definition: " + std::string(name)));
                }

                auto* llvm_return_type = lower_type(*return_type, context);
                auto* function_type = llvm::FunctionType::get(llvm_return_type, false);

                auto* llvm_function = llvm::Function::Create(function_type,
                                                             llvm::GlobalValue::ExternalLinkage,
                                                             std::string(name),
                                                             module);

                auto* entry = llvm::BasicBlock::Create(context, "entry", llvm_function);
                builder.SetInsertPoint(entry);

                std::unordered_map<std::string, LocalValue> locals = std::unordered_map<std::string, LocalValue>();

                usize temporary_index = 0;
                bool has_return = false;

                for (auto statement_id : function.body) {
                    if (ast.template is<intermediate::VariableDecl>(statement_id)) {
                        if (has_return) {
                            return std::unexpected(unsupported("A statement cannot follow return"));
                        }

                        const auto& declaration = ast.template get<intermediate::VariableDecl>(statement_id);
                        const auto declared_name = tokens.string_interner().find(declaration.type);
                        const auto declared_type = core::find_integer_type(declared_name);

                        if (!declared_type) {
                            return std::unexpected(unsupported("Unsupported integer local type: " +
                                                               std::string(declared_name)));
                        }

                        if (!ast.template is<intermediate::IntegerExpr>(declaration.initializer)) {
                            return std::unexpected(unsupported("A local initializer must be an integer literal"));
                        }

                        const auto& initial = ast.template get<intermediate::IntegerExpr>(declaration.initializer);

                        if (!declared_type->can_represent(initial.value)) {
                            return std::unexpected(unsupported("Integer literal does not fit in " +
                                                               std::string(declared_name)));
                        }

                        const auto variable_name = tokens.string_interner().find(declaration.name);

                        if (locals.contains(std::string(variable_name))) {
                            return std::unexpected(unsupported("Duplicate local variable: " +
                                                               std::string(variable_name)));
                        }

                        auto* llvm_local_type = lower_type(*declared_type, context);
                        auto* slot = builder.CreateAlloca(llvm_local_type, nullptr, std::string(variable_name));
                        auto* value = llvm::ConstantInt::get(llvm_local_type, initial.value, declared_type->is_signed);

                        builder.CreateStore(value, slot);
                        locals.emplace(std::string(variable_name), LocalValue(slot, *declared_type));
                        continue;
                    }

                    if (!ast.template is<intermediate::ReturnStmt>(statement_id)) {
                        return std::unexpected(unsupported("Only local declarations and return statements are supported"));
                    }

                    if (has_return) {
                        return std::unexpected(unsupported("A function can contain only one return statement"));
                    }

                    const auto& statement = ast.template get<intermediate::ReturnStmt>(statement_id);

                    if (ast.template is<intermediate::IntegerExpr>(statement.value)) {
                        const auto& value = ast.template get<intermediate::IntegerExpr>(statement.value);

                        if (!return_type->can_represent(value.value)) {
                            return std::unexpected(unsupported("Integer literal does not fit in " +
                                                               std::string(return_name)));
                        }

                        auto* constant = llvm::ConstantInt::get(llvm_return_type, value.value, return_type->is_signed);
                        builder.CreateRet(constant);
                    } else if (ast.template is<intermediate::NameExpr>(statement.value)) {
                        const auto& value = ast.template get<intermediate::NameExpr>(statement.value);
                        const std::string spelling = std::string(tokens.string_interner().find(value.name));

                        const auto local = locals.find(spelling);
                        if (local == locals.end()) {
                            return std::unexpected(unsupported("Unknown local variable: " + spelling));
                        }

                        if (local->second.type.name != return_name) {
                            return std::unexpected(unsupported("Cannot return local of type " +
                                                               std::string(local->second.type.name) + " from function returning " +
                                                               std::string(return_name)));
                        }

                        auto* loaded = builder.CreateLoad(llvm_return_type, local->second.slot,
                                                          "load." + std::to_string(temporary_index++));
                        builder.CreateRet(loaded);
                    } else {
                        return std::unexpected(unsupported("Return value must be an integer literal or local name"));
                    }
                    has_return = true;
                }

                if (!has_return) {
                    return std::unexpected(unsupported("Every function must return a value"));
                }
            }

            if (llvm::verifyModule(module, &llvm::errs())) {
                return std::unexpected(unsupported("LLVM rejected the generated module"));
            }
            return core::Result<void>();
        }
    } // namespace

    template<typename AST>
    core::Result<void> compile(const intermediate::ParseResult<AST>& parsed,
                               const frontend::TokenBuffer& tokens,
                               const std::filesystem::path& output) {
        llvm::LLVMContext context = llvm::LLVMContext();
        llvm::Module module = llvm::Module("Cinnabar", context);

        llvm::Triple target_triple = llvm::Triple(llvm::sys::getDefaultTargetTriple());
        set_module_target_triple(module, target_triple);

        auto lowered = lower(parsed.ast, tokens, module);
        if (!lowered) {
            return std::unexpected(lowered.error());
        }

        if (llvm::InitializeNativeTarget()) {
            return std::unexpected(unsupported("Could not initialize the host LLVM target"));
        }

        if (llvm::InitializeNativeTargetAsmPrinter()) {
            return std::unexpected(unsupported("Could not initialize the host LLVM assembly printer"));
        }

        std::string target_error = std::string();

        const llvm::Target* target = llvm::TargetRegistry::lookupTarget(module.getTargetTriple(), target_error);
        if (target == nullptr) {
            return std::unexpected(unsupported("Could not find LLVM target: " + target_error));
        }

        llvm::TargetOptions target_options = llvm::TargetOptions();

        std::unique_ptr<llvm::TargetMachine> target_machine = std::unique_ptr<llvm::TargetMachine>(
            target->createTargetMachine(module.getTargetTriple(), llvm::sys::getHostCPUName(), "",
                                        target_options, std::nullopt));
        if (target_machine == nullptr) {
            return std::unexpected(unsupported("Could not create an LLVM target machine"));
        }
        module.setDataLayout(target_machine->createDataLayout());

        llvm::SmallVector<char, 0> bitcode_bytes = llvm::SmallVector<char, 0>();
        llvm::raw_svector_ostream bitcode_stream = llvm::raw_svector_ostream(bitcode_bytes);

        llvm::WriteBitcodeToFile(module, bitcode_stream);

        llvm::StringRef bitcode_data = llvm::StringRef(bitcode_bytes.data(), bitcode_bytes.size());
        llvm::MemoryBufferRef bitcode_buffer = llvm::MemoryBufferRef(bitcode_data, "Cinnabar bitcode");
        auto bitcode_module_or_error = llvm::parseBitcodeFile(bitcode_buffer, context);
        if (!bitcode_module_or_error) {
            return std::unexpected(unsupported("Could not read generated bitcode: " +
                                               llvm::toString(bitcode_module_or_error.takeError())));
        }

        std::unique_ptr<llvm::Module> bitcode_module = std::move(*bitcode_module_or_error);

        std::error_code filesystem_error = std::error_code();
        if (!output.parent_path().empty()) {
            std::filesystem::create_directories(output.parent_path(), filesystem_error);
        }
        if (filesystem_error) {
            return std::unexpected(unsupported("Could not create the output directory: " + filesystem_error.message()));
        }

        const std::string extension = output.extension().string();

        if (extension == ".bc") {
            std::error_code stream_error = std::error_code();

            llvm::raw_fd_ostream bitcode_output = llvm::raw_fd_ostream(output.string(), stream_error,
                                                                        llvm::sys::fs::OF_None);
            if (stream_error) {
                return std::unexpected(unsupported("Could not open bitcode output: " + stream_error.message()));
            }

            bitcode_output.write(bitcode_data.data(), bitcode_data.size());
            bitcode_output.flush();

            if (bitcode_output.has_error()) {
                return std::unexpected(unsupported("Failed while writing bitcode output"));
            }
            return core::Result<void>();
        }

        const bool object_output = extension == ".o" || extension == ".obj";
        std::filesystem::path object_path = output;
        std::unique_ptr<TemporaryFile> temporary_object = std::unique_ptr<TemporaryFile>();

        if (!object_output) {
            llvm::SmallVector<char, 128> temporary_path = llvm::SmallVector<char, 128>();

#if defined(_WIN32)
            const llvm::StringRef object_suffix = "obj";
#else
            const llvm::StringRef object_suffix = "o";
#endif

            std::error_code temporary_error = llvm::sys::fs::createTemporaryFile(
                "catalyst", object_suffix, temporary_path);
            if (temporary_error) {
                return std::unexpected(unsupported("Could not create temporary object file: " +
                                                   temporary_error.message()));
            }

            object_path = std::filesystem::path(std::string(temporary_path.begin(), temporary_path.end()));
            temporary_object = std::make_unique<TemporaryFile>(object_path);
        }

        std::error_code object_stream_error = std::error_code();
        llvm::raw_fd_ostream object_stream = llvm::raw_fd_ostream(object_path.string(), object_stream_error,
                                                                   llvm::sys::fs::OF_None);
        if (object_stream_error) {
            return std::unexpected(unsupported("Could not open object output: " + object_stream_error.message()));
        }

        llvm::legacy::PassManager code_generation = llvm::legacy::PassManager();
        if (target_machine->addPassesToEmitFile(code_generation, object_stream, nullptr,
                                                llvm::CodeGenFileType::ObjectFile)) {
            return std::unexpected(unsupported("LLVM cannot emit an object file for the host target"));
        }

        code_generation.run(*bitcode_module);
        object_stream.flush();
        object_stream.close();

        if (object_stream.has_error()) {
            return std::unexpected(unsupported("Failed while writing native object file"));
        }

        if (!object_output) {
            std::string linker = std::string(CATALYST_LINKER_DRIVER);
            std::string object_argument = object_path.string();
            std::string output_path_argument = output.string();

            std::vector<std::string> linker_argument_storage = std::vector<std::string>();
            linker_argument_storage.push_back(linker);
            linker_argument_storage.push_back(object_argument);

#if defined(_MSC_VER)
            std::string output_argument = "/Fe:" + output_path_argument;
            linker_argument_storage.push_back(output_argument);

            linker_argument_storage.push_back("/link");

            const std::string library_directories = std::string(CATALYST_MSVC_LIBRARY_DIRECTORIES);
            std::size_t directory_begin = 0;
            while (directory_begin < library_directories.size()) {
                const std::size_t directory_end = library_directories.find('|', directory_begin);
                const std::size_t directory_length = directory_end == std::string::npos
                    ? std::string::npos
                    : directory_end - directory_begin;
                const std::string directory = library_directories.substr(directory_begin, directory_length);

                if (!directory.empty()) {
                    linker_argument_storage.push_back("/LIBPATH:" + directory);
                }

                if (directory_end == std::string::npos) {
                    break;
                }

                directory_begin = directory_end + 1;
            }

            linker_argument_storage.push_back("/DEFAULTLIB:libcmt");
#else
            linker_argument_storage.push_back("-o");
            linker_argument_storage.push_back(output_path_argument);
#endif

            llvm::SmallVector<llvm::StringRef, 16> linker_arguments = llvm::SmallVector<llvm::StringRef, 16>();
            for (const std::string& argument : linker_argument_storage) {
                linker_arguments.push_back(argument);
            }

            const int linker_result = llvm::sys::ExecuteAndWait(linker, linker_arguments);
            if (linker_result != 0) {
                return std::unexpected(unsupported("The system linker failed to create the executable"));
            }
        }
        return core::Result<void>();
    }

    template core::Result<void> compile(const intermediate::ParseResult<intermediate::AbstractSyntaxTree<
        intermediate::IntegerExpr, intermediate::NameExpr, intermediate::VariableDecl,
        intermediate::ReturnStmt, intermediate::FunctionDecl>>&,
        const frontend::TokenBuffer&, const std::filesystem::path&);

} // namespace backend
