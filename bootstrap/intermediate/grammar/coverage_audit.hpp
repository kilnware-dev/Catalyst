#pragma once

#include "intermediate/grammar/catalog.hpp"
#include "intermediate/grammar/plan_inspection.hpp"

#include <optional>
#include <span>

namespace intermediate::grammar {

    struct PlanLowererActionId {
        std::uint32_t value{};
        constexpr auto operator<=>(const PlanLowererActionId&) const = default;
    };

    struct AuditedSourceRoute {
        ProductionId production;
        std::string_view name;
        SelectionRole role;
        ContainmentContext containment;
        std::string_view evidence;
    };

    enum class AstOutputDisposition : unsigned char { mapped, parent_produced, eliminated, helper, unsupported, not_applicable };

    struct AstOutputAuditEntry {
        std::uint32_t node_kind{};
        std::string_view node_name;
        AstOutputDisposition disposition = AstOutputDisposition::unsupported;
        std::span<const PlanLowererActionId> actions;
        std::string_view rationale;
    };

    struct AstOutputNode {
        std::uint32_t node_kind{};
        std::string_view node_name;
    };

    struct PlanLowererAuditEntry {
        PlanLowererActionId action;
        ProductionId production;
        std::span<const std::uint32_t> output_node_kinds;
    };

    enum class GrammarAuditState : unsigned char { ready, incomplete, unresolved, resource_limit, missing, invalid };
    enum class LowererAuditState : unsigned char { registered, no_registered_handler, registry_unavailable, invalid };
    enum class AstOutputAuditState : unsigned char { covered, explained, unverified, missing_mapping, invalid_mapping };

    struct ProductionCoverageEntry {
        ProductionId production;
        std::string_view name;
        std::string_view source_evidence;
        GrammarAuditState grammar = GrammarAuditState::missing;
        LowererAuditState lowerer = LowererAuditState::registry_unavailable;
        std::string detail;
        std::vector<ProductionReadinessEntry> dependency_readiness;
    };

    struct AstOutputCoverageEntry {
        std::uint32_t node_kind{};
        std::string_view node_name;
        AstOutputAuditState state = AstOutputAuditState::missing_mapping;
        std::vector<PlanLowererActionId> actions;
        std::string detail;
    };

    struct ParserCoverageAuditInput {
        std::string_view inventory_version;
        std::span<const AuditedSourceRoute> source_routes;
        std::span<const AstOutputNode> ast_nodes;
        std::span<const AstOutputAuditEntry> ast_outputs;
        // nullopt means no typed registration table exists. A present span is
        // a read-only projection of actual callable registrations.
        std::optional<std::span<const PlanLowererAuditEntry>> plan_lowerers;
    };

    struct ParserCoverageAuditReport {
        bool valid = false;
        bool grammar_complete = false;
        bool lowerers_complete = false;
        std::string inventory_version;
        std::vector<ProductionCoverageEntry> productions;
        std::vector<AstOutputCoverageEntry> ast_outputs;
        std::vector<std::string> errors;
    };

    // Audits inactive parser coverage. It never makes productions selectable,
    // invokes lowerers, or changes the live parser route.
    ParserCoverageAuditReport audit_parser_coverage(const GrammarCatalog& catalog, const ParserCoverageAuditInput& input,
                                                    usize maximum_productions = 4096);

} // namespace intermediate::grammar
