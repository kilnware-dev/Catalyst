#pragma once

#include "frontend/ast/expr/expression.hpp"
#include "frontend/parser/capture.hpp"

namespace frontend::ast::expr {

struct Unary {
    Token::Kind operation{Token::Kind::none};
    Expression::ID operand;

    static void register_grammar(frontend::grammar::Grammar& grammar);
};

}
