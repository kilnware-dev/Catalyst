#pragma once

#include "intermediate/grammar/grammar.hpp"

namespace intermediate::grammar {

    inline constexpr auto return_statement =
        capture<"return-statement">(sequence(token<frontend::Token::Kind::kw_return>(), optional(capture<"return-expression">(expression())),
                                             token<frontend::Token::Kind::punc_semicolon>()));

    inline constexpr auto discard_statement = capture<"discard-statement">(sequence(
        token<frontend::Token::Kind::kw_discard>(), capture<"discard-expression">(expression()), token<frontend::Token::Kind::punc_semicolon>()));

    inline constexpr auto abandon_statement = capture<"abandon-statement">(sequence(
        token<frontend::Token::Kind::kw_abandon>(), capture<"abandon-expression">(expression()), token<frontend::Token::Kind::punc_semicolon>()));

    inline constexpr auto raise_statement = capture<"raise-statement">(sequence(
        token<frontend::Token::Kind::kw_raise>(), capture<"raise-expression">(expression()), token<frontend::Token::Kind::punc_semicolon>()));

    inline constexpr auto yield_statement =
        capture<"yield-statement">(sequence(token<frontend::Token::Kind::kw_yield>(), optional(capture<"yield-expression">(expression())),
                                            token<frontend::Token::Kind::punc_semicolon>()));

    inline constexpr auto if_statement = capture<"if-statement">(
        sequence(token<frontend::Token::Kind::kw_if>(), token<frontend::Token::Kind::punc_lparen>(), capture<"if-condition">(expression()),
                 token<frontend::Token::Kind::punc_rparen>(), capture<"then-statement">(statement()),
                 optional(sequence(token<frontend::Token::Kind::kw_else>(), capture<"else-statement">(statement())))));

    inline constexpr auto while_statement = capture<"while-statement">(
        sequence(token<frontend::Token::Kind::kw_while>(), token<frontend::Token::Kind::punc_lparen>(), capture<"while-condition">(expression()),
                 token<frontend::Token::Kind::punc_rparen>(), capture<"while-body">(statement())));

    inline constexpr auto do_while_statement = capture<"do-while-statement">(
        sequence(token<frontend::Token::Kind::kw_do>(), capture<"do-body">(statement()), token<frontend::Token::Kind::kw_while>(),
                 token<frontend::Token::Kind::punc_lparen>(), capture<"do-condition">(expression()), token<frontend::Token::Kind::punc_rparen>(),
                 token<frontend::Token::Kind::punc_semicolon>()));

    inline constexpr auto for_init_declaration = capture<"for-init-declaration">(sequence(
        capture<"for-init-type">(type()), capture<"for-init-first-declarator">(init_declarator_reference()),
        repeat(sequence(token<frontend::Token::Kind::punc_comma>(), capture<"for-init-additional-declarator">(init_declarator_reference())))));

    inline constexpr auto for_initializer_rule = alternative(capture<"for-init-expression">(expression()), for_init_declaration);

    inline constexpr auto for_statement = capture<"for-statement">(
        sequence(token<frontend::Token::Kind::kw_for>(), token<frontend::Token::Kind::punc_lparen>(),
                 optional(capture<"for-initializer">(for_initializer())), token<frontend::Token::Kind::punc_semicolon>(),
                 optional(capture<"for-condition">(expression())), token<frontend::Token::Kind::punc_semicolon>(),
                 optional(capture<"for-iteration">(expression())), token<frontend::Token::Kind::punc_rparen>(), capture<"for-body">(statement())));

    inline constexpr auto case_label_statement_rule = capture<"case-label-statement">(
        sequence(alternative(sequence(token<frontend::Token::Kind::kw_case>(), capture<"case-value">(constant_expression())),
                             token<frontend::Token::Kind::kw_default>()),
                 token<frontend::Token::Kind::punc_colon>(), capture<"case-body">(statement())));

    inline constexpr auto switch_statement = capture<"switch-statement">(
        sequence(token<frontend::Token::Kind::kw_switch>(), token<frontend::Token::Kind::punc_lparen>(), capture<"switch-condition">(expression()),
                 token<frontend::Token::Kind::punc_rparen>(), capture<"switch-body">(statement())));

    inline constexpr auto jump_statement_rule =
        capture<"jump-statement">(sequence(alternative(capture<"break-keyword">(token<frontend::Token::Kind::kw_break>()),
                                                       capture<"continue-keyword">(token<frontend::Token::Kind::kw_continue>())),
                                           capture<"jump-semicolon">(token<frontend::Token::Kind::punc_semicolon>())));

    inline constexpr auto jump_statement_reference = capture<"jump-statement">(jump_statement());

    inline constexpr auto expression_statement = capture<"expression-statement">(
        sequence(optional(capture<"statement-expression">(expression())), token<frontend::Token::Kind::punc_semicolon>()));

    inline constexpr auto variable_declaration_statement = capture<"declaration-statement">(variable_declaration());

    inline constexpr auto statement_rule =
        alternative(compound_block(), discard_statement, abandon_statement, return_statement, raise_statement, yield_statement, if_statement,
                    while_statement, do_while_statement, for_statement, switch_statement, jump_statement_reference, expression_statement,
                    variable_declaration_statement, case_label_statement());

    inline constexpr auto compound_block_rule = capture<"compound-block">(sequence(
        token<frontend::Token::Kind::punc_lbrace>(), repeat(capture<"block-statement">(statement())), token<frontend::Token::Kind::punc_rbrace>()));

    template <>
    struct GrammarDefinition<StatementTag> {
        static constexpr auto rule() { return statement_rule; }
    };

    template <>
    struct GrammarDefinition<CompoundBlockTag> {
        static constexpr auto rule() { return compound_block_rule; }
    };

    template <>
    struct GrammarDefinition<ForInitializerTag> {
        static constexpr auto rule() { return for_initializer_rule; }
    };

    template <>
    struct GrammarDefinition<CaseLabelStatementTag> {
        static constexpr auto rule() { return case_label_statement_rule; }
    };

    template <>
    struct GrammarDefinition<JumpStatementTag> {
        static constexpr auto rule() { return jump_statement_rule; }
    };

} // namespace intermediate::grammar
