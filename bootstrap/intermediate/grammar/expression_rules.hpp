#pragma once

#include "intermediate/grammar/type_rules.hpp"

namespace intermediate::grammar {

    template <FixedString StepName, typename OperatorRule, typename OperandRule>
    constexpr auto binary_steps(OperatorRule operators, OperandRule operand) {
        return repeat(capture<StepName>(sequence(operators, capture<"right-operand">(operand))));
    }

    inline constexpr auto assignment_operator_rule =
        alternative(capture<"assignment-equal">(token<frontend::Token::Kind::punc_equal>()),
                    capture<"assignment-add">(token<frontend::Token::Kind::punc_plusequal>()),
                    capture<"assignment-subtract">(token<frontend::Token::Kind::punc_minusequal>()),
                    capture<"assignment-multiply">(token<frontend::Token::Kind::punc_starequal>()),
                    capture<"assignment-divide">(token<frontend::Token::Kind::punc_slashequal>()),
                    capture<"assignment-remainder">(token<frontend::Token::Kind::punc_percentequal>()),
                    capture<"assignment-shift-left">(token<frontend::Token::Kind::punc_lchevron_lchevron_equal>()),
                    capture<"assignment-shift-right">(token<frontend::Token::Kind::punc_rchevron_rchevron_equal>()),
                    capture<"assignment-and">(token<frontend::Token::Kind::punc_ampersandequal>()),
                    capture<"assignment-xor">(token<frontend::Token::Kind::punc_caretequal>()),
                    capture<"assignment-or">(token<frontend::Token::Kind::punc_pipeequal>()));

    inline constexpr auto multiplicative_operator_rule = alternative(capture<"multiply-operator">(token<frontend::Token::Kind::punc_star>()),
                                                                     capture<"divide-operator">(token<frontend::Token::Kind::punc_slash>()),
                                                                     capture<"remainder-operator">(token<frontend::Token::Kind::punc_percent>()));

    inline constexpr auto additive_operator_rule = alternative(capture<"add-operator">(token<frontend::Token::Kind::punc_plus>()),
                                                               capture<"subtract-operator">(token<frontend::Token::Kind::punc_minus>()));

    inline constexpr auto shift_operator_rule = alternative(capture<"shift-left-operator">(token<frontend::Token::Kind::punc_lchevron_lchevron>()),
                                                            capture<"shift-right-operator">(token<frontend::Token::Kind::punc_rchevron_rchevron>()));

    inline constexpr auto relational_operator_rule =
        alternative(capture<"less-than-operator">(token<frontend::Token::Kind::punc_lchevron>()),
                    capture<"less-equal-operator">(token<frontend::Token::Kind::punc_lchevron_equal>()),
                    capture<"greater-than-operator">(token<frontend::Token::Kind::punc_rchevron>()),
                    capture<"greater-equal-operator">(token<frontend::Token::Kind::punc_rchevron_equal>()));

    inline constexpr auto equality_operator_rule = alternative(capture<"equal-operator">(token<frontend::Token::Kind::punc_equalequal>()),
                                                               capture<"not-equal-operator">(token<frontend::Token::Kind::punc_exclamationequal>()));

    inline constexpr auto pointer_to_member_operator_rule =
        alternative(capture<"pointer-member-dot-operator">(token<frontend::Token::Kind::punc_dotstar>()),
                    capture<"pointer-member-arrow-operator">(token<frontend::Token::Kind::punc_arrowstar>()));

    inline constexpr auto expression_name_rule = capture<"expression-name">(
        sequence(optional(token<frontend::Token::Kind::punc_coloncolon>()), token<frontend::Token::Kind::identifier>(),
                 repeat(sequence(token<frontend::Token::Kind::punc_coloncolon>(), token<frontend::Token::Kind::identifier>()))));

    inline constexpr auto expression_template_id_rule =
        capture<"expression-template-id">(sequence(expression_name_rule, capture<"explicit-template-arguments">(template_argument_list())));

    inline constexpr auto call_argument_rule =
        capture<"call-argument">(sequence(optional(capture<"call-argument-access-marker">(token<frontend::Token::Kind::punc_at>())),
                                          capture<"call-argument-expression">(assignment_expression())));

