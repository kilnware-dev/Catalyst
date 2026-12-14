#pragma once

#include "core/identifier.hpp"
#include "core/identifier_table.hpp"
#include "frontend/ast/decl/declaration.hpp"
#include "frontend/ast/expr/expression.hpp"
#include "frontend/ast/type/type.hpp"
#include "frontend/parser/capture.hpp"

namespace frontend::ast {

class ast_builder;
} // namespace frontend::ast

namespace frontend::ast::decl {

struct Variable {
    using ID = identifier<Variable>;

    IdentifierTable::Symbol name;
    Type::ID type;
    Expression::ID initializer;

    static void register_grammar(frontend::grammar::Grammar& grammar);
    static Declaration::ID analyze(ast_builder& builder, const frontend::parser::Match& match);
};

} // namespace frontend::ast::decl
