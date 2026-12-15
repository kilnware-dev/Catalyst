#include "frontend/ast/expr/nullptr.hpp"

#include "frontend/grammar/language.hpp"

namespace frontend::ast::expr {

void Nullptr::register_grammar(grammar::Grammar& grammar) {
    grammar.add({grammar::language_rules::null_literal(), {grammar::token(Token::Kind::kw_nullptr)}});
}

}
