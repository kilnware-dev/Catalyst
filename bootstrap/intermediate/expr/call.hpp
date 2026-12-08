#pragma once

#include "intermediate/parser.hpp"

#include <vector>

namespace intermediate {

    struct CallExpr {
        frontend::Token::Symbol callee{};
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
    };

} // namespace intermediate
