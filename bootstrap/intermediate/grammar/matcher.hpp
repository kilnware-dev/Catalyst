#pragma once

#include "intermediate/grammar/grammar.hpp"
#include "intermediate/syntax_plan.hpp"

#include <functional>
#include <typeindex>
#include <utility>
#include <vector>

namespace intermediate::grammar {

    class GrammarCatalog;

    struct MatchLimits {
        usize maximum_work = 100'000;
        usize maximum_alternatives = 16'384;
    };

    struct TokenView {
        SyntaxPlanNode::TokenProvenance provenance;
        TokenCursor next;
        GrammarContextId grammar_context;
        LookupContextId lookup_context;
    };

    struct MatchAlternative {
        SyntaxPlanNode::ID plan;
        TokenCursor endpoint;
        GrammarContextId grammar_context;
        LookupContextId lookup_context;
        std::optional<ProductionId> family;
        FamilyCommit commit = FamilyCommit::speculative;
    };

    class MatchResult {
      public:
        std::span<const MatchAlternative> candidate_alternatives() const noexcept { return _alternatives; }
        std::span<const ParseFailureTrace> failure_traces() const noexcept { return _failures; }
        bool exhausted() const noexcept { return _resource_exhausted; }

        const SyntaxPlanArena* arena() const noexcept { return _arena; }
        const GrammarContextArena* contexts() const noexcept { return _contexts; }
        const GrammarCatalog* catalog() const noexcept { return _catalog; }
        TokenCursor start() const noexcept { return _start; }
        GrammarContextId starting_grammar_context() const noexcept { return _grammar_context; }
        LookupContextId starting_lookup_context() const noexcept { return _lookup_context; }
        std::optional<ProductionId> matched_production() const noexcept { return _matched_production; }

      private:
        friend class PlanMatcher;
        std::vector<MatchAlternative> _alternatives;
        std::vector<ParseFailureTrace> _failures;
        bool _resource_exhausted = false;
        const SyntaxPlanArena* _arena = nullptr;
        const GrammarContextArena* _contexts = nullptr;
        const GrammarCatalog* _catalog = nullptr;
        TokenCursor _start;
        GrammarContextId _grammar_context;
        LookupContextId _lookup_context;
        std::optional<ProductionId> _matched_production;

        void bind(const SyntaxPlanArena& arena, const GrammarContextArena& contexts, const GrammarCatalog& catalog, const TokenCursor& start,
                  GrammarContextId grammar_context, LookupContextId lookup_context) noexcept {
            _arena = &arena;
            _contexts = &contexts;
            _catalog = &catalog;
            _start = start;
            _grammar_context = grammar_context;
            _lookup_context = lookup_context;
        }
    };

    template <typename Tag>
    struct ContextDefinition;

    template <>
    struct ContextDefinition<TemplateAngleContextTag> {
        static GrammarContextId enter(GrammarContextArena& contexts, GrammarContextId parent) {
            return contexts.permit_template_angle_fragments(parent);
        }
    };

    class ImmutableTokenViewReader {
      public:
        ImmutableTokenViewReader(const frontend::TokenBuffer& tokens, frontend::SourceFile::ID source_file, SourceLeaseId source_lease,
                                 const GrammarContextArena& contexts)
            : _tokens(tokens), _source_file(source_file), _source_lease(source_lease), _contexts(contexts) {}

        std::vector<TokenView> operator()(const TokenCursor& cursor, GrammarContextId grammar_context) const {
            if (cursor.source_file != _source_file || cursor.source_lease != _source_lease || cursor.token_buffer_identity != &_tokens ||
                cursor.raw_token_index >= _tokens.size()) {
                return {};
            }
            const auto context = _contexts.find(grammar_context);
            if (!context) {
                return {};
            }
            const frontend::Token& raw = _tokens[cursor.raw_token_index];
            if (cursor.fragment_count > 1 || cursor.decomposition_rule != 0 || cursor.fragment_index != 0 || cursor.view.value != 0) {
                const auto fragment = continuation(cursor, raw, grammar_context, context->lookup_context);
                return fragment ? std::vector<TokenView>{*fragment} : std::vector<TokenView>{};
            }

            std::vector<TokenView> views;
            views.push_back(raw_view(cursor, raw, grammar_context, context->lookup_context));
            if (!context->permits_template_angle_fragments) {
                return views;
            }
            const Decomposition decomposition = decomposition_for(raw.kind);
            if (decomposition == Decomposition::none) {
                return views;
            }
            views.push_back(first_fragment(cursor, raw, decomposition, grammar_context, context->lookup_context));
            return views;
        }

