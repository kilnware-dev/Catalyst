#include "intermediate/grammar/declaration_scaffold.hpp"

#include "intermediate/grammar/declaration_rules.hpp"
#include "intermediate/grammar/source_directive_plan.hpp"
#include "intermediate/grammar/statement_rules.hpp"

#include <stdexcept>

namespace intermediate::grammar {
    namespace {

        ProductionSchema unresolved_rule(std::uint32_t id, std::string_view name, std::string note) {
            ProductionSchema schema{ProductionId{id}, name, {}};
            schema.completeness = ProductionCompleteness::unresolved;
            schema.completeness_note = std::move(note);
            return schema;
        }

        ProductionSchema schema_for(ProductionId id, std::string_view name, const auto& rule, ProductionCompleteness completeness,
                                    std::string note = {}) {
            SchemaBuildResult result = make_syntax_schema(id, name, rule, completeness);
            if (!result) {
                throw std::logic_error("Invalid grammar schema for " + std::string(name) + ": " + result.error);
            }
            result.production.completeness_note = std::move(note);
            return std::move(result.production);
        }

    } // namespace

    GrammarCatalog make_declaration_scaffold_catalog() {
        ProductionBuildResult source_directive = make_source_directive_production();
        if (!source_directive) {
            throw std::logic_error("Invalid source-directive grammar schema: " + source_directive.error);
        }

        std::vector<ProductionSchema> schemas;
        const auto add_incomplete_schema = [&](ProductionId id, std::string_view name, const auto& rule) {
            schemas.push_back(schema_for(id, name, rule, ProductionCompleteness::incomplete,
                                         "The grammar is defined, but selected-plan lowering and semantic consumers are incomplete"));
        };
        add_incomplete_schema(ProductionId{ExpressionTag::rule_id}, "expression", comma_expression_rule);
        add_incomplete_schema(ProductionId{AssignmentExpressionTag::rule_id}, "assignment-expression", assignment_expression_rule);
        add_incomplete_schema(ProductionId{ConditionalExpressionTag::rule_id}, "conditional-expression", conditional_expression_rule);
        add_incomplete_schema(ProductionId{LogicalOrExpressionTag::rule_id}, "logical-or-expression", logical_or_expression_rule);
        add_incomplete_schema(ProductionId{LogicalAndExpressionTag::rule_id}, "logical-and-expression", logical_and_expression_rule);
        add_incomplete_schema(ProductionId{InclusiveOrExpressionTag::rule_id}, "inclusive-or-expression", inclusive_or_expression_rule);
        add_incomplete_schema(ProductionId{ExclusiveOrExpressionTag::rule_id}, "exclusive-or-expression", exclusive_or_expression_rule);
        add_incomplete_schema(ProductionId{AndExpressionTag::rule_id}, "and-expression", and_expression_rule);
        add_incomplete_schema(ProductionId{EqualityExpressionTag::rule_id}, "equality-expression", equality_expression_rule);
        add_incomplete_schema(ProductionId{RelationalExpressionTag::rule_id}, "relational-expression", relational_expression_rule);
        add_incomplete_schema(ProductionId{ThreeWayComparisonExpressionTag::rule_id}, "three-way-comparison-expression",
                              three_way_comparison_expression_rule);
        add_incomplete_schema(ProductionId{ShiftExpressionTag::rule_id}, "shift-expression", shift_expression_rule);
        add_incomplete_schema(ProductionId{AdditiveExpressionTag::rule_id}, "additive-expression", additive_expression_rule);
        add_incomplete_schema(ProductionId{MultiplicativeExpressionTag::rule_id}, "multiplicative-expression", multiplicative_expression_rule);
        add_incomplete_schema(ProductionId{PointerToMemberExpressionTag::rule_id}, "pointer-to-member-expression", pointer_to_member_expression_rule);
        add_incomplete_schema(ProductionId{UnaryExpressionTag::rule_id}, "unary-expression", unary_expression_rule);
        add_incomplete_schema(ProductionId{PostfixExpressionTag::rule_id}, "postfix-expression", postfix_expression_rule);
        add_incomplete_schema(ProductionId{PrimaryExpressionTag::rule_id}, "primary-expression", primary_expression_rule);
        add_incomplete_schema(ProductionId{ResultDispatchExpressionTag::rule_id}, "result-dispatch-expression", result_dispatch_expression_rule);
        add_incomplete_schema(ProductionId{CallArgumentTag::rule_id}, "call-argument", call_argument_rule);
        add_incomplete_schema(ProductionId{TemplateArgumentListTag::rule_id}, "template-argument-list", template_argument_list_rule);
        add_incomplete_schema(ProductionId{TypeNameComponentTag::rule_id}, "type-name-component", type_name_component_rule);
        add_incomplete_schema(ProductionId{PackIndexTag::rule_id}, "pack-index", pack_index_rule);
        add_incomplete_schema(ProductionId{TypeTag::rule_id}, "type", type_rule);
        add_incomplete_schema(ProductionId{TypeNameTag::rule_id}, "type-name", type_name_rule);
        schemas.push_back(
            schema_for(ProductionId{QualifiedNameTag::rule_id}, "qualified-name", qualified_name_rule, ProductionCompleteness::complete));
        schemas.push_back(schema_for(ProductionId{QualifiedIdentifierTag::rule_id}, "qualified-identifier", qualified_identifier_rule,
                                     ProductionCompleteness::complete));
        schemas.push_back(schema_for(ProductionId{ConstantExpressionTag::rule_id}, "constant-expression", constant_expression_rule,
                                     ProductionCompleteness::incomplete,
                                     "qualified value lookup and integer meta-value validation are not lowered from selected plans"));
        schemas.push_back(schema_for(ProductionId{BracedInitializerTag::rule_id}, "braced-initializer", braced_initializer_rule,
                                     ProductionCompleteness::incomplete, "recursive initializer clauses have no selected-plan lowerer"));
        schemas.push_back(schema_for(ProductionId{InitDeclaratorTag::rule_id}, "init-declarator", init_declarator_rule,
                                     ProductionCompleteness::incomplete,
                                     "dependent array bounds, initializer actions, and ordered declarator scope updates are not lowered"));
        schemas.push_back(schema_for(ProductionId{VariableDeclarationTag::rule_id}, "variable-declaration", variable_declaration_rule,
                                     ProductionCompleteness::incomplete,
                                     "types, dependent bounds, initializer actions, and ordered declaration effects have no selected-plan lowerer"));

        schemas.push_back(schema_for(ProductionId{ConstraintExpressionTag::rule_id}, "constraint-expression", constraint_disjunction,
                                     ProductionCompleteness::complete));
        schemas.push_back(schema_for(
            ProductionId{ConstraintPrimaryTag::rule_id}, "constraint-primary", constraint_primary_alternatives, ProductionCompleteness::incomplete,
            "concept predicate arguments currently recognize type names only; the specification permits full template arguments"));
        schemas.push_back(schema_for(ProductionId{OperationRequirementTag::rule_id}, "operation-requirement", operation_requirement_alternatives,
                                     ProductionCompleteness::incomplete,
                                     "the Cinnabar specification leaves operation-requirement syntax incomplete"));
        schemas.push_back(schema_for(ProductionId{TemplateHeadTag::rule_id}, "template-head", template_head_rule, ProductionCompleteness::complete));
        schemas.push_back(std::move(source_directive.schema));
        schemas.push_back(
            schema_for(type_alias_declaration_production, "type-alias-declaration", type_alias_declaration_rule, ProductionCompleteness::complete));
        schemas.push_back(
            schema_for(concept_declaration_production, "concept-declaration", concept_declaration_rule, ProductionCompleteness::complete));
        schemas.push_back(schema_for(ProductionId{FunctionParameterTag::rule_id}, "function-parameter", function_parameter_rule,
                                     ProductionCompleteness::incomplete,
                                     "type, array-bound, default-expression, and parameter-context validation are not lowered from plans"));
        schemas.push_back(schema_for(ProductionId{FunctionDeclaratorTag::rule_id}, "function-declarator", function_declarator_rule,
                                     ProductionCompleteness::incomplete,
                                     "return types, parameter types, and declarator semantic checks remain unresolved"));
        schemas.push_back(schema_for(function_declaration_production, "function-declaration", function_declaration_rule,
                                     ProductionCompleteness::incomplete,
                                     "function declaration, definition, deletion, export, C-linkage and body plans have no typed lowerer"));
        schemas.push_back(schema_for(ProductionId{MemberFunctionDeclarationTag::rule_id}, "member-function-declaration",
                                     member_function_declaration_rule, ProductionCompleteness::incomplete,
                                     "template/constraint/export compatibility provenance and member-context lowering remain unresolved"));
        schemas.push_back(schema_for(ProductionId{ClassBaseClauseTag::rule_id}, "class-base-clause", class_base_clause_rule,
                                     ProductionCompleteness::incomplete, "type lookup, base identity, access, and cycle checks remain unresolved"));
        schemas.push_back(schema_for(ProductionId{DataMemberDeclarationTag::rule_id}, "data-member-declaration", data_member_declaration_rule,
                                     ProductionCompleteness::incomplete,
                                     "only the legacy equal-expression initializer is represented; Cinnabar direct/list forms, member types, bounds, "
                                     "access, and static semantics remain unresolved"));
        schemas.push_back(schema_for(ProductionId{ConstructorDeclarationTag::rule_id}, "constructor-declaration", constructor_declaration_rule,
                                     ProductionCompleteness::incomplete,
                                     "constructor failures, initializer selection, cleanup, and body lowering remain unresolved"));
        schemas.push_back(schema_for(ProductionId{DestructorDeclarationTag::rule_id}, "destructor-declaration", destructor_declaration_rule,
                                     ProductionCompleteness::incomplete,
                                     "member identity, object parameter validation, and body lowering remain unresolved"));
        schemas.push_back(schema_for(ProductionId{OperatorDeclarationTag::rule_id}, "operator-declaration", operator_declaration_rule,
                                     ProductionCompleteness::incomplete,
                                     "operator inventory, operator token validation, overload identity, and body lowering remain unresolved"));
        schemas.push_back(schema_for(ProductionId{BaseUsingDeclarationTag::rule_id}, "base-using-declaration", base_using_declaration_rule,
                                     ProductionCompleteness::incomplete,
                                     "base lookup, inherited-member resolution, and access checks remain unresolved"));
        schemas.push_back(
            schema_for(class_member_production, "class-member", class_member_rule, ProductionCompleteness::incomplete,
                       "member-level and function-level requires clauses may overlap; ordered lowering and access-transition state are unresolved"));
        schemas.push_back(schema_for(ProductionId{ClassBodyTag::rule_id}, "class-body", class_body_rule, ProductionCompleteness::incomplete,
                                     "member ordering, access transitions, declaration identity, and class-body lowering remain unresolved"));
        schemas.push_back(
            schema_for(class_declaration_production, "class-declaration", class_declaration_rule, ProductionCompleteness::incomplete,
                       "class forward/definition actions, bases, constraints, members, and semantic registration have no typed lowerer"));
        schemas.push_back(schema_for(ProductionId{CompoundBlockTag::rule_id}, "compound-block", compound_block_rule,
                                     ProductionCompleteness::incomplete,
                                     "statement children and scope/lifetime lowering are incomplete; recursive dependencies remain nonselectable"));
        schemas.push_back(schema_for(ProductionId{StatementTag::rule_id}, "statement", statement_rule, ProductionCompleteness::incomplete,
                                     "all statement child plans, lookup-sensitive declaration selection, and typed lowerers remain incomplete"));
        schemas.push_back(schema_for(ProductionId{ForInitializerTag::rule_id}, "for-initializer", for_initializer_rule,
                                     ProductionCompleteness::incomplete,
                                     "type/expression/init-declarator dependencies, per-declarator scope updates, and lowerers remain incomplete"));
        schemas.push_back(schema_for(ProductionId{CaseLabelStatementTag::rule_id}, "case-label-statement", case_label_statement_rule,
                                     ProductionCompleteness::incomplete,
                                     "constant-expression validation, nearest-switch binding, CFG entry, and scope checks remain incomplete"));
        schemas.push_back(schema_for(ProductionId{JumpStatementTag::rule_id}, "jump-statement", jump_statement_rule, ProductionCompleteness::complete,
                                     "syntax only; loop/switch legality is checked by semantic analysis"));

        SyntaxPlanCatalog plan_schemas(std::move(schemas));
        if (!plan_schemas.valid()) {
            throw std::logic_error("Declaration scaffold produced an invalid syntax plan catalog");
        }

        std::vector<ProductionDescriptor> descriptors;
        descriptors.push_back(std::move(source_directive.descriptor));
        descriptors.push_back(ProductionDescriptor{type_alias_declaration_production,
                                                   "type-alias-declaration",
                                                   {SelectionRole::file_declaration},
                                                   {ContainmentContext::file_scope, ContainmentContext::namespace_body}});
        descriptors.push_back(ProductionDescriptor{concept_declaration_production,
                                                   "concept-declaration",
                                                   {SelectionRole::file_declaration},
                                                   {ContainmentContext::file_scope, ContainmentContext::namespace_body}});
        descriptors.push_back(
            ProductionDescriptor{function_declaration_production,
                                 "function-declaration",
                                 {SelectionRole::file_declaration, SelectionRole::member_declaration},
                                 {ContainmentContext::file_scope, ContainmentContext::namespace_body, ContainmentContext::class_body}});
        descriptors.push_back(ProductionDescriptor{class_declaration_production,
                                                   "class-declaration",
                                                   {SelectionRole::file_declaration},
                                                   {ContainmentContext::file_scope, ContainmentContext::namespace_body}});
        descriptors.push_back(ProductionDescriptor{
            ProductionId{VariableDeclarationTag::rule_id}, "variable-declaration", {SelectionRole::statement}, {ContainmentContext::function_body}});
        descriptors.push_back(
            ProductionDescriptor{class_member_production, "class-member", {SelectionRole::member_declaration}, {ContainmentContext::class_body}});
        descriptors.push_back(
            ProductionDescriptor{ProductionId{StatementTag::rule_id}, "statement", {SelectionRole::statement}, {ContainmentContext::function_body}});
        descriptors.push_back(ProductionDescriptor{
            ProductionId{ForInitializerTag::rule_id}, "for-initializer", {SelectionRole::for_initializer}, {ContainmentContext::function_body}});
        descriptors.push_back(ProductionDescriptor{
            ProductionId{JumpStatementTag::rule_id}, "jump-statement", {SelectionRole::statement}, {ContainmentContext::function_body}});

        GrammarCatalog catalog(std::move(descriptors), std::move(plan_schemas));
        if (!catalog.valid()) {
            throw std::logic_error("Declaration scaffold produced an invalid grammar catalog");
        }
        return catalog;
    }

} // namespace intermediate::grammar
