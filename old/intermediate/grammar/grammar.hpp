#pragma once

#include "frontend/token.hpp"

#include <array>
#include <string_view>
#include <tuple>
#include <type_traits>

namespace intermediate::grammar {

    enum class Role : unsigned char { declaration = 1, statement = 2, expression = 4 };

    inline constexpr unsigned char declaration_role = static_cast<unsigned char>(Role::declaration);
    inline constexpr unsigned char statement_role = static_cast<unsigned char>(Role::statement);
    inline constexpr unsigned char expression_role = static_cast<unsigned char>(Role::expression);
    inline constexpr unsigned char declaration_statement_roles = declaration_role | statement_role;

    template <typename Rule, unsigned char Roles>
    struct Categorized {
        Rule rule;
        static constexpr unsigned char roles = Roles;
    };

    template <typename Rule>
    constexpr auto declaration(Rule rule) {
        return Categorized<Rule, declaration_role>{rule};
    }
    template <typename Rule>
    constexpr auto statement(Rule rule) {
        return Categorized<Rule, statement_role>{rule};
    }
    template <typename Rule>
    constexpr auto expression(Rule rule) {
        return Categorized<Rule, expression_role>{rule};
    }
    template <typename Rule>
    constexpr auto declaration_statement(Rule rule) {
        return Categorized<Rule, declaration_statement_roles>{rule};
    }

    template <typename Rule>
    struct Optional {
        Rule rule;
    };
    template <typename Rule>
    constexpr auto optional(Rule rule) {
        return Optional<Rule>{rule};
    }

    template <typename Rule>
    struct Repeat {
        Rule rule;
    };
    template <typename Rule>
    constexpr auto repeat(Rule rule) {
        return Repeat<Rule>{rule};
    }

    template <typename... Rules>
    struct Alternative {
        std::tuple<Rules...> rules;
    };
    template <typename... Rules>
    constexpr auto alternative(Rules... rules) {
        return Alternative<Rules...>{std::tuple<Rules...>{rules...}};
    }

    template <typename Rule>
    struct RoleMask {
        static constexpr unsigned char value = 0;
    };
    template <typename Rule, unsigned char Roles>
    struct RoleMask<Categorized<Rule, Roles>> {
        static constexpr unsigned char value = Roles;
    };
    template <typename Rule>
    inline constexpr unsigned char role_mask_v = RoleMask<std::remove_cvref_t<Rule>>::value;

