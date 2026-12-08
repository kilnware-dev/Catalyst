#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct BinaryExpr {
        Expr::ID left{};
        frontend::Token::Kind operation = frontend::Token::Kind::none;
        Expr::ID right{};

        // Binary expressions are built by precedence parsing, not by the
        // single-token expression dispatcher.
        static constexpr auto grammar = intermediate::grammar::token<frontend::Token::Kind::none>();
    };

} // namespace intermediate
