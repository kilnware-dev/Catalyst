#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct VariableDecl {
        using Name = decltype(frontend::Token::text);

        Name type{};
        Name name{};
        Expr::ID initializer{};

        static constexpr auto grammar = intermediate::grammar::sequence(
            intermediate::grammar::capture<&VariableDecl::type>(intermediate::grammar::type_name()),
            intermediate::grammar::capture<&VariableDecl::name>(intermediate::grammar::token<frontend::Token::Kind::identifier>()),
            intermediate::grammar::token<frontend::Token::Kind::punc_equal>(),
            intermediate::grammar::capture<&VariableDecl::initializer>(intermediate::grammar::expression()),
            intermediate::grammar::token<frontend::Token::Kind::punc_semicolon>()
        );
    };

} // namespace intermediate
