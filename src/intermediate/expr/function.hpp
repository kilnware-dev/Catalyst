#pragma once

#include "intermediate/parser.hpp"

#include <vector>

namespace intermediate {

    struct FunctionDecl {
        using Name = decltype(frontend::Token::text);

        Name name{};
        Name return_type{};
        std::vector<Expr::ID> body;

        static constexpr auto grammar = intermediate::grammar::sequence(
            intermediate::grammar::token<frontend::Token::Kind::kw_fn>(),
            intermediate::grammar::capture<&FunctionDecl::name>(intermediate::grammar::token<frontend::Token::Kind::identifier>()),
            intermediate::grammar::token<frontend::Token::Kind::punc_lparen>(),
            intermediate::grammar::token<frontend::Token::Kind::punc_rparen>(),
            intermediate::grammar::token<frontend::Token::Kind::punc_arrow>(),
            intermediate::grammar::capture<&FunctionDecl::return_type>(intermediate::grammar::type_name()),
            intermediate::grammar::capture<&FunctionDecl::body>(intermediate::grammar::compound_block())
        );
    };

} // namespace intermediate
