#pragma once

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
        std::optional<FunctionDeclId> selected_function;
        std::optional<MemberRelocationPlan> member_relocation;

        // @GPT : like i love the idea of declaring what grammar is expected and putting it in a trie and then stepping through the trie to find whatever grammar there is (not max munch tho i think?)
        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

} // namespace intermediate
