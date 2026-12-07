#include "llvm_backend.hpp"

#include "intermediate/expr/function.hpp"
#include "intermediate/expr/integer.hpp"
#include "intermediate/expr/name.hpp"
#include "intermediate/expr/return.hpp"
#include "intermediate/expr/variable.hpp"
#include "intermediate/ast.hpp"

#include <fstream>
#include <limits>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <process.h>
#endif

#ifndef CATALYST_CLANG_EXECUTABLE
#error CATALYST_CLANG_EXECUTABLE must point to the vcpkg LLVM clang executable
#endif

namespace backend {

    namespace {
        core::Error unsupported(std::string message) {
            return core::Error(core::ErrorCode::UnsupportedFeature, {}, std::move(message));
        }

        template<typename AST>
        core::Result<std::string> lower(const AST& ast, const frontend::TokenBuffer& tokens) {
            std::string ir;
            bool found_main = false;

            for (const auto& function : ast.template pool<intermediate::FunctionDecl>()) {
                const auto name = tokens.string_interner().find(function.name);
                const auto return_type = tokens.string_interner().find(function.return_type);
                if (return_type != "i32")
                    return std::unexpected(unsupported("Only i32 function results are supported"));

                if (name == "main") found_main = true;
                ir += "define i32 @";
                ir.append(name);
                ir += "() {\nentry:\n";

                std::unordered_map<std::string, std::string> locals;
                usize temporary_index = 0;
                bool has_return = false;
                for (auto statement_id : function.body) {
                    if (ast.template is<intermediate::VariableDecl>(statement_id)) {
                        if (has_return) return std::unexpected(unsupported("A statement cannot follow return"));
                        const auto& declaration = ast.template get<intermediate::VariableDecl>(statement_id);
                        if (tokens.string_interner().find(declaration.type) != "i32")
                            return std::unexpected(unsupported("Only i32 local variables are supported"));
                        if (!ast.template is<intermediate::IntegerExpr>(declaration.initializer))
                            return std::unexpected(unsupported("A local initializer must be an integer literal"));
                        const auto& initial = ast.template get<intermediate::IntegerExpr>(declaration.initializer);
                        if (initial.value < std::numeric_limits<i32>::min() || initial.value > std::numeric_limits<i32>::max())
                            return std::unexpected(unsupported("Integer literal does not fit in i32"));
                        const auto variable_name = tokens.string_interner().find(declaration.name);
                        if (locals.contains(std::string(variable_name)))
                            return std::unexpected(unsupported("Duplicate local variable"));
                        const auto slot = "%slot" + std::to_string(temporary_index++);
                        locals.emplace(variable_name, slot);
                        ir += "  " + slot + " = alloca i32\n  store i32 " + std::to_string(initial.value) + ", ptr " + slot + "\n";
                        continue;
                    }

                    if (!ast.template is<intermediate::ReturnStmt>(statement_id))
                        return std::unexpected(unsupported("Only local declarations and return statements are supported"));
                    if (has_return) return std::unexpected(unsupported("A function can contain only one return statement"));

                    const auto& statement = ast.template get<intermediate::ReturnStmt>(statement_id);
                    if (ast.template is<intermediate::IntegerExpr>(statement.value)) {
                        const auto& value = ast.template get<intermediate::IntegerExpr>(statement.value);
                        if (value.value < std::numeric_limits<i32>::min() || value.value > std::numeric_limits<i32>::max())
                            return std::unexpected(unsupported("Return value does not fit in i32"));
                        ir += "  ret i32 " + std::to_string(value.value) + "\n";
                    } else if (ast.template is<intermediate::NameExpr>(statement.value)) {
                        const auto& value = ast.template get<intermediate::NameExpr>(statement.value);
                        const auto spelling = std::string(tokens.string_interner().find(value.name));
                        const auto local = locals.find(spelling);
                        if (local == locals.end()) return std::unexpected(unsupported("Unknown local variable: " + spelling));
                        const auto loaded = "%value" + std::to_string(temporary_index++);
                        ir += "  " + loaded + " = load i32, ptr " + local->second + "\n  ret i32 " + loaded + "\n";
                    } else {
                        return std::unexpected(unsupported("Return value must be an integer literal or local name"));
                    }
                    has_return = true;
                }

                if (!has_return) return std::unexpected(unsupported("Every function must return a value"));
                ir += "\n}\n\n";
            }

            if (!found_main) return std::unexpected(unsupported("Program must define fn main() -> i32"));
            return ir;
        }

        core::Result<void> invoke_clang(const std::filesystem::path& llvm_ir,
                                        const std::filesystem::path& output) {
#ifdef _WIN32
            const std::wstring clang = std::filesystem::path(CATALYST_CLANG_EXECUTABLE).wstring();
            const std::wstring input = llvm_ir.wstring();
            const std::wstring destination = output.wstring();
            std::vector<std::wstring> arguments{clang, input, L"-o", destination, L"-fuse-ld=lld", L"-Wno-override-module"};
            std::vector<const wchar_t*> argv;
            argv.reserve(arguments.size() + 1);
            for (const auto& argument : arguments) argv.push_back(argument.c_str());
            argv.push_back(nullptr);

            const intptr_t status = _wspawnv(_P_WAIT, clang.c_str(), argv.data());
            if (status != 0)
                return std::unexpected(unsupported("LLVM clang failed to create the executable"));
            return {};
#else
            return std::unexpected(unsupported("The configured LLVM executable driver is Windows-only"));
#endif
        }
    } // namespace

    template<typename AST>
    core::Result<void> compile(const intermediate::ParseResult<AST>& parsed,
                               const frontend::TokenBuffer& tokens,
                               const std::filesystem::path& output) {
        auto ir = lower(parsed.ast, tokens);
        if (!ir) return std::unexpected(ir.error());

        std::error_code filesystem_error;
        if (!output.parent_path().empty())
            std::filesystem::create_directories(output.parent_path(), filesystem_error);
        if (filesystem_error)
            return std::unexpected(unsupported("Could not create the output directory: " + filesystem_error.message()));

        auto ir_path = output;
        ir_path += ".tmp.ll";
        {
            std::ofstream file(ir_path, std::ios::binary);
            if (!file) return std::unexpected(unsupported("Could not write temporary LLVM IR"));
            file << *ir;
            if (!file) return std::unexpected(unsupported("Failed while writing temporary LLVM IR"));
        }

        auto result = invoke_clang(ir_path, output);
        std::filesystem::remove(ir_path, filesystem_error);
        return result;
    }

    template core::Result<void> compile(const intermediate::ParseResult<intermediate::AbstractSyntaxTree<
        intermediate::IntegerExpr, intermediate::NameExpr, intermediate::VariableDecl,
        intermediate::ReturnStmt, intermediate::FunctionDecl>>&,
        const frontend::TokenBuffer&, const std::filesystem::path&);

} // namespace backend
