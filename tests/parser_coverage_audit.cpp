#include "intermediate/grammar/coverage_audit.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <vector>

using namespace intermediate;
using namespace intermediate::grammar;

namespace {

    bool require(bool condition, const char* message) {
        if (!condition) {
            std::cerr << message << '\n';
            return false;
        }
        return true;
    }

    ProductionDescriptor descriptor(ProductionId id, std::string_view name) {
        return {id, name, {SelectionRole::statement}, {ContainmentContext::function_body}};
    }

    ProductionSchema schema(ProductionId id, std::string_view name, ProductionCompleteness completeness,
                            std::vector<ProductionId> dependencies = {}) {
        ProductionSchema result{id, name, {}};
        result.completeness = completeness;
        result.dependencies = std::move(dependencies);
        return result;
    }

} // namespace

int main() {
    constexpr ProductionId jump{1};
    constexpr ProductionId incomplete{2};
    constexpr ProductionId missing{3};
    constexpr ProductionId absent_dependency{4};
    constexpr PlanLowererActionId jump_action{11};

    GrammarCatalog catalog({descriptor(jump, "jump-statement"), descriptor(incomplete, "incomplete-statement")},
                           SyntaxPlanCatalog({schema(jump, "jump-statement", ProductionCompleteness::complete),
                                              schema(incomplete, "incomplete-statement", ProductionCompleteness::incomplete, {absent_dependency})}));

    const std::array routes = {AuditedSourceRoute{jump, "jump-statement", SelectionRole::statement, ContainmentContext::function_body,
                                                  "legacy: JumpStmt::parse; spec: jump-statement"},
                               AuditedSourceRoute{incomplete, "incomplete-statement", SelectionRole::statement, ContainmentContext::function_body,
                                                  "legacy: statement route; spec: statement"},
                               AuditedSourceRoute{missing, "missing-production", SelectionRole::statement, ContainmentContext::function_body,
                                                  "legacy: verified route omitted from new catalog"}};
    const std::array jump_outputs = {std::uint32_t{1}};
    const std::array jump_actions = {jump_action};
    const std::array lowerers = {PlanLowererAuditEntry{jump_action, jump, jump_outputs}};
    const std::array ast_nodes = {AstOutputNode{1, "JumpStmt"}, AstOutputNode{2, "DeferredStatement"}};
    const std::array outputs = {
        AstOutputAuditEntry{1, "JumpStmt", AstOutputDisposition::mapped, jump_actions, {}},
        AstOutputAuditEntry{2, "DeferredStatement", AstOutputDisposition::eliminated, {}, "legacy parser recovery node removed at atomic cutover"}};
    const ParserCoverageAuditInput input{"cinnabar-route-audit-2026-12", routes, ast_nodes, outputs, std::span{lowerers}};
    const ParserCoverageAuditReport report = audit_parser_coverage(catalog, input);

    bool passed = true;
    passed &= require(report.valid, "A complete audit input should be structurally valid");
    passed &= require(!report.grammar_complete, "Missing and incomplete grammar routes must block grammar coverage");
    passed &= require(!report.lowerers_complete, "A production without a typed lowerer must block lowerer coverage");
    passed &= require(report.productions.size() == 3 && report.productions[0].production == jump,
                      "Production report must include every route and sort deterministically");
    passed &= require(report.productions[0].grammar == GrammarAuditState::ready && report.productions[0].lowerer == LowererAuditState::registered,
                      "The jump leaf should be independently grammar-ready and lowerer-registered");
    passed &= require(report.productions[1].grammar == GrammarAuditState::incomplete,
                      "An incomplete production must remain incomplete even with a missing dependency");
    passed &= require(std::any_of(report.productions[1].dependency_readiness.begin(), report.productions[1].dependency_readiness.end(),
                                  [&](const ProductionReadinessEntry& entry) {
                                      return entry.production == absent_dependency && entry.readiness == DependencyReadiness::missing;
                                  }),
                      "The audit must preserve missing dependency evidence below an incomplete production");
    passed &= require(report.productions[2].grammar == GrammarAuditState::missing,
                      "The independent route inventory must catch a production absent from the catalog");
    passed &= require(report.ast_outputs.size() == 2 && report.ast_outputs[0].state == AstOutputAuditState::covered &&
                          report.ast_outputs[1].state == AstOutputAuditState::explained,
                      "Mapped AST outputs and helper nodes need distinct dispositions");
    passed &= require(report.productions[0].source_evidence == routes[0].evidence && report.inventory_version == input.inventory_version,
                      "The audit output must retain inventory version and route evidence");

    const std::array unknown_action = {PlanLowererActionId{999}};
    const std::array invalid_outputs = {AstOutputAuditEntry{1, "JumpStmt", AstOutputDisposition::mapped, unknown_action, {}}};
    const ParserCoverageAuditReport invalid_mapping =
        audit_parser_coverage(catalog, {input.inventory_version, routes, ast_nodes, invalid_outputs, std::span{lowerers}});
    passed &= require(!invalid_mapping.valid && invalid_mapping.ast_outputs[0].state == AstOutputAuditState::invalid_mapping,
                      "An AST map must not reference an absent lowerer action");

    const ParserCoverageAuditReport no_registry = audit_parser_coverage(catalog, {input.inventory_version, routes, ast_nodes, outputs, std::nullopt});
    passed &= require(no_registry.valid && !no_registry.lowerers_complete &&
                          no_registry.productions[0].lowerer == LowererAuditState::registry_unavailable &&
                          no_registry.ast_outputs[0].state == AstOutputAuditState::unverified,
                      "An unavailable typed registry must be reported as unverified, not self-attested or absent");

    const std::array incomplete_ast_nodes = {AstOutputNode{1, "JumpStmt"}, AstOutputNode{2, "JumpStmt::Kind"}, AstOutputNode{3, "UnmappedNode"}};
    const ParserCoverageAuditReport missing_ast_map =
        audit_parser_coverage(catalog, {input.inventory_version, routes, incomplete_ast_nodes, outputs, std::span{lowerers}});
    passed &= require(!missing_ast_map.lowerers_complete && std::any_of(missing_ast_map.ast_outputs.begin(), missing_ast_map.ast_outputs.end(),
                                                                        [](const AstOutputCoverageEntry& entry) {
                                                                            return entry.node_kind == 3 &&
                                                                                   entry.state == AstOutputAuditState::missing_mapping;
                                                                        }),
                      "The independent AST node inventory must catch omitted output mappings");

    if (!passed) {
        return 1;
    }
    return 0;
}
