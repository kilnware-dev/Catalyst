#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct CastExpr {
        TypeSyntax target_type;
        Expr::ID operand{};

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

} // namespace intermediate