        core::SourceSpan point_span(const TokenCursor& cursor) const noexcept {
            if (cursor.source_file != _source_file || cursor.token_buffer_identity != &_tokens || cursor.raw_token_index >= _tokens.size()) {
                return {0, 0, _source_file};
            }
            const frontend::Token& raw = _tokens[cursor.raw_token_index];
            if (cursor.fragment_count <= 1 || cursor.decomposition_rule == 0) {
                return {raw.offset, 0, _source_file};
            }
            const auto decomposition = static_cast<Decomposition>(cursor.decomposition_rule);
            if (decomposition_for(raw.kind) != decomposition || cursor.view.value != cursor.decomposition_rule ||
                cursor.fragment_count != fragment_count(decomposition) || cursor.fragment_index >= cursor.fragment_count) {
                return {raw.offset, 0, _source_file};
            }
            usize offset = raw.offset;
            for (usize index = 0; index < cursor.fragment_index; ++index) {
                offset += fragment_length(decomposition, index);
            }
            return {offset, 0, _source_file};
        }

        TokenCursor begin(usize raw_token_index = 0) const noexcept {
            return TokenCursor{_source_file, _source_lease, &_tokens, raw_token_index, 0, 1, 0, {}};
        }

      private:
        enum class Decomposition : std::uint32_t { none, greater_greater, greater_equal, greater_greater_equal };

        static Decomposition decomposition_for(frontend::Token::Kind kind) noexcept {
            using Kind = frontend::Token::Kind;
            switch (kind) {
            case Kind::punc_rchevron_rchevron:
                return Decomposition::greater_greater;
            case Kind::punc_rchevron_equal:
                return Decomposition::greater_equal;
            case Kind::punc_rchevron_rchevron_equal:
                return Decomposition::greater_greater_equal;
            default:
                return Decomposition::none;
            }
        }

        static usize fragment_count(Decomposition decomposition) noexcept {
            switch (decomposition) {
            case Decomposition::greater_greater:
            case Decomposition::greater_equal:
                return 2;
            case Decomposition::greater_greater_equal:
                return 3;
            case Decomposition::none:
                return 0;
            }
            return 0;
        }

        static usize fragment_length(Decomposition, usize) noexcept { return 1; }

        static frontend::Token::Kind fragment_kind(Decomposition decomposition, usize index) noexcept {
            using Kind = frontend::Token::Kind;
            if (index == 0 || (decomposition == Decomposition::greater_greater && index == 1) ||
                (decomposition == Decomposition::greater_greater_equal && index == 1)) {
                return Kind::punc_rchevron;
            }
            return Kind::punc_equal;
        }

        std::string_view spelling(const frontend::Token& raw, usize fragment_index, usize length) const {
            const std::string_view raw_spelling = _tokens.string_interner().find(raw.text);
            if (fragment_index > raw_spelling.size() || length > raw_spelling.size() - fragment_index) {
                return {};
            }
            return raw_spelling.substr(fragment_index, length);
        }

        TokenView raw_view(const TokenCursor& cursor, const frontend::Token& raw, GrammarContextId grammar_context,
                           LookupContextId lookup_context) const {
            SyntaxPlanNode::TokenProvenance provenance{
                _source_file, _source_lease, &_tokens, cursor.raw_token_index, 0, 1, 0, {}, raw, spelling(raw, 0, raw.length)};
            TokenCursor next{_source_file, _source_lease, &_tokens, cursor.raw_token_index + 1, 0, 1, 0, {}};
            return TokenView{std::move(provenance), next, grammar_context, lookup_context};
        }

        TokenView first_fragment(const TokenCursor& cursor, const frontend::Token& raw, Decomposition decomposition, GrammarContextId grammar_context,
                                 LookupContextId lookup_context) const {
            return fragment_view(cursor, raw, decomposition, 0, grammar_context, lookup_context);
        }

        std::optional<TokenView> continuation(const TokenCursor& cursor, const frontend::Token& raw, GrammarContextId grammar_context,
                                              LookupContextId lookup_context) const {
            const auto decomposition = static_cast<Decomposition>(cursor.decomposition_rule);
            if (decomposition == Decomposition::none || decomposition_for(raw.kind) != decomposition ||
                cursor.view.value != cursor.decomposition_rule || cursor.fragment_count != fragment_count(decomposition) ||
                cursor.fragment_index >= cursor.fragment_count) {
                return std::nullopt;
            }
            return fragment_view(cursor, raw, decomposition, cursor.fragment_index, grammar_context, lookup_context);
        }

