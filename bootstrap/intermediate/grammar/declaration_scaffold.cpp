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
        schemas.push_back(unresolved_rule(ExpressionTag::rule_id, "expression", "the complete expression grammar is not installed"));
        schemas.push_back(unresolved_rule(AssignmentExpressionTag::rule_id, "assignment-expression",
                                          "the complete assignment-expression grammar is not installed"));
        schemas.push_back(unresolved_rule(TypeTag::rule_id, "type", "the complete Cinnabar type grammar is not installed"));
        schemas.push_back(unresolved_rule(TypeNameTag::rule_id, "type-name", "the current type-name recognizer is not a complete type grammar"));
        schemas.push_back(unresolved_rule(QualifiedNameTag::rule_id, "qualified-name", "the complete qualified-name production is not installed"));
        schemas.push_back(unresolved_rule(ConstantExpressionTag::rule_id, "constant-expression", "the constant-expression grammar is not installed"));
        schemas.push_back(
            unresolved_rule(VariableDeclarationTag::rule_id, "variable-declaration", "the shared variable-declaration grammar is not installed"));
        schemas.push_back(unresolved_rule(InitDeclaratorTag::rule_id, "init-declarator", "the shared init-declarator grammar is not installed"));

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
