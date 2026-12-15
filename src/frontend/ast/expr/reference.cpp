#include "frontend/ast/expr/reference.hpp"
#include "frontend/grammar/language.hpp"

namespace frontend::ast::expr {

void Reference::register_grammar(grammar::Grammar& grammar) {
    grammar.add({grammar::language_rules::reference(), {grammar::rule(grammar::language_rules::qualified_name())}});
}

} // namespace frontend::ast::expr