        TokenView fragment_view(const TokenCursor& cursor, const frontend::Token& raw, Decomposition decomposition, usize index,
                                GrammarContextId grammar_context, LookupContextId lookup_context) const {
            const usize length = fragment_length(decomposition, index);
            const usize offset = raw.offset + index;
            const frontend::Token fragment{.text = raw.text, .kind = fragment_kind(decomposition, index), .offset = offset, .length = length};
            const TokenViewId view{static_cast<std::uint32_t>(decomposition)};
            SyntaxPlanNode::TokenProvenance provenance{_source_file,
                                                       _source_lease,
                                                       &_tokens,
                                                       cursor.raw_token_index,
                                                       index,
                                                       fragment_count(decomposition),
                                                       static_cast<std::uint32_t>(decomposition),
                                                       view,
                                                       fragment,
                                                       spelling(raw, index, length)};
            TokenCursor next = cursor;
            if (index + 1 == fragment_count(decomposition)) {
                next.raw_token_index++;
                next.fragment_index = 0;
                next.fragment_count = 1;
                next.decomposition_rule = 0;
                next.view = {};
            } else {
                next.fragment_index = index + 1;
            }
            return TokenView{std::move(provenance), next, grammar_context, lookup_context};
        }

        const frontend::TokenBuffer& _tokens;
        frontend::SourceFile::ID _source_file;
        SourceLeaseId _source_lease;
        const GrammarContextArena& _contexts;
    };

    // The reader owns token-view policy. It must return immutable branch-local
    // views, including contextual angle-token decompositions, without changing
    // parser state. Nonterminal recognizers return plans and endpoints; they do
    // not intern names, assign binders, emit AST nodes, or produce diagnostics.
    class PlanMatcher {
      public:
        using TokenViewReader = std::function<std::vector<TokenView>(const TokenCursor&, GrammarContextId)>;
        using PointSpanReader = std::function<core::SourceSpan(const TokenCursor&)>;

        PlanMatcher(SyntaxPlanArena& arena, GrammarContextArena& contexts, const GrammarCatalog& catalog, TokenViewReader token_views,
                    PointSpanReader point_span, MatchLimits limits = {})
            : _arena(arena), _contexts(contexts), _catalog(catalog), _token_views(std::move(token_views)), _point_span(std::move(point_span)),
              _limits(limits) {}

        template <typename Rule>
        MatchResult match(const Rule& rule, const TokenCursor& start, GrammarContextId grammar_context, LookupContextId lookup_context) {
            _work = 0;
            _rule_stack.clear();
            MatchResult result = match_rule(rule, start, grammar_context, lookup_context, {});
            result.bind(_arena, _contexts, _catalog, start, grammar_context, lookup_context);
            if (result._resource_exhausted) {
                result._alternatives.clear();
            }
            return result;
        }

        template <typename Rule>
        MatchResult match_production(ProductionId production, const Rule& rule, const TokenCursor& start, GrammarContextId grammar_context,
                                     LookupContextId lookup_context) {
            MatchResult result = match(rule, start, grammar_context, lookup_context);
            result._matched_production = production;
            return result;
        }

        template <typename AST>
        MatchResult match_registered(unsigned char role, const TokenCursor& start, GrammarContextId grammar_context, LookupContextId lookup_context) {
            _work = 0;
            _rule_stack.clear();
            MatchResult result;
            match_registered_nodes<AST>(static_cast<typename AST::Types*>(nullptr), role, start, grammar_context, lookup_context, result);
            result.bind(_arena, _contexts, _catalog, start, grammar_context, lookup_context);
            if (result._resource_exhausted) {
                result._alternatives.clear();
            }
            return result;
        }

      private:
        template <typename AST, typename... Nodes>
        void match_registered_nodes(std::tuple<Nodes...>*, unsigned char role, const TokenCursor& start, GrammarContextId grammar_context,
                                    LookupContextId lookup_context, MatchResult& result) {
            const auto consider = [&]<typename Node>() {
                if constexpr (requires { Node::grammar; }) {
                    constexpr unsigned char roles = role_mask_v<decltype(Node::grammar)>;
                    if constexpr (roles != 0) {
                        if ((roles & role) != 0) {
                            MatchResult candidate = match_rule(Node::grammar, start, grammar_context, lookup_context, {});
                            if (candidate._resource_exhausted) {
                                result._resource_exhausted = true;
                                result._alternatives.clear();
                                result._failures.clear();
                                result._failures.push_back(
                                    failure(start, ProductionId{static_cast<std::uint32_t>(AST::template kind<Node>().index() + 1)},
                                            "Grammar production matching exceeded its resource limit", ParseFailureKind::resource_limit));
                                return;
                            }
                            result._failures.insert(result._failures.end(), std::make_move_iterator(candidate._failures.begin()),
                                                    std::make_move_iterator(candidate._failures.end()));
                            const ProductionId production{static_cast<std::uint32_t>(AST::template kind<Node>().index() + 1)};
                            for (MatchAlternative& alternative : candidate._alternatives) {
                                SyntaxPlanNode::Production content{
                                    production, alternative.lookup_context, span_of(alternative.plan), {alternative.plan}};
                                const auto appended = _arena.append(SyntaxPlanNode{std::move(content), span_of(alternative.plan)});
                                if (!appended) {
                                    result = exhausted_result(start, production);
                                    return;
                                }
                                alternative.plan = appended.id;
                                append_alternative(result, std::move(alternative), start, production);
                                if (result._resource_exhausted) {
                                    return;
                                }
                            }
                        }
                    }
                }
            };
            (consider.template operator()<Nodes>(), ...);
        }

