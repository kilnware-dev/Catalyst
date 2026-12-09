#pragma once

#include "intermediate/parser.hpp"

#include <optional>
#include <string>

namespace intermediate {

    struct BinaryExpr {
        Expr::ID left{};
        frontend::Token::Kind operation = frontend::Token::Kind::none;
        Expr::ID right{};
        std::optional<std::string> selected_link_name;

        // Binary expressions are built by precedence parsing, not by the
        // single-token expression dispatcher.
        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

} // namespace intermediate
