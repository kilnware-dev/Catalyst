#pragma once

#include "core/identifier_table.hpp"
#include "frontend/ast/expr/expression.hpp"
#include "frontend/grammar/production.hpp"

namespace frontend::ast::expr {

struct String {
    using ID = identifier<String>;

    IdentifierTable::Symbol value;

    static void register_grammar(grammar::Grammar& grammar);
};

} // namespace frontend::ast::expr
