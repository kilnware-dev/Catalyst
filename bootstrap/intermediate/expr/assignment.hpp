#pragma once

#include "intermediate/expr/function_decl.hpp"
#include "intermediate/parser.hpp"

namespace intermediate {

    struct AssignmentExpr {
        static constexpr bool is_expression_node = true;
        Expr::ID target{};
        frontend::Token::Kind operation = frontend::Token::Kind::punc_equal;
        Expr::ID value{};

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

} // namespace intermediate
