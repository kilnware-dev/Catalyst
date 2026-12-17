#include "frontend/ast/decl/class.hpp"

#include "frontend/grammar/language.hpp"

namespace frontend::ast::decl {

void Class::register_grammar(grammar::Grammar& grammar) {
    using grammar::language_rules;
    using grammar::rule;
    using grammar::token;
    using kind = Token::Kind;

    grammar.add({language_rules::class_declaration(), {token(kind::kw_class), rule(language_rules::qualified_type_name()), token(kind::punc_semicolon)}});
    grammar.add({language_rules::class_declaration(), {token(kind::kw_class), rule(language_rules::qualified_type_name()), token(kind::punc_lbrace),
        rule(language_rules::class_fields()), token(kind::punc_rbrace), rule(language_rules::class_terminator())}});
    grammar.add({language_rules::class_declaration(), {rule(language_rules::template_head()), token(kind::kw_class),
        rule(language_rules::qualified_type_name()), token(kind::punc_lbrace), rule(language_rules::class_fields()), token(kind::punc_rbrace),
        rule(language_rules::class_terminator())}});
    grammar.add({language_rules::class_terminator(), {}});
    grammar.add({language_rules::class_terminator(), {token(kind::punc_semicolon)}});
    grammar.add({language_rules::class_fields(), {}});
    grammar.add({language_rules::class_fields(), {rule(language_rules::class_field()), rule(language_rules::class_fields())}});
    grammar.add({language_rules::class_field(), {rule(language_rules::class_declaration())}});
    grammar.add({language_rules::class_field(), {rule(language_rules::type()), token(kind::identifier), token(kind::punc_semicolon)}});
    grammar.add({language_rules::class_field(), {token(kind::kw_public), token(kind::punc_colon)}});
    grammar.add({language_rules::class_field(), {token(kind::kw_private), token(kind::punc_colon)}});
    grammar.add({language_rules::class_field(), {rule(language_rules::function())}});
    grammar.add({language_rules::class_field(), {rule(language_rules::constructor_function())}});
    grammar.add({language_rules::class_field(), {rule(language_rules::fallible_function())}});
    grammar.add({language_rules::class_field(), {rule(language_rules::operator_function())}});
    grammar.add({language_rules::class_field(), {rule(language_rules::destructor_function())}});
    grammar.add({language_rules::class_field(), {rule(language_rules::deleted_function())}});
    grammar.add({language_rules::operator_function(), {token(kind::kw_fn), token(kind::kw_operator), token(kind::punc_lparen),
        token(kind::punc_rparen), token(kind::punc_lparen), rule(language_rules::parameters()), token(kind::punc_rparen),
        rule(language_rules::block())}});
    grammar.add({language_rules::operator_function(), {token(kind::kw_fn), token(kind::kw_operator), token(kind::punc_lbracket),
        token(kind::punc_rbracket), token(kind::punc_lparen), rule(language_rules::parameters()), token(kind::punc_rparen),
        rule(language_rules::return_type()), rule(language_rules::block())}});
    grammar.add({language_rules::operator_function(), {token(kind::kw_fn), token(kind::kw_operator), token(kind::punc_lbracket),
        token(kind::punc_rbracket), token(kind::punc_lparen), rule(language_rules::parameters()), token(kind::punc_rparen),
        rule(language_rules::function_result_type()), rule(language_rules::function_failure()), rule(language_rules::block())}});
    for (kind operation : {kind::punc_plus, kind::punc_minus, kind::punc_star, kind::punc_slash, kind::punc_percent,
                           kind::punc_equalequal, kind::punc_exclamationequal, kind::punc_lchevron, kind::punc_rchevron,
                           kind::punc_lchevron_equal, kind::punc_rchevron_equal, kind::punc_equal}) {
        grammar.add({language_rules::operator_function(), {token(kind::kw_fn), token(kind::kw_operator), token(operation),
            token(kind::punc_lparen), rule(language_rules::parameters()), token(kind::punc_rparen),
            rule(language_rules::return_type()), rule(language_rules::block())}});
    }
}

} // namespace frontend::ast::decl
