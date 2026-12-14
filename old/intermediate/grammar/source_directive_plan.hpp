#pragma once

#include "intermediate/grammar/catalog.hpp"

namespace intermediate::grammar {

    inline constexpr ProductionId source_directive_production{0x10001};

    ProductionBuildResult make_source_directive_production();
    SyntaxPlanCatalog make_source_directive_catalog();

    class SourceDirectivePlanView {
      public:
        enum class Kind : unsigned char { include_file, include_library, import_file, import_module };

        SourceDirectivePlanView(const SyntaxPlanArena& arena, const SyntaxPlanCatalog& catalog, SyntaxPlanNode::ID plan);

        explicit operator bool() const noexcept { return _view && _kind.has_value(); }
        std::optional<Kind> kind() const noexcept { return _kind; }
        SyntaxPlanNode::ID plan() const noexcept { return _plan; }
        core::SourceSpan source_span() const noexcept { return _view.source_span(); }
        std::vector<const SyntaxPlanNode::TokenProvenance*> tokens() const;
        std::vector<const SyntaxPlanNode::TokenProvenance*> operands() const;

      private:
        SyntaxPlanView _view;
        SyntaxPlanNode::ID _plan;
        std::optional<Kind> _kind;
        CaptureId _selected_capture{};
        std::vector<CaptureId> _operand_captures;
    };

} // namespace intermediate::grammar