    template <frontend::Token::Kind Kind>
    struct Token {
        static constexpr auto kind = Kind;
    };
    struct ExpressionTag {
        static constexpr std::uint32_t rule_id = 0x30001;
    };
    struct AssignmentExpressionTag {
        static constexpr std::uint32_t rule_id = 0x30002;
    };
    struct TypeTag {
        static constexpr std::uint32_t rule_id = 0x30003;
    };
    struct TypeNameTag {
        static constexpr std::uint32_t rule_id = 0x30004;
    };
    struct CompoundBlockTag {
        static constexpr std::uint32_t rule_id = 0x30005;
    };
    struct QualifiedNameTag {
        static constexpr std::uint32_t rule_id = 0x30006;
    };
    struct QualifiedIdentifierTag {
        static constexpr std::uint32_t rule_id = 0x30036;
    };
    struct TemplateHeadTag {
        static constexpr std::uint32_t rule_id = 0x30007;
    };
    struct ConstraintExpressionTag {
        static constexpr std::uint32_t rule_id = 0x30008;
    };
    struct ConstraintPrimaryTag {
        static constexpr std::uint32_t rule_id = 0x30009;
    };
    struct OperationRequirementTag {
        static constexpr std::uint32_t rule_id = 0x3000A;
    };
    struct SourceDirectiveTag {
        static constexpr std::uint32_t rule_id = 0x3000B;
    };
    struct StatementTag {
        static constexpr std::uint32_t rule_id = 0x30019;
    };
    struct ForInitializerTag {
        static constexpr std::uint32_t rule_id = 0x3001A;
    };
    struct CaseLabelStatementTag {
        static constexpr std::uint32_t rule_id = 0x3001B;
    };
    struct JumpStatementTag {
        static constexpr std::uint32_t rule_id = 0x3001F;
    };
    struct CommaExpressionTag {
        static constexpr std::uint32_t rule_id = 0x30020;
    };
    struct ConditionalExpressionTag {
        static constexpr std::uint32_t rule_id = 0x30021;
    };
    struct LogicalOrExpressionTag {
        static constexpr std::uint32_t rule_id = 0x30022;
    };
    struct LogicalAndExpressionTag {
        static constexpr std::uint32_t rule_id = 0x30023;
    };
    struct InclusiveOrExpressionTag {
        static constexpr std::uint32_t rule_id = 0x30024;
    };
    struct ExclusiveOrExpressionTag {
        static constexpr std::uint32_t rule_id = 0x30025;
    };
    struct AndExpressionTag {
        static constexpr std::uint32_t rule_id = 0x30026;
    };
    struct EqualityExpressionTag {
        static constexpr std::uint32_t rule_id = 0x30027;
    };
    struct RelationalExpressionTag {
        static constexpr std::uint32_t rule_id = 0x30028;
    };
    struct ThreeWayComparisonExpressionTag {
        static constexpr std::uint32_t rule_id = 0x30029;
    };
    struct ShiftExpressionTag {
        static constexpr std::uint32_t rule_id = 0x3002A;
    };
    struct AdditiveExpressionTag {
        static constexpr std::uint32_t rule_id = 0x3002B;
    };
    struct MultiplicativeExpressionTag {
        static constexpr std::uint32_t rule_id = 0x3002C;
    };
    struct PointerToMemberExpressionTag {
        static constexpr std::uint32_t rule_id = 0x3002D;
    };
    struct UnaryExpressionTag {
        static constexpr std::uint32_t rule_id = 0x3002E;
    };
    struct PostfixExpressionTag {
        static constexpr std::uint32_t rule_id = 0x3002F;
    };
    struct PrimaryExpressionTag {
        static constexpr std::uint32_t rule_id = 0x30030;
    };
    struct ResultDispatchExpressionTag {
        static constexpr std::uint32_t rule_id = 0x30031;
    };
    struct CallArgumentTag {
        static constexpr std::uint32_t rule_id = 0x30032;
    };
    struct TemplateArgumentListTag {
        static constexpr std::uint32_t rule_id = 0x30033;
    };
    struct TypeNameComponentTag {
        static constexpr std::uint32_t rule_id = 0x30034;
    };
    struct PackIndexTag {
        static constexpr std::uint32_t rule_id = 0x30035;
    };
    struct ConstantExpressionTag {
        static constexpr std::uint32_t rule_id = 0x3001C;
    };
    struct VariableDeclarationTag {
        static constexpr std::uint32_t rule_id = 0x3001D;
    };
    struct InitDeclaratorTag {
        static constexpr std::uint32_t rule_id = 0x3001E;
    };
    struct BracedInitializerTag {
        static constexpr std::uint32_t rule_id = 0x30037;
    };
    struct TemplateAngleContextTag {};
    template <typename RuleTag>
    struct Nonterminal {
        using Tag = RuleTag;
    };
    template <typename RuleTag>
    struct RuleRef {
        using RuleTagType = RuleTag;
    };
    template <typename Tag, typename Rule>
    struct WithContext {
        Rule rule;
    };
    using Expression = Nonterminal<ExpressionTag>;
    using AssignmentExpression = Nonterminal<AssignmentExpressionTag>;
    using ConditionalExpression = Nonterminal<ConditionalExpressionTag>;
    using LogicalOrExpression = Nonterminal<LogicalOrExpressionTag>;
    using LogicalAndExpression = Nonterminal<LogicalAndExpressionTag>;
    using InclusiveOrExpression = Nonterminal<InclusiveOrExpressionTag>;
    using ExclusiveOrExpression = Nonterminal<ExclusiveOrExpressionTag>;
    using AndExpression = Nonterminal<AndExpressionTag>;
    using EqualityExpression = Nonterminal<EqualityExpressionTag>;
    using RelationalExpression = Nonterminal<RelationalExpressionTag>;
    using ThreeWayComparisonExpression = Nonterminal<ThreeWayComparisonExpressionTag>;
    using ShiftExpression = Nonterminal<ShiftExpressionTag>;
    using AdditiveExpression = Nonterminal<AdditiveExpressionTag>;
    using MultiplicativeExpression = Nonterminal<MultiplicativeExpressionTag>;
    using PointerToMemberExpression = Nonterminal<PointerToMemberExpressionTag>;
    using UnaryExpression = Nonterminal<UnaryExpressionTag>;
    using PostfixExpression = Nonterminal<PostfixExpressionTag>;
    using PrimaryExpression = Nonterminal<PrimaryExpressionTag>;
    using ResultDispatchExpression = Nonterminal<ResultDispatchExpressionTag>;
    using CallArgument = RuleRef<CallArgumentTag>;
    using TemplateArgumentList = RuleRef<TemplateArgumentListTag>;
    using TypeNameComponent = RuleRef<TypeNameComponentTag>;
    using PackIndex = RuleRef<PackIndexTag>;
    using Type = Nonterminal<TypeTag>;
    using TypeName = Nonterminal<TypeNameTag>;
    using CompoundBlock = Nonterminal<CompoundBlockTag>;
    using QualifiedName = Nonterminal<QualifiedNameTag>;
    using QualifiedIdentifier = Nonterminal<QualifiedIdentifierTag>;
    using TemplateHead = Nonterminal<TemplateHeadTag>;
    using ConstraintExpression = RuleRef<ConstraintExpressionTag>;
    using ConstraintPrimary = RuleRef<ConstraintPrimaryTag>;
    using OperationRequirement = RuleRef<OperationRequirementTag>;
    using SourceDirective = RuleRef<SourceDirectiveTag>;
    template <typename Rule, frontend::Token::Kind Separator, frontend::Token::Kind Terminator, bool AllowEmpty = true>
    struct DelimitedList {
        Rule rule;
    };
    template <std::size_t Size>
    struct FixedString {
        char value[Size]{};

