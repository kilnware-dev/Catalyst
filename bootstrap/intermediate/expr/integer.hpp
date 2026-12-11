#pragma once

#include "core/types.hpp"
#include "intermediate/parser.hpp"

namespace intermediate {

    struct NullptrExpr {
        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_nullptr>();

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto token = parser.expect(frontend::Token::Kind::kw_nullptr);
            if (!token) return std::unexpected(token.error());
            return ast.template emplace<NullptrExpr>();
        }
    };

    struct BooleanExpr {
        bool value = false;
        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_true>();

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            const bool value = parser.match(frontend::Token::Kind::kw_true);
            if (!value && !parser.match(frontend::Token::Kind::kw_false)) {
                return std::unexpected(
                    core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(), "Expected a boolean literal"));
            }
            return ast.template emplace<BooleanExpr>(BooleanExpr{value});
        }
    };

    struct FalseExpr {
        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_false>();

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto token = parser.expect(frontend::Token::Kind::kw_false);
            if (!token) {
                return std::unexpected(token.error());
            }
            return ast.template emplace<BooleanExpr>(BooleanExpr{false});
        }
    };

    struct IntegerExpr {
        u64 value;

        static constexpr auto grammar = grammar::sequence(
            grammar::capture<&IntegerExpr::value>(grammar::token<frontend::Token::Kind::number_literal>()));
    };

} // namespace intermediate
