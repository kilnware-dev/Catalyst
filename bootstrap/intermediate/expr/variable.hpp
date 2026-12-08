#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct VariableDecl {
        using Name = decltype(frontend::Token::text);

        TypeSyntax type{};
        Name name{};
        Expr::ID initializer{};

        static constexpr auto type_rule = grammar::capture<&VariableDecl::type>(
            grammar::type_name());

        static constexpr auto name_rule = grammar::capture<&VariableDecl::name>(
            grammar::token<frontend::Token::Kind::identifier>());

        static constexpr auto equals_token = grammar::token<frontend::Token::Kind::punc_equal>();

        static constexpr auto initializer_rule = grammar::capture<&VariableDecl::initializer>(
            grammar::expression());

        static constexpr auto semicolon_token = grammar::token<frontend::Token::Kind::punc_semicolon>();

        static constexpr auto grammar = grammar::sequence(
            type_rule,
            name_rule,
            equals_token,
            initializer_rule,
            semicolon_token
        );
    };

} // namespace intermediate
