#pragma once

#include "intermediate/grammar/grammar.hpp"

namespace intermediate::grammar {

    struct FunctionParameterTag {
        static constexpr std::uint32_t rule_id = 0x3000C;
    };
    struct FunctionDeclaratorTag {
        static constexpr std::uint32_t rule_id = 0x3000D;
    };
    struct FunctionDeclarationTag {
        static constexpr std::uint32_t rule_id = 0x3000E;
    };
    struct ClassBaseClauseTag {
        static constexpr std::uint32_t rule_id = 0x3000F;
    };
    struct DataMemberDeclarationTag {
        static constexpr std::uint32_t rule_id = 0x30010;
    };
    struct ConstructorDeclarationTag {
        static constexpr std::uint32_t rule_id = 0x30011;
    };
    struct DestructorDeclarationTag {
        static constexpr std::uint32_t rule_id = 0x30012;
    };
    struct OperatorDeclarationTag {
        static constexpr std::uint32_t rule_id = 0x30013;
    };
    struct BaseUsingDeclarationTag {
        static constexpr std::uint32_t rule_id = 0x30014;
    };
    struct ClassMemberTag {
        static constexpr std::uint32_t rule_id = 0x30015;
    };
    struct ClassBodyTag {
        static constexpr std::uint32_t rule_id = 0x30016;
    };
    struct ClassDeclarationTag {
        static constexpr std::uint32_t rule_id = 0x30017;
    };
    struct MemberFunctionDeclarationTag {
        static constexpr std::uint32_t rule_id = 0x30018;
    };

    constexpr auto function_parameter() { return RuleRef<FunctionParameterTag>{}; }
    constexpr auto function_declarator() { return RuleRef<FunctionDeclaratorTag>{}; }
    constexpr auto function_declaration() { return RuleRef<FunctionDeclarationTag>{}; }
    constexpr auto class_base_clause() { return RuleRef<ClassBaseClauseTag>{}; }
    constexpr auto data_member_declaration() { return RuleRef<DataMemberDeclarationTag>{}; }
    constexpr auto constructor_declaration() { return RuleRef<ConstructorDeclarationTag>{}; }
    constexpr auto destructor_declaration() { return RuleRef<DestructorDeclarationTag>{}; }
    constexpr auto operator_declaration() { return RuleRef<OperatorDeclarationTag>{}; }
    constexpr auto base_using_declaration() { return RuleRef<BaseUsingDeclarationTag>{}; }
    constexpr auto class_member() { return RuleRef<ClassMemberTag>{}; }
    constexpr auto class_body() { return RuleRef<ClassBodyTag>{}; }
    constexpr auto class_declaration() { return RuleRef<ClassDeclarationTag>{}; }
    constexpr auto member_function_declaration() { return RuleRef<MemberFunctionDeclarationTag>{}; }

    inline constexpr auto parameter_array_suffix = capture<"parameter-array-suffix">(
        sequence(token<frontend::Token::Kind::punc_lbracket>(), optional(assignment_expression()), token<frontend::Token::Kind::punc_rbracket>()));
    inline constexpr auto declarator_array_suffix = capture<"declarator-array-suffix">(
        sequence(token<frontend::Token::Kind::punc_lbracket>(), assignment_expression(), token<frontend::Token::Kind::punc_rbracket>()));
    inline constexpr auto ordinary_parameter = capture<"ordinary-parameter">(sequence(
        optional(capture<"parameter-mutability-marker">(token<frontend::Token::Kind::kw_mut>())), capture<"parameter-type">(type()),
        capture<"parameter-name">(token<frontend::Token::Kind::identifier>()), optional(parameter_array_suffix), repeat(declarator_array_suffix),
        optional(capture<"compat-parameter-default">(sequence(token<frontend::Token::Kind::punc_equal>(), assignment_expression())))));
    inline constexpr auto explicit_object_parameter = capture<"explicit-object-parameter">(
        sequence(optional(capture<"mutable-object-marker">(token<frontend::Token::Kind::kw_mut>())), token<frontend::Token::Kind::kw_this>()));
    inline constexpr auto function_parameter_rule = alternative(explicit_object_parameter, ordinary_parameter);

