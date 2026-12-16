#pragma once

#include "frontend/ast/decl/declaration.hpp"
#include "frontend/ast/decl/function.hpp"
#include "frontend/ast/type/type.hpp"

#include <vector>
#include <string>
#include <utility>

namespace frontend::ast::decl {

struct Class {
    using ID = identifier<Class>;

    struct Field {
        IdentifierTable::Symbol name;
        Type::ID type;
        SourceSpan span;
    };

    ID id;
    IdentifierTable::Symbol name;
    TemplateParameterList::ID template_parameters;
    std::vector<Field> fields;
    std::vector<Function::ID> methods;
    bool exported{};
    bool incomplete{};
    Token::Kind enum_base{Token::Kind::none};
    std::vector<std::pair<IdentifierTable::Symbol, std::string>> enumerators;
    SourceSpan span;

    static void register_grammar(frontend::grammar::Grammar& grammar);
};

} // namespace frontend::ast::decl
