#include "frontend/ast/expr/integer.hpp"
#include "frontend/grammar/language.hpp"

namespace frontend::ast::expr {

void Integer::register_grammar(grammar::Grammar& grammar) {
    grammar.add({grammar::language_rules::integer(), {grammar::token(Token::Kind::number_literal)}});
}

} // namespace frontend::ast::expr
