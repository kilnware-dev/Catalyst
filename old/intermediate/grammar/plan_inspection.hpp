#pragma once

#include "intermediate/grammar/catalog.hpp"

#include <optional>
#include <unordered_set>
#include <variant>

namespace intermediate::grammar {

    enum class DependencyReadiness : unsigned char { complete, incomplete, unresolved, missing, blocked, resource_limit };

    struct ProductionReadinessEntry {
        ProductionId production;
        DependencyReadiness readiness = DependencyReadiness::unresolved;
        bool recursive = false;
        std::vector<ProductionId> cycle_path;
        std::vector<ProductionId> dependency_path;
        std::string note;
    };

    struct ProductionReadinessReport {
        ProductionId root;
        bool ready = false;
        bool resource_exhausted = false;
        std::vector<ProductionReadinessEntry> productions;
    };

    ProductionReadinessReport inspect_production_readiness(const SyntaxPlanCatalog& catalog, ProductionId root, usize maximum_productions = 4096);

    enum class PlanInspectionStatus : unsigned char { valid, invalid_id, malformed, resource_limit };

    struct InspectedChoiceAlternative {
        SyntaxPlanNode::ID choice;
        usize branch_index = 0;
        SyntaxPlanNode::ID plan;
        TokenCursor endpoint;
        GrammarContextId grammar_context;
        LookupContextId lookup_context;
        std::optional<ProductionId> family;
        FamilyCommit commit = FamilyCommit::speculative;
    };

    struct InspectedIncompletePlan {
        SyntaxPlanNode::ID node;
        ParseFailureTrace failure;
        SyntaxPlanNode::Incomplete::Recovery recovery = SyntaxPlanNode::Incomplete::Recovery::production;
    };

    struct InspectedChildProduction {
        SyntaxPlanNode::ID parent;
        SyntaxPlanNode::ID child;
        ProductionId production;
        ProductionCompleteness completeness = ProductionCompleteness::unresolved;
    };

    struct InspectedTokenCapture {
        const SyntaxPlanNode::TokenProvenance* provenance = nullptr;
    };

    struct InspectedPlanCapture {
        SyntaxPlanNode::ID plan;
        ProductionId production;
        ProductionCompleteness completeness = ProductionCompleteness::unresolved;
    };

    struct InspectedOpaqueCapture {
        SyntaxPlanNode::ID node;
    };

    using InspectedCaptureValue = std::variant<InspectedTokenCapture, InspectedPlanCapture, InspectedOpaqueCapture>;

    enum class CaptureInspectionStatus : unsigned char {
        present,
        absent,
        unknown_capture,
        wrong_kind,
        malformed,
        choice,
        incomplete,
        resource_limit
    };

    struct CaptureInspectionResult {
        CaptureInspectionStatus status = CaptureInspectionStatus::malformed;
        std::vector<InspectedCaptureValue> values;
        bool present_empty_list = false;
    };

    // Structural observation never makes a plan selectable. Returned token
    // provenance borrows the arena's retained source lease and token buffer.
    class SyntaxPlanInspectionView {
      public:
        SyntaxPlanInspectionView(const SyntaxPlanArena& arena, const SyntaxPlanCatalog& catalog, SyntaxPlanNode::ID root,
                                 usize maximum_nodes = 100'000);

        PlanInspectionStatus status() const noexcept { return _status; }
        explicit operator bool() const noexcept { return _status == PlanInspectionStatus::valid; }
        SyntaxPlanNode::ID root() const noexcept { return _root; }
        std::optional<ProductionId> production() const noexcept { return _production; }
        ProductionReadinessReport readiness() const;
        const std::vector<InspectedChoiceAlternative>& choices() const noexcept { return _choices; }
        const std::vector<InspectedIncompletePlan>& incomplete_nodes() const noexcept { return _incomplete; }
        const std::vector<InspectedChildProduction>& child_productions() const noexcept { return _children; }
        CaptureInspectionResult capture(CaptureId id, CaptureValueKind expected_kind) const;

      private:
        bool inspect_node(SyntaxPlanNode::ID id, usize depth);
        bool inspect_production(SyntaxPlanNode::ID id, const SyntaxPlanNode::Production& production, usize depth);
        bool inspect_capture_shape(const ProductionSchema& schema, const SyntaxPlanNode::Production& production) const;

        const SyntaxPlanArena& _arena;
        const SyntaxPlanCatalog& _catalog;
        SyntaxPlanNode::ID _root;
        usize _maximum_nodes;
        PlanInspectionStatus _status = PlanInspectionStatus::invalid_id;
        std::optional<ProductionId> _production;
        std::vector<InspectedChoiceAlternative> _choices;
        std::vector<InspectedIncompletePlan> _incomplete;
        std::vector<InspectedChildProduction> _children;
        std::unordered_set<SyntaxPlanNode::ID, SyntaxPlanNode::ID::Hash> _visited;
        std::unordered_set<SyntaxPlanNode::ID, SyntaxPlanNode::ID::Hash> _active;
        usize _visited_count = 0;
    };

} // namespace intermediate::grammar
