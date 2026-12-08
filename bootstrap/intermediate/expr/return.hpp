#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct ReturnStmt {
        Expr::ID value{};

        static constexpr auto grammar = grammar::sequence(
            grammar::token<frontend::Token::Kind::kw_return>(),
            grammar::capture<&ReturnStmt::value>(grammar::expression()),
            grammar::token<frontend::Token::Kind::punc_semicolon>()
        );
    };

} // namespace intermediate
