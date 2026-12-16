#pragma once

#include "core/identifier_table.hpp"
#include "frontend/ast/expr/expression.hpp"
#include "frontend/ast/decl/function_instance.hpp"
#include "frontend/parser/capture.hpp"

#include <vector>

namespace frontend::ast {
class ast_builder;
}

namespace frontend::ast::expr {

struct Call {
    IdentifierTable::Symbol source_name;
    decl::FunctionInstance::ID callee;
    std::vector<Expression::ID> arguments;
    Expression::ID receiver;
    bool mutable_receiver{};
    Expression::ID callee_expression;
    IdentifierTable::Symbol unqualified_name;

    static void register_grammar(frontend::grammar::Grammar& grammar);
    static Expression::ID analyze(ast_builder& builder, const frontend::Match& match);
};

} // namespace frontend::ast::expr
