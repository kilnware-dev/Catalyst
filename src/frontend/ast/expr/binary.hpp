#pragma once

#include "frontend/ast/expr/expression.hpp"
#include "frontend/parser/capture.hpp"
#include "frontend/token.hpp"

namespace frontend::ast {
class ast_builder;
}

namespace frontend::ast::expr {

struct Binary {
    Expression::ID left;
    Expression::ID right;
    Token::Kind operation;

    static void register_grammar(frontend::grammar::Grammar& grammar);
    static Expression::ID analyze(ast_builder& builder, const frontend::parser::Match& match);
};

} // namespace frontend::ast::expr