    inline constexpr auto call_argument_list_rule =
        delimited_list<frontend::Token::Kind::punc_comma, frontend::Token::Kind::punc_rparen>(call_argument());

    inline constexpr auto call_suffix_rule =
        capture<"call-suffix">(sequence(token<frontend::Token::Kind::punc_lparen>(), optional(capture<"call-arguments">(call_argument_list_rule)),
                                        token<frontend::Token::Kind::punc_rparen>()));

    inline constexpr auto subscript_suffix_rule = capture<"subscript-suffix">(sequence(
        token<frontend::Token::Kind::punc_lbracket>(), capture<"subscript-index">(expression()), token<frontend::Token::Kind::punc_rbracket>()));

    inline constexpr auto overloaded_operator_token_rule = alternative(
        token<frontend::Token::Kind::punc_plus>(), token<frontend::Token::Kind::punc_minus>(), token<frontend::Token::Kind::punc_star>(),
        token<frontend::Token::Kind::punc_slash>(), token<frontend::Token::Kind::punc_percent>(), token<frontend::Token::Kind::punc_comma>(),
        token<frontend::Token::Kind::punc_ampersand>(), token<frontend::Token::Kind::punc_pipe>(), token<frontend::Token::Kind::punc_caret>(),
        token<frontend::Token::Kind::punc_exclamation>(), token<frontend::Token::Kind::punc_tilde>(), token<frontend::Token::Kind::punc_plusplus>(),
        token<frontend::Token::Kind::punc_minusminus>(), token<frontend::Token::Kind::punc_lchevron_lchevron>(),
        token<frontend::Token::Kind::punc_rchevron_rchevron>(), token<frontend::Token::Kind::punc_ampersandampersand>(),
        token<frontend::Token::Kind::punc_pipepipe>(), token<frontend::Token::Kind::punc_spaceship>(),
        token<frontend::Token::Kind::punc_equalequal>(), token<frontend::Token::Kind::punc_exclamationequal>(),
        token<frontend::Token::Kind::punc_lchevron>(), token<frontend::Token::Kind::punc_rchevron>(),
        token<frontend::Token::Kind::punc_lchevron_equal>(), token<frontend::Token::Kind::punc_rchevron_equal>(),
        token<frontend::Token::Kind::punc_lparen>(), token<frontend::Token::Kind::punc_lbracket>());

    inline constexpr auto operator_member_name_rule = capture<"operator-member-name">(
        sequence(capture<"operator-name-identifier">(token<frontend::Token::Kind::identifier>()),
                 capture<"operator-name-designator">(alternative(
                     capture<"call-operator-designator">(sequence(token<frontend::Token::Kind::punc_lparen>(),
                                                                    token<frontend::Token::Kind::punc_rparen>())),
                     capture<"subscript-operator-designator">(sequence(token<frontend::Token::Kind::punc_lbracket>(),
                                                                         token<frontend::Token::Kind::punc_rbracket>())),
                     overloaded_operator_token_rule))));

    inline constexpr auto member_name_rule =
        alternative(capture<"identifier-member-name">(sequence(token<frontend::Token::Kind::identifier>(), optional(template_argument_list()))),
                    operator_member_name_rule, capture<"destructor-member-name">(sequence(token<frontend::Token::Kind::punc_tilde>(), type_name())));

    inline constexpr auto member_access_suffix_rule = capture<"member-access-suffix">(
        sequence(capture<"member-access-operator">(alternative(token<frontend::Token::Kind::punc_dot>(), token<frontend::Token::Kind::punc_arrow>())),
                 capture<"member-name">(member_name_rule)));

    inline constexpr auto named_member_access_suffix_rule = capture<"named-member-access-suffix">(sequence(
        capture<"named-member-access-operator">(alternative(token<frontend::Token::Kind::punc_dot>(), token<frontend::Token::Kind::punc_arrow>())),
        capture<"named-member-name">(sequence(token<frontend::Token::Kind::identifier>(), optional(template_argument_list())))));

