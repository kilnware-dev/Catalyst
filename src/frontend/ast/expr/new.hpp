#pragma once

#include "frontend/ast/expr/expression.hpp"
#include "frontend/ast/type/type.hpp"
#include "frontend/parser/capture.hpp"

#include <vector>

namespace frontend::ast::expr {

struct New {
    Type::ID type;
    std::vector<Expression::ID> arguments;
    Expression::ID storage;

    static void register_grammar(frontend::grammar::Grammar& grammar);
};

}
