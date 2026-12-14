#pragma once

#include "intermediate/cinnabar_ast.hpp"
#include "intermediate/grammar/coverage_audit.hpp"
#include "intermediate/grammar/selected_plan.hpp"

namespace intermediate::grammar {

    using PlanLowererHandler = core::Result<Expr::ID> (*)(CinnabarAST&, const SelectedSyntaxPlanView&);

    struct PlanLowererRegistration {
        PlanLowererActionId action;
        ProductionId production;
        std::vector<std::uint32_t> output_node_kinds;
        PlanLowererHandler handler = nullptr;
    };

    class PlanLowererRegistry {
      public:
        PlanLowererRegistry(const SyntaxPlanArena& arena, const GrammarContextArena& contexts, const GrammarCatalog& catalog)
            : _arena(arena), _contexts(contexts), _catalog(catalog) {}

        bool register_lowerer(PlanLowererRegistration registration);
        bool seal() noexcept;
        bool sealed() const noexcept { return _sealed; }
        std::span<const PlanLowererRegistration> registrations() const noexcept { return _registrations; }
        const PlanLowererRegistration* find(ProductionId production) const noexcept;
        core::Result<Expr::ID> lower(CinnabarAST& ast, const SelectedSyntaxPlanView& selected) const;

      private:
        const SyntaxPlanArena& _arena;
        const GrammarContextArena& _contexts;
        const GrammarCatalog& _catalog;
        std::vector<PlanLowererRegistration> _registrations;
        bool _sealed = false;
    };

    bool register_jump_statement_lowerer(PlanLowererRegistry& registry);

} // namespace intermediate::grammar
