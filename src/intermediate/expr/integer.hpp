#pragma once

#include "core/types.hpp"
#include "intermediate/parser.hpp"

namespace intermediate {

    struct IntegerExpr {
        i64 value;

        static constexpr auto grammar = intermediate::grammar::sequence(
            intermediate::grammar::capture<&IntegerExpr::value>(intermediate::grammar::token<frontend::Token::Kind::number_literal>())
        );
    };

} // namespace intermediate
