#include "intermediate/grammar/selected_plan.hpp"

#include <algorithm>
#include <functional>
#include <unordered_set>

namespace intermediate::grammar {
    namespace {

        enum class TreeState : unsigned char { complete, ambiguous, incomplete, invalid, resource_limit };

        TokenCursor token_start(const SyntaxPlanNode::TokenProvenance& token) {
            return TokenCursor{token.source_file,    token.source_lease,   token.token_buffer_identity, token.raw_token_index,
                               token.fragment_index, token.fragment_count, token.decomposition_rule,    token.view};
        }

        TokenCursor token_end(const SyntaxPlanNode::TokenProvenance& token) {
            TokenCursor result = token_start(token);
            if (token.fragment_count > 1 && token.fragment_index + 1 < token.fragment_count) {
                ++result.fragment_index;
                return result;
            }
            ++result.raw_token_index;
            result.fragment_index = 0;
            result.fragment_count = 1;
            result.decomposition_rule = 0;
            result.view = {};
            return result;
        }

        TreeState collect_tokens(const SyntaxPlanArena& arena, SyntaxPlanNode::ID root, usize maximum_nodes,
                                 std::vector<const SyntaxPlanNode::TokenProvenance*>& tokens) {
            usize work = 0;
            std::unordered_set<SyntaxPlanNode::ID, SyntaxPlanNode::ID::Hash> active;
            std::function<TreeState(SyntaxPlanNode::ID)> visit = [&](SyntaxPlanNode::ID id) {
                if (++work > maximum_nodes) {
                    return TreeState::resource_limit;
                }
                const SyntaxPlanNode* node = arena.find(id);
                if (node == nullptr || !active.insert(id).second) {
                    return TreeState::invalid;
                }
                TreeState state = TreeState::complete;
                if (const auto* token = std::get_if<SyntaxPlanNode::Token>(&node->content)) {
                    if (!arena.retains(token->provenance)) {
                        state = TreeState::invalid;
                    } else {
                        tokens.push_back(&token->provenance);
                    }
                } else if (std::holds_alternative<SyntaxPlanNode::Choice>(node->content)) {
                    state = TreeState::ambiguous;
                } else if (std::holds_alternative<SyntaxPlanNode::Incomplete>(node->content)) {
                    state = TreeState::incomplete;
                } else if (const auto* production = std::get_if<SyntaxPlanNode::Production>(&node->content)) {
                    for (const SyntaxPlanNode::ID child : production->children) {
                        const TreeState child_state = visit(child);
                        if (child_state != TreeState::complete) {
                            state = child_state;
                            break;
                        }
                    }
                } else if (const auto* structure = std::get_if<SyntaxPlanNode::Structure>(&node->content)) {
                    if ((structure->kind == SyntaxPlanNode::Structure::Kind::alternative) != structure->selected_alternative.has_value()) {
                        state = TreeState::invalid;
                    } else {
                        for (const SyntaxPlanNode::ID child : structure->children) {
                            const TreeState child_state = visit(child);
                            if (child_state != TreeState::complete) {
                                state = child_state;
                                break;
                            }
                        }
                    }
                } else if (const auto* prefix = std::get_if<SyntaxPlanNode::SequencePrefix>(&node->content)) {
                    if (prefix->prefix) {
                        state = visit(*prefix->prefix);
                    }
                    if (state == TreeState::complete) {
                        state = visit(prefix->next);
                    }
                } else {
                    state = TreeState::invalid;
                }
                active.erase(id);
                return state;
            };
            return visit(root);
        }

        bool matches_cursor_path(std::span<const SyntaxPlanNode::TokenProvenance* const> tokens, const TokenCursor& start,
                                 const TokenCursor& endpoint, core::SourceSpan span) {
            if (tokens.empty()) {
                return false;
            }
            TokenCursor cursor = start;
            usize previous_end = 0;
            for (const SyntaxPlanNode::TokenProvenance* token : tokens) {
                if (token == nullptr || token_start(*token) != cursor || token->source_file != start.source_file ||
                    token->source_lease != start.source_lease || token->token_buffer_identity != start.token_buffer_identity ||
                    token->span().offset < previous_end) {
                    return false;
                }
                previous_end = token->span().offset + token->span().length;
                cursor = token_end(*token);
            }
            return cursor == endpoint && tokens.front()->span().file == span.file && tokens.front()->span().offset == span.offset &&
                   previous_end == span.offset + span.length;
        }

    } // namespace