        consteval FixedString(const char (&text)[Size]) {
            for (std::size_t index = 0; index < Size; ++index) {
                value[index] = text[index];
            }
        }

        constexpr std::string_view view() const noexcept { return {value, Size - 1}; }
        constexpr bool operator==(const FixedString&) const = default;
    };

    template <std::size_t Size>
    FixedString(const char (&)[Size]) -> FixedString<Size>;

    template <FixedString Name, typename Rule>
    struct Capture {
        using RuleType = Rule;
        static constexpr std::string_view name = Name.view();
        Rule rule;
    };
    template <typename... Rules>
    struct Sequence {
        std::tuple<Rules...> rules;
    };

    template <auto Family>
    struct Commit {
        static constexpr auto family = Family;
    };

    template <frontend::Token::Kind Kind>
    constexpr auto token() {
        return Token<Kind>{};
    }
    constexpr auto expression() { return Expression{}; }
    constexpr auto assignment_expression() { return AssignmentExpression{}; }
    constexpr auto conditional_expression() { return ConditionalExpression{}; }
    constexpr auto logical_or_expression() { return LogicalOrExpression{}; }
    constexpr auto logical_and_expression() { return LogicalAndExpression{}; }
    constexpr auto inclusive_or_expression() { return InclusiveOrExpression{}; }
    constexpr auto exclusive_or_expression() { return ExclusiveOrExpression{}; }
    constexpr auto and_expression() { return AndExpression{}; }
    constexpr auto equality_expression() { return EqualityExpression{}; }
    constexpr auto relational_expression() { return RelationalExpression{}; }
    constexpr auto three_way_comparison_expression() { return ThreeWayComparisonExpression{}; }
    constexpr auto shift_expression() { return ShiftExpression{}; }
    constexpr auto additive_expression() { return AdditiveExpression{}; }
    constexpr auto multiplicative_expression() { return MultiplicativeExpression{}; }
    constexpr auto pointer_to_member_expression() { return PointerToMemberExpression{}; }
    constexpr auto unary_expression() { return UnaryExpression{}; }
    constexpr auto postfix_expression() { return PostfixExpression{}; }
    constexpr auto primary_expression() { return PrimaryExpression{}; }
    constexpr auto result_dispatch_expression() { return ResultDispatchExpression{}; }
    constexpr auto call_argument() { return CallArgument{}; }
    constexpr auto template_argument_list() { return TemplateArgumentList{}; }
    constexpr auto type_name_component() { return TypeNameComponent{}; }
    constexpr auto pack_index() { return PackIndex{}; }
    constexpr auto type() { return Type{}; }
    constexpr auto type_name() { return TypeName{}; }
    constexpr auto compound_block() { return CompoundBlock{}; }
    constexpr auto qualified_name() { return QualifiedName{}; }
    constexpr auto qualified_identifier() { return QualifiedIdentifier{}; }
    constexpr auto template_head() { return TemplateHead{}; }
    constexpr auto template_head_reference() { return RuleRef<TemplateHeadTag>{}; }
    constexpr auto constraint_expression() { return ConstraintExpression{}; }
    constexpr auto constraint_primary() { return ConstraintPrimary{}; }
    constexpr auto operation_requirement() { return OperationRequirement{}; }
    constexpr auto source_directive() { return SourceDirective{}; }
    constexpr auto statement() { return Nonterminal<StatementTag>{}; }
    constexpr auto for_initializer() { return RuleRef<ForInitializerTag>{}; }
    constexpr auto case_label_statement() { return RuleRef<CaseLabelStatementTag>{}; }
    constexpr auto jump_statement() { return RuleRef<JumpStatementTag>{}; }
    constexpr auto constant_expression() { return RuleRef<ConstantExpressionTag>{}; }
    constexpr auto variable_declaration() { return RuleRef<VariableDeclarationTag>{}; }
    constexpr auto init_declarator_reference() { return RuleRef<InitDeclaratorTag>{}; }
    template <frontend::Token::Kind Separator, frontend::Token::Kind Terminator, typename Rule>
    constexpr auto delimited_list(Rule rule) {
        return DelimitedList<Rule, Separator, Terminator, true>{rule};
    }
    template <frontend::Token::Kind Separator, frontend::Token::Kind Terminator, typename Rule>
    constexpr auto nonempty_delimited_list(Rule rule) {
        return DelimitedList<Rule, Separator, Terminator, false>{rule};
    }
    template <FixedString Name, typename Rule>
    constexpr auto capture(Rule rule) {
        return Capture<Name, Rule>{rule};
    }
    template <typename... Rules>
    constexpr auto sequence(Rules... rules) {
        return Sequence<Rules...>{std::tuple<Rules...>{rules...}};
    }
    template <typename Tag, typename Rule>
    constexpr auto with_context(Rule rule) {
        return WithContext<Tag, Rule>{rule};
    }
    template <auto Family>
    constexpr auto commit() {
        return Commit<Family>{};
    }

