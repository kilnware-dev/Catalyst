#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct NameExpr {
        frontend::Token::Symbol name{};

        static constexpr auto grammar = grammar::sequence(
            grammar::capture<&NameExpr::name>(grammar::token<frontend::Token::Kind::identifier>())
        );
    };

} // namespace intermediate
