#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct AssignmentExpr {
        Expr::ID target{};
        frontend::Token::Kind operation = frontend::Token::Kind::punc_equal;
        Expr::ID value{};

        static constexpr auto grammar = intermediate::grammar::token<frontend::Token::Kind::none>();
    };

} // namespace intermediate
