#pragma once

#include "frontend/ast/expr/expression.hpp"
#include "frontend/parser/capture.hpp"

namespace frontend::ast {

class ast_builder;

}

namespace frontend::ast::expr {

struct Boolean {
    bool value{};

    static void register_grammar(frontend::grammar::Grammar& grammar);
    static Expression::ID analyze(ast_builder& builder, const frontend::Match& match);
};

}
