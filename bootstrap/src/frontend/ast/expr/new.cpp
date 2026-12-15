#include "frontend/ast/expr/new.hpp"

#include "frontend/grammar/language.hpp"

namespace frontend::ast::expr {

void New::register_grammar(grammar::Grammar& grammar) {
    using grammar::language_rules;
    using grammar::rule;
    using grammar::token;
    using kind = Token::Kind;

    grammar.add({language_rules::primary_expression(), {token(kind::kw_new), rule(language_rules::type()),
        token(kind::punc_lparen), rule(language_rules::arguments()), token(kind::punc_rparen),
        token(kind::punc_at), token(kind::punc_lparen), rule(language_rules::expression()), token(kind::punc_rparen)}});
}

}
