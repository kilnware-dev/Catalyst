#include "frontend/ast/stmt/block.hpp"
#include "frontend/grammar/language.hpp"

namespace frontend::ast::stmt {

void Block::register_grammar(grammar::Grammar& grammar) {
    using grammar::language_rules;
    using grammar::rule;
    using grammar::token;
    using kind = Token::Kind;

    grammar.add({language_rules::block(), {token(kind::punc_lbrace), rule(language_rules::statements()), token(kind::punc_rbrace)}});
    grammar.add({language_rules::statements(), {}});
    grammar.add({language_rules::statements(), {rule(language_rules::statement()), rule(language_rules::statements())}});
}

} // namespace frontend::ast::stmt