    inline constexpr auto parameter_sequence =
        alternative(capture<"empty-parameter-sequence">(sequence()), capture<"compat-variadic-only">(token<frontend::Token::Kind::punc_ellipsis>()),
                    capture<"nonempty-parameter-sequence">(
                        sequence(function_parameter(), repeat(sequence(token<frontend::Token::Kind::punc_comma>(), function_parameter())),
                                 optional(capture<"compat-variadic-tail">(
                                     sequence(token<frontend::Token::Kind::punc_comma>(), token<frontend::Token::Kind::punc_ellipsis>()))))));
    inline constexpr auto function_return_form = capture<"function-return-form">(
        sequence(optional(capture<"discard-marker">(token<frontend::Token::Kind::kw_discard>())), capture<"return-type">(type()),
                 repeat(sequence(token<frontend::Token::Kind::punc_pipe>(), capture<"return-alternative">(type())))));
    inline constexpr auto function_declarator_rule =
        sequence(token<frontend::Token::Kind::kw_fn>(), capture<"function-name">(token<frontend::Token::Kind::identifier>()),
                 token<frontend::Token::Kind::punc_lparen>(), parameter_sequence, token<frontend::Token::Kind::punc_rparen>(),
                 optional(sequence(token<frontend::Token::Kind::punc_arrow>(), function_return_form)));

    inline constexpr auto declaration_export_marker = capture<"compat-export-marker">(token<frontend::Token::Kind::kw_export>());
    inline constexpr auto declaration_c_linkage = capture<"compat-c-linkage">(
        sequence(token<frontend::Token::Kind::kw_extern>(), capture<"compat-linkage-string">(token<frontend::Token::Kind::string_literal>())));
    inline constexpr auto deleted_declaration_suffix = capture<"compat-deleted-suffix">(
        sequence(token<frontend::Token::Kind::punc_equal>(), capture<"compat-delete-spelling">(token<frontend::Token::Kind::identifier>()),
                 token<frontend::Token::Kind::punc_semicolon>()));
    inline constexpr auto function_declaration_suffix =
        alternative(capture<"function-declaration-terminator">(token<frontend::Token::Kind::punc_semicolon>()),
                    capture<"function-definition-body">(compound_block()), deleted_declaration_suffix);
    inline constexpr auto function_declaration_rule =
        declaration(sequence(optional(capture<"function-template-head">(template_head_reference())),
                             optional(capture<"function-requires-clause">(requires_clause)), optional(declaration_export_marker),
                             optional(declaration_c_linkage), capture<"function-declarator">(function_declarator()), function_declaration_suffix));
    inline constexpr auto member_function_declaration_rule =
        alternative(sequence(token<frontend::Token::Kind::kw_fn>(), function_declarator(), function_declaration_suffix),
                    sequence(template_head_reference(), optional(capture<"member-function-requires">(requires_clause)), function_declarator(),
                             function_declaration_suffix),
                    sequence(template_head_reference(), optional(capture<"member-function-requires">(requires_clause)), declaration_export_marker,
                             optional(declaration_c_linkage), function_declarator(), function_declaration_suffix),
                    sequence(requires_clause, optional(declaration_export_marker), optional(declaration_c_linkage), function_declarator(),
                             function_declaration_suffix));

    inline constexpr auto class_access_specifier = alternative(
        token<frontend::Token::Kind::kw_public>(), token<frontend::Token::Kind::kw_protected>(), token<frontend::Token::Kind::kw_private>());
    inline constexpr auto class_base_specifier =
        capture<"class-base-specifier">(sequence(optional(capture<"base-access">(class_access_specifier)), capture<"base-type">(type_name())));
    inline constexpr auto class_base_clause_rule = sequence(
        token<frontend::Token::Kind::punc_colon>(),
        capture<"class-bases">(nonempty_delimited_list<frontend::Token::Kind::punc_comma, frontend::Token::Kind::punc_lbrace>(class_base_specifier)));

    inline constexpr auto member_initializer =
        capture<"compat-member-equal-initializer">(sequence(token<frontend::Token::Kind::punc_equal>(), assignment_expression()));
    inline constexpr auto init_declarator = capture<"init-declarator">(
        sequence(capture<"member-name">(token<frontend::Token::Kind::identifier>()), repeat(declarator_array_suffix), optional(member_initializer)));
    inline constexpr auto data_member_declaration_rule =
        declaration(sequence(optional(capture<"member-static">(token<frontend::Token::Kind::kw_static>())), capture<"member-type">(type()),
                             nonempty_delimited_list<frontend::Token::Kind::punc_comma, frontend::Token::Kind::punc_semicolon>(init_declarator),
                             token<frontend::Token::Kind::punc_semicolon>()));