    // Named rules remain opaque in the grammar graph. The plan matcher expands
    // them recursively so they retain the same token view, branch state and
    // failure provenance as inline productions.
    inline constexpr auto constraint_conjunction =
        sequence(constraint_primary(), repeat(sequence(token<frontend::Token::Kind::punc_ampersandampersand>(), constraint_primary())));
    inline constexpr auto constraint_disjunction =
        sequence(constraint_conjunction, repeat(sequence(token<frontend::Token::Kind::punc_pipepipe>(), constraint_conjunction)));
    inline constexpr auto requires_clause = sequence(token<frontend::Token::Kind::kw_requires>(), constraint_disjunction);

    inline constexpr auto qualified_name_rule = capture<"qualified-name">(
        sequence(optional(capture<"global-name-qualifier">(token<frontend::Token::Kind::punc_coloncolon>())),
                 capture<"qualified-name-owner">(token<frontend::Token::Kind::identifier>()), token<frontend::Token::Kind::punc_coloncolon>(),
                 capture<"qualified-name-final-component">(token<frontend::Token::Kind::identifier>()),
                 repeat(sequence(token<frontend::Token::Kind::punc_coloncolon>(),
                                 capture<"qualified-name-trailing-component">(token<frontend::Token::Kind::identifier>())))));

