#pragma once

#include "core/identifier.hpp"
#include "core/identifier_table.hpp"
#include "frontend/ast/decl/declaration.hpp"
#include "frontend/ast/stmt/statement.hpp"
#include "frontend/ast/type/type.hpp"
#include "frontend/parser/capture.hpp"

#include <vector>

namespace frontend::ast {

class ast_builder;

struct TemplateParameterList {
    using ID = identifier<TemplateParameterList>;

    std::vector<IdentifierTable::Symbol> names;
};

struct ParameterList {
    using ID = identifier<ParameterList>;

    std::vector<Type::ID> types;
    std::vector<IdentifierTable::Symbol> names;
};

struct Constraint {
    using ID = identifier<Constraint>;

    enum class Kind : u08 {
        True,
        False,
        Predicate,
        Conjunction,
        Disjunction
    };

    Kind kind;
    usize payload_index;
};

enum class FunctionOrigin : u08 {
    Ordinary,
    Template
};
} // namespace frontend::ast

namespace frontend::ast::decl {

struct Function {
    using ID = identifier<Function>;

    ID id;
    IdentifierTable::Symbol name;
    TemplateParameterList::ID template_parameters;
    ParameterList::ID parameters;
    Type::ID return_type;
    Constraint::ID explicit_constraint;
    Statement::ID body;
    FunctionOrigin origin;

    static void register_grammar(frontend::grammar::Grammar& grammar);
    static Declaration::ID analyze(ast_builder& builder, const frontend::parser::Match& match);
};

} // namespace frontend::ast::decl
