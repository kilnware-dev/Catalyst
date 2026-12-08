#pragma once

#include "intermediate/parser.hpp"

#include <vector>

namespace intermediate {

    struct CallExpr {
        frontend::Token::Symbol callee{};
        core::SourceSpan callee_span{};
        std::vector<Expr::ID> arguments;

        static constexpr auto grammar = grammar::sequence(
            grammar::capture<&CallExpr::callee>(
                grammar::token<frontend::Token::Kind::identifier>()),
            grammar::token<frontend::Token::Kind::punc_lparen>(),
            grammar::capture<&CallExpr::arguments>(
                grammar::delimited_list<frontend::Token::Kind::punc_comma,
                                                      frontend::Token::Kind::punc_rparen>(
                    grammar::expression())),
            grammar::token<frontend::Token::Kind::punc_rparen>()
        );

        template<typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            CallExpr call = CallExpr();
            auto callee = parser.expect(frontend::Token::Kind::identifier);
            if (!callee) return std::unexpected(callee.error());
            call.callee = callee->text;
            call.callee_span = parser.span(*callee);

            auto open_paren = parser.expect(frontend::Token::Kind::punc_lparen);
            if (!open_paren) return std::unexpected(open_paren.error());
            while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rparen)) {
                auto argument = detail::parse_assignment_expression(parser, ast);
                if (!argument) return std::unexpected(argument.error());
                call.arguments.push_back(*argument);
                if (!parser.match(frontend::Token::Kind::punc_comma)) break;
            }
            auto close_paren = parser.expect(frontend::Token::Kind::punc_rparen);
            if (!close_paren) return std::unexpected(close_paren.error());
            return ast.template emplace<CallExpr>(std::move(call));
        }
    };

} // namespace intermediate
