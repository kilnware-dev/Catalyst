#pragma once

#include "frontend/ast/stmt/statement.hpp"
#include "frontend/parser/capture.hpp"

#include <vector>

namespace frontend::ast {

class ast_builder;
} // namespace frontend::ast

namespace frontend::ast::stmt {

struct Block {
    std::vector<Statement::ID> statements;

    static void register_grammar(frontend::grammar::Grammar& grammar);
    static Statement::ID analyze(ast_builder& builder, const frontend::parser::Match& match);
};

} // namespace frontend::ast::stmt
