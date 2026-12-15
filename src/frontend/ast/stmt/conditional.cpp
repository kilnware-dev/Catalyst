#include "frontend/ast/stmt/conditional.hpp"

#include "frontend/grammar/language.hpp"

namespace frontend::ast::stmt {

void Conditional::register_grammar(grammar::Grammar& grammar) {
    using grammar::language_rules;
    using grammar::rule;
    using grammar::token;
    using kind = Token::Kind;

    grammar.add({language_rules::statement(), {rule(language_rules::conditional_statement())}});
    grammar.add({language_rules::conditional_statement(), {token(kind::kw_if), token(kind::punc_lparen),
        rule(language_rules::expression()), token(kind::punc_rparen), rule(language_rules::statement()),
        rule(language_rules::else_clause())}});
    grammar.add({language_rules::else_clause(), {}});
    grammar.add({language_rules::else_clause(), {token(kind::kw_else), rule(language_rules::statement())}});
}

}