    SelectedSyntaxPlanView::SelectedSyntaxPlanView(const SyntaxPlanArena& arena, const GrammarContextArena& contexts, const GrammarCatalog& catalog,
                                                   SyntaxPlanNode::ID root, SelectionRole role, ContainmentContext containment, TokenCursor start,
                                                   GrammarContextId starting_grammar_context, LookupContextId starting_lookup_context,
                                                   MatchAlternative candidate, std::vector<ParseFailureTrace> failures)
        : _arena(&arena), _contexts(&contexts), _catalog(&catalog), _root(root), _role(role), _containment(containment), _start(start),
          _starting_grammar_context(starting_grammar_context), _starting_lookup_context(starting_lookup_context), _candidate(std::move(candidate)),
          _failures(std::move(failures)) {}

    SelectedSyntaxPlanView::operator bool() const {
        if (_arena == nullptr || _contexts == nullptr || _catalog == nullptr || !_root || !_arena->accepts(_start) ||
            !_arena->accepts(_candidate.endpoint) || !_catalog->selection_eligibility(production(), _role, _containment).selectable) {
            return false;
        }
        const auto start_context = _contexts->find(_starting_grammar_context);
        const auto candidate_context = _contexts->find(_candidate.grammar_context);
        const std::optional<SyntaxPlanView> selected_plan = plan();
        return start_context && candidate_context && start_context->lookup_context == _starting_lookup_context &&
               candidate_context->lookup_context == _candidate.lookup_context && _candidate.endpoint.source_file == _start.source_file &&
               _candidate.endpoint.source_lease == _start.source_lease && _candidate.endpoint.token_buffer_identity == _start.token_buffer_identity &&
               selected_plan && static_cast<bool>(*selected_plan);
    }

    ProductionId SelectedSyntaxPlanView::production() const noexcept {
        const SyntaxPlanNode* node = _arena == nullptr ? nullptr : _arena->find(_root);
        const auto* value = node == nullptr ? nullptr : std::get_if<SyntaxPlanNode::Production>(&node->content);
        return value == nullptr ? ProductionId{} : value->production;
    }

    core::SourceSpan SelectedSyntaxPlanView::source_span() const noexcept {
        const SyntaxPlanNode* node = _arena == nullptr ? nullptr : _arena->find(_root);
        const auto* value = node == nullptr ? nullptr : std::get_if<SyntaxPlanNode::Production>(&node->content);
        return value == nullptr ? core::SourceSpan{} : value->source_span;
    }

    std::optional<SyntaxPlanView> SelectedSyntaxPlanView::plan() const {
        if (_arena == nullptr || _catalog == nullptr || !_root) {
            return std::nullopt;
        }
        return SyntaxPlanView{*_arena, _catalog->schemas(), _root};
    }

    std::optional<std::vector<const SyntaxPlanNode::TokenProvenance*>> SelectedSyntaxPlanView::captured_tokens(CaptureId id) const {
        if (!static_cast<bool>(*this)) {
            return std::nullopt;
        }
        const std::optional<SyntaxPlanView> selected = plan();
        if (!selected || !static_cast<bool>(*selected)) {
            return std::nullopt;
        }
        const auto occurrences = selected->capture(id, CaptureValueKind::token);
        if (!occurrences) {
            return std::nullopt;
        }
        std::vector<const SyntaxPlanNode::TokenProvenance*> tokens;
        for (const SyntaxPlanView::CaptureOccurrence& occurrence : *occurrences) {
            const SyntaxPlanNode* capture = _arena->find(occurrence.node);
            const auto* structure = capture == nullptr ? nullptr : std::get_if<SyntaxPlanNode::Structure>(&capture->content);
            const SyntaxPlanNode* child =
                structure == nullptr || structure->children.size() != 1 ? nullptr : _arena->find(structure->children.front());
            const auto* token = child == nullptr ? nullptr : std::get_if<SyntaxPlanNode::Token>(&child->content);
            if (structure == nullptr || structure->kind != SyntaxPlanNode::Structure::Kind::capture || token == nullptr ||
                !_arena->retains(token->provenance)) {
                return std::nullopt;
            }
            tokens.push_back(&token->provenance);
        }
        return tokens;
    }

