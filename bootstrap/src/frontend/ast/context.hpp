#pragma once

#include "frontend/ast/storage.hpp"
#include "frontend/ast/type/type.hpp"
#include "frontend/ast/decl/function_instance.hpp"
#include "core/identifier_table.hpp"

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

struct TypeAlias {
    IdentifierTable::Symbol name;
    Type::ID target;
    SourceSpan span;
    bool exported{};
    std::vector<Type::ID> alternatives;
};

struct NamedConcept {
    IdentifierTable::Symbol name;
    SourceSpan span;
    bool exported{};
    TemplateParameterList::ID parameters;
    std::vector<decl::Function::OperationRequirement> requirements;
};

struct ast_context {
    ExpressionStorage expressions;
    StatementStorage statements;
    DeclarationStorage declarations;
    TypeStorage types;
    TypeSyntaxStorage type_syntax;
    std::vector<TemplateParameterList> template_parameter_lists;
    std::vector<ParameterList> parameter_lists;
    std::vector<ResolvedReference> resolved_references;
    std::vector<ResolvedCall> resolved_calls;
    std::vector<TypeAlias> type_aliases;
    std::vector<NamedConcept> concepts;
};

} // namespace frontend::ast
