#pragma once

#include "intermediate/expr/function.hpp"

namespace intermediate {

    struct ExternalFunctionDecl {
        static constexpr auto grammar = grammar::declaration(grammar::token<frontend::Token::Kind::kw_extern>());

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            return FunctionDecl::parse(parser, ast);
        }
    };

} // namespace intermediate
