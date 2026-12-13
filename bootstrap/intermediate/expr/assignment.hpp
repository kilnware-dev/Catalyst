#pragma once

#include "intermediate/expr/function_decl.hpp"
#include "intermediate/parser.hpp"

namespace intermediate {

    struct AssignmentExpr {
        Expr::ID target{};
        frontend::Token::Kind operation = frontend::Token::Kind::punc_equal;
        Expr::ID value{};
        std::optional<FunctionDecl::ID> selected_function;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

} // namespace intermediate
