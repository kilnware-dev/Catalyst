#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct VariableDecl {
        using Name = decltype(frontend::Token::text);

        Name type{};
        Name name{};
        Expr::ID initializer{};

        static constexpr auto type_rule = intermediate::grammar::capture<&VariableDecl::type>(
            intermediate::grammar::type_name());

        static constexpr auto name_rule = intermediate::grammar::capture<&VariableDecl::name>(
            intermediate::grammar::token<frontend::Token::Kind::identifier>());

        static constexpr auto equals_token = intermediate::grammar::token<frontend::Token::Kind::punc_equal>();

        static constexpr auto initializer_rule = intermediate::grammar::capture<&VariableDecl::initializer>(
            intermediate::grammar::expression());

        static constexpr auto semicolon_token = intermediate::grammar::token<frontend::Token::Kind::punc_semicolon>();

        static constexpr auto grammar = intermediate::grammar::sequence(
            type_rule,
            name_rule,
            equals_token,
            initializer_rule,
            semicolon_token
        );
    };

} // namespace intermediate