        struct Partial {
            TokenCursor cursor;
            GrammarContextId grammar_context;
            LookupContextId lookup_context;
            std::optional<ProductionId> family;
            FamilyCommit commit = FamilyCommit::speculative;
            std::vector<SyntaxPlanNode::ID> children;
            usize list_elements = 0;
        };

        struct RuleInvocation {
            std::type_index tag;
            TokenCursor cursor;
            GrammarContextId grammar_context;
            LookupContextId lookup_context;
            std::optional<ProductionId> family;

            bool operator==(const RuleInvocation&) const = default;
        };

        MatchResult match_rule(const auto& rule, const TokenCursor& start, GrammarContextId grammar_context, LookupContextId lookup_context,
                               std::optional<ProductionId> family) {
            grammar_context = _contexts.with_lookup_context(grammar_context, lookup_context);
            if (grammar_context.value == 0) {
                return failed_result(start, family, "Grammar matching received an invalid immutable context", ParseFailureKind::invalid_grammar);
            }
            if (!charge_work(start, family)) {
                return exhausted_result(start, family);
            }
            return match_rule_impl(rule, start, grammar_context, lookup_context, family);
        }

        template <typename Rule, unsigned char Roles>
        MatchResult match_rule_impl(const Categorized<Rule, Roles>& categorized, const TokenCursor& start, GrammarContextId grammar_context,
                                    LookupContextId lookup_context, std::optional<ProductionId> family) {
            return match_rule(categorized.rule, start, grammar_context, lookup_context, family);
        }

        template <frontend::Token::Kind Kind>
        MatchResult match_rule_impl(Token<Kind>, const TokenCursor& start, GrammarContextId grammar_context, LookupContextId lookup_context,
                                    std::optional<ProductionId> family) {
            MatchResult result;
            if constexpr (Kind == frontend::Token::Kind::none) {
                result._failures.push_back(failure(start, family, "The grammar contains a nonterminal placeholder token"));
                return result;
            }
            const std::vector<TokenView> views = _token_views(start, grammar_context);
            for (const TokenView& view : views) {
                if (view.provenance.token.kind != Kind) {
                    continue;
                }
                const auto appended = _arena.append(SyntaxPlanNode{SyntaxPlanNode::Token{view.provenance}, view.provenance.span()});
                if (!appended) {
                    return exhausted_result(start, family);
                }
                if (!append_alternative(
                        result,
                        MatchAlternative{appended.id, view.next, view.grammar_context, view.lookup_context, family, FamilyCommit::speculative}, start,
                        family)) {
                    return exhausted_result(start, family);
                }
            }
            if (result._alternatives.empty()) {
                ParseFailureTrace trace = failure(start, family, "Expected a grammar token");
                trace.expected.push_back(Kind);
                result._failures.push_back(std::move(trace));
            }
            return result;
        }

        template <typename... Rules>
        MatchResult match_rule_impl(const Sequence<Rules...>& sequence, const TokenCursor& start, GrammarContextId grammar_context,
                                    LookupContextId lookup_context, std::optional<ProductionId> family) {
            std::vector<Partial> current{Partial{start, grammar_context, lookup_context, family, FamilyCommit::speculative, {}}};
            std::vector<ParseFailureTrace> failures;
            bool exhausted = false;
            match_sequence<0>(sequence, current, failures, exhausted);
            if (exhausted) {
                return exhausted_result(start, family);
            }

            MatchResult result;
            result._failures = std::move(failures);
            for (Partial& partial : current) {
                const core::SourceSpan span = span_for(partial.children, start);
                const auto appended = append_structure(SyntaxPlanNode::Structure::Kind::sequence, std::nullopt, std::nullopt,
                                                       std::move(partial.children), span, start, partial.family);
                if (!appended) {
                    return exhausted_result(start, family);
                }
                if (!append_alternative(result,
                                        MatchAlternative{appended.id, partial.cursor, partial.grammar_context, partial.lookup_context, partial.family,
                                                         partial.commit},
                                        start, family)) {
                    return exhausted_result(start, family);
                }
            }
            return result;
        }

