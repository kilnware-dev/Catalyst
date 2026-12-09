#pragma once

#include "intermediate/parser.hpp"

#include <optional>
#include <string>

namespace intermediate {

    struct UnaryExpr {
        frontend::Token::Kind operation = frontend::Token::Kind::none;
        Expr::ID operand{};
        bool is_postfix = false;
        std::optional<std::string> selected_link_name;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

} // namespace intermediate
