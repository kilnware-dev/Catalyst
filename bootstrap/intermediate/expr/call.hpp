#pragma once

#include "intermediate/parser.hpp"

#include <vector>

namespace intermediate {

    struct CallExpr {
        frontend::Token::Symbol callee{};
        std::vector<Expr::ID> arguments;

        static constexpr auto grammar = intermediate::grammar::sequence(
            intermediate::grammar::capture<&CallExpr::callee>(
                intermediate::grammar::token<frontend::Token::Kind::identifier>()),
            intermediate::grammar::token<frontend::Token::Kind::punc_lparen>(),
            intermediate::grammar::capture<&CallExpr::arguments>(
                intermediate::grammar::delimited_list<frontend::Token::Kind::punc_comma,
                                                      frontend::Token::Kind::punc_rparen>(
                    intermediate::grammar::expression())),
            intermediate::grammar::token<frontend::Token::Kind::punc_rparen>()
        );
    };

} // namespace intermediate
