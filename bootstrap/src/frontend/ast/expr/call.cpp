#include "frontend/ast/expr/call.hpp"
#include "frontend/grammar/language.hpp"

namespace frontend::ast::expr {

void Call::register_grammar(grammar::Grammar& grammar) {
    using grammar::language_rules;
    using grammar::rule;
    using grammar::token;
    using kind = Token::Kind;

    grammar.add({language_rules::call(), {rule(language_rules::qualified_name()), token(kind::punc_lparen),
        rule(language_rules::arguments()), token(kind::punc_rparen)}});
    grammar.add({language_rules::call(), {token(kind::punc_lparen), rule(language_rules::prefix_expression()),
        token(kind::punc_rparen), token(kind::punc_lparen), rule(language_rules::arguments()), token(kind::punc_rparen)}});
    grammar.add({language_rules::call(), {rule(language_rules::call()), token(kind::punc_lparen),
        rule(language_rules::arguments()), token(kind::punc_rparen)}});
    grammar.add({language_rules::arguments(), {}});
    grammar.add({language_rules::arguments(), {rule(language_rules::expression()), rule(language_rules::argument_tail())}});
    grammar.add({language_rules::arguments(), {rule(language_rules::marked_argument()), rule(language_rules::argument_tail())}});
    grammar.add({language_rules::marked_argument(), {token(kind::punc_at), rule(language_rules::reference())}});
    grammar.add({language_rules::argument_tail(), {token(kind::punc_comma), rule(language_rules::marked_argument()), rule(language_rules::argument_tail())}});
    grammar.add({language_rules::argument_tail(), {}});
    grammar.add({language_rules::argument_tail(), {token(kind::punc_comma), rule(language_rules::expression()),
        rule(language_rules::argument_tail())}});
}

} // namespace frontend::ast::expr
