#pragma once

#include "intermediate/parser.hpp"

#include <optional>
#include <utility>

namespace intermediate {

    struct ReturnStmt {
        std::optional<Expr::ID> value;

        static constexpr bool is_statement = true;
        static constexpr auto grammar = grammar::statement(grammar::token<frontend::Token::Kind::kw_return>());

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto keyword = parser.expect(frontend::Token::Kind::kw_return);
            if (!keyword) {
                return std::unexpected(keyword.error());
            }

            ReturnStmt statement = ReturnStmt();
            if (!parser.check(frontend::Token::Kind::punc_semicolon)) {
                auto value = detail::parse_expression(parser, ast);
                if (!value) {
                    return std::unexpected(value.error());
                }
                statement.value = *value;
            }
            auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
            if (!semicolon) {
                return std::unexpected(semicolon.error());
            }
            return ast.template emplace<ReturnStmt>(std::move(statement));
        }
    };

} // namespace intermediate
