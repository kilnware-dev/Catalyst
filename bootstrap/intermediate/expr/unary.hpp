#pragma once

#include "intermediate/expr/function_decl.hpp"
#include "intermediate/parser.hpp"

#include <optional>

namespace intermediate {

    struct MemberRelocationPlan {
        Expr::ID root_identity;
        Expr::ID selected_member;
    };

    struct UnaryExpr {
        frontend::Token::Kind operation = frontend::Token::Kind::none;
        Expr::ID operand{};
        bool is_postfix = false;
        std::optional<FunctionDecl::ID> selected_function;
        std::optional<MemberRelocationPlan> member_relocation;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

} // namespace intermediate
