#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct CastExpr {
        static constexpr bool is_expression_node = true;
        TypeSyntax target_type;
        core::SourceSpan target_type_span{};
        Expr::ID operand{};

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

} // namespace intermediate
