#pragma once

#include "frontend/ast/expr/expression.hpp"
#include "frontend/ast/stmt/statement.hpp"
#include "frontend/parser/capture.hpp"

namespace frontend::ast::stmt {

struct Break {
    static void register_grammar(frontend::grammar::Grammar& grammar);
};

struct Continue {
    static void register_grammar(frontend::grammar::Grammar& grammar);
};

struct While {
    frontend::ast::Expression::ID condition;
    Statement::ID body;

    static void register_grammar(frontend::grammar::Grammar& grammar);
};

}
