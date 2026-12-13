#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct ConditionalExpr {
        static constexpr bool is_expression_node = true;
        Expr::ID condition{};
        Expr::ID when_true{};
        Expr::ID when_false{};

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

    namespace detail {
        template <typename AST>
        core::Result<Expr::ID> parse_conditional_expression(Parser& parser, AST& ast, Expr::ID condition) {
            auto question = parser.expect(frontend::Token::Kind::punc_question);
            if (!question) {
                return std::unexpected(question.error());
            }

            auto when_true = parse_expression(parser, ast);
            if (!when_true) {
                return std::unexpected(when_true.error());
            }

            auto colon = parser.expect(frontend::Token::Kind::punc_colon);
            if (!colon) {
                return std::unexpected(colon.error());
            }

            auto when_false = parse_binary_expression(parser, ast, 0);
            if (!when_false) {
                return std::unexpected(when_false.error());
            }

            return ast.template emplace<ConditionalExpr>(ConditionalExpr{condition, *when_true, *when_false});
        }
    } // namespace detail

} // namespace intermediate
