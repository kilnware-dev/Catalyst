#pragma once

#include "intermediate/parser.hpp"
#include "intermediate/constant_expression.hpp"
#include "intermediate/expr/initializer_list.hpp"

#include <limits>
#include <optional>
#include <vector>

namespace intermediate {

    struct VariableDeclGroup {
        using Kind = frontend::Token::Kind;

        static constexpr auto grammar = grammar::token<Kind::none>();

        std::vector<Expr::ID> declarations;
    };

    struct VariableDecl {
        using Name = decltype(frontend::Token::text);

        TypeSyntax type{};
        Name name{};
        core::SourceSpan name_span{};
        std::optional<Expr::ID> initializer;
        std::vector<Expr::ID> direct_arguments;
        bool has_direct_initializer = false;
        bool is_inferred = false;

        static constexpr auto grammar = grammar::type_name();

        template<typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            VariableDecl declaration = VariableDecl();
            const bool is_const = parser.match(frontend::Token::Kind::kw_const);
            if (parser.match(frontend::Token::Kind::kw_var)) {
                declaration.is_inferred = true;
                declaration.type.is_const = is_const;
                auto name = parser.expect(frontend::Token::Kind::identifier);
                if (!name) return std::unexpected(name.error());
                declaration.name = name->text;
                declaration.name_span = parser.span(*name);
                if (!parser.match(frontend::Token::Kind::punc_equal)) {
                    return std::unexpected(core::Error(core::ErrorCode::ExpectedToken, parser.current_span(),
                                                       "An inferred variable requires an initializer"));
                }
                auto initializer = detail::parse_assignment_expression(parser, ast);
                if (!initializer) return std::unexpected(initializer.error());
                declaration.initializer = *initializer;
                auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
                if (!semicolon) return std::unexpected(semicolon.error());
                return ast.template emplace<VariableDecl>(std::move(declaration));
            } else {
                if (is_const && (parser.check(frontend::Token::Kind::kw_const) ||
                                 parser.check(frontend::Token::Kind::kw_mut))) {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken,
                        parser.current_span(), "A type cannot have both const and mut qualifiers"));
                }
                auto type = detail::parse_type_name(parser);
                if (!type) return std::unexpected(type.error());
                declaration.type = std::move(*type);
                declaration.type.is_const = declaration.type.is_const || is_const;
            }

            TypeSyntax base_type = declaration.type;
            std::vector<Expr::ID> declarators;
            while (true) {
                VariableDecl current = VariableDecl();
                current.type = base_type;
                while (parser.match(frontend::Token::Kind::punc_lbracket)) {
                    auto bound = detail::parse_assignment_expression(parser, ast);
                    if (!bound) return std::unexpected(bound.error());
                    auto close = parser.expect(frontend::Token::Kind::punc_rbracket);
                    if (!close) return std::unexpected(close.error());
                    const auto count = evaluate_integer_constant(ast, *bound);
                    if (!count || *count <= 0 ||
                        static_cast<u64>(*count) > std::numeric_limits<usize>::max()) {
                        return std::unexpected(core::Error(core::ErrorCode::ExpectedToken,
                            parser.current_span(), "An array bound must be a positive integer constant expression"));
                    }
                    current.type.array_extents.push_back(static_cast<usize>(*count));
                }

                auto name = parser.expect(frontend::Token::Kind::identifier);
                if (!name) return std::unexpected(name.error());
                current.name = name->text;
                current.name_span = parser.span(*name);

                if (parser.match(frontend::Token::Kind::punc_equal)) {
                    core::Result<Expr::ID> initializer = parser.check(frontend::Token::Kind::punc_lbrace)
                        ? InitializerListExpr::parse(parser, ast)
                        : detail::parse_assignment_expression(parser, ast);
                    if (!initializer) return std::unexpected(initializer.error());
                    current.initializer = *initializer;
                } else if (parser.check(frontend::Token::Kind::punc_lbrace)) {
                    const core::SourceSpan initializer_span = parser.current_span();
                    auto direct_initializer = InitializerListExpr::parse(parser, ast);
                    if (!direct_initializer) return std::unexpected(direct_initializer.error());
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken,
                        initializer_span, "A braced initializer must be written with '='"));
                } else if (parser.match(frontend::Token::Kind::punc_lparen)) {
                    current.has_direct_initializer = true;
                    while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rparen)) {
                        auto argument = detail::parse_assignment_expression(parser, ast);
                        if (!argument) return std::unexpected(argument.error());
                        current.direct_arguments.push_back(*argument);
                        if (!parser.match(frontend::Token::Kind::punc_comma)) break;
                    }
                    auto close = parser.expect(frontend::Token::Kind::punc_rparen);
                    if (!close) return std::unexpected(close.error());
                }
                declarators.push_back(ast.template emplace<VariableDecl>(std::move(current)));
                if (!parser.match(frontend::Token::Kind::punc_comma)) break;
            }

            auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
            if (!semicolon) return std::unexpected(semicolon.error());
            if (declarators.size() == 1) return declarators.front();
            return ast.template emplace<VariableDeclGroup>(VariableDeclGroup{std::move(declarators)});
        }
    };

    namespace detail {
        template<typename AST>
        core::Result<Expr::ID> parse_variable_decl(Parser& parser, AST& ast) {
            return VariableDecl::parse(parser, ast);
        }
    }

} // namespace intermediate
