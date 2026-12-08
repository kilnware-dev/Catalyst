#pragma once

#include "core/types.hpp"
#include "intermediate/parser.hpp"

namespace intermediate {

    struct IntegerExpr {
        u64 value;

        static constexpr auto grammar = grammar::sequence(
            grammar::capture<&IntegerExpr::value>(grammar::token<frontend::Token::Kind::number_literal>())
        );
    };

} // namespace intermediate
