#include "frontend/ast/stmt/return.hpp"
#include "frontend/grammar/language.hpp"

namespace frontend::ast::stmt {

void Return::register_grammar(grammar::Grammar& grammar) {
    using grammar::language_rules;
    using grammar::rule;
    using grammar::token;
    using kind = Token::Kind;

    grammar.add({language_rules::return_statement(), {token(kind::kw_return), token(kind::punc_semicolon)}});
    grammar.add({language_rules::return_statement(), {token(kind::kw_return), rule(language_rules::expression()), token(kind::punc_semicolon)}});
}

} // namespace frontend::ast::stmt
