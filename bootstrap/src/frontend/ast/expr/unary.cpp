#include "frontend/ast/expr/unary.hpp"

#include "frontend/grammar/language.hpp"

namespace frontend::ast::expr {

void Unary::register_grammar(grammar::Grammar& grammar) {
    using grammar::language_rules;
    using grammar::rule;
    using grammar::token;
    using kind = Token::Kind;

    for (kind operation : {kind::punc_dollar, kind::punc_star, kind::punc_ampersand, kind::punc_minus,
                           kind::punc_plusplus, kind::punc_minusminus, kind::punc_plus,
                           kind::punc_exclamation, kind::punc_tilde}) {
        grammar.add({language_rules::prefix_expression(), {token(operation), rule(language_rules::primary_expression())}});
    }
}

}