        template <std::size_t Index, typename... Rules>
        void match_sequence(const Sequence<Rules...>& sequence, std::vector<Partial>& states, std::vector<ParseFailureTrace>& failures,
                            bool& exhausted) {
            if constexpr (Index < sizeof...(Rules)) {
                std::vector<Partial> next;
                for (const Partial& state : states) {
                    MatchResult element =
                        match_rule(std::get<Index>(sequence.rules), state.cursor, state.grammar_context, state.lookup_context, state.family);
                    if (element._resource_exhausted) {
                        exhausted = true;
                        return;
                    }
                    failures.insert(failures.end(), std::make_move_iterator(element._failures.begin()),
                                    std::make_move_iterator(element._failures.end()));
                    for (MatchAlternative& alternative : element._alternatives) {
                        Partial successor{alternative.endpoint,
                                          alternative.grammar_context,
                                          alternative.lookup_context,
                                          alternative.family ? alternative.family : state.family,
                                          alternative.commit == FamilyCommit::committed ? alternative.commit : state.commit,
                                          state.children};
                        successor.children.push_back(alternative.plan);
                        next.push_back(std::move(successor));
                        if (!within_alternative_limit(next.size(), state.cursor, state.family)) {
                            exhausted = true;
                            return;
                        }
                    }
                }
                states = std::move(next);
                if (!states.empty()) {
                    match_sequence<Index + 1>(sequence, states, failures, exhausted);
                }
            }
        }

        template <typename... Rules>
        MatchResult match_rule_impl(const Alternative<Rules...>& alternatives, const TokenCursor& start, GrammarContextId grammar_context,
                                    LookupContextId lookup_context, std::optional<ProductionId> family) {
            MatchResult result;
            std::uint32_t selected = 0;
            std::apply(
                [&](const auto&... rule) {
                    (([&] {
                         MatchResult branch = match_rule(rule, start, grammar_context, lookup_context, family);
                         if (branch._resource_exhausted) {
                             result._resource_exhausted = true;
                             return;
                         }
                         result._failures.insert(result._failures.end(), std::make_move_iterator(branch._failures.begin()),
                                                 std::make_move_iterator(branch._failures.end()));
                         for (MatchAlternative& alternative : branch._alternatives) {
                             const auto wrapped = append_structure(SyntaxPlanNode::Structure::Kind::alternative, std::nullopt, selected,
                                                                   {alternative.plan}, span_of(alternative.plan), start, family);
                             if (!wrapped) {
                                 result._resource_exhausted = true;
                                 return;
                             }
                             alternative.plan = wrapped.id;
                             if (!append_alternative(result, std::move(alternative), start, family)) {
                                 result._resource_exhausted = true;
                                 return;
                             }
                         }
                         ++selected;
                     }()),
                     ...);
                },
                alternatives.rules);
            if (result._resource_exhausted) {
                return exhausted_result(start, family);
            }
            return result;
        }

        template <typename Rule>
        MatchResult match_rule_impl(const Optional<Rule>& optional, const TokenCursor& start, GrammarContextId grammar_context,
                                    LookupContextId lookup_context, std::optional<ProductionId> family) {
            MatchResult result;
            const auto empty =
                append_structure(SyntaxPlanNode::Structure::Kind::optional, std::nullopt, std::nullopt, {}, _point_span(start), start, family);
            if (!empty) {
                return exhausted_result(start, family);
            }
            result._alternatives.push_back(MatchAlternative{empty.id, start, grammar_context, lookup_context, family, FamilyCommit::speculative});
            MatchResult present = match_rule(optional.rule, start, grammar_context, lookup_context, family);
            if (present._resource_exhausted) {
                return exhausted_result(start, family);
            }
            result._failures = std::move(present._failures);
            for (MatchAlternative& alternative : present._alternatives) {
                const auto wrapped = append_structure(SyntaxPlanNode::Structure::Kind::optional, std::nullopt, std::nullopt, {alternative.plan},
                                                      span_of(alternative.plan), start, family);
                if (!wrapped) {
                    return exhausted_result(start, family);
                }
                alternative.plan = wrapped.id;
                if (!append_alternative(result, std::move(alternative), start, family)) {
                    return exhausted_result(start, family);
                }
            }
            return result;
        }

