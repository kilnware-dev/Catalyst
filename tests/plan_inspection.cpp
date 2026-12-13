#include "intermediate/grammar/plan_inspection.hpp"
#include "core/arena_allocator.hpp"
#include "core/string_interner.hpp"
#include "frontend/lexer.hpp"
#include "intermediate/grammar/matcher.hpp"
#include "intermediate/grammar/statement_rules.hpp"

#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <typeindex>
#include <vector>

namespace {

    using namespace intermediate;
    using namespace intermediate::grammar;

    bool require(bool condition, std::string_view message) {
        if (!condition) {
            std::cerr << message << '\n';
            return false;
        }
        return true;
    }

    struct PlanSource {
        StringInterner interner;
        std::string source = "break; template";
        frontend::TokenBuffer tokens{interner};

        PlanSource() {
            frontend::TokenBuffer lexed = frontend::lex(source, interner);
            for (const frontend::Token& token : lexed) {
                tokens.push_back(token);
            }
        }
    };

    struct IncompleteTemplateHeadTag {
        static constexpr std::uint32_t rule_id = 0x7f000001;
    };

    static_assert(capture_value_kind<RuleRef<IncompleteTemplateHeadTag>>() == CaptureValueKind::production);

    constexpr ProductionId jump_id{JumpStatementTag::rule_id};
    constexpr ProductionId template_head_id{IncompleteTemplateHeadTag::rule_id};
    constexpr ProductionId template_function_id{0x7f000002};

    SyntaxPlanNode::ID append_node(SyntaxPlanArena& arena, SyntaxPlanNode node) {
        const SyntaxPlanArena::AppendResult result = arena.append(std::move(node));
        if (!result) {
            return {};
        }
        return result.id;
    }

    SyntaxPlanNode::ID append_capture(SyntaxPlanArena& arena, CaptureId name, SyntaxPlanNode::ID value) {
        return append_node(arena,
                           SyntaxPlanNode{SyntaxPlanNode::Structure{SyntaxPlanNode::Structure::Kind::capture, name, std::nullopt, {value}, 0}, {}});
    }

} // namespace

