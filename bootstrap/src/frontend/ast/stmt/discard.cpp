#include "frontend/ast/stmt/discard.hpp"

#include "frontend/grammar/language.hpp"

namespace frontend::ast::stmt {

void Discard::register_grammar(grammar::Grammar& grammar) {
    using grammar::language_rules;
    using grammar::rule;
    using grammar::token;
    using kind = Token::Kind;

    grammar.add({language_rules::statement(), {rule(language_rules::discard_statement())}});
    grammar.add({language_rules::discard_statement(), {token(kind::kw_abandon), rule(language_rules::expression()),
        token(kind::punc_semicolon)}});
    grammar.add({language_rules::discard_statement(), {token(kind::kw_discard), rule(language_rules::expression()),
        token(kind::punc_semicolon)}});
}

}
