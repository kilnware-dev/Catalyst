#pragma once

#include "frontend/ast/expr/expression.hpp"
#include "frontend/ast/stmt/statement.hpp"
#include "frontend/ast/type/type.hpp"
#include "frontend/parser/capture.hpp"

namespace frontend::ast {

class ast_builder;

}

namespace frontend::ast::stmt {

struct For {
    Type::ID variable_type;
    IdentifierTable::Symbol variable_name;
    frontend::ast::Expression::ID initializer;
    frontend::ast::Expression::ID condition;
    frontend::ast::Expression::ID increment;
    Statement::ID body;

    static void register_grammar(frontend::grammar::Grammar& grammar);
};

}