    inline constexpr auto constructor_failure =
        sequence(token<frontend::Token::Kind::punc_exclamation>(), capture<"constructor-first-failure-type">(type()),
                 repeat(sequence(token<frontend::Token::Kind::punc_pipe>(), capture<"constructor-additional-failure-type">(type()))));
    inline constexpr auto constructor_argument = capture<"constructor-argument">(
        sequence(optional(capture<"argument-access-marker">(token<frontend::Token::Kind::punc_at>())), assignment_expression()));
    inline constexpr auto constructor_base_initializer = capture<"constructor-base-initializer">(
        sequence(capture<"base-initializer-type">(type_name()), token<frontend::Token::Kind::punc_lparen>(),
                 delimited_list<frontend::Token::Kind::punc_comma, frontend::Token::Kind::punc_rparen>(constructor_argument),
                 token<frontend::Token::Kind::punc_rparen>()));
    inline constexpr auto constructor_member_initializer = capture<"constructor-member-initializer">(
        sequence(optional(capture<"initializer-access">(class_access_specifier)), token<frontend::Token::Kind::kw_this>(),
                 token<frontend::Token::Kind::punc_dot>(), capture<"initialized-member-name">(token<frontend::Token::Kind::identifier>()),
                 token<frontend::Token::Kind::punc_equal>(), assignment_expression()));
    inline constexpr auto constructor_initializer = alternative(constructor_base_initializer, constructor_member_initializer);
    inline constexpr auto constructor_initializer_list = capture<"constructor-initializers">(
        sequence(token<frontend::Token::Kind::punc_colon>(),
                 nonempty_delimited_list<frontend::Token::Kind::punc_comma, frontend::Token::Kind::punc_lbrace>(constructor_initializer)));
    inline constexpr auto constructor_declaration_rule = declaration(
        sequence(optional(capture<"compat-implicit-constructor">(token<frontend::Token::Kind::kw_implicit>())), token<frontend::Token::Kind::kw_fn>(),
                 capture<"constructor-name">(type_name()), token<frontend::Token::Kind::punc_lparen>(),
                 delimited_list<frontend::Token::Kind::punc_comma, frontend::Token::Kind::punc_rparen>(function_parameter()),
                 token<frontend::Token::Kind::punc_rparen>(), optional(capture<"constructor-failures">(constructor_failure)),
                 alternative(capture<"constructor-declaration-terminator">(token<frontend::Token::Kind::punc_semicolon>()),
                             sequence(optional(constructor_initializer_list), capture<"constructor-definition-body">(compound_block())),
                             capture<"compat-deleted-constructor">(deleted_declaration_suffix))));

    inline constexpr auto destructor_declaration_rule = declaration(
        sequence(token<frontend::Token::Kind::kw_fn>(), token<frontend::Token::Kind::punc_tilde>(), capture<"destructor-name">(type_name()),
                 token<frontend::Token::Kind::punc_lparen>(), explicit_object_parameter, token<frontend::Token::Kind::punc_rparen>(),
                 alternative(capture<"destructor-declaration-terminator">(token<frontend::Token::Kind::punc_semicolon>()),
                             capture<"destructor-definition-body">(compound_block()))));

    inline constexpr auto operator_spelling = alternative(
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
        token<frontend::Token::Kind::punc_equal>(), token<frontend::Token::Kind::punc_plusequal>(), token<frontend::Token::Kind::punc_minusequal>(),
        token<frontend::Token::Kind::punc_starequal>(), token<frontend::Token::Kind::punc_slashequal>(),
        token<frontend::Token::Kind::punc_percentequal>(), token<frontend::Token::Kind::punc_ampersandequal>(),
        token<frontend::Token::Kind::punc_pipeequal>(), token<frontend::Token::Kind::punc_caretequal>(),
        token<frontend::Token::Kind::punc_lchevron_lchevron_equal>(), token<frontend::Token::Kind::punc_rchevron_rchevron_equal>());
    inline constexpr auto operator_name_and_designator = alternative(
        capture<"operator-token-designator">(operator_spelling),
        capture<"call-operator-designator">(sequence(token<frontend::Token::Kind::punc_lparen>(), token<frontend::Token::Kind::punc_rparen>())),
        capture<"subscript-operator-designator">(
            sequence(token<frontend::Token::Kind::punc_lbracket>(), token<frontend::Token::Kind::punc_rbracket>())));
    inline constexpr auto operator_declarator_rule = alternative(
        sequence(optional(capture<"compat-implicit-operator">(token<frontend::Token::Kind::kw_implicit>())), token<frontend::Token::Kind::kw_fn>(),
                 capture<"compat-operator-keyword">(token<frontend::Token::Kind::identifier>()), operator_name_and_designator,
                 token<frontend::Token::Kind::punc_lparen>(),
                 delimited_list<frontend::Token::Kind::punc_comma, frontend::Token::Kind::punc_rparen>(function_parameter()),
                 token<frontend::Token::Kind::punc_rparen>(), optional(sequence(token<frontend::Token::Kind::punc_arrow>(), function_return_form))),
        sequence(token<frontend::Token::Kind::kw_fn>(), token<frontend::Token::Kind::identifier>(), capture<"conversion-target">(type()),
                 token<frontend::Token::Kind::punc_lparen>(), token<frontend::Token::Kind::punc_rparen>()),
        sequence(token<frontend::Token::Kind::kw_op>(), operator_name_and_designator, token<frontend::Token::Kind::punc_lparen>(),
                 delimited_list<frontend::Token::Kind::punc_comma, frontend::Token::Kind::punc_rparen>(function_parameter()),
                 token<frontend::Token::Kind::punc_rparen>()));
    inline constexpr auto operator_declaration_rule =
        declaration(sequence(optional(capture<"operator-requires-clause">(requires_clause)), capture<"operator-declarator">(operator_declarator_rule),
                             alternative(capture<"operator-declaration-terminator">(token<frontend::Token::Kind::punc_semicolon>()),
                                         capture<"operator-definition-body">(compound_block()))));