        template <typename Rule>
        MatchResult match_rule_impl(const Repeat<Rule>& repeated, const TokenCursor& start, GrammarContextId grammar_context,
                                    LookupContextId lookup_context, std::optional<ProductionId> family) {
            MatchResult result;
            std::vector<Partial> frontier{Partial{start, grammar_context, lookup_context, family, FamilyCommit::speculative, {}}};
            const auto empty = repeat_alternative(frontier.front(), start, family);
            if (!empty) {
                return exhausted_result(start, family);
            }
            result._alternatives.push_back(*empty);
            while (!frontier.empty()) {
                std::vector<Partial> next;
                for (const Partial& state : frontier) {
                    MatchResult iteration = match_rule(repeated.rule, state.cursor, state.grammar_context, state.lookup_context, state.family);
                    if (iteration._resource_exhausted) {
                        return exhausted_result(start, family);
                    }
                    result._failures.insert(result._failures.end(), std::make_move_iterator(iteration._failures.begin()),
                                            std::make_move_iterator(iteration._failures.end()));
                    for (MatchAlternative& alternative : iteration._alternatives) {
                        if (alternative.endpoint == state.cursor) {
                            return failed_result(start, family, "A repeated grammar rule matched without advancing its cursor");
                        }
                        Partial successor{alternative.endpoint,
                                          alternative.grammar_context,
                                          alternative.lookup_context,
                                          alternative.family ? alternative.family : state.family,
                                          alternative.commit == FamilyCommit::committed ? alternative.commit : state.commit,
                                          state.children};
                        successor.children.push_back(alternative.plan);
                        const auto repeated_plan = repeat_alternative(successor, start, family);
                        if (!repeated_plan) {
                            return exhausted_result(start, family);
                        }
                        result._alternatives.push_back(*repeated_plan);
                        next.push_back(std::move(successor));
                        if (!within_alternative_limit(result._alternatives.size(), start, family)) {
                            return exhausted_result(start, family);
                        }
                    }
                }
                frontier = std::move(next);
            }
            return result;
        }

        template <frontend::Token::Kind Separator, frontend::Token::Kind Terminator, bool AllowEmpty, typename Rule>
        MatchResult match_rule_impl(const DelimitedList<Rule, Separator, Terminator, AllowEmpty>& list, const TokenCursor& start,
                                    GrammarContextId grammar_context, LookupContextId lookup_context, std::optional<ProductionId> family) {
            MatchResult result;
            std::vector<Partial> frontier{Partial{start, grammar_context, lookup_context, family, FamilyCommit::speculative, {}}};
            bool initial = true;
            while (!frontier.empty()) {
                std::vector<Partial> next;
                for (const Partial& state : frontier) {
                    if constexpr (AllowEmpty) {
                        if (initial) {
                            MatchResult terminator =
                                match_rule(Token<Terminator>{}, state.cursor, state.grammar_context, state.lookup_context, state.family);
                            if (terminator._resource_exhausted) {
                                return exhausted_result(start, family);
                            }
                            for (MatchAlternative& alternative : terminator._alternatives) {
                                Partial empty{alternative.endpoint, alternative.grammar_context, alternative.lookup_context, state.family,
                                              state.commit,         {alternative.plan}};
                                const auto empty_plan = list_alternative(empty, start, family);
                                if (!empty_plan) {
                                    return exhausted_result(start, family);
                                }
                                result._alternatives.push_back(*empty_plan);
                            }
                        }
                    }
                    MatchResult element = match_rule(list.rule, state.cursor, state.grammar_context, state.lookup_context, state.family);
                    if (element._resource_exhausted) {
                        return exhausted_result(start, family);
                    }
                    result._failures.insert(result._failures.end(), std::make_move_iterator(element._failures.begin()),
                                            std::make_move_iterator(element._failures.end()));
                    for (MatchAlternative& matched : element._alternatives) {
                        if (matched.endpoint == state.cursor) {
                            return failed_result(start, family, "A delimited-list element matched without advancing its cursor");
                        }
                        Partial after_element{matched.endpoint,
                                              matched.grammar_context,
                                              matched.lookup_context,
                                              matched.family ? matched.family : state.family,
                                              matched.commit == FamilyCommit::committed ? matched.commit : state.commit,
                                              state.children};
                        after_element.list_elements = state.list_elements + 1;
                        after_element.children.push_back(matched.plan);
                        MatchResult terminator = match_rule(Token<Terminator>{}, after_element.cursor, after_element.grammar_context,
                                                            after_element.lookup_context, after_element.family);
                        if (terminator._resource_exhausted) {
                            return exhausted_result(start, family);
                        }
                        for (MatchAlternative& close : terminator._alternatives) {
                            Partial complete = after_element;
                            complete.cursor = close.endpoint;
                            complete.grammar_context = close.grammar_context;
                            complete.lookup_context = close.lookup_context;
                            complete.children.push_back(close.plan);
                            const auto list_plan = list_alternative(complete, start, family);
                            if (!list_plan) {
                                return exhausted_result(start, family);
                            }
                            result._alternatives.push_back(*list_plan);
                        }
                        MatchResult separator = match_rule(Token<Separator>{}, after_element.cursor, after_element.grammar_context,
                                                           after_element.lookup_context, after_element.family);
                        if (separator._resource_exhausted) {
                            return exhausted_result(start, family);
                        }
                        for (MatchAlternative& comma : separator._alternatives) {
                            Partial continue_list = after_element;
                            continue_list.cursor = comma.endpoint;
                            continue_list.grammar_context = comma.grammar_context;
                            continue_list.lookup_context = comma.lookup_context;
                            continue_list.children.push_back(comma.plan);
                            next.push_back(std::move(continue_list));
                        }
                    }
                }
                initial = false;
                if (!within_alternative_limit(result._alternatives.size() + next.size(), start, family)) {
                    return exhausted_result(start, family);
                }
                frontier = std::move(next);
            }
            if (result._alternatives.empty() && result._failures.empty()) {
                ParseFailureTrace trace = failure(start, family, "Expected a delimited-list element or terminator");
                trace.expected = {Separator, Terminator};
                result._failures.push_back(std::move(trace));
            }
            return result;
        }