    inline constexpr auto postfix_increment_rule =
        capture<"postfix-increment-or-decrement">(alternative(capture<"postfix-increment">(token<frontend::Token::Kind::punc_plusplus>()),
                                                              capture<"postfix-decrement">(token<frontend::Token::Kind::punc_minusminus>())));

    inline constexpr auto postfix_suffix_rule =
        alternative(call_suffix_rule, subscript_suffix_rule, member_access_suffix_rule, postfix_increment_rule);

    inline constexpr auto ordinary_postfix_expression_rule =
        capture<"ordinary-postfix-expression">(sequence(primary_expression(), repeat(capture<"postfix-suffix">(postfix_suffix_rule))));

    inline constexpr auto access_qualifier_rule = alternative(capture<"public-access-qualifier">(token<frontend::Token::Kind::kw_public>()),
                                                              capture<"protected-access-qualifier">(token<frontend::Token::Kind::kw_protected>()),
                                                              capture<"private-access-qualifier">(token<frontend::Token::Kind::kw_private>()));

    inline constexpr auto mutable_member_call_rule = capture<"mutable-member-call">(sequence(
        token<frontend::Token::Kind::punc_at>(), primary_expression(), member_access_suffix_rule, call_suffix_rule, repeat(postfix_suffix_rule)));

    inline constexpr auto access_qualified_member_expression_rule = capture<"access-qualified-member-expression">(
        sequence(access_qualifier_rule, primary_expression(), named_member_access_suffix_rule, repeat(postfix_suffix_rule)));

    inline constexpr auto access_qualified_mutable_member_call_rule =
        capture<"access-qualified-mutable-member-call">(sequence(access_qualifier_rule, token<frontend::Token::Kind::punc_at>(), primary_expression(),
                                                                 named_member_access_suffix_rule, call_suffix_rule, repeat(postfix_suffix_rule)));

    inline constexpr auto type_qualifier_rule =
        alternative(capture<"primitive-type-qualifier">(primitive_type_keyword), capture<"named-type-qualifier">(type_name()));

    inline constexpr auto access_qualified_type_member_expression_rule = capture<"access-qualified-type-member-expression">(
        sequence(access_qualifier_rule, type_qualifier_rule, token<frontend::Token::Kind::punc_coloncolon>(),
                 token<frontend::Token::Kind::identifier>(), optional(template_argument_list()), repeat(postfix_suffix_rule)));

    inline constexpr auto postfix_operand_rule =
        alternative(ordinary_postfix_expression_rule, mutable_member_call_rule, access_qualified_member_expression_rule,
                    access_qualified_mutable_member_call_rule, access_qualified_type_member_expression_rule);

    inline constexpr auto abbreviated_dispatch_type_rule = capture<"abbreviated-dispatch-type">(
        alternative(primitive_type_keyword, type_name(),
                    sequence(token<frontend::Token::Kind::punc_lparen>(), type(), token<frontend::Token::Kind::punc_rparen>())));

    inline constexpr auto result_dispatch_label_rule = capture<"result-dispatch-label">(alternative(
        sequence(capture<"default-dispatch-keyword">(token<frontend::Token::Kind::kw_default>()), token<frontend::Token::Kind::punc_colon>()),
        sequence(capture<"case-dispatch-keyword">(token<frontend::Token::Kind::kw_case>()), type(),
                 optional(token<frontend::Token::Kind::identifier>()), token<frontend::Token::Kind::punc_colon>())));

    inline constexpr auto result_dispatch_branch_rule = capture<"result-dispatch-branch">(sequence(result_dispatch_label_rule, statement()));

    inline constexpr auto result_dispatch_suffix_rule = capture<"result-dispatch-suffix">(
        sequence(token<frontend::Token::Kind::punc_questionquestion>(),
                 alternative(capture<"abbreviated-result-dispatch">(abbreviated_dispatch_type_rule),
                             capture<"compound-result-dispatch">(sequence(
                                 optional(sequence(token<frontend::Token::Kind::punc_lparen>(), type(), token<frontend::Token::Kind::punc_rparen>())),
                                 token<frontend::Token::Kind::punc_lbrace>(), capture<"first-result-dispatch-branch">(result_dispatch_branch_rule),
                                 repeat(capture<"following-result-dispatch-branch">(result_dispatch_branch_rule)),
                                 token<frontend::Token::Kind::punc_rbrace>())))));

