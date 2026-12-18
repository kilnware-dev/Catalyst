#include "frontend/ast/expr/binary.hpp"

#include "frontend/grammar/language.hpp"

namespace frontend::ast::expr {

void Binary::register_grammar(grammar::Grammar& grammar) {
    using grammar::language_rules;
    using grammar::rule;
    using grammar::token;
    using kind = Token::Kind;

    grammar.add({language_rules::expression(), {rule(language_rules::assignment_expression())}});
    grammar.add({language_rules::assignment_expression(), {rule(language_rules::equality_expression())}});
    grammar.add({language_rules::assignment_expression(), {rule(language_rules::primary_expression()), token(kind::punc_equal),
        rule(language_rules::assignment_expression())}});
    grammar.add({language_rules::equality_expression(), {rule(language_rules::relational_expression())}});
    grammar.add({language_rules::equality_expression(), {rule(language_rules::relational_expression()), token(kind::punc_equalequal),
        rule(language_rules::relational_expression())}});
    grammar.add({language_rules::equality_expression(), {rule(language_rules::relational_expression()), token(kind::punc_exclamationequal),
        rule(language_rules::relational_expression())}});
    grammar.add({language_rules::relational_expression(), {rule(language_rules::additive_expression())}});
    grammar.add({language_rules::relational_expression(), {rule(language_rules::additive_expression()), token(kind::punc_rchevron),
        rule(language_rules::additive_expression())}});
    grammar.add({language_rules::relational_expression(), {rule(language_rules::additive_expression()), token(kind::punc_lchevron),
        rule(language_rules::additive_expression())}});
    grammar.add({language_rules::relational_expression(), {rule(language_rules::additive_expression()), token(kind::punc_rchevron_equal),
        rule(language_rules::additive_expression())}});
    grammar.add({language_rules::relational_expression(), {rule(language_rules::additive_expression()), token(kind::punc_lchevron_equal),
        rule(language_rules::additive_expression())}});
    grammar.add({language_rules::additive_expression(), {rule(language_rules::multiplicative_expression())}});
    grammar.add({language_rules::additive_expression(), {rule(language_rules::result_dispatch())}});
    grammar.add({language_rules::additive_expression(), {rule(language_rules::additive_expression()), token(kind::punc_minus),
        rule(language_rules::multiplicative_expression())}});
    grammar.add({language_rules::additive_expression(), {rule(language_rules::additive_expression()), token(kind::punc_plus),
        rule(language_rules::multiplicative_expression())}});
    grammar.add({language_rules::multiplicative_expression(), {rule(language_rules::primary_expression())}});
    grammar.add({language_rules::multiplicative_expression(), {rule(language_rules::multiplicative_expression()), token(kind::punc_star),
        rule(language_rules::primary_expression())}});
    grammar.add({language_rules::multiplicative_expression(), {rule(language_rules::multiplicative_expression()), token(kind::punc_slash),
        rule(language_rules::primary_expression())}});
    grammar.add({language_rules::multiplicative_expression(), {rule(language_rules::multiplicative_expression()), token(kind::punc_percent),
        rule(language_rules::primary_expression())}});
    grammar.add({language_rules::primary_expression(), {rule(language_rules::member_call())}});
    grammar.add({language_rules::primary_expression(), {rule(language_rules::member_access())}});
    grammar.add({language_rules::primary_expression(), {rule(language_rules::subscript_expression())}});
    grammar.add({language_rules::primary_expression(), {rule(language_rules::prefix_expression())}});
    grammar.add({language_rules::member_access(), {rule(language_rules::reference()), token(kind::punc_dot), token(kind::identifier)}});
    grammar.add({language_rules::member_access(), {token(kind::kw_this), token(kind::punc_dot), token(kind::identifier)}});
    grammar.add({language_rules::subscript_expression(), {rule(language_rules::member_access()), token(kind::punc_lbracket),
        rule(language_rules::expression()), token(kind::punc_rbracket)}});
    grammar.add({language_rules::subscript_expression(), {rule(language_rules::member_call()), token(kind::punc_lbracket),
        rule(language_rules::expression()), token(kind::punc_rbracket)}});
    grammar.add({language_rules::subscript_expression(), {rule(language_rules::call()), token(kind::punc_lbracket),
        rule(language_rules::expression()), token(kind::punc_rbracket)}});
    grammar.add({language_rules::subscript_expression(), {rule(language_rules::reference()), token(kind::punc_lbracket),
        rule(language_rules::expression()), token(kind::punc_rbracket)}});
    grammar.add({language_rules::member_call(), {rule(language_rules::member_access()), token(kind::punc_dot),
        token(kind::identifier), token(kind::punc_lparen), rule(language_rules::arguments()), token(kind::punc_rparen)}});
    grammar.add({language_rules::member_call(), {rule(language_rules::reference()), token(kind::punc_dot),
        token(kind::identifier), token(kind::punc_lparen), rule(language_rules::arguments()), token(kind::punc_rparen)}});
    grammar.add({language_rules::member_call(), {token(kind::punc_at), rule(language_rules::reference()),
        token(kind::punc_dot), token(kind::identifier), token(kind::punc_lparen), rule(language_rules::arguments()),
        token(kind::punc_rparen)}});
    grammar.add({language_rules::member_call(), {token(kind::kw_this), token(kind::punc_dot), token(kind::identifier),
        token(kind::punc_lparen), rule(language_rules::arguments()), token(kind::punc_rparen)}});
    grammar.add({language_rules::member_call(), {token(kind::punc_at), token(kind::kw_this), token(kind::punc_dot),
        token(kind::identifier), token(kind::punc_lparen), rule(language_rules::arguments()), token(kind::punc_rparen)}});
}

}