        template <FixedString Name, typename Rule>
        MatchResult match_rule_impl(const Capture<Name, Rule>& capture, const TokenCursor& start, GrammarContextId grammar_context,
                                    LookupContextId lookup_context, std::optional<ProductionId> family) {
            MatchResult result = match_rule(capture.rule, start, grammar_context, lookup_context, family);
            if (result._resource_exhausted) {
                return result;
            }
            for (MatchAlternative& alternative : result._alternatives) {
                const auto wrapped = append_structure(SyntaxPlanNode::Structure::Kind::capture, CaptureId{Name.view()}, std::nullopt,
                                                      {alternative.plan}, span_of(alternative.plan), start, family);
                if (!wrapped) {
                    return exhausted_result(start, family);
                }
                alternative.plan = wrapped.id;
            }
            return result;
        }

        template <auto Family>
        MatchResult match_rule_impl(Commit<Family>, const TokenCursor& start, GrammarContextId grammar_context, LookupContextId lookup_context,
                                    std::optional<ProductionId>) {
            const ProductionId committed_family = family_id(Family);
            const auto empty = append_structure(SyntaxPlanNode::Structure::Kind::sequence, std::nullopt, std::nullopt, {}, _point_span(start), start,
                                                committed_family);
            if (!empty) {
                return exhausted_result(start, committed_family);
            }
            return MatchResult{
                {MatchAlternative{empty.id, start, grammar_context, lookup_context, committed_family, FamilyCommit::committed}}, {}, false};
        }

        template <typename Tag>
        MatchResult match_rule_impl(RuleRef<Tag>, const TokenCursor& start, GrammarContextId grammar_context, LookupContextId lookup_context,
                                    std::optional<ProductionId> family) {
            return match_named_rule<Tag>(start, grammar_context, lookup_context, family);
        }

        template <typename Tag>
        MatchResult match_rule_impl(Nonterminal<Tag>, const TokenCursor& start, GrammarContextId grammar_context, LookupContextId lookup_context,
                                    std::optional<ProductionId> family) {
            return match_named_rule<Tag>(start, grammar_context, lookup_context, family);
        }

        template <typename Tag>
        MatchResult match_named_rule(const TokenCursor& start, GrammarContextId grammar_context, LookupContextId lookup_context,
                                     std::optional<ProductionId> family) {
            const RuleInvocation invocation{std::type_index(typeid(Tag)), start, grammar_context, lookup_context, family};
            if (std::find(_rule_stack.begin(), _rule_stack.end(), invocation) != _rule_stack.end()) {
                return failed_result(start, family, "Grammar rule recursion made no token progress", ParseFailureKind::invalid_grammar);
            }
            _rule_stack.push_back(invocation);
            MatchResult result = match_rule(GrammarDefinition<Tag>::rule(), start, grammar_context, lookup_context, family);
            _rule_stack.pop_back();
            return result;
        }

        template <typename Tag, typename Rule>
        MatchResult match_rule_impl(const WithContext<Tag, Rule>& scoped, const TokenCursor& start, GrammarContextId grammar_context,
                                    LookupContextId lookup_context, std::optional<ProductionId> family) {
            const GrammarContextId child_context = ContextDefinition<Tag>::enter(_contexts, grammar_context);
            if (child_context.value == 0) {
                return exhausted_result(start, family);
            }
            MatchResult result = match_rule(scoped.rule, start, child_context, lookup_context, family);
            if (!result._resource_exhausted) {
                for (MatchAlternative& alternative : result._alternatives) {
                    alternative.grammar_context = _contexts.with_lookup_context(grammar_context, alternative.lookup_context);
                    if (alternative.grammar_context.value == 0) {
                        return exhausted_result(start, family);
                    }
                }
            }
            return result;
        }

        MatchResult match_rule_impl(const auto&, const TokenCursor& start, GrammarContextId, LookupContextId, std::optional<ProductionId> family) {
            return failed_result(start, family, "No compositional matcher exists for this grammar rule");
        }

