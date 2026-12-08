#pragma once

#include "core/diagnostic.hpp"
#include "core/integer_type.hpp"
#include "expr/function.hpp"
#include "expr/integer.hpp"
#include "expr/name.hpp"
#include "expr/return.hpp"
#include "expr/variable.hpp"

#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace intermediate {

    namespace detail {

        inline core::SourceSpan symbol_span(frontend::Token::Symbol symbol, const frontend::TokenBuffer& tokens) {
            const StringInterner& interner = tokens.string_interner();
            const std::string_view spelling = interner.find(symbol);
            for (const frontend::Token& token : tokens) {
                if (interner.find(token.text) == spelling) {
                    return core::SourceSpan{token.offset, token.length};
                }
            }
            return core::SourceSpan();
        }

        inline void add_semantic_error(core::Diagnostics& diagnostics, core::SourceSpan span, std::string message) {
            diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, span, std::move(message));
        }

        template<typename AST>
        core::Diagnostics analyze_semantics(const AST& ast, const frontend::TokenBuffer& tokens) {
            core::Diagnostics diagnostics = core::Diagnostics();
            const StringInterner& interner = tokens.string_interner();
            std::unordered_set<std::string> function_names = std::unordered_set<std::string>();

            for (const FunctionDecl& function : ast.template pool<FunctionDecl>()) {
                const std::string function_name = std::string(interner.find(function.name));
                const core::SourceSpan function_span = symbol_span(function.name, tokens);
                if (!function_names.insert(function_name).second) {
                    add_semantic_error(diagnostics, function_span, "Duplicate function definition: " + function_name);
                }

                const std::string return_name = std::string(interner.find(function.return_type));
                const std::optional<core::IntegerType> return_type = core::find_integer_type(return_name);
                if (!return_type) {
                    add_semantic_error(diagnostics, symbol_span(function.return_type, tokens),
                                       "Unsupported function return type: " + return_name);
                }

                std::unordered_map<std::string, std::string> locals = std::unordered_map<std::string, std::string>();
                for (const FunctionParameter& parameter : function.parameters) {
                    const std::string parameter_name = std::string(interner.find(parameter.name));
                    const std::string parameter_type = std::string(interner.find(parameter.type));
                    if (!core::find_integer_type(parameter_type)) {
                        add_semantic_error(diagnostics, symbol_span(parameter.type, tokens),
                                           "Unsupported parameter type: " + parameter_type);
                    }
                    if (!locals.emplace(parameter_name, parameter_type).second) {
                        add_semantic_error(diagnostics, symbol_span(parameter.name, tokens),
                                           "Duplicate parameter name: " + parameter_name);
                    }
                }

                bool saw_return = false;
                for (const Expr::ID statement_id : function.body) {
                    if (saw_return) {
                        add_semantic_error(diagnostics, function_span, "A statement cannot follow return");
                        break;
                    }

                    if (ast.template is<VariableDecl>(statement_id)) {
                        const VariableDecl& declaration = ast.template get<VariableDecl>(statement_id);
                        const std::string variable_name = std::string(interner.find(declaration.name));
                        const std::string declared_type = std::string(interner.find(declaration.type));
                        const core::SourceSpan variable_span = symbol_span(declaration.name, tokens);
                        const std::optional<core::IntegerType> integer_type = core::find_integer_type(declared_type);

                        if (!integer_type) {
                            add_semantic_error(diagnostics, symbol_span(declaration.type, tokens),
                                               "Unsupported local variable type: " + declared_type);
                        }

                        if (ast.template is<IntegerExpr>(declaration.initializer)) {
                            const IntegerExpr& initializer = ast.template get<IntegerExpr>(declaration.initializer);
                            if (integer_type && !integer_type->can_represent(initializer.value)) {
                                add_semantic_error(diagnostics, variable_span,
                                                   "Integer literal does not fit in " + declared_type);
                            }
                        } else if (ast.template is<NameExpr>(declaration.initializer)) {
                            const NameExpr& initializer = ast.template get<NameExpr>(declaration.initializer);
                            const std::string initializer_name = std::string(interner.find(initializer.name));
                            const auto found = locals.find(initializer_name);
                            if (found == locals.end()) {
                                add_semantic_error(diagnostics, symbol_span(initializer.name, tokens),
                                                   "Unknown local variable: " + initializer_name);
                            } else if (found->second != declared_type) {
                                add_semantic_error(diagnostics, symbol_span(initializer.name, tokens),
                                                   "Cannot initialize " + declared_type + " from " + found->second +
                                                       "; this conversion is not supported by the bootstrap compiler");
                            }
                        } else {
                            add_semantic_error(diagnostics, variable_span,
                                               "Initializer expression is not supported by the bootstrap compiler");
                        }

                        if (!locals.emplace(variable_name, declared_type).second) {
                            add_semantic_error(diagnostics, variable_span, "Duplicate local variable: " + variable_name);
                        }
                        continue;
                    }

                    if (!ast.template is<ReturnStmt>(statement_id)) {
                        add_semantic_error(diagnostics, function_span,
                                           "Only local declarations and return statements are supported");
                        continue;
                    }

                    const ReturnStmt& statement = ast.template get<ReturnStmt>(statement_id);
                    if (ast.template is<IntegerExpr>(statement.value)) {
                        const IntegerExpr& value = ast.template get<IntegerExpr>(statement.value);
                        if (return_type && !return_type->can_represent(value.value)) {
                            add_semantic_error(diagnostics, function_span,
                                               "Integer literal does not fit in " + return_name);
                        }
                    } else if (ast.template is<NameExpr>(statement.value)) {
                        const NameExpr& value = ast.template get<NameExpr>(statement.value);
                        const std::string value_name = std::string(interner.find(value.name));
                        const auto found = locals.find(value_name);
                        if (found == locals.end()) {
                            add_semantic_error(diagnostics, symbol_span(value.name, tokens),
                                               "Unknown local variable: " + value_name);
                        } else if (found->second != return_name) {
                            add_semantic_error(diagnostics, symbol_span(value.name, tokens),
                                               "Cannot return " + found->second + " from a function returning " +
                                                   return_name + "; this conversion is not supported by the bootstrap compiler");
                        }
                    } else {
                        add_semantic_error(diagnostics, function_span,
                                           "Return expression is not supported by the bootstrap compiler");
                    }
                    saw_return = true;
                }

                if (!saw_return) {
                    add_semantic_error(diagnostics, function_span, "Every function must return a value");
                }
            }

            return diagnostics;
        }

    } // namespace detail

    template<typename AST>
    core::Diagnostics analyze(const AST& ast, const frontend::TokenBuffer& tokens) {
        return detail::analyze_semantics(ast, tokens);
    }

} // namespace intermediate
