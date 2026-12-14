#pragma once

#include "intermediate/grammar/expression_rules.hpp"

namespace intermediate::grammar {

    constexpr auto braced_initializer() { return RuleRef<BracedInitializerTag>{}; }

    inline constexpr auto constant_expression_rule =
        capture<"constant-expression">(alternative(capture<"integer-constant">(token<frontend::Token::Kind::number_literal>()),
                                                   capture<"character-constant">(token<frontend::Token::Kind::character_literal>()),
                                                   integer_primitive_meta_value_rule, capture<"qualified-name-constant">(qualified_name())));

    inline constexpr auto array_bound_rule = capture<"array-bound">(alternative(
        capture<"constant-array-bound">(constant_expression()), capture<"value-parameter-array-bound">(token<frontend::Token::Kind::identifier>())));

    inline constexpr auto array_declarator_suffix_rule = capture<"array-declarator-suffix">(
        sequence(token<frontend::Token::Kind::punc_lbracket>(), array_bound_rule, token<frontend::Token::Kind::punc_rbracket>()));

    inline constexpr auto initializer_clause_rule =
        alternative(capture<"expression-initializer-clause">(assignment_expression()), capture<"braced-initializer-clause">(braced_initializer()));

    inline constexpr auto braced_initializer_rule = capture<"braced-initializer">(
        sequence(token<frontend::Token::Kind::punc_lbrace>(),
                 optional(capture<"initializer-list">(
                     delimited_list<frontend::Token::Kind::punc_comma, frontend::Token::Kind::punc_rbrace>(initializer_clause_rule))),
                 token<frontend::Token::Kind::punc_rbrace>()));

    inline constexpr auto copy_initializer_rule = capture<"copy-initializer">(
        sequence(token<frontend::Token::Kind::punc_equal>(), capture<"copy-initializer-expression">(assignment_expression())));

    inline constexpr auto list_initializer_rule =
        capture<"list-initializer">(sequence(token<frontend::Token::Kind::punc_equal>(), braced_initializer()));

    inline constexpr auto direct_initializer_rule = capture<"direct-initializer">(
        sequence(token<frontend::Token::Kind::punc_lparen>(), optional(capture<"direct-initializer-arguments">(call_argument_list_rule)),
                 token<frontend::Token::Kind::punc_rparen>()));

    inline constexpr auto initializer_rule = alternative(copy_initializer_rule, list_initializer_rule, direct_initializer_rule);

    inline constexpr auto init_declarator_rule = capture<"init-declarator">(sequence(
        capture<"declarator-name">(token<frontend::Token::Kind::identifier>()), repeat(array_declarator_suffix_rule), optional(initializer_rule)));

    inline constexpr auto typed_variable_declaration_body = capture<"typed-variable-declaration-body">(
        sequence(capture<"declared-type">(type()), capture<"first-init-declarator">(init_declarator_reference()),
                 repeat(sequence(token<frontend::Token::Kind::punc_comma>(), capture<"additional-init-declarator">(init_declarator_reference())))));

    inline constexpr auto typed_variable_declaration_rule =
        capture<"typed-variable-declaration">(sequence(typed_variable_declaration_body, token<frontend::Token::Kind::punc_semicolon>()));

    inline constexpr auto inferred_variable_declaration_rule = capture<"inferred-variable-declaration">(
        sequence(optional(capture<"inferred-binding-const">(token<frontend::Token::Kind::kw_const>())), token<frontend::Token::Kind::kw_var>(),
                 capture<"inferred-binding-name">(token<frontend::Token::Kind::identifier>()), token<frontend::Token::Kind::punc_equal>(),
                 capture<"inferred-initializer-expression">(assignment_expression()), token<frontend::Token::Kind::punc_semicolon>()));

    inline constexpr auto variable_declaration_rule =
        declaration_statement(capture<"variable-declaration">(alternative(typed_variable_declaration_rule, inferred_variable_declaration_rule)));

    template <>
    struct GrammarDefinition<ConstantExpressionTag> {
        static constexpr auto rule() { return constant_expression_rule; }
    };

    template <>
    struct GrammarDefinition<VariableDeclarationTag> {
        static constexpr auto rule() { return variable_declaration_rule; }
    };

    template <>
    struct GrammarDefinition<InitDeclaratorTag> {
        static constexpr auto rule() { return init_declarator_rule; }
    };

    template <>
    struct GrammarDefinition<BracedInitializerTag> {
        static constexpr auto rule() { return braced_initializer_rule; }
    };

} // namespace intermediate::grammar