        std::optional<MatchAlternative> repeat_alternative(const Partial& partial, const TokenCursor& start, std::optional<ProductionId> family) {
            const auto appended = append_structure(SyntaxPlanNode::Structure::Kind::repeat, std::nullopt, std::nullopt, partial.children,
                                                   span_for(partial.children, start), start, family);
            if (!appended) {
                return std::nullopt;
            }
            return MatchAlternative{appended.id, partial.cursor, partial.grammar_context, partial.lookup_context, partial.family, partial.commit};
        }

        std::optional<MatchAlternative> list_alternative(const Partial& partial, const TokenCursor& start, std::optional<ProductionId> family) {
            const auto appended = append_structure(SyntaxPlanNode::Structure::Kind::delimited_list, std::nullopt, std::nullopt, partial.children,
                                                   span_for(partial.children, start), start, family, partial.list_elements);
            if (!appended) {
                return std::nullopt;
            }
            return MatchAlternative{appended.id, partial.cursor, partial.grammar_context, partial.lookup_context, partial.family, partial.commit};
        }

        SyntaxPlanArena::AppendResult append_structure(SyntaxPlanNode::Structure::Kind kind, std::optional<CaptureId> capture,
                                                       std::optional<std::uint32_t> selected_alternative, std::vector<SyntaxPlanNode::ID> children,
                                                       core::SourceSpan span, const TokenCursor& start, std::optional<ProductionId> family,
                                                       usize list_element_count = 0) {
            const auto appended = _arena.append(
                SyntaxPlanNode{SyntaxPlanNode::Structure{kind, capture, selected_alternative, std::move(children), list_element_count}, span});
            (void)start;
            (void)family;
            return appended;
        }

        core::SourceSpan span_for(const std::vector<SyntaxPlanNode::ID>& children, const TokenCursor& start) const {
            if (children.empty()) {
                return _point_span(start);
            }
            const core::SourceSpan first = span_of(children.front());
            const core::SourceSpan last = span_of(children.back());
            if (first.file != last.file || last.offset < first.offset) {
                return first;
            }
            return {first.offset, last.offset + last.length - first.offset, first.file};
        }

        core::SourceSpan span_of(SyntaxPlanNode::ID id) const { return _arena.get(id).source_span; }

        bool append_alternative(MatchResult& result, MatchAlternative alternative, const TokenCursor& at, std::optional<ProductionId> family) {
            result._alternatives.push_back(std::move(alternative));
            if (!within_alternative_limit(result._alternatives.size(), at, family)) {
                result._resource_exhausted = true;
                result._alternatives.clear();
                result._failures.clear();
                result._failures.push_back(failure(at, family, "Grammar match exceeded its alternative limit", ParseFailureKind::resource_limit));
                return false;
            }
            return true;
        }

        bool within_alternative_limit(usize count, const TokenCursor& at, std::optional<ProductionId> family) {
            if (count <= _limits.maximum_alternatives) {
                return true;
            }
            (void)family;
            (void)at;
            return false;
        }

        bool charge_work(const TokenCursor& at, std::optional<ProductionId> family, bool force = false) {
            (void)at;
            (void)family;
            if (force) {
                return false;
            }
            return ++_work <= _limits.maximum_work;
        }

        MatchResult exhausted_result(const TokenCursor& at, std::optional<ProductionId> family) const {
            return failed_result(at, family, "Grammar match exceeded its resource limit", ParseFailureKind::resource_limit);
        }

        MatchResult failed_result(const TokenCursor& at, std::optional<ProductionId> family, std::string message,
                                  ParseFailureKind kind = ParseFailureKind::syntax) const {
            MatchResult result;
            result._resource_exhausted = kind == ParseFailureKind::resource_limit;
            result._failures.push_back(failure(at, family, std::move(message), kind));
            return result;
        }

        ParseFailureTrace failure(const TokenCursor& cursor, std::optional<ProductionId> family, std::string message,
                                  ParseFailureKind kind = ParseFailureKind::syntax) const {
            return ParseFailureTrace{kind, family, FamilyCommit::speculative, cursor, {}, std::move(message)};
        }

        core::SourceSpan point_span(const TokenCursor& cursor) const { return _point_span(cursor); }

        template <typename Family>
        static ProductionId family_id(Family family) {
            if constexpr (std::is_enum_v<Family>) {
                return ProductionId{static_cast<std::uint32_t>(family) + 1};
            } else if constexpr (requires { family.value; }) {
                return ProductionId{static_cast<std::uint32_t>(family.value)};
            } else {
                return ProductionId{};
            }
        }

        SyntaxPlanArena& _arena;
        GrammarContextArena& _contexts;
        const GrammarCatalog& _catalog;
        TokenViewReader _token_views;
        PointSpanReader _point_span;
        MatchLimits _limits;
        usize _work = 0;

        std::vector<RuleInvocation> _rule_stack;
    };

} // namespace intermediate::grammar