    inline constexpr auto result_dispatch_expression_rule =
        capture<"result-dispatch-expression">(sequence(postfix_operand_rule, result_dispatch_suffix_rule, repeat(result_dispatch_suffix_rule)));

    inline constexpr auto postfix_expression_rule =
        alternative(capture<"postfix-operand-expression">(postfix_operand_rule), result_dispatch_expression());

    inline constexpr auto relocation_expression_rule =
        capture<"relocation-expression">(sequence(token<frontend::Token::Kind::punc_dollar>(), unary_expression()));

    inline constexpr auto new_expression_rule =
        capture<"new-expression">(sequence(token<frontend::Token::Kind::kw_new>(), capture<"new-construction-operand">(unary_expression()),
                                           token<frontend::Token::Kind::punc_at>(), capture<"new-storage-operand">(unary_expression())));

    inline constexpr auto cast_expression_rule =
        capture<"cast-expression">(sequence(token<frontend::Token::Kind::punc_lparen>(), capture<"cast-target-type">(type()),
                                            token<frontend::Token::Kind::punc_rparen>(), capture<"cast-operand">(unary_expression())));

    inline constexpr auto prefix_operator_rule = alternative(capture<"prefix-increment">(token<frontend::Token::Kind::punc_plusplus>()),
                                                             capture<"prefix-decrement">(token<frontend::Token::Kind::punc_minusminus>()),
                                                             capture<"prefix-plus">(token<frontend::Token::Kind::punc_plus>()),
                                                             capture<"prefix-minus">(token<frontend::Token::Kind::punc_minus>()),
                                                             capture<"prefix-not">(token<frontend::Token::Kind::punc_exclamation>()),
                                                             capture<"prefix-complement">(token<frontend::Token::Kind::punc_tilde>()),
                                                             capture<"prefix-dereference">(token<frontend::Token::Kind::punc_star>()),
                                                             capture<"prefix-address-of">(token<frontend::Token::Kind::punc_ampersand>()));

    inline constexpr auto prefix_expression_rule = capture<"prefix-expression">(sequence(prefix_operator_rule, unary_expression()));

    inline constexpr auto unary_expression_rule =
        capture<"unary-expression">(alternative(postfix_expression(), relocation_expression_rule, new_expression_rule, cast_expression_rule,
                                                prefix_expression_rule, sequence(token<frontend::Token::Kind::kw_sizeof>(), unary_expression()),
                                                sequence(token<frontend::Token::Kind::kw_sizeof>(), token<frontend::Token::Kind::punc_lparen>(),
                                                         type(), token<frontend::Token::Kind::punc_rparen>()),
                                                sequence(token<frontend::Token::Kind::kw_alignof>(), token<frontend::Token::Kind::punc_lparen>(),
                                                         type(), token<frontend::Token::Kind::punc_rparen>())));

    inline constexpr auto integer_primitive_keyword_rule =
        alternative(token<frontend::Token::Kind::kw_i08>(), token<frontend::Token::Kind::kw_i16>(), token<frontend::Token::Kind::kw_i32>(),
                    token<frontend::Token::Kind::kw_i64>(), token<frontend::Token::Kind::kw_i128>(), token<frontend::Token::Kind::kw_ptrdiff>(),
                    token<frontend::Token::Kind::kw_u08>(), token<frontend::Token::Kind::kw_u16>(), token<frontend::Token::Kind::kw_u32>(),
                    token<frontend::Token::Kind::kw_u64>(), token<frontend::Token::Kind::kw_u128>(), token<frontend::Token::Kind::kw_usize>());

    inline constexpr auto integer_primitive_meta_value_rule =
        capture<"integer-primitive-meta-value">(sequence(integer_primitive_keyword_rule, token<frontend::Token::Kind::punc_coloncolon>(),
                                                         alternative(capture<"integer-min-name">(token<frontend::Token::Kind::identifier>()),
                                                                     capture<"integer-max-name">(token<frontend::Token::Kind::identifier>()))));

