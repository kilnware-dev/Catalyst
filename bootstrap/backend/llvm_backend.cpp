#include "llvm_backend.hpp"

#include "core/integer_type.hpp"
#include "intermediate/ast.hpp"
#include "intermediate/expr/function.hpp"
#include "intermediate/expr/integer.hpp"
#include "intermediate/expr/name.hpp"
#include "intermediate/expr/return.hpp"
#include "intermediate/expr/variable.hpp"

#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/GlobalValue.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/TargetParser/Host.h>
#include <llvm/TargetParser/Triple.h>

#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>

namespace backend {

    namespace {
        core::Error unsupported(std::string message) {
            return core::Error(core::ErrorCode::UnsupportedFeature, core::SourceSpan(), std::move(message));
        }

        struct LocalValue {
            llvm::AllocaInst* slot;
            core::IntegerType type;
        };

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
        module.setTargetTriple(std::move(target_triple));

        auto lowered = lower(parsed.ast, tokens, module);
        if (!lowered) {
            return std::unexpected(lowered.error());
        }

        std::error_code filesystem_error = std::error_code();
        if (!output.parent_path().empty()) {
            std::filesystem::create_directories(output.parent_path(), filesystem_error);
        }
        if (filesystem_error) {
            return std::unexpected(unsupported("Could not create the output directory: " + filesystem_error.message()));
        }

        std::error_code stream_error = std::error_code();
        llvm::raw_fd_ostream bitcode = llvm::raw_fd_ostream(output.string(), stream_error, llvm::sys::fs::OF_None);
        if (stream_error) {
            return std::unexpected(unsupported("Could not open bitcode output: " + stream_error.message()));
        }

        llvm::WriteBitcodeToFile(module, bitcode);
        bitcode.flush();
        if (bitcode.has_error()) {
            return std::unexpected(unsupported("Failed while writing LLVM bitcode"));
        }
        return core::Result<void>();
    }

    template core::Result<void> compile(const intermediate::ParseResult<intermediate::AbstractSyntaxTree<
        intermediate::IntegerExpr, intermediate::NameExpr, intermediate::VariableDecl,
        intermediate::ReturnStmt, intermediate::FunctionDecl>>&,
        const frontend::TokenBuffer&, const std::filesystem::path&);

} // namespace backend
