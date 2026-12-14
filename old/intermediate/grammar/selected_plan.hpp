#pragma once

#include "intermediate/grammar/catalog.hpp"
#include "intermediate/grammar/matcher.hpp"
#include "intermediate/grammar/plan_inspection.hpp"

#include <optional>

namespace intermediate::grammar {

    enum class PlanSelectionStatus : unsigned char {
        selected,
        no_match,
        ambiguous,
        pending_lookup,
        incomplete,
        wrong_context,
        resource_limit,
        invalid_plan
    };

    class SelectedSyntaxPlanView {
      public:
        SelectedSyntaxPlanView() = default;

        explicit operator bool() const;
        ProductionId production() const noexcept;
        SelectionRole role() const noexcept { return _role; }
        ContainmentContext containment() const noexcept { return _containment; }
        TokenCursor start() const noexcept { return _start; }
        TokenCursor endpoint() const noexcept { return _candidate.endpoint; }
        GrammarContextId grammar_context() const noexcept { return _candidate.grammar_context; }
        LookupContextId lookup_context() const noexcept { return _candidate.lookup_context; }
        core::SourceSpan source_span() const noexcept;
        std::optional<SyntaxPlanView> plan() const;
        std::optional<std::vector<const SyntaxPlanNode::TokenProvenance*>> captured_tokens(CaptureId id) const;
        const SyntaxPlanArena* arena() const noexcept { return _arena; }
        const GrammarContextArena* contexts() const noexcept { return _contexts; }
        const GrammarCatalog* catalog() const noexcept { return _catalog; }
        std::span<const ParseFailureTrace> failures() const noexcept { return _failures; }

      private:
        friend class SyntaxPlanSelector;
        SelectedSyntaxPlanView(const SyntaxPlanArena& arena, const GrammarContextArena& contexts, const GrammarCatalog& catalog,
                               SyntaxPlanNode::ID root, SelectionRole role, ContainmentContext containment, TokenCursor start,
                               GrammarContextId starting_grammar_context, LookupContextId starting_lookup_context, MatchAlternative candidate,
                               std::vector<ParseFailureTrace> failures);

        const SyntaxPlanArena* _arena = nullptr;
        const GrammarContextArena* _contexts = nullptr;
        const GrammarCatalog* _catalog = nullptr;
        SyntaxPlanNode::ID _root;
        SelectionRole _role = SelectionRole::statement;
        ContainmentContext _containment = ContainmentContext::function_body;
        TokenCursor _start;
        GrammarContextId _starting_grammar_context;
        LookupContextId _starting_lookup_context;
        MatchAlternative _candidate;
        std::vector<ParseFailureTrace> _failures;
    };

    struct PlanSelectionResult {
        PlanSelectionStatus status = PlanSelectionStatus::invalid_plan;
        std::optional<SelectedSyntaxPlanView> selected;
        std::vector<ParseFailureTrace> failures;

        explicit operator bool() const noexcept { return status == PlanSelectionStatus::selected && selected.has_value(); }
    };

    class SyntaxPlanSelector {
      public:
        // This exactly-one policy is intentionally local to unambiguous leaves
        // such as jump statements. It is not a general language disambiguator.
        static PlanSelectionResult select_unique_match(const MatchResult& match, SyntaxPlanArena& arena, GrammarContextArena& contexts,
                                                       const GrammarCatalog& catalog, ProductionId production, SelectionRole role,
                                                       ContainmentContext containment, usize maximum_nodes = 100'000);
    };

} // namespace intermediate::grammar