    inline constexpr auto qualified_identifier_rule = capture<"qualified-identifier">(
        sequence(optional(capture<"global-identifier-qualifier">(token<frontend::Token::Kind::punc_coloncolon>())),
                 capture<"qualified-identifier-component">(token<frontend::Token::Kind::identifier>()),
                 repeat(sequence(token<frontend::Token::Kind::punc_coloncolon>(),
                                 capture<"qualified-identifier-trailing-component">(token<frontend::Token::Kind::identifier>())))));

    inline constexpr auto named_concept_predicate =
        sequence(qualified_identifier(), optional(with_context<TemplateAngleContextTag>(sequence(
                                             token<frontend::Token::Kind::punc_lchevron>(),
                                             delimited_list<frontend::Token::Kind::punc_comma, frontend::Token::Kind::punc_rchevron>(type_name())))));
    inline constexpr auto inline_concept_requirements =
        sequence(token<frontend::Token::Kind::kw_concept>(), token<frontend::Token::Kind::punc_lbrace>(), repeat(operation_requirement()),
                 token<frontend::Token::Kind::punc_rbrace>());
    inline constexpr auto constrained_template_prefix = sequence(optional(template_head()), optional(requires_clause));

    inline constexpr auto type_template_parameter = capture<"template-type-parameter">(
        sequence(token<frontend::Token::Kind::kw_typename>(), optional(capture<"template-type-pack">(token<frontend::Token::Kind::punc_ellipsis>())),
                 capture<"template-type-parameter-name">(token<frontend::Token::Kind::identifier>()),
                 optional(sequence(token<frontend::Token::Kind::punc_equal>(), capture<"template-type-default">(type())))));
    inline constexpr auto value_template_parameter = capture<"template-value-parameter">(
        sequence(capture<"template-value-type">(type()), optional(capture<"template-value-pack">(token<frontend::Token::Kind::punc_ellipsis>())),
                 capture<"template-value-parameter-name">(token<frontend::Token::Kind::identifier>()),
                 optional(sequence(token<frontend::Token::Kind::punc_equal>(), capture<"template-value-default">(assignment_expression())))));
    inline constexpr auto template_parameter_rule = alternative(type_template_parameter, value_template_parameter);
    inline constexpr auto template_head_rule =
        sequence(token<frontend::Token::Kind::kw_template>(), token<frontend::Token::Kind::punc_lchevron>(),
                 capture<"template-parameter-list">(
                     nonempty_delimited_list<frontend::Token::Kind::punc_comma, frontend::Token::Kind::punc_rchevron>(template_parameter_rule)),
                 token<frontend::Token::Kind::punc_rchevron>());

    // These are inactive production definitions. Their catalog entries remain
    // incomplete while any referenced type, expression, constraint, or
    // operation-requirement production is unresolved.
    inline constexpr auto type_alias_declaration_rule = declaration(
        sequence(optional(capture<"alias-template-head">(template_head_reference())), optional(capture<"alias-constraint">(requires_clause)),
                 token<frontend::Token::Kind::kw_using>(), capture<"alias-name">(token<frontend::Token::Kind::identifier>()),
                 token<frontend::Token::Kind::punc_equal>(), capture<"alias-target">(type()), token<frontend::Token::Kind::punc_semicolon>()));
    inline constexpr auto concept_declaration_rule =
        declaration(sequence(capture<"concept-template-head">(template_head_reference()), token<frontend::Token::Kind::kw_concept>(),
                             capture<"concept-name">(token<frontend::Token::Kind::identifier>()), token<frontend::Token::Kind::punc_lbrace>(),
                             repeat(capture<"concept-operation-requirement">(operation_requirement())), token<frontend::Token::Kind::punc_rbrace>()));

