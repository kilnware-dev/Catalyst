#pragma once

#include "core/identifier_table.hpp"
#include "frontend/ast/expr/expression.hpp"
#include "frontend/parser/capture.hpp"

namespace frontend::ast {
class ast_builder;
}

namespace frontend::ast::expr {

struct Integer {
    IdentifierTable::Symbol digits;

    static void register_grammar(frontend::grammar::Grammar& grammar);
    static Expression::ID analyze(ast_builder& builder, const frontend::parser::Match& match);
};

} // namespace frontend::ast::expr