    inline constexpr auto base_using_declaration_rule = declaration(
        sequence(token<frontend::Token::Kind::kw_using>(), capture<"base-using-type">(type_name()), token<frontend::Token::Kind::punc_coloncolon>(),
                 capture<"inherited-member-name">(token<frontend::Token::Kind::identifier>()), token<frontend::Token::Kind::punc_semicolon>()));
    inline constexpr auto class_access_section =
        capture<"class-access-transition">(sequence(class_access_specifier, token<frontend::Token::Kind::punc_colon>()));
    inline constexpr auto class_member_rule =
        alternative(class_access_section, sequence(optional(capture<"class-member-requires-clause">(requires_clause)),
                                                   alternative(data_member_declaration(), constructor_declaration(), destructor_declaration(),
                                                               operator_declaration(), member_function_declaration(), base_using_declaration())));
    inline constexpr auto class_body_rule = repeat(capture<"ordered-class-member">(class_member()));
    inline constexpr auto class_declaration_rule = declaration(
        sequence(optional(capture<"class-template-head">(template_head_reference())), optional(capture<"class-requires-clause">(requires_clause)),
                 optional(declaration_export_marker), token<frontend::Token::Kind::kw_class>(),
                 capture<"class-name">(token<frontend::Token::Kind::identifier>()),
                 alternative(capture<"class-forward-declaration">(token<frontend::Token::Kind::punc_semicolon>()),
                             sequence(optional(class_base_clause()), token<frontend::Token::Kind::punc_lbrace>(), capture<"class-body">(class_body()),
                                      token<frontend::Token::Kind::punc_rbrace>(),
                                      optional(capture<"compat-class-trailing-semicolon">(token<frontend::Token::Kind::punc_semicolon>()))))));

    template <>
    struct GrammarDefinition<FunctionParameterTag> {
        static constexpr auto rule() { return function_parameter_rule; }
    };
    template <>
    struct GrammarDefinition<FunctionDeclaratorTag> {
        static constexpr auto rule() { return function_declarator_rule; }
    };
    template <>
    struct GrammarDefinition<FunctionDeclarationTag> {
        static constexpr auto rule() { return function_declaration_rule; }
    };
    template <>
    struct GrammarDefinition<ClassBaseClauseTag> {
        static constexpr auto rule() { return class_base_clause_rule; }
    };
    template <>
    struct GrammarDefinition<DataMemberDeclarationTag> {
        static constexpr auto rule() { return data_member_declaration_rule; }
    };
    template <>
    struct GrammarDefinition<ConstructorDeclarationTag> {
        static constexpr auto rule() { return constructor_declaration_rule; }
    };
    template <>
    struct GrammarDefinition<DestructorDeclarationTag> {
        static constexpr auto rule() { return destructor_declaration_rule; }
    };
    template <>
    struct GrammarDefinition<OperatorDeclarationTag> {
        static constexpr auto rule() { return operator_declaration_rule; }
    };
    template <>
    struct GrammarDefinition<BaseUsingDeclarationTag> {
        static constexpr auto rule() { return base_using_declaration_rule; }
    };
    template <>
    struct GrammarDefinition<ClassMemberTag> {
        static constexpr auto rule() { return class_member_rule; }
    };
    template <>
    struct GrammarDefinition<ClassBodyTag> {
        static constexpr auto rule() { return class_body_rule; }
    };
    template <>
    struct GrammarDefinition<ClassDeclarationTag> {
        static constexpr auto rule() { return class_declaration_rule; }
    };
    template <>
    struct GrammarDefinition<MemberFunctionDeclarationTag> {
        static constexpr auto rule() { return member_function_declaration_rule; }
    };

} // namespace intermediate::grammar
