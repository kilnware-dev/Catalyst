#include "frontend/ast/expr/size.hpp"

#include "frontend/grammar/language.hpp"

void frontend::ast::expr::CountOf::register_grammar(frontend::grammar::Grammar& grammar) {
    using kind = frontend::Token::Kind;
    using frontend::grammar::language_rules;
    using frontend::grammar::token;
    grammar.add({language_rules::primary_expression(), {token(kind::kw_countof), token(kind::punc_lparen), token(kind::identifier), token(kind::punc_rparen)}});
}

void frontend::ast::expr::SizeOf::register_grammar(frontend::grammar::Grammar& grammar) {
    using kind = frontend::Token::Kind;
    using frontend::grammar::language_rules;
    using frontend::grammar::rule;
    using frontend::grammar::token;

    grammar.add({language_rules::primary_expression(), {token(kind::kw_sizeof), token(kind::punc_lparen),
        rule(language_rules::type()), token(kind::punc_rparen)}});
}

void frontend::ast::expr::AlignOf::register_grammar(frontend::grammar::Grammar& grammar) {
    using kind = frontend::Token::Kind;
    using frontend::grammar::language_rules;
    using frontend::grammar::rule;
    using frontend::grammar::token;

    grammar.add({language_rules::primary_expression(), {token(kind::kw_alignof), token(kind::punc_lparen),
        rule(language_rules::type()), token(kind::punc_rparen)}});
}