    PlanSelectionResult SyntaxPlanSelector::select_unique_match(const MatchResult& match, SyntaxPlanArena& arena, GrammarContextArena& contexts,
                                                                const GrammarCatalog& catalog, ProductionId production, SelectionRole role,
                                                                ContainmentContext containment, usize maximum_nodes) {
        PlanSelectionResult result;
        result.failures.assign(match.failure_traces().begin(), match.failure_traces().end());
        if (match.exhausted() || std::any_of(match.failure_traces().begin(), match.failure_traces().end(),
                                             [](const ParseFailureTrace& failure) { return failure.kind == ParseFailureKind::resource_limit; })) {
            result.status = PlanSelectionStatus::resource_limit;
            return result;
        }
        if (std::any_of(match.failure_traces().begin(), match.failure_traces().end(),
                        [](const ParseFailureTrace& failure) { return failure.kind == ParseFailureKind::pending_lookup; })) {
            result.status = PlanSelectionStatus::pending_lookup;
            return result;
        }
        if (match.candidate_alternatives().empty()) {
            result.status = PlanSelectionStatus::no_match;
            return result;
        }
        if (match.candidate_alternatives().size() != 1) {
            result.status = PlanSelectionStatus::ambiguous;
            return result;
        }
        const auto start_context = contexts.find(match.starting_grammar_context());
        const auto candidate_context = contexts.find(match.candidate_alternatives().front().grammar_context);
        if (match.arena() != &arena || match.contexts() != &contexts || match.catalog() != &catalog || match.matched_production() != production ||
            !arena.accepts(match.start()) || match.start().source_file != match.candidate_alternatives().front().endpoint.source_file ||
            match.start().source_lease != match.candidate_alternatives().front().endpoint.source_lease ||
            match.start().token_buffer_identity != match.candidate_alternatives().front().endpoint.token_buffer_identity || !start_context ||
            !candidate_context || start_context->lookup_context != match.starting_lookup_context() ||
            candidate_context->lookup_context != match.candidate_alternatives().front().lookup_context ||
            !arena.accepts(match.candidate_alternatives().front().endpoint)) {
            result.status = PlanSelectionStatus::invalid_plan;
            return result;
        }
        const ProductionDescriptor* descriptor = catalog.find(production);
        if (descriptor == nullptr || std::find(descriptor->roles.begin(), descriptor->roles.end(), role) == descriptor->roles.end() ||
            std::find(descriptor->permitted_containment.begin(), descriptor->permitted_containment.end(), containment) ==
                descriptor->permitted_containment.end()) {
            result.status = PlanSelectionStatus::wrong_context;
            return result;
        }
        const ProductionSelectionEligibility eligible = catalog.selection_eligibility(production, role, containment);
        if (!eligible.selectable) {
            result.status = PlanSelectionStatus::incomplete;
            return result;
        }

        const MatchAlternative& candidate = match.candidate_alternatives().front();
        std::vector<const SyntaxPlanNode::TokenProvenance*> tokens;
        const TreeState tree = collect_tokens(arena, candidate.plan, maximum_nodes, tokens);
        if (tree == TreeState::resource_limit) {
            result.status = PlanSelectionStatus::resource_limit;
            return result;
        }
        if (tree == TreeState::ambiguous) {
            result.status = PlanSelectionStatus::ambiguous;
            return result;
        }
        if (tree == TreeState::incomplete) {
            result.status = PlanSelectionStatus::incomplete;
            return result;
        }
        const SyntaxPlanNode* candidate_node = arena.find(candidate.plan);
        if (tree != TreeState::complete || candidate_node == nullptr || candidate.endpoint.raw_token_index < match.start().raw_token_index ||
            !matches_cursor_path(tokens, match.start(), candidate.endpoint, candidate_node->source_span)) {
            result.status = PlanSelectionStatus::invalid_plan;
            return result;
        }

        SyntaxPlanNode::Production selected_production{production, candidate.lookup_context, candidate_node->source_span, {candidate.plan}};
        if (!catalog.schemas().validate(selected_production, arena)) {
            const ProductionReadinessReport readiness = inspect_production_readiness(catalog.schemas(), production);
            result.status = readiness.ready ? PlanSelectionStatus::invalid_plan : PlanSelectionStatus::incomplete;
            return result;
        }
        const SyntaxPlanArena::AppendResult appended = arena.append(SyntaxPlanNode{std::move(selected_production), candidate_node->source_span});
        if (!appended) {
            result.status = appended.status == SyntaxPlanArena::AppendResult::Status::resource_limit ? PlanSelectionStatus::resource_limit
                                                                                                     : PlanSelectionStatus::invalid_plan;
            return result;
        }
        SelectedSyntaxPlanView selected(arena, contexts, catalog, appended.id, role, containment, match.start(), match.starting_grammar_context(),
                                        match.starting_lookup_context(), candidate,
                                        std::vector<ParseFailureTrace>(match.failure_traces().begin(), match.failure_traces().end()));
        result.selected = std::move(selected);
        result.status = *result.selected ? PlanSelectionStatus::selected : PlanSelectionStatus::invalid_plan;
        if (result.status != PlanSelectionStatus::selected) {
            result.selected.reset();
        }
        return result;
    }

} // namespace intermediate::grammar
