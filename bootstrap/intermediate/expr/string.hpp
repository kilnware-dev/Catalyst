#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct StringExpr {
        frontend::Token::Symbol value{};

        static constexpr auto grammar = intermediate::grammar::sequence(
            intermediate::grammar::capture<&StringExpr::value>(
                intermediate::grammar::token<frontend::Token::Kind::string_literal>())
        );
    };

} // namespace intermediate
