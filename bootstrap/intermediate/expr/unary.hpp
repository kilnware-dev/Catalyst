#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct UnaryExpr {
        frontend::Token::Kind operation = frontend::Token::Kind::none;
        Expr::ID operand{};

        static constexpr auto grammar = intermediate::grammar::token<frontend::Token::Kind::none>();
    };

} // namespace intermediate
