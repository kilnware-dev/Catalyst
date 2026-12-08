#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct StringExpr {
        frontend::Token::Symbol value{};

        static constexpr auto grammar = grammar::sequence(
            grammar::capture<&StringExpr::value>(
                grammar::token<frontend::Token::Kind::string_literal>())
        );
    };

} // namespace intermediate