    inline constexpr auto type_qualified_member_expression_rule =
        capture<"type-qualified-member-expression">(sequence(type_qualifier_rule, token<frontend::Token::Kind::punc_coloncolon>(),
                                                             token<frontend::Token::Kind::identifier>(), optional(template_argument_list())));

    inline constexpr auto literal_rule = capture<"literal">(alternative(
        capture<"numeric-literal">(token<frontend::Token::Kind::number_literal>()),
        capture<"character-literal">(token<frontend::Token::Kind::character_literal>()),
        capture<"string-literal">(token<frontend::Token::Kind::string_literal>()), capture<"true-literal">(token<frontend::Token::Kind::kw_true>()),
        capture<"false-literal">(token<frontend::Token::Kind::kw_false>()),
        capture<"null-pointer-extension">(token<frontend::Token::Kind::kw_nullptr>())));

    inline constexpr auto parenthesized_expression_rule = capture<"parenthesized-expression">(
        sequence(token<frontend::Token::Kind::punc_lparen>(), expression(), token<frontend::Token::Kind::punc_rparen>()));

    inline constexpr auto primary_expression_rule = capture<"primary-expression">(alternative(
        capture<"this-expression">(token<frontend::Token::Kind::kw_this>()), integer_primitive_meta_value_rule, type_qualified_member_expression_rule,
        expression_template_id_rule, expression_name_rule, literal_rule, parenthesized_expression_rule));

    inline constexpr auto pointer_to_member_expression_rule = capture<"pointer-to-member-expression">(
        sequence(unary_expression(), binary_steps<"pointer-member-step">(pointer_to_member_operator_rule, unary_expression())));

    inline constexpr auto multiplicative_expression_rule = capture<"multiplicative-expression">(
        sequence(pointer_to_member_expression(), binary_steps<"multiplicative-step">(multiplicative_operator_rule, pointer_to_member_expression())));

    inline constexpr auto additive_expression_rule = capture<"additive-expression">(
        sequence(multiplicative_expression(), binary_steps<"additive-step">(additive_operator_rule, multiplicative_expression())));

    inline constexpr auto shift_expression_rule =
        capture<"shift-expression">(sequence(additive_expression(), binary_steps<"shift-step">(shift_operator_rule, additive_expression())));

    inline constexpr auto three_way_comparison_expression_rule = capture<"three-way-comparison-expression">(
        sequence(shift_expression(),
                 binary_steps<"three-way-step">(capture<"three-way-operator">(token<frontend::Token::Kind::punc_spaceship>()), shift_expression())));

    inline constexpr auto relational_expression_rule = capture<"relational-expression">(
        sequence(three_way_comparison_expression(), binary_steps<"relational-step">(relational_operator_rule, three_way_comparison_expression())));

    inline constexpr auto equality_expression_rule = capture<"equality-expression">(
        sequence(relational_expression(), binary_steps<"equality-step">(equality_operator_rule, relational_expression())));

    inline constexpr auto and_expression_rule = capture<"and-expression">(
        sequence(equality_expression(),
                 binary_steps<"and-step">(capture<"and-operator">(token<frontend::Token::Kind::punc_ampersand>()), equality_expression())));

    inline constexpr auto exclusive_or_expression_rule = capture<"exclusive-or-expression">(
        sequence(and_expression(),
                 binary_steps<"exclusive-or-step">(capture<"exclusive-or-operator">(token<frontend::Token::Kind::punc_caret>()), and_expression())));

    inline constexpr auto inclusive_or_expression_rule = capture<"inclusive-or-expression">(sequence(
        exclusive_or_expression(),
        binary_steps<"inclusive-or-step">(capture<"inclusive-or-operator">(token<frontend::Token::Kind::punc_pipe>()), exclusive_or_expression())));

    inline constexpr auto logical_and_expression_rule = capture<"logical-and-expression">(
        sequence(inclusive_or_expression(),
                 binary_steps<"logical-and-step">(capture<"logical-and-operator">(token<frontend::Token::Kind::punc_ampersandampersand>()),
                                                  inclusive_or_expression())));

    inline constexpr auto logical_or_expression_rule = capture<"logical-or-expression">(sequence(
        logical_and_expression(),
        binary_steps<"logical-or-step">(capture<"logical-or-operator">(token<frontend::Token::Kind::punc_pipepipe>()), logical_and_expression())));

