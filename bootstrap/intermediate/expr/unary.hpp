#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct UnaryExpr {
        frontend::Token::Kind operation = frontend::Token::Kind::none;
        Expr::ID operand{};
        bool is_postfix = false;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

} // namespace intermediate
