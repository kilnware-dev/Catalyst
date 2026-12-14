#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct NameExpr {
        static constexpr bool is_expression_node = true;
        frontend::Token::Symbol name{};
        core::SourceSpan span{};

        static constexpr auto grammar = grammar::expression(grammar::token<frontend::Token::Kind::identifier>());

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto name = parser.expect(frontend::Token::Kind::identifier);
            if (!name) {
                return std::unexpected(name.error());
            }
            return ast.template emplace<NameExpr>(NameExpr{name->text, parser.span(*name)});
        }
    };

} // namespace intermediate
