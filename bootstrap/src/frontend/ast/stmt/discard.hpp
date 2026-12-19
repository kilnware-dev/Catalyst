#pragma once

#include "frontend/ast/expr/expression.hpp"
#include "frontend/ast/stmt/statement.hpp"
#include "frontend/parser/capture.hpp"

namespace frontend::ast::stmt {

struct Discard {
    frontend::ast::Expression::ID expression;
    bool abandon{};

    static void register_grammar(frontend::grammar::Grammar& grammar);
};

}
