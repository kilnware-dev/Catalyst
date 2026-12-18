#include "frontend/ast/decl/function.hpp"
#include "frontend/grammar/language.hpp"

namespace frontend::ast {

void TemplateParameterList::register_grammar(grammar::Grammar& grammar) {
    using grammar::language_rules;
    using grammar::rule;
    using grammar::token;
    using kind = Token::Kind;

    grammar.add({language_rules::template_head(), {token(kind::kw_template), token(kind::punc_lchevron),
        rule(language_rules::template_parameters()), token(kind::punc_rchevron, kind::punc_rchevron_rchevron)}});
    grammar.add({language_rules::template_head(), {token(kind::kw_template), token(kind::punc_lchevron),
        rule(language_rules::template_parameters()), token(kind::punc_rchevron, kind::punc_rchevron_rchevron),
        rule(language_rules::requires_clause())}});
    grammar.add({language_rules::template_parameters(), {rule(language_rules::template_parameter())}});
    grammar.add({language_rules::template_parameters(), {rule(language_rules::template_parameter()), token(kind::punc_comma),
        rule(language_rules::template_parameters())}});
    grammar.add({language_rules::template_parameter(), {token(kind::identifier)}});
    grammar.add({language_rules::template_parameter(), {token(kind::kw_typename), token(kind::identifier)}});
    grammar.add({language_rules::template_parameter(), {token(kind::kw_typename), token(kind::punc_ellipsis), token(kind::identifier)}});
    grammar.add({language_rules::template_parameter(), {token(kind::kw_typename), token(kind::identifier), token(kind::punc_equal),
        rule(language_rules::type())}});
    grammar.add({language_rules::template_parameter(), {rule(language_rules::type()), token(kind::identifier)}});
    grammar.add({language_rules::requires_clause(), {token(kind::kw_requires), token(kind::kw_concept), token(kind::punc_lbrace),
        rule(language_rules::concept_requirements()), token(kind::punc_rbrace)}});
    grammar.add({language_rules::requires_clause(), {token(kind::kw_requires), rule(language_rules::template_type())}});
    grammar.add({language_rules::concept_requirements(), {}});
    grammar.add({language_rules::concept_requirements(), {token(kind::kw_fn), rule(language_rules::qualified_name()),
        token(kind::punc_lparen), rule(language_rules::parameters()), token(kind::punc_rparen),
        rule(language_rules::return_type()), token(kind::punc_semicolon), rule(language_rules::concept_requirements())}});
    grammar.add({language_rules::concept_requirements(), {token(kind::kw_fn), rule(language_rules::qualified_name()),
        token(kind::punc_lparen), rule(language_rules::parameters()), token(kind::punc_rparen),
        rule(language_rules::function_result_type()), rule(language_rules::function_failure()),
        token(kind::punc_semicolon), rule(language_rules::concept_requirements())}});
}

}