    inline constexpr auto conditional_expression_rule = capture<"conditional-expression">(
        alternative(capture<"unconditional-logical-or">(logical_or_expression()),
                    sequence(capture<"conditional-condition">(logical_or_expression()), token<frontend::Token::Kind::punc_question>(),
                             capture<"conditional-middle">(expression()), token<frontend::Token::Kind::punc_colon>(),
                             capture<"conditional-final">(assignment_expression()))));

    inline constexpr auto assignment_expression_rule =
        capture<"assignment-expression">(alternative(capture<"non-assignment-expression">(conditional_expression()),
                                                     sequence(capture<"assignment-left">(logical_or_expression()), assignment_operator_rule,
                                                              capture<"assignment-right">(assignment_expression()))));

    inline constexpr auto comma_expression_rule = capture<"comma-expression">(
        sequence(assignment_expression(),
                 repeat(capture<"comma-expression-tail">(sequence(token<frontend::Token::Kind::punc_comma>(), assignment_expression())))));

    template <>
    struct GrammarDefinition<CallArgumentTag> {
        static constexpr auto rule() { return call_argument_rule; }
    };

    template <>
    struct GrammarDefinition<ExpressionTag> {
        static constexpr auto rule() { return comma_expression_rule; }
    };

    template <>
    struct GrammarDefinition<AssignmentExpressionTag> {
        static constexpr auto rule() { return assignment_expression_rule; }
    };

    template <>
    struct GrammarDefinition<ConditionalExpressionTag> {
        static constexpr auto rule() { return conditional_expression_rule; }
    };

    template <>
    struct GrammarDefinition<LogicalOrExpressionTag> {
        static constexpr auto rule() { return logical_or_expression_rule; }
    };

    template <>
    struct GrammarDefinition<LogicalAndExpressionTag> {
        static constexpr auto rule() { return logical_and_expression_rule; }
    };

    template <>
    struct GrammarDefinition<InclusiveOrExpressionTag> {
        static constexpr auto rule() { return inclusive_or_expression_rule; }
    };

    template <>
    struct GrammarDefinition<ExclusiveOrExpressionTag> {
        static constexpr auto rule() { return exclusive_or_expression_rule; }
    };

    template <>
    struct GrammarDefinition<AndExpressionTag> {
        static constexpr auto rule() { return and_expression_rule; }
    };

    template <>
    struct GrammarDefinition<EqualityExpressionTag> {
        static constexpr auto rule() { return equality_expression_rule; }
    };

    template <>
    struct GrammarDefinition<RelationalExpressionTag> {
        static constexpr auto rule() { return relational_expression_rule; }
    };

    template <>
    struct GrammarDefinition<ThreeWayComparisonExpressionTag> {
        static constexpr auto rule() { return three_way_comparison_expression_rule; }
    };

    template <>
    struct GrammarDefinition<ShiftExpressionTag> {
        static constexpr auto rule() { return shift_expression_rule; }
    };

    template <>
    struct GrammarDefinition<AdditiveExpressionTag> {
        static constexpr auto rule() { return additive_expression_rule; }
    };

    template <>
    struct GrammarDefinition<MultiplicativeExpressionTag> {
        static constexpr auto rule() { return multiplicative_expression_rule; }
    };

    template <>
    struct GrammarDefinition<PointerToMemberExpressionTag> {
        static constexpr auto rule() { return pointer_to_member_expression_rule; }
    };

    template <>
    struct GrammarDefinition<UnaryExpressionTag> {
        static constexpr auto rule() { return unary_expression_rule; }
    };

    template <>
    struct GrammarDefinition<PostfixExpressionTag> {
        static constexpr auto rule() { return postfix_expression_rule; }
    };

    template <>
    struct GrammarDefinition<PrimaryExpressionTag> {
        static constexpr auto rule() { return primary_expression_rule; }
    };

    template <>
    struct GrammarDefinition<ResultDispatchExpressionTag> {
        static constexpr auto rule() { return result_dispatch_expression_rule; }
    };

} // namespace intermediate::grammar
