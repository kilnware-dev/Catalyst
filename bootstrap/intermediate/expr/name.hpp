#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct NameExpr {
        frontend::Token::Symbol name{};

        static constexpr auto grammar = intermediate::grammar::sequence(
            intermediate::grammar::capture<&NameExpr::name>(intermediate::grammar::token<frontend::Token::Kind::identifier>())
        );
    };

} // namespace intermediate
