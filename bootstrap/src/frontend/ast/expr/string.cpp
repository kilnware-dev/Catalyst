#include "frontend/ast/expr/string.hpp"

#include "frontend/grammar/language.hpp"

namespace frontend::ast::expr {

void String::register_grammar(grammar::Grammar& grammar) {
    grammar.add({grammar::language_rules::string_literal(), {grammar::token(Token::Kind::string_literal)}});
}

} // namespace frontend::ast::expr
