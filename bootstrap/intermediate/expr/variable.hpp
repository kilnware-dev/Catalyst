#pragma once

#include "intermediate/constant_expression.hpp"
#include "intermediate/expr/argument.hpp"
#include "intermediate/expr/function.hpp"
#include "intermediate/expr/initializer_list.hpp"
#include "intermediate/parser.hpp"

#include <limits>
#include <optional>
#include <vector>

namespace intermediate {

    struct DirectInitExpr {
        ArgumentList arguments;
    };

    struct VariableDeclGroup {
        using Kind = frontend::Token::Kind;

        std::vector<Expr::ID> declarations;
    };

    struct ArrayElementInitializationPlan {
        FunctionDecl::ID constructor_id;
        ArgumentList arguments;
    };

    struct VariableDecl {
        using Name = decltype(frontend::Token::text);

        TypeSyntax type{};
        Name name{};
        core::SourceSpan name_span{};
        std::optional<Expr::ID> initializer;
        bool is_inferred = false;
        std::optional<FunctionDecl::ID> selected_constructor_id;
        std::optional<FunctionDecl::ID> selected_array_element_constructor_id;
        std::vector<ArrayElementInitializationPlan> array_element_initialization_plan;

        static constexpr auto grammar = grammar::declaration_statement(grammar::alternative(
            grammar::sequence(grammar::optional(grammar::token<frontend::Token::Kind::kw_const>()), grammar::token<frontend::Token::Kind::kw_var>(),
                              grammar::token<frontend::Token::Kind::identifier>()),
            grammar::sequence(grammar::optional(grammar::token<frontend::Token::Kind::kw_const>()), grammar::type_name(),
                              grammar::token<frontend::Token::Kind::identifier>())));

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            VariableDecl declaration = VariableDecl();
            const bool is_const = parser.match(frontend::Token::Kind::kw_const);
            if (parser.match(frontend::Token::Kind::kw_var)) {
                declaration.is_inferred = true;
                declaration.type.qualifiers.object_constness = is_const ? ObjectConstness::const_object : ObjectConstness::mutable_object;
                auto name = parser.expect(frontend::Token::Kind::identifier);
                if (!name) {
                    return std::unexpected(name.error());
                }
                declaration.name = name->text;
                declaration.name_span = parser.span(*name);
                if (!parser.match(frontend::Token::Kind::punc_equal)) {
                    return std::unexpected(
                        core::Error(core::ErrorCode::ExpectedToken, parser.current_span(), "An inferred variable requires an initializer"));
                }
                auto initializer = detail::parse_assignment_expression(parser, ast);
                if (!initializer) {
                    return std::unexpected(initializer.error());
                }
                declaration.initializer = *initializer;
                auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
                if (!semicolon) {
                    return std::unexpected(semicolon.error());
                }
                return ast.template emplace<VariableDecl>(std::move(declaration));
            } else {
                if (is_const && (parser.check(frontend::Token::Kind::kw_const) || parser.check(frontend::Token::Kind::kw_mut))) {
                    return std::unexpected(
                        core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(), "A type cannot have both const and mut qualifiers"));
                }
                auto type = detail::parse_type_name(parser);
                if (!type) {
                    return std::unexpected(type.error());
                }
                declaration.type = std::move(*type);
                declaration.type.qualifiers.object_constness =
                    declaration.type.qualifiers.object_is_const() || is_const ? ObjectConstness::const_object : ObjectConstness::mutable_object;
            }

            TypeSyntax base_type = declaration.type;

            std::vector<Expr::ID> declarators;

            do {
                VariableDecl current = VariableDecl();
                current.type = base_type;
                auto suffixes = detail::parse_type_suffixes(parser, ast, current.type);
                if (!suffixes) {
                    return std::unexpected(suffixes.error());
                }

                auto name = parser.expect(frontend::Token::Kind::identifier);
                if (!name) {
                    return std::unexpected(name.error());
                }
                current.name = name->text;
                current.name_span = parser.span(*name);

                if (parser.match(frontend::Token::Kind::punc_equal)) {
                    core::Result<Expr::ID> initializer = parser.check(frontend::Token::Kind::punc_lbrace)
                                                             ? InitializerListExpr::parse(parser, ast)
                                                             : detail::parse_assignment_expression(parser, ast);
                    if (!initializer) {
                        return std::unexpected(initializer.error());
                    }
                    current.initializer = *initializer;
                } else if (parser.check(frontend::Token::Kind::punc_lbrace)) {
                    const core::SourceSpan initializer_span = parser.current_span();
                    auto direct_initializer = InitializerListExpr::parse(parser, ast);
                    if (!direct_initializer) {
                        return std::unexpected(direct_initializer.error());
                    }
                    return std::unexpected(
                        core::Error(core::ErrorCode::UnexpectedToken, initializer_span, "A braced initializer must be written with '='"));
                } else if (parser.match(frontend::Token::Kind::punc_lparen)) {
                    DirectInitExpr direct_initializer;
                    while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rparen)) {
                        auto argument = detail::parse_assignment_expression(parser, ast);
                        if (!argument) {
                            return std::unexpected(argument.error());
                        }
                        direct_initializer.arguments.push_back(Argument{*argument});
                        if (!parser.match(frontend::Token::Kind::punc_comma)) {
                            break;
                        }
                    }
                    auto close = parser.expect(frontend::Token::Kind::punc_rparen);
                    if (!close) {
                        return std::unexpected(close.error());
                    }
                    current.initializer = ast.template emplace<DirectInitExpr>(std::move(direct_initializer));
                }
                declarators.push_back(ast.template emplace<VariableDecl>(std::move(current)));
            } while (parser.match(frontend::Token::Kind::punc_comma));

            auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
            if (!semicolon) {
                return std::unexpected(semicolon.error());
            }
            if (declarators.size() == 1) {
                return declarators.front();
            }
            return ast.template emplace<VariableDeclGroup>(VariableDeclGroup{std::move(declarators)});
        }
    };

    namespace detail {
        template <typename AST>
        core::Result<Expr::ID> parse_variable_decl(Parser& parser, AST& ast) {
            return VariableDecl::parse(parser, ast);
        }
    } // namespace detail

} // namespace intermediate
