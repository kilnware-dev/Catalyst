#pragma once

#include "intermediate/parser.hpp"

#include <optional>

namespace intermediate {

    struct VariableDecl {
        using Name = decltype(frontend::Token::text);

        TypeSyntax type{};
        Name name{};
        core::SourceSpan name_span{};
        std::optional<Expr::ID> initializer;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();

        template<typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            VariableDecl declaration = VariableDecl();
            auto type = detail::parse_type_name(parser);
            if (!type) return std::unexpected(type.error());
            declaration.type = std::move(*type);

            auto name = parser.expect(frontend::Token::Kind::identifier);
            if (!name) return std::unexpected(name.error());
            declaration.name = name->text;
            declaration.name_span = parser.span(*name);

            if (parser.match(frontend::Token::Kind::punc_equal)) {
                auto initializer = detail::parse_expression(parser, ast);
                if (!initializer) return std::unexpected(initializer.error());
                declaration.initializer = *initializer;
            }

            auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
            if (!semicolon) return std::unexpected(semicolon.error());
            return ast.template emplace<VariableDecl>(std::move(declaration));
        }
    };

    namespace detail {
        template<typename AST>
        core::Result<Expr::ID> parse_variable_decl(Parser& parser, AST& ast) {
            return VariableDecl::parse(parser, ast);
        }
    }

} // namespace intermediate
