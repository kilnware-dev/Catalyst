#pragma once

#include "frontend/ast/expr/expression.hpp"
#include "frontend/ast/type/type.hpp"
#include "frontend/grammar/production.hpp"

namespace frontend::ast::expr {

struct SizeOf {
    Type::ID type;

    static void register_grammar(frontend::grammar::Grammar& grammar);
};

struct AlignOf {
    Type::ID type;

    static void register_grammar(frontend::grammar::Grammar& grammar);
};

} // namespace frontend::ast::expr
