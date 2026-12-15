#include "frontend/ast/expr/boolean.hpp"

#include "frontend/grammar/language.hpp"

namespace frontend::ast::expr {

void Boolean::register_grammar(grammar::Grammar& grammar) {
    using grammar::language_rules;
    using grammar::token;

    grammar.add({language_rules::boolean_literal(), {token(Token::Kind::kw_true)}});
    grammar.add({language_rules::boolean_literal(), {token(Token::Kind::kw_false)}});
}

}