    inline constexpr auto constraint_primary_alternatives =
        alternative(capture<"parenthesized">(
                        sequence(token<frontend::Token::Kind::punc_lparen>(), constraint_expression(), token<frontend::Token::Kind::punc_rparen>())),
                    capture<"named-predicate">(named_concept_predicate), capture<"inline-concept">(inline_concept_requirements));

    // The following requirement spellings mirror the current compiler's
    // implementation subset. The specification leaves this grammar open, so
    // catalog completeness must remain false until its normative rule settles.
    inline constexpr auto function_requirement_name =
        alternative(capture<"unqualified-function-requirement-name">(token<frontend::Token::Kind::identifier>()),
                    capture<"qualified-function-requirement-name">(
                        sequence(capture<"function-requirement-owner">(
                                     sequence(token<frontend::Token::Kind::identifier>(), optional(template_argument_list()))),
                                 repeat(sequence(token<frontend::Token::Kind::punc_coloncolon>(),
                                                 capture<"function-requirement-owner-component">(
                                                     sequence(token<frontend::Token::Kind::identifier>(), optional(template_argument_list()))))),
                                 token<frontend::Token::Kind::punc_coloncolon>(),
                                 capture<"function-requirement-member-name">(token<frontend::Token::Kind::identifier>()))));
    inline constexpr auto function_operation_requirement =
        sequence(token<frontend::Token::Kind::kw_fn>(), capture<"function-requirement-name">(function_requirement_name),
                 token<frontend::Token::Kind::punc_lparen>(),
                 delimited_list<frontend::Token::Kind::punc_comma, frontend::Token::Kind::punc_rparen>(
                     sequence(type_name(), optional(token<frontend::Token::Kind::identifier>()))),
                 token<frontend::Token::Kind::punc_arrow>(), type_name(),
                 repeat(sequence(token<frontend::Token::Kind::punc_pipe>(), type_name())), token<frontend::Token::Kind::punc_semicolon>());
    inline constexpr auto operator_operation_requirement = sequence(
        token<frontend::Token::Kind::kw_op>(),
        alternative(token<frontend::Token::Kind::punc_plus>(), token<frontend::Token::Kind::punc_minus>(), token<frontend::Token::Kind::punc_star>(),
                    token<frontend::Token::Kind::punc_slash>(), token<frontend::Token::Kind::punc_percent>(),
                    token<frontend::Token::Kind::punc_ampersand>(), token<frontend::Token::Kind::punc_pipe>(),
                    token<frontend::Token::Kind::punc_caret>(), token<frontend::Token::Kind::punc_exclamation>(),
                    token<frontend::Token::Kind::punc_tilde>(), token<frontend::Token::Kind::punc_plusplus>(),
                    token<frontend::Token::Kind::punc_minusminus>(), token<frontend::Token::Kind::punc_lchevron_lchevron>(),
                    token<frontend::Token::Kind::punc_rchevron_rchevron>(), token<frontend::Token::Kind::punc_ampersandampersand>(),
                    token<frontend::Token::Kind::punc_pipepipe>(), token<frontend::Token::Kind::punc_spaceship>(),
                    token<frontend::Token::Kind::punc_equalequal>(), token<frontend::Token::Kind::punc_exclamationequal>(),
                    token<frontend::Token::Kind::punc_lchevron>(), token<frontend::Token::Kind::punc_rchevron>(),
                    token<frontend::Token::Kind::punc_lchevron_equal>(), token<frontend::Token::Kind::punc_rchevron_equal>()),
        token<frontend::Token::Kind::punc_lparen>(),
        delimited_list<frontend::Token::Kind::punc_comma, frontend::Token::Kind::punc_rparen>(
            sequence(type_name(), optional(token<frontend::Token::Kind::identifier>()))),
        token<frontend::Token::Kind::punc_arrow>(), type_name(),
        repeat(sequence(token<frontend::Token::Kind::punc_pipe>(), type_name())), token<frontend::Token::Kind::punc_semicolon>());
    inline constexpr auto operation_requirement_alternatives =
        alternative(capture<"function-requirement">(function_operation_requirement), capture<"operator-requirement">(operator_operation_requirement));

