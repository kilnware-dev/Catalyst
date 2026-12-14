#pragma once

#include "frontend/ast/storage.hpp"
#include "frontend/ast/type/type.hpp"
#include "frontend/ast/decl/function_instance.hpp"

#include <vector>

namespace frontend::ast {

struct ResolvedReference {
    Expression::ID expression;
    Declaration::ID declaration;
};

struct ResolvedCall {
    Expression::ID expression;
    decl::FunctionInstance::ID instance;
};

struct ast_context {
    ExpressionStorage expressions;
    StatementStorage statements;
    DeclarationStorage declarations;
    TypeStorage types;
    TypeSyntaxStorage type_syntax;
    std::vector<ResolvedReference> resolved_references;
    std::vector<ResolvedCall> resolved_calls;
};

} // namespace frontend::ast
