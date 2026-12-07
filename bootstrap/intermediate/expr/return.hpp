#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct ReturnStmt {
        Expr::ID value{};

        static constexpr auto grammar = intermediate::grammar::sequence(
            intermediate::grammar::token<frontend::Token::Kind::kw_return>(),
            intermediate::grammar::capture<&ReturnStmt::value>(intermediate::grammar::expression()),
            intermediate::grammar::token<frontend::Token::Kind::punc_semicolon>()
        );
    };

} // namespace intermediate
