#pragma once

#include "intermediate/parser.hpp"

#include <optional>
#include <string>

namespace intermediate {

    struct MemberRelocationPlan {
        Expr::ID root_identity;
        Expr::ID selected_member;
    };

    struct UnaryExpr {
        frontend::Token::Kind operation = frontend::Token::Kind::none;
        Expr::ID operand{};
        bool is_postfix = false;
        std::optional<std::string> selected_link_name;
        std::optional<MemberRelocationPlan> member_relocation;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

} // namespace intermediate
