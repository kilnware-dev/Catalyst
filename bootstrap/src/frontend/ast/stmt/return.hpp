#pragma once

#include "frontend/ast/expr/expression.hpp"
#include "frontend/ast/stmt/statement.hpp"
#include "frontend/parser/capture.hpp"

namespace frontend::ast {

class ast_builder;
} // namespace frontend::ast

namespace frontend::ast::stmt {

struct Return {
    frontend::ast::Expression::ID expression;
    bool raised{};

    static void register_grammar(frontend::grammar::Grammar& grammar);
    static Statement::ID analyze(ast_builder& builder, const frontend::Match& match);
};

} // namespace frontend::ast::stmt
