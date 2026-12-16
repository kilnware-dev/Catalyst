#include "frontend/ast/stmt/loop_control.hpp"

#include "frontend/grammar/language.hpp"

namespace frontend::ast::stmt {

void Break::register_grammar(grammar::Grammar& grammar) {
    using grammar::language_rules;
    using grammar::rule;
    using grammar::token;
    using kind = Token::Kind;

    grammar.add({language_rules::statement(), {rule(language_rules::break_statement())}});
    grammar.add({language_rules::break_statement(), {token(kind::kw_break), token(kind::punc_semicolon)}});
}

void Continue::register_grammar(grammar::Grammar& grammar) {
    using grammar::language_rules;
    using grammar::rule;
    using grammar::token;
    using kind = Token::Kind;

    grammar.add({language_rules::statement(), {rule(language_rules::continue_statement())}});
    grammar.add({language_rules::continue_statement(), {token(kind::kw_continue), token(kind::punc_semicolon)}});
}

void While::register_grammar(grammar::Grammar& grammar) {
    using grammar::language_rules;
    using grammar::rule;
    using grammar::token;
    using kind = Token::Kind;

    grammar.add({language_rules::statement(), {rule(language_rules::while_statement())}});
    grammar.add({language_rules::while_statement(), {token(kind::kw_while), token(kind::punc_lparen),
        rule(language_rules::expression()), token(kind::punc_rparen), rule(language_rules::block())}});
    grammar.add({language_rules::while_statement(), {token(kind::kw_while), token(kind::punc_lparen),
        rule(language_rules::expression()), token(kind::punc_rparen), rule(language_rules::expression_statement())}});
}

}
