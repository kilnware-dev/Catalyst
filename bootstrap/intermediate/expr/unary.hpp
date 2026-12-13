#pragma once

#include "intermediate/expr/function_decl.hpp"
#include "intermediate/parser.hpp"

#include <optional>

namespace intermediate {

    struct UnaryExpr {
        static constexpr bool is_expression_node = true;
        frontend::Token::Kind operation = frontend::Token::Kind::none;
        Expr::ID operand{};
        bool is_postfix = false;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

} // namespace intermediate
