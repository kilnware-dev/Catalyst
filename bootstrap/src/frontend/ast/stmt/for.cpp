#include "frontend/ast/stmt/for.hpp"

#include "frontend/grammar/language.hpp"

namespace frontend::ast::stmt {

void For::register_grammar(grammar::Grammar& grammar) {
    using grammar::language_rules;
    using grammar::rule;
    using grammar::token;
    using kind = Token::Kind;

    grammar.add({language_rules::statement(), {rule(language_rules::for_statement())}});
    grammar.add({language_rules::for_statement(), {token(kind::kw_for), token(kind::punc_lparen),
        rule(language_rules::for_initializer()), token(kind::punc_semicolon), rule(language_rules::expression()),
        token(kind::punc_semicolon), rule(language_rules::expression()), token(kind::punc_rparen),
        rule(language_rules::block())}});
    grammar.add({language_rules::for_statement(), {token(kind::kw_for), token(kind::punc_lparen),
        rule(language_rules::for_initializer()), token(kind::punc_semicolon), rule(language_rules::expression()),
        token(kind::punc_semicolon), rule(language_rules::expression()), token(kind::punc_rparen),
        rule(language_rules::expression_statement())}});
    grammar.add({language_rules::for_initializer(), {rule(language_rules::expression())}});
    grammar.add({language_rules::for_initializer(), {rule(language_rules::type()), token(kind::identifier),
        token(kind::punc_equal), rule(language_rules::expression())}});
}

}
