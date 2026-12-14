#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct StringExpr {
        static constexpr bool is_expression_node = true;
        frontend::Token::Symbol value{};

        static constexpr auto grammar = grammar::expression(grammar::token<frontend::Token::Kind::string_literal>());

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            const usize start = parser.current_span().offset;
            auto token = parser.expect(frontend::Token::Kind::string_literal);
            if (!token) {
                return std::unexpected(token.error());
            }
            Expr::ID result = ast.template emplace<StringExpr>(StringExpr{token->text});
            result.span = parser.span_from(start);
            return result;
        }
    };

} // namespace intermediate
