#include "frontend/ast/decl/variable.hpp"
#include "frontend/grammar/language.hpp"

namespace frontend::ast::decl {

void Variable::register_grammar(grammar::Grammar& grammar) {
    using grammar::language_rules;
    using grammar::rule;
    using grammar::token;
    using kind = Token::Kind;

    grammar.add({language_rules::variable(), {token(kind::kw_var), token(kind::identifier), token(kind::punc_equal),
        rule(language_rules::expression()), token(kind::punc_semicolon)}});
    grammar.add({language_rules::variable(), {rule(language_rules::type()), token(kind::identifier), token(kind::punc_equal),
        rule(language_rules::expression()), token(kind::punc_semicolon)}});
    grammar.add({language_rules::variable(), {rule(language_rules::type()), token(kind::identifier), token(kind::punc_semicolon)}});
    grammar.add({language_rules::variable(), {rule(language_rules::type()), token(kind::identifier), token(kind::punc_lparen),
        rule(language_rules::arguments()), token(kind::punc_rparen), token(kind::punc_semicolon)}});
}

} // namespace frontend::ast::decl