int main() {
    auto source = std::make_shared<PlanSource>();
    const frontend::SourceFile::ID source_id{1};
    SyntaxPlanArena arena;
    const SourceLeaseId lease = arena.retain_source(source, source_id, source->tokens);
    if (!require(lease.value != 0, "the inspection fixture must retain its source and interner lease")) {
        return 1;
    }
    const auto append_source_token = [&](usize raw_index) {
        const frontend::Token& token = source->tokens[raw_index];
        const core::SourceSpan span{token.offset, token.length, source_id};
        return append_node(arena,
                           SyntaxPlanNode{SyntaxPlanNode::Token{SyntaxPlanNode::TokenProvenance{
                                              source_id, lease, &source->tokens, raw_index, 0, 1, 0, {}, token, source->interner.find(token.text)}},
                                          span});
    };
    const frontend::Token& first_token = source->tokens[0];
    const SyntaxPlanNode::TokenProvenance invalid_provenance{
        source_id, SourceLeaseId{999}, &source->tokens, 0, 0, 1, 0, {}, first_token, source->interner.find(first_token.text)};
    const SyntaxPlanArena::AppendResult invalid_token =
        arena.append(SyntaxPlanNode{SyntaxPlanNode::Token{invalid_provenance}, {first_token.offset, first_token.length, source_id}});
    if (!require(invalid_token.status == SyntaxPlanArena::AppendResult::Status::invalid_source_lease,
                 "the arena must reject token captures without a retained source lease")) {
        return 1;
    }

    GrammarContextArena contexts;
    const LookupContextId lookup{1};
    const GrammarContextId grammar_context = contexts.append(GrammarContext{lookup, false});
    ImmutableTokenViewReader token_reader(source->tokens, source_id, lease, contexts);
    PlanMatcher matcher(
        arena, contexts, [&](const TokenCursor& cursor, GrammarContextId context) { return token_reader(cursor, context); },
        [](std::type_index, const TokenCursor&, GrammarContextId, LookupContextId) { return std::vector<RecognizedNonterminal>{}; },
        [&](const TokenCursor& cursor) { return token_reader.point_span(cursor); });
    const MatchResult matched = matcher.match(jump_statement_rule, token_reader.begin(), grammar_context, lookup);
    if (!require(matched.alternatives.size() == 1, "the complete jump leaf must match exactly once")) {
        return 1;
    }

    ProductionSchema jump_schema = make_syntax_schema(jump_id, "jump-statement", jump_statement_rule, ProductionCompleteness::complete).production;
    const SyntaxPlanCatalog declarations({std::move(jump_schema)});
    const core::SourceSpan jump_span{0, 6, source_id};
    const auto jump_plan =
        append_node(arena, SyntaxPlanNode{SyntaxPlanNode::Production{jump_id, lookup, jump_span, {matched.alternatives[0].plan}}, jump_span});
    if (!require(static_cast<bool>(jump_plan), "the complete leaf production must append")) {
        return 1;
    }
    SyntaxPlanInspectionView jump_view(arena, declarations, jump_plan);
    if (!require(jump_view && jump_view.production() == jump_id && jump_view.readiness().ready,
                 "complete leaf inspection must be structurally valid and report its schema as ready")) {
        return 1;
    }
    const CaptureInspectionResult break_capture = jump_view.capture(CaptureId{"break-keyword"}, CaptureValueKind::token);
    if (!require(break_capture.status == CaptureInspectionStatus::present && break_capture.values.size() == 1 &&
                     std::get<InspectedTokenCapture>(break_capture.values[0]).provenance->spelling == "break" &&
                     std::get<InspectedTokenCapture>(break_capture.values[0]).provenance->span().offset == 0 &&
                     std::get<InspectedTokenCapture>(break_capture.values[0]).provenance->span().length == 5,
                 "terminal capture access must preserve the exact token spelling and source span")) {
        return 1;
    }
    if (!require(jump_view.capture(CaptureId{"absent"}, CaptureValueKind::token).status == CaptureInspectionStatus::unknown_capture &&
                     jump_view.capture(CaptureId{"break-keyword"}, CaptureValueKind::production).status == CaptureInspectionStatus::wrong_kind,
                 "unknown capture IDs and wrong capture kinds must be rejected explicitly")) {
        return 1;
    }

    constexpr auto child_rule = capture<"template-token">(token<frontend::Token::Kind::kw_template>());
    constexpr auto parent_rule = capture<"template-head">(RuleRef<IncompleteTemplateHeadTag>{});
    ProductionSchema child_schema =
        make_syntax_schema(template_head_id, "incomplete-template-head", child_rule, ProductionCompleteness::incomplete).production;
    child_schema.completeness_note = "the complete type-parameter grammar is not installed";
    ProductionSchema parent_schema =
        make_syntax_schema(template_function_id, "synthetic-template-function", parent_rule, ProductionCompleteness::incomplete).production;
    parent_schema.completeness_note = "typed function lowering is not installed";
    SyntaxPlanCatalog incomplete_catalog({std::move(child_schema), std::move(parent_schema)});
    const frontend::Token& template_token = source->tokens[2];
    const auto token_node = append_source_token(2);
    const auto template_capture = append_capture(arena, CaptureId{"template-token"}, token_node);
    const core::SourceSpan template_span{template_token.offset, template_token.length, source_id};
    const auto child_plan =
        append_node(arena, SyntaxPlanNode{SyntaxPlanNode::Production{template_head_id, lookup, template_span, {template_capture}}, template_span});
    const auto parent_capture = append_capture(arena, CaptureId{"template-head"}, child_plan);
    const auto parent_plan =
        append_node(arena, SyntaxPlanNode{SyntaxPlanNode::Production{template_function_id, lookup, template_span, {parent_capture}}, template_span});
    SyntaxPlanInspectionView incomplete_view(arena, incomplete_catalog, parent_plan);
    const ProductionReadinessReport readiness = incomplete_view.readiness();
    const CaptureInspectionResult child_capture = incomplete_view.capture(CaptureId{"template-head"}, CaptureValueKind::production);
    if (!require(incomplete_view && !readiness.ready && child_capture.status == CaptureInspectionStatus::present &&
                     child_capture.values.size() == 1 && std::get<InspectedPlanCapture>(child_capture.values.front()).plan == child_plan &&
                     std::get<InspectedPlanCapture>(child_capture.values.front()).completeness == ProductionCompleteness::incomplete &&
                     incomplete_view.child_productions().size() == 1 && incomplete_view.child_productions().front().production == template_head_id,
                 "an incomplete nonterminal must remain an opaque child plan with explicit readiness")) {
        return 1;
    }
    const SyntaxPlanInspectionView child_view(arena, incomplete_catalog, child_plan);
    const CaptureInspectionResult template_capture_value = child_view.capture(CaptureId{"template-token"}, CaptureValueKind::token);
    if (!require(template_capture_value.status == CaptureInspectionStatus::present && template_capture_value.values.size() == 1 &&
                     std::get<InspectedTokenCapture>(template_capture_value.values.front()).provenance->spelling == "template",
                 "nested incomplete production captures must remain independently inspectable")) {
        return 1;
    }

    constexpr auto optional_rule = optional(capture<"maybe">(token<frontend::Token::Kind::kw_template>()));
    ProductionSchema optional_schema =
        make_syntax_schema(ProductionId{0x7f000003}, "optional-capture-fixture", optional_rule, ProductionCompleteness::incomplete).production;
    const SyntaxPlanCatalog optional_catalog({std::move(optional_schema)});
    const auto optional_plan =
        append_node(arena, SyntaxPlanNode{SyntaxPlanNode::Production{ProductionId{0x7f000003}, lookup, template_span, {}}, template_span});
    const SyntaxPlanInspectionView optional_view(arena, optional_catalog, optional_plan);
    if (!require(optional_view && optional_view.capture(CaptureId{"maybe"}, CaptureValueKind::token).status == CaptureInspectionStatus::absent,
                 "an absent optional capture must remain distinct from a present empty list")) {
        return 1;
    }

    constexpr auto list_rule = capture<"items">(
        delimited_list<frontend::Token::Kind::punc_comma, frontend::Token::Kind::punc_semicolon>(token<frontend::Token::Kind::identifier>()));
    ProductionSchema list_schema =
        make_syntax_schema(ProductionId{0x7f000004}, "empty-list-fixture", list_rule, ProductionCompleteness::incomplete).production;
    const SyntaxPlanCatalog list_catalog({std::move(list_schema)});
    const auto terminator_node = append_source_token(1);
    const auto empty_list = append_node(
        arena,
        SyntaxPlanNode{SyntaxPlanNode::Structure{SyntaxPlanNode::Structure::Kind::delimited_list, std::nullopt, std::nullopt, {terminator_node}, 0},
                       template_span});
    const auto list_capture = append_capture(arena, CaptureId{"items"}, empty_list);
    const auto list_plan = append_node(
        arena, SyntaxPlanNode{SyntaxPlanNode::Production{ProductionId{0x7f000004}, lookup, template_span, {list_capture}}, template_span});
    const SyntaxPlanInspectionView list_view(arena, list_catalog, list_plan);
    const CaptureInspectionResult empty_list_result = list_view.capture(CaptureId{"items"}, CaptureValueKind::plan_node);
    if (!require(list_view && empty_list_result.status == CaptureInspectionStatus::present && empty_list_result.present_empty_list,
                 "a present zero-element list capture must not be reported as absent")) {
        return 1;
    }

    constexpr auto repeated_rule = repeat(capture<"item">(token<frontend::Token::Kind::kw_template>()));
    ProductionSchema repeated_schema =
        make_syntax_schema(ProductionId{0x7f000005}, "repeated-capture-fixture", repeated_rule, ProductionCompleteness::incomplete).production;
    const SyntaxPlanCatalog repeated_catalog({std::move(repeated_schema)});
    const auto repeated_capture_a = append_capture(arena, CaptureId{"item"}, token_node);
    const auto repeated_capture_b = append_capture(arena, CaptureId{"item"}, token_node);
    const auto repeated_plan = append_node(
        arena, SyntaxPlanNode{SyntaxPlanNode::Production{ProductionId{0x7f000005}, lookup, template_span, {repeated_capture_a, repeated_capture_b}},
                              template_span});
    const SyntaxPlanInspectionView repeated_view(arena, repeated_catalog, repeated_plan);
    const CaptureInspectionResult repeated_result = repeated_view.capture(CaptureId{"item"}, CaptureValueKind::token);
    if (!require(repeated_view && repeated_result.status == CaptureInspectionStatus::present && repeated_result.values.size() == 2,
                 "repeated capture occurrences must be preserved in source order")) {
        return 1;
    }

    std::vector<ProductionSchema> choice_schemas(declarations.productions().begin(), declarations.productions().end());
    choice_schemas.insert(choice_schemas.end(), incomplete_catalog.productions().begin(), incomplete_catalog.productions().end());
    const SyntaxPlanCatalog choice_catalog(std::move(choice_schemas));
    std::vector<SyntaxPlanNode::Choice::Alternative> choice_alternatives{
        {jump_plan, token_reader.begin(), grammar_context, lookup, jump_id, FamilyCommit::speculative},
        {parent_plan, token_reader.begin(), grammar_context, lookup, template_function_id, FamilyCommit::committed}};
    const auto choice = append_node(arena, SyntaxPlanNode{SyntaxPlanNode::Choice{jump_span, std::move(choice_alternatives), {}}, jump_span});
    const SyntaxPlanInspectionView choice_view(arena, choice_catalog, choice);
    if (!require(choice_view && choice_view.choices().size() == 2 && choice_view.choices()[0].branch_index == 0 &&
                     choice_view.choices()[1].branch_index == 1 && choice_view.choices()[1].commit == FamilyCommit::committed,
                 "choice alternatives must retain branch-local plans, endpoints, contexts and commitment")) {
        return 1;
    }
    const SyntaxPlanInspectionView committed_branch_view(arena, choice_catalog, choice_view.choices()[1].plan);
    if (!require(committed_branch_view && committed_branch_view.capture(CaptureId{"template-head"}, CaptureValueKind::production).status ==
                                              CaptureInspectionStatus::present,
                 "captures from a choice must be inspected through their own branch without merging sibling captures")) {
        return 1;
    }
    const ParseFailureTrace failure{ParseFailureKind::syntax,       template_function_id, FamilyCommit::committed, token_reader.begin(), {},
                                    "incomplete template candidate"};
    const auto incomplete =
        append_node(arena, SyntaxPlanNode{SyntaxPlanNode::Incomplete{failure, SyntaxPlanNode::Incomplete::Recovery::declaration}, jump_span});
    const SyntaxPlanInspectionView incomplete_node_view(arena, incomplete_catalog, incomplete);
    if (!require(incomplete_node_view && incomplete_node_view.incomplete_nodes().size() == 1 &&
                     incomplete_node_view.incomplete_nodes().front().failure.family == template_function_id,
                 "explicit incomplete plans must remain observable without selecting or discarding them")) {
        return 1;
    }
    if (!require(SyntaxPlanInspectionView(arena, incomplete_catalog, SyntaxPlanNode::ID{999999}).status() == PlanInspectionStatus::invalid_id,
                 "out-of-bounds plan identifiers must fail inspection without throwing")) {
        return 1;
    }
    if (!require(SyntaxPlanInspectionView(arena, incomplete_catalog, parent_plan, 0).status() == PlanInspectionStatus::resource_limit,
                 "plan inspection must stop cleanly when its node budget is exhausted")) {
        return 1;
    }
    const SyntaxPlanArena::AppendResult invalid_reference = arena.append(
        SyntaxPlanNode{SyntaxPlanNode::Production{template_function_id, lookup, template_span, {SyntaxPlanNode::ID{999999}}}, template_span});
    if (!require(invalid_reference.status == SyntaxPlanArena::AppendResult::Status::invalid_reference,
                 "the plan arena must reject malformed out-of-bounds child references")) {
        return 1;
    }

    const SyntaxPlanCatalog cyclic_catalog(
        {ProductionSchema{ProductionId{0x7f100001}, "cycle-a", {}, ProductionCompleteness::complete, {ProductionId{0x7f100002}}, {}},
         ProductionSchema{ProductionId{0x7f100002}, "cycle-b", {}, ProductionCompleteness::complete, {ProductionId{0x7f100001}}, {}},
         ProductionSchema{ProductionId{0x7f100003},
                          "incomplete-root",
                          {},
                          ProductionCompleteness::incomplete,
                          {ProductionId{0x7f100004}},
                          "body captures are unavailable"},
         ProductionSchema{ProductionId{0x7f100005}, "unresolved-root", {}, ProductionCompleteness::unresolved, {}, {}}});
    const ProductionReadinessReport cycle_report = inspect_production_readiness(cyclic_catalog, ProductionId{0x7f100001});
    const ProductionReadinessReport incomplete_report = inspect_production_readiness(cyclic_catalog, ProductionId{0x7f100003});
    const ProductionReadinessReport unresolved_report = inspect_production_readiness(cyclic_catalog, ProductionId{0x7f100005});
    const ProductionReadinessReport bounded_report = inspect_production_readiness(cyclic_catalog, ProductionId{0x7f100001}, 1);
    if (!require(cycle_report.ready && cycle_report.productions.size() == 2 && cycle_report.productions[0].recursive &&
                     cycle_report.productions[0].cycle_path.size() >= 3 && incomplete_report.productions.size() == 2 &&
                     incomplete_report.productions[0].readiness == DependencyReadiness::incomplete &&
                     incomplete_report.productions[1].readiness == DependencyReadiness::missing && unresolved_report.productions.size() == 1 &&
                     unresolved_report.productions[0].readiness == DependencyReadiness::unresolved && bounded_report.resource_exhausted,
                 "dependency readiness must solve recursive components and report incomplete, unresolved, missing and resource-limited states")) {
        return 1;
    }

    return 0;
}