namespace frontend::ast::decl {

void Function::register_grammar(grammar::Grammar& grammar) {
    using grammar::language_rules;
    using grammar::rule;
    using grammar::token;
    using kind = Token::Kind;

    grammar.add({language_rules::function(), {token(kind::kw_fn), rule(language_rules::qualified_name()), token(kind::punc_lparen),
        rule(language_rules::parameters()), token(kind::punc_rparen), rule(language_rules::return_type()), rule(language_rules::block())}});
    grammar.add({language_rules::function(), {token(kind::kw_fn), rule(language_rules::qualified_name()), token(kind::punc_lparen),
        rule(language_rules::parameters()), token(kind::punc_rparen), rule(language_rules::function_result_type()),
        rule(language_rules::function_failure()), rule(language_rules::block())}});
    grammar.add({language_rules::function(), {rule(language_rules::template_head()), token(kind::kw_fn), rule(language_rules::qualified_name()),
        token(kind::punc_lparen), rule(language_rules::parameters()), token(kind::punc_rparen), rule(language_rules::return_type()),
        rule(language_rules::block())}});
    grammar.add({language_rules::function(), {rule(language_rules::template_head()), token(kind::kw_fn), rule(language_rules::qualified_name()),
        token(kind::punc_lparen), rule(language_rules::parameters()), token(kind::punc_rparen), rule(language_rules::function_result_type()),
        rule(language_rules::function_failure()), rule(language_rules::block())}});
    grammar.add({language_rules::foreign_function(), {token(kind::kw_extern), token(kind::string_literal), token(kind::kw_fn),
        token(kind::identifier), token(kind::punc_lparen), rule(language_rules::parameters()), token(kind::punc_rparen),
        rule(language_rules::foreign_return_type()), token(kind::punc_semicolon)}});
    grammar.add({language_rules::foreign_function(), {token(kind::kw_extern), token(kind::string_literal), token(kind::kw_fn),
        token(kind::identifier), token(kind::punc_lparen), rule(language_rules::parameters()), token(kind::punc_rparen),
        rule(language_rules::foreign_return_type()), rule(language_rules::block())}});
    grammar.add({language_rules::foreign_function(), {token(kind::kw_extern), token(kind::kw_fn),
        token(kind::identifier), token(kind::punc_lparen), rule(language_rules::parameters()), token(kind::punc_rparen),
        rule(language_rules::return_type()), token(kind::punc_semicolon)}});
    grammar.add({language_rules::foreign_function(), {token(kind::kw_extern), token(kind::kw_fn),
        token(kind::identifier), token(kind::punc_lparen), rule(language_rules::parameters()), token(kind::punc_rparen),
        rule(language_rules::return_type()), rule(language_rules::block())}});
    grammar.add({language_rules::foreign_return_type(), {}});
    grammar.add({language_rules::foreign_return_type(), {token(kind::punc_arrow), rule(language_rules::type()),
        rule(language_rules::return_type_tail())}});
    grammar.add({language_rules::foreign_return_type(), {token(kind::punc_arrow), token(kind::kw_discard),
        rule(language_rules::type()), rule(language_rules::return_type_tail())}});
    grammar.add({language_rules::parameters(), {}});
    grammar.add({language_rules::parameters(), {rule(language_rules::parameter()), rule(language_rules::parameter_tail())}});
    grammar.add({language_rules::parameter_tail(), {}});
    grammar.add({language_rules::parameter_tail(), {token(kind::punc_comma), rule(language_rules::parameter()), rule(language_rules::parameter_tail())}});
    grammar.add({language_rules::parameter(), {rule(language_rules::type())}});
    grammar.add({language_rules::parameter(), {rule(language_rules::type()), token(kind::identifier)}});
    grammar.add({language_rules::parameter(), {token(kind::kw_this)}});
    grammar.add({language_rules::parameter(), {token(kind::kw_mut), token(kind::kw_this)}});
    grammar.add({language_rules::parameter(), {token(kind::kw_auto), token(kind::kw_this)}});
    grammar.add({language_rules::constructor_function(), {token(kind::kw_fn), rule(language_rules::qualified_name()),
        token(kind::punc_lparen), rule(language_rules::parameters()), token(kind::punc_rparen), token(kind::punc_colon),
        rule(language_rules::constructor_initializers()), rule(language_rules::block())}});
    grammar.add({language_rules::constructor_initializers(), {token(kind::kw_this), token(kind::punc_dot),
        token(kind::identifier), token(kind::punc_equal), rule(language_rules::expression()),
        rule(language_rules::constructor_initializer_tail())}});
    grammar.add({language_rules::constructor_initializer_tail(), {}});
    grammar.add({language_rules::constructor_initializer_tail(), {token(kind::punc_comma), token(kind::kw_this),
        token(kind::punc_dot), token(kind::identifier), token(kind::punc_equal), rule(language_rules::expression()),
        rule(language_rules::constructor_initializer_tail())}});
    grammar.add({language_rules::fallible_function(), {token(kind::kw_fn), rule(language_rules::qualified_name()),
        token(kind::punc_lparen), rule(language_rules::parameters()), token(kind::punc_rparen),
        rule(language_rules::function_failure()), rule(language_rules::block())}});
    grammar.add({language_rules::function_failure(), {token(kind::punc_exclamation), rule(language_rules::type()),
        rule(language_rules::failure_type_tail())}});
    grammar.add({language_rules::failure_type_tail(), {}});
    grammar.add({language_rules::failure_type_tail(), {token(kind::punc_pipe), rule(language_rules::type()),
        rule(language_rules::failure_type_tail())}});
    grammar.add({language_rules::return_type(), {}});
    grammar.add({language_rules::return_type(), {token(kind::punc_arrow), rule(language_rules::type()),
        rule(language_rules::return_type_tail())}});
    grammar.add({language_rules::return_type(), {token(kind::punc_arrow), token(kind::kw_discard),
        rule(language_rules::type()), rule(language_rules::return_type_tail())}});
    grammar.add({language_rules::function_result_type(), {token(kind::punc_arrow), rule(language_rules::type()),
        rule(language_rules::return_type_tail())}});
    grammar.add({language_rules::function_result_type(), {token(kind::punc_arrow), token(kind::kw_discard),
        rule(language_rules::type()), rule(language_rules::return_type_tail())}});
    grammar.add({language_rules::return_type_tail(), {}});
    grammar.add({language_rules::return_type_tail(), {token(kind::punc_pipe), rule(language_rules::type()),
        rule(language_rules::return_type_tail())}});

    for (kind type : {kind::kw_void, kind::kw_bool, kind::kw_i08, kind::kw_i16, kind::kw_i32, kind::kw_i64,
                      kind::kw_i128, kind::kw_u08, kind::kw_u16, kind::kw_u32, kind::kw_u64, kind::kw_u128,
                      kind::kw_ptrdiff, kind::kw_usize, kind::kw_f32, kind::kw_f64, kind::kw_char, kind::kw_wchar,
        kind::kw_wwchar}) {
        grammar.add({language_rules::type_atom(), {token(type)}});
        grammar.add({language_rules::qualified_name(), {token(type), rule(language_rules::qualified_name_tail())}});
    }
    grammar.add({language_rules::type_atom(), {token(kind::kw_class), token(kind::identifier)}});
    grammar.add({language_rules::type_atom(), {rule(language_rules::qualified_type_name())}});
    grammar.add({language_rules::type_atom(), {rule(language_rules::template_type())}});
    grammar.add({language_rules::template_type(), {rule(language_rules::qualified_type_name()), token(kind::punc_lchevron),
        rule(language_rules::type_arguments()), token(kind::punc_rchevron, kind::punc_rchevron_rchevron)}});
    grammar.add({language_rules::template_type(), {rule(language_rules::qualified_type_name()), token(kind::punc_lchevron), token(kind::punc_rchevron, kind::punc_rchevron_rchevron)}});
    grammar.add({language_rules::type_arguments(), {rule(language_rules::type()), rule(language_rules::type_argument_tail())}});
    grammar.add({language_rules::type_argument_tail(), {}});
    grammar.add({language_rules::type_argument_tail(), {token(kind::punc_comma), rule(language_rules::type()),
        rule(language_rules::type_argument_tail())}});
    // Function types are separate from pointer composition: the result type
    // consumes its own suffixes, while parentheses delimit the function type.
    grammar.add({language_rules::function_type_parameters(), {}});
    grammar.add({language_rules::function_type_parameters(), {rule(language_rules::type_arguments())}});
    grammar.add({language_rules::function_type(), {token(kind::kw_fn), token(kind::punc_lparen),
        rule(language_rules::function_type_parameters()), token(kind::punc_rparen),
        token(kind::punc_arrow), rule(language_rules::type())}});
    grammar.add({language_rules::function_type(), {token(kind::kw_extern), token(kind::string_literal),
        token(kind::kw_fn), token(kind::punc_lparen), rule(language_rules::function_type_parameters()),
        token(kind::punc_rparen), token(kind::punc_arrow), rule(language_rules::type())}});
    grammar.add({language_rules::type(), {rule(language_rules::function_type())}});
    grammar.add({language_rules::type_atom(), {token(kind::punc_lparen),
        rule(language_rules::function_type()), token(kind::punc_rparen)}});
    grammar.add({language_rules::type(), {rule(language_rules::type_atom()), rule(language_rules::pointer_tail())}});
    grammar.add({language_rules::type(), {token(kind::kw_mut), rule(language_rules::type())}});
    grammar.add({language_rules::type(), {token(kind::kw_const), rule(language_rules::type())}});
    grammar.add({language_rules::type(), {token(kind::kw_auto), rule(language_rules::type())}});
    for (kind source : {kind::identifier, kind::kw_this})
        grammar.add({language_rules::type(), {token(kind::kw_auto), token(kind::punc_lparen), token(source),
            token(kind::punc_rparen), rule(language_rules::type())}});
    grammar.add({language_rules::pointer_tail(), {}});
    grammar.add({language_rules::pointer_tail(), {token(kind::punc_star), rule(language_rules::pointer_tail())}});
    grammar.add({language_rules::pointer_tail(), {token(kind::punc_ampersand), rule(language_rules::pointer_tail())}});
    grammar.add({language_rules::pointer_tail(), {token(kind::punc_dollar), rule(language_rules::pointer_tail())}});
    grammar.add({language_rules::destructor_function(), {token(kind::kw_fn), token(kind::punc_tilde), token(kind::identifier),
        token(kind::punc_lparen), rule(language_rules::parameters()), token(kind::punc_rparen), rule(language_rules::block())}});
    grammar.add({language_rules::deleted_function(), {token(kind::kw_fn), rule(language_rules::qualified_name()), token(kind::punc_lparen),
        rule(language_rules::parameters()), token(kind::punc_rparen), token(kind::punc_equal), token(kind::kw_delete), token(kind::punc_semicolon)}});
    grammar.add({language_rules::deleted_function(), {token(kind::kw_fn), token(kind::kw_operator), token(kind::punc_equal),
        token(kind::punc_lparen), rule(language_rules::parameters()), token(kind::punc_rparen), token(kind::punc_equal),
        token(kind::kw_delete), token(kind::punc_semicolon)}});
}

} // namespace frontend::ast::decl
