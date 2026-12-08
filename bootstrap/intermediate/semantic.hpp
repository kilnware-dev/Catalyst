#pragma once

#include "core/diagnostic.hpp"
#include "core/integer_type.hpp"
#include "expr/assignment.hpp"
#include "expr/binary.hpp"
#include "expr/call.hpp"
#include "expr/external_function.hpp"
#include "expr/function.hpp"
#include "expr/integer.hpp"
#include "expr/name.hpp"
#include "expr/return.hpp"
#include "expr/string.hpp"
#include "expr/unary.hpp"
#include "expr/variable.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace intermediate {

    namespace detail {

        inline core::SourceSpan symbol_span(frontend::Token::Symbol symbol, const frontend::TokenBuffer& tokens) {
            const std::string_view spelling = tokens.string_interner().find(symbol);
            for (const frontend::Token& token : tokens) {
                if (tokens.string_interner().find(token.text) == spelling) {
                    return {token.offset, token.length};
                }
            }
            return {};
        }

        inline void add_semantic_error(core::Diagnostics& diagnostics, core::SourceSpan span, std::string message) {
            diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, span, std::move(message));
        }

        inline std::string describe_type(const TypeSyntax& type) {
            std::string result = type.is_const ? "const " : "";
            result += type.name;
            result.append(type.pointer_depth, '*');
            return result;
        }

        inline bool supported_type(const TypeSyntax& type, bool allow_void = false) {
            if (type.pointer_depth != 0) {
                return type.name == "char" || type.name == "void" || core::find_integer_type(type.name).has_value();
            }
            if (allow_void && type.name == "void") return true;
            return type.name == "bool" || type.name == "char" || core::find_integer_type(type.name).has_value();
        }

        inline bool same_type(const TypeSyntax& left, const TypeSyntax& right) {
            return left.name == right.name && left.pointer_depth == right.pointer_depth;
        }

        template<typename AST>
        void check_call(const AST& ast, const CallExpr& call,
                        const std::unordered_map<std::string, const FunctionDecl*>& functions,
                        const std::unordered_map<std::string, TypeSyntax>& locals,
                        const frontend::TokenBuffer& tokens, core::Diagnostics& diagnostics) {
            const std::string name(tokens.string_interner().find(call.callee));
            const auto target = functions.find(name);
            if (target == functions.end()) {
                add_semantic_error(diagnostics, symbol_span(call.callee, tokens), "Unknown function: " + name);
                return;
            }
            const FunctionDecl& function = *target->second;
            if (call.arguments.size() < function.parameters.size() ||
                (!function.is_variadic && call.arguments.size() != function.parameters.size())) {
                add_semantic_error(diagnostics, symbol_span(call.callee, tokens),
                                   "Function '" + name + "' expects " + std::to_string(function.parameters.size()) +
                                   (function.is_variadic ? " or more arguments, but got " : " arguments, but got ") +
                                   std::to_string(call.arguments.size()));
            }
            const usize count = std::min(call.arguments.size(), function.parameters.size());
            for (usize index = 0; index < count; ++index) {
                const Expr::ID argument = call.arguments[index];
                const TypeSyntax& expected = function.parameters[index].type;
                bool compatible = false;
                if (ast.template is<StringExpr>(argument)) {
                    compatible = expected.name == "char" && expected.pointer_depth == 1;
                } else if (ast.template is<IntegerExpr>(argument)) {
                    const auto type = core::find_integer_type(expected.name);
                    compatible = expected.pointer_depth == 0 && type &&
                                 type->can_represent(ast.template get<IntegerExpr>(argument).value);
                } else if (ast.template is<NameExpr>(argument)) {
                    const auto local = locals.find(std::string(tokens.string_interner().find(
                        ast.template get<NameExpr>(argument).name)));
                    compatible = local != locals.end() && same_type(local->second, expected);
                }
                if (!compatible) {
                    add_semantic_error(diagnostics, symbol_span(call.callee, tokens),
                                       "Argument " + std::to_string(index + 1) + " to '" + name +
                                       "' does not match parameter type " + describe_type(expected));
                }
            }
        }

        template<typename AST>
        core::Diagnostics analyze_semantics(const AST& ast, const frontend::TokenBuffer& tokens) {
            core::Diagnostics diagnostics;
            const auto& interner = tokens.string_interner();
            std::unordered_map<std::string, const FunctionDecl*> functions;
            std::unordered_set<std::string> defined_functions;

            for (const FunctionDecl& function : ast.template pool<FunctionDecl>()) {
                const std::string name(interner.find(function.name));
                const auto [found, inserted] = functions.emplace(name, &function);
                if (!inserted) {
                    const FunctionDecl& previous = *found->second;
                    bool compatible = same_type(previous.return_type, function.return_type) &&
                                      previous.parameters.size() == function.parameters.size();
                    if (compatible) {
                        for (usize index = 0; index < function.parameters.size(); ++index) {
                            compatible = compatible && same_type(previous.parameters[index].type,
                                                                 function.parameters[index].type);
                        }
                    }
                    if (!compatible) {
                        add_semantic_error(diagnostics, symbol_span(function.name, tokens),
                                           "Conflicting declarations for function: " + name);
                    }
                }

                if (function.is_definition && !defined_functions.insert(name).second) {
                    add_semantic_error(diagnostics, symbol_span(function.name, tokens),
                                       "Duplicate function definition: " + name);
                }

                if (!supported_type(function.return_type, true)) {
                    add_semantic_error(diagnostics, symbol_span(function.name, tokens),
                                       "Unsupported return type: " + describe_type(function.return_type));
                }
                for (const FunctionParameter& parameter : function.parameters) {
                    if (!supported_type(parameter.type)) {
                        add_semantic_error(diagnostics, symbol_span(parameter.name, tokens),
                                           "Unsupported parameter type: " + describe_type(parameter.type));
                    }
                }
            }

            for (const FunctionDecl& function : ast.template pool<FunctionDecl>()) {
                if (!function.is_definition) continue;

                const std::string function_name(interner.find(function.name));
                std::unordered_map<std::string, TypeSyntax> locals;
                for (const FunctionParameter& parameter : function.parameters) {
                    const std::string name(interner.find(parameter.name));
                    if (!locals.emplace(name, parameter.type).second) {
                        add_semantic_error(diagnostics, symbol_span(parameter.name, tokens),
                                           "Duplicate parameter name: " + name);
                    }
                }

                bool saw_return = false;
                for (const Expr::ID statement_id : function.body) {
                    if (saw_return) {
                        add_semantic_error(diagnostics, symbol_span(function.name, tokens),
                                           "A statement cannot follow return");
                        break;
                    }

                    if (ast.template is<VariableDecl>(statement_id)) {
                        const VariableDecl& declaration = ast.template get<VariableDecl>(statement_id);
                        const std::string name(interner.find(declaration.name));
                        if (!supported_type(declaration.type)) {
                            add_semantic_error(diagnostics, symbol_span(declaration.name, tokens),
                                               "Unsupported local type: " + describe_type(declaration.type));
                        }
                        if (!locals.emplace(name, declaration.type).second) {
                            add_semantic_error(diagnostics, symbol_span(declaration.name, tokens),
                                               "Duplicate local variable: " + name);
                        }
                        if (ast.template is<IntegerExpr>(declaration.initializer) &&
                            declaration.type.pointer_depth == 0) {
                            const auto integer_type = core::find_integer_type(declaration.type.name);
                            const auto& literal = ast.template get<IntegerExpr>(declaration.initializer);
                            if (integer_type && !integer_type->can_represent(literal.value)) {
                                add_semantic_error(diagnostics, symbol_span(declaration.name, tokens),
                                                   "Integer literal does not fit in " + describe_type(declaration.type));
                            }
                        } else if (ast.template is<StringExpr>(declaration.initializer) &&
                                   declaration.type.pointer_depth == 0) {
                            add_semantic_error(diagnostics, symbol_span(declaration.name, tokens),
                                               "A string literal requires a pointer destination");
                        }
                        continue;
                    }

                    if (ast.template is<CallExpr>(statement_id)) {
                        check_call(ast, ast.template get<CallExpr>(statement_id), functions, locals, tokens, diagnostics);
                        continue;
                    }
                    if (ast.template is<BinaryExpr>(statement_id) || ast.template is<UnaryExpr>(statement_id) ||
                        ast.template is<AssignmentExpr>(statement_id)) continue;
                    if (!ast.template is<ReturnStmt>(statement_id)) {
                        add_semantic_error(diagnostics, symbol_span(function.name, tokens),
                                           "Unsupported statement in function: " + function_name);
                        continue;
                    }

                    const ReturnStmt& statement = ast.template get<ReturnStmt>(statement_id);
                    if (ast.template is<IntegerExpr>(statement.value)) {
                        const auto integer_type = core::find_integer_type(function.return_type.name);
                        const auto& literal = ast.template get<IntegerExpr>(statement.value);
                        if (function.return_type.pointer_depth != 0 || !integer_type ||
                            !integer_type->can_represent(literal.value)) {
                            add_semantic_error(diagnostics, symbol_span(function.name, tokens),
                                               "Return value does not match " + describe_type(function.return_type));
                        }
                    } else if (ast.template is<NameExpr>(statement.value)) {
                        const auto& value = ast.template get<NameExpr>(statement.value);
                        const std::string name(interner.find(value.name));
                        const auto local = locals.find(name);
                        if (local == locals.end()) {
                            add_semantic_error(diagnostics, symbol_span(value.name, tokens),
                                               "Unknown local variable: " + name);
                        } else if (!same_type(local->second, function.return_type)) {
                            add_semantic_error(diagnostics, symbol_span(value.name, tokens),
                                               "Cannot return " + describe_type(local->second) + " from a function returning " +
                                                   describe_type(function.return_type));
                        }
                    } else if (ast.template is<CallExpr>(statement.value)) {
                        const auto& call = ast.template get<CallExpr>(statement.value);
                        check_call(ast, call, functions, locals, tokens, diagnostics);
                        const std::string callee(interner.find(call.callee));
                        const auto target = functions.find(callee);
                        if (target == functions.end()) {
                            add_semantic_error(diagnostics, symbol_span(call.callee, tokens),
                                               "Unknown function: " + callee);
                        } else if (!same_type(target->second->return_type, function.return_type)) {
                            add_semantic_error(diagnostics, symbol_span(call.callee, tokens),
                                               "Call result type does not match the function return type");
                        }
                    } else if (ast.template is<BinaryExpr>(statement.value)) {
                        if (function.return_type.pointer_depth != 0 ||
                            (!core::find_integer_type(function.return_type.name) && function.return_type.name != "bool")) {
                            add_semantic_error(diagnostics, symbol_span(function.name, tokens),
                                               "A numeric expression cannot return " + describe_type(function.return_type));
                        }
                    } else if (ast.template is<UnaryExpr>(statement.value)) {
                        if (function.return_type.pointer_depth != 0 ||
                            (!core::find_integer_type(function.return_type.name) && function.return_type.name != "bool")) {
                            add_semantic_error(diagnostics, symbol_span(function.name, tokens),
                                               "A unary expression cannot return " + describe_type(function.return_type));
                        }
                    } else if (ast.template is<AssignmentExpr>(statement.value)) {
                        const AssignmentExpr& assignment = ast.template get<AssignmentExpr>(statement.value);
                        if (ast.template is<NameExpr>(assignment.target)) {
                            const auto& target_name = ast.template get<NameExpr>(assignment.target);
                            const std::string name(interner.find(target_name.name));
                            const auto local = locals.find(name);
                            if (local == locals.end() || !same_type(local->second, function.return_type)) {
                                add_semantic_error(diagnostics, symbol_span(target_name.name, tokens),
                                                   "Assignment result does not match the function return type");
                            }
                        }
                    } else {
                        add_semantic_error(diagnostics, symbol_span(function.name, tokens),
                                           "Unsupported return expression");
                    }
                    saw_return = true;
                }

                if (!saw_return && function.return_type.name != "void") {
                    add_semantic_error(diagnostics, symbol_span(function.name, tokens),
                                       "Every non-void function must return a value");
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
