#include "intermediate/grammar/source_directive_plan.hpp"

#include <array>
#include <stdexcept>

namespace intermediate::grammar {

    ProductionBuildResult make_source_directive_production() {
        ProductionDescriptor descriptor{source_directive_production,
                                        "source-directive",
                                        {SelectionRole::source_directive},
                                        {ContainmentContext::file_scope, ContainmentContext::module_body}};
        SchemaBuildResult schema =
            make_syntax_schema(source_directive_production, descriptor.name, source_directive_rule, ProductionCompleteness::complete);
        return ProductionBuildResult{std::move(descriptor), std::move(schema.production), std::move(schema.error)};
    }

    SyntaxPlanCatalog make_source_directive_catalog() {
        ProductionBuildResult production = make_source_directive_production();
        if (!production) {
            throw std::logic_error("Invalid source-directive grammar schema: " + production.error);
        }
        return SyntaxPlanCatalog({std::move(production.schema)});
    }

    SourceDirectivePlanView::SourceDirectivePlanView(const SyntaxPlanArena& arena, const SyntaxPlanCatalog& catalog, SyntaxPlanNode::ID plan)
        : _view(arena, catalog, plan), _plan(plan) {
        struct Branch {
            std::string_view name;
            Kind kind;
            std::array<std::string_view, 2> operands;
            usize operand_count;
        };
        constexpr std::array branches{Branch{"include-file", Kind::include_file, {"include-file-path", {}}, 1},
                                      Branch{"include-library", Kind::include_library, {"include-library-name", {}}, 1},
                                      Branch{"import-file", Kind::import_file, {"import-file-path", {}}, 1},
                                      Branch{"import-module", Kind::import_module, {"import-module-name", {}}, 1}};

        if (!_view) {
            return;
        }

        const Branch* selected_branch = nullptr;
        for (const Branch& branch : branches) {
            const auto occurrences = _view.capture(CaptureId{branch.name}, CaptureValueKind::plan_node);
            if (!occurrences) {
                return;
            }
            if (occurrences->empty()) {
                continue;
            }
            if (occurrences->size() != 1 || selected_branch != nullptr) {
                return;
            }
            selected_branch = &branch;
        }
        if (selected_branch == nullptr) {
            return;
        }

        for (const Branch& branch : branches) {
            for (usize index = 0; index < branch.operand_count; ++index) {
                const auto operands = _view.capture(CaptureId{branch.operands[index]}, CaptureValueKind::token);
                if (!operands || (branch.name != selected_branch->name && !operands->empty())) {
                    return;
                }
                if (branch.name == selected_branch->name && operands->empty() && index == 0) {
                    return;
                }
            }
        }

        _kind = selected_branch->kind;
        _selected_capture = CaptureId{selected_branch->name};
        _operand_captures.reserve(selected_branch->operand_count);
        for (usize index = 0; index < selected_branch->operand_count; ++index) {
            _operand_captures.push_back(CaptureId{selected_branch->operands[index]});
        }

        const auto selected_tokens = tokens();
        if (selected_tokens.empty() || selected_tokens.front()->source_file != _view.source_span().file ||
            selected_tokens.front()->token.offset != _view.source_span().offset ||
            selected_tokens.back()->token.offset + selected_tokens.back()->token.length > _view.source_span().offset + _view.source_span().length) {
            _kind.reset();
            _selected_capture = {};
            _operand_captures.clear();
        }
    }

    std::vector<const SyntaxPlanNode::TokenProvenance*> SourceDirectivePlanView::tokens() const {
        if (!*this) {
            return {};
        }
        const auto tokens = _view.captured_tokens(_selected_capture);
        return tokens.value_or(std::vector<const SyntaxPlanNode::TokenProvenance*>{});
    }

    std::vector<const SyntaxPlanNode::TokenProvenance*> SourceDirectivePlanView::operands() const {
        if (!*this) {
            return {};
        }
        std::vector<const SyntaxPlanNode::TokenProvenance*> result;
        for (const CaptureId capture : _operand_captures) {
            const auto tokens = _view.captured_tokens(capture);
            if (!tokens) {
                return {};
            }
            result.insert(result.end(), tokens->begin(), tokens->end());
        }
        return result;
    }

} // namespace intermediate::grammar
