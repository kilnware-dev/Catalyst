#pragma once

#include "intermediate/parser.hpp"

#include <vector>

namespace intermediate {

    struct InitializerListExpr {
        std::vector<Expr::ID> elements;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto open = parser.expect(frontend::Token::Kind::punc_lbrace);
            if (!open) {
                return std::unexpected(open.error());
            }

            InitializerListExpr list;
            while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rbrace)) {
                core::Result<Expr::ID> element = parser.check(frontend::Token::Kind::punc_lbrace)
                                                     ? parse(parser, ast)
                                                     : detail::parse_assignment_expression(parser, ast);
                if (!element) {
                    return std::unexpected(element.error());
                }
                list.elements.push_back(*element);
                if (!parser.match(frontend::Token::Kind::punc_comma)) {
                    break;
                }
            }

            auto close = parser.expect(frontend::Token::Kind::punc_rbrace);
            if (!close) {
                return std::unexpected(close.error());
            }
            return ast.template emplace<InitializerListExpr>(std::move(list));
        }
    };

} // namespace intermediate
