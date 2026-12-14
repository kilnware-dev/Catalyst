#include "intermediate/grammar/plan_lowerer.hpp"

#include <algorithm>

namespace intermediate::grammar {
    namespace {

        core::Error lowerer_error(core::ErrorCode code, const SelectedSyntaxPlanView& selected, std::string message) {
            return core::Error(code, selected.source_span(), std::move(message));
        }

        core::Result<Expr::ID> lower_jump_statement(CinnabarAST& ast, const SelectedSyntaxPlanView& selected) {
            const std::optional<SyntaxPlanView> plan = selected.plan();
            if (!selected || !plan || plan->production() != ProductionId{JumpStatementTag::rule_id}) {
                return std::unexpected(lowerer_error(core::ErrorCode::UnsupportedFeature, selected, "Expected a selected jump-statement plan"));
            }
            const auto break_tokens = selected.captured_tokens(CaptureId{"break-keyword"});
            const auto continue_tokens = selected.captured_tokens(CaptureId{"continue-keyword"});
            const auto semicolon_tokens = selected.captured_tokens(CaptureId{"jump-semicolon"});
            if (!break_tokens || !continue_tokens || !semicolon_tokens || semicolon_tokens->size() != 1 ||
                (break_tokens->size() == 1) == (continue_tokens->size() == 1)) {
                return std::unexpected(lowerer_error(core::ErrorCode::UnexpectedToken, selected, "Selected jump-statement captures are malformed"));
            }

            const bool is_continue = continue_tokens->size() == 1;
            const SyntaxPlanNode::TokenProvenance* keyword = is_continue ? continue_tokens->front() : break_tokens->front();
            const SyntaxPlanNode::TokenProvenance* semicolon = semicolon_tokens->front();
            const core::SourceSpan span = selected.source_span();
            const auto valid_token = [&](const SyntaxPlanNode::TokenProvenance* token) {
                return token != nullptr && selected.arena()->retains(*token) && token->source_file == span.file &&
                       token->source_lease == selected.start().source_lease && token->token_buffer_identity == selected.start().token_buffer_identity;
            };
            if (!valid_token(keyword) || !valid_token(semicolon) ||
                keyword->token.kind != (is_continue ? frontend::Token::Kind::kw_continue : frontend::Token::Kind::kw_break) ||
                semicolon->token.kind != frontend::Token::Kind::punc_semicolon || keyword->span().offset != span.offset ||
                semicolon->span().offset + semicolon->span().length != span.offset + span.length) {
                return std::unexpected(
                    lowerer_error(core::ErrorCode::UnexpectedToken, selected, "Selected jump tokens do not match their source span"));
            }

            Expr::ID result = ast.emplace<JumpStmt>(JumpStmt{is_continue});
            result.span = span;
            return result;
        }

    } // namespace

    bool PlanLowererRegistry::register_lowerer(PlanLowererRegistration registration) {
        if (_sealed || registration.action.value == 0 || registration.production.value == 0 || registration.handler == nullptr ||
            registration.output_node_kinds.empty() || _catalog.find(registration.production) == nullptr ||
            std::any_of(_registrations.begin(), _registrations.end(),
                        [&](const PlanLowererRegistration& current) { return current.production == registration.production; })) {
            return false;
        }
        for (usize index = 0; index < registration.output_node_kinds.size(); ++index) {
            if (registration.output_node_kinds[index] == 0 ||
                std::find(registration.output_node_kinds.begin(), registration.output_node_kinds.begin() + static_cast<std::ptrdiff_t>(index),
                          registration.output_node_kinds[index]) != registration.output_node_kinds.begin() + static_cast<std::ptrdiff_t>(index)) {
                return false;
            }
        }
        _registrations.push_back(std::move(registration));
        return true;
    }

    bool PlanLowererRegistry::seal() noexcept {
        if (_sealed) {
            return true;
        }
        if (!_catalog.valid() || std::any_of(_registrations.begin(), _registrations.end(),
                                             [](const PlanLowererRegistration& registration) { return registration.handler == nullptr; })) {
            return false;
        }
        std::sort(_registrations.begin(), _registrations.end(),
                  [](const PlanLowererRegistration& left, const PlanLowererRegistration& right) { return left.production < right.production; });
        _sealed = true;
        return true;
    }

    const PlanLowererRegistration* PlanLowererRegistry::find(ProductionId production) const noexcept {
        const auto found = std::find_if(_registrations.begin(), _registrations.end(),
                                        [&](const PlanLowererRegistration& registration) { return registration.production == production; });
        return found == _registrations.end() ? nullptr : &*found;
    }

    core::Result<Expr::ID> PlanLowererRegistry::lower(CinnabarAST& ast, const SelectedSyntaxPlanView& selected) const {
        if (!_sealed || !selected || selected.arena() != &_arena || selected.contexts() != &_contexts || selected.catalog() != &_catalog) {
            return std::unexpected(
                lowerer_error(core::ErrorCode::UnsupportedFeature, selected, "Plan lowering requires a selected plan from this sealed session"));
        }
        const PlanLowererRegistration* registration = find(selected.production());
        if (registration == nullptr || registration->handler == nullptr) {
            return std::unexpected(
                lowerer_error(core::ErrorCode::UnsupportedFeature, selected, "No typed plan lowerer is registered for this production"));
        }
        core::Result<Expr::ID> result = registration->handler(ast, selected);
        if (!result) {
            return std::unexpected(std::move(result.error()));
        }
        if (!*result || std::find(registration->output_node_kinds.begin(), registration->output_node_kinds.end(), result->kind.index()) ==
                            registration->output_node_kinds.end()) {
            return std::unexpected(
                lowerer_error(core::ErrorCode::UnsupportedFeature, selected, "Typed plan lowerer returned an unregistered AST output kind"));
        }
        return result;
    }

    bool register_jump_statement_lowerer(PlanLowererRegistry& registry) {
        const std::uint32_t output_kind = CinnabarAST::kind<JumpStmt>().index();
        PlanLowererRegistration registration{PlanLowererActionId{1}, ProductionId{JumpStatementTag::rule_id}, {output_kind}, &lower_jump_statement};
        return registry.register_lowerer(std::move(registration));
    }

} // namespace intermediate::grammar