    inline constexpr auto source_file_include = capture<"include-file">(
        sequence(token<frontend::Token::Kind::kw_include>(), capture<"include-file-path">(token<frontend::Token::Kind::string_literal>()),
                 token<frontend::Token::Kind::punc_semicolon>()));
    inline constexpr auto source_library_include =
        capture<"include-library">(sequence(token<frontend::Token::Kind::kw_include>(), token<frontend::Token::Kind::punc_lchevron>(),
                                            capture<"include-library-name">(token<frontend::Token::Kind::identifier>()),
                                            token<frontend::Token::Kind::punc_rchevron>(), token<frontend::Token::Kind::punc_semicolon>()));
    inline constexpr auto source_file_import = capture<"import-file">(
        sequence(token<frontend::Token::Kind::kw_import>(), capture<"import-file-path">(token<frontend::Token::Kind::string_literal>()),
                 token<frontend::Token::Kind::punc_semicolon>()));
    inline constexpr auto source_module_import =
        capture<"import-module">(sequence(token<frontend::Token::Kind::kw_import>(), token<frontend::Token::Kind::punc_lchevron>(),
                                          capture<"import-module-name">(token<frontend::Token::Kind::identifier>()),
                                          token<frontend::Token::Kind::punc_rchevron>(), token<frontend::Token::Kind::punc_semicolon>()));
    inline constexpr auto source_directive_rule = alternative(source_file_include, source_library_include, source_file_import, source_module_import);

    template <typename Tag>
    struct GrammarDefinition;

    template <>
    struct GrammarDefinition<ConstraintExpressionTag> {
        static constexpr auto rule() { return constraint_disjunction; }
    };

    template <>
    struct GrammarDefinition<QualifiedNameTag> {
        static constexpr auto rule() { return qualified_name_rule; }
    };

    template <>
    struct GrammarDefinition<QualifiedIdentifierTag> {
        static constexpr auto rule() { return qualified_identifier_rule; }
    };

    template <>
    struct GrammarDefinition<ConstraintPrimaryTag> {
        static constexpr auto rule() { return constraint_primary_alternatives; }
    };

    template <>
    struct GrammarDefinition<OperationRequirementTag> {
        static constexpr auto rule() { return operation_requirement_alternatives; }
    };

    template <>
    struct GrammarDefinition<SourceDirectiveTag> {
        static constexpr auto rule() { return source_directive_rule; }
    };

    template <>
    struct GrammarDefinition<TemplateHeadTag> {
        static constexpr auto rule() { return template_head_rule; }
    };

    inline constexpr auto type_name_kinds = std::array{
        frontend::Token::Kind::kw_const, frontend::Token::Kind::kw_mut,     frontend::Token::Kind::identifier, frontend::Token::Kind::kw_bool,
        frontend::Token::Kind::kw_char,  frontend::Token::Kind::kw_f32,     frontend::Token::Kind::kw_f64,     frontend::Token::Kind::kw_float,
        frontend::Token::Kind::kw_i08,   frontend::Token::Kind::kw_i16,     frontend::Token::Kind::kw_i32,     frontend::Token::Kind::kw_i64,
        frontend::Token::Kind::kw_i128,  frontend::Token::Kind::kw_ptrdiff, frontend::Token::Kind::kw_u08,     frontend::Token::Kind::kw_u16,
        frontend::Token::Kind::kw_u32,   frontend::Token::Kind::kw_u64,     frontend::Token::Kind::kw_u128,    frontend::Token::Kind::kw_usize,
        frontend::Token::Kind::kw_void,  frontend::Token::Kind::kw_wchar,   frontend::Token::Kind::kw_wwchar};

} // namespace intermediate::grammar
