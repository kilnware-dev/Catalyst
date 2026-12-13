#pragma once

#include "core/diagnostic.hpp"
#include "frontend/source_file.hpp"
#include "frontend/token.hpp"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace intermediate {

    struct ProductionId {
        std::uint32_t value{};
        constexpr auto operator<=>(const ProductionId&) const = default;
    };

    struct CaptureId {
        std::string_view name;
        constexpr bool operator==(const CaptureId&) const = default;
    };

    struct LookupContextId {
        std::uint32_t value{};
        constexpr auto operator<=>(const LookupContextId&) const = default;
    };

    struct SourceLeaseId {
        std::uint32_t value{};
        constexpr auto operator<=>(const SourceLeaseId&) const = default;
    };

    struct TokenViewId {
        std::uint32_t value{};
        constexpr auto operator<=>(const TokenViewId&) const = default;
    };

    struct GrammarContextId {
        std::uint32_t value{};
        constexpr auto operator<=>(const GrammarContextId&) const = default;
    };

    struct GrammarContext {
        LookupContextId lookup_context;
        bool permits_template_angle_fragments = false;

        bool operator==(const GrammarContext&) const = default;
    };

    class GrammarContextArena {
      public:
        GrammarContextId append(GrammarContext context) {
            for (usize index = 0; index < _contexts.size(); ++index) {
                if (_contexts[index] == context) {
                    return GrammarContextId{static_cast<std::uint32_t>(index + 1)};
                }
            }
            if (_contexts.size() >= std::numeric_limits<std::uint32_t>::max()) {
                return {};
            }
            _contexts.push_back(context);
            return GrammarContextId{static_cast<std::uint32_t>(_contexts.size())};
        }

        std::optional<GrammarContext> find(GrammarContextId id) const noexcept {
            if (id.value == 0 || id.value > _contexts.size()) {
                return std::nullopt;
            }
            return _contexts[id.value - 1];
        }

        GrammarContextId permit_template_angle_fragments(GrammarContextId parent) {
            const auto context = find(parent);
            if (!context) {
                return {};
            }
            GrammarContext child = *context;
            child.permits_template_angle_fragments = true;
            return append(child);
        }

        GrammarContextId with_lookup_context(GrammarContextId parent, LookupContextId lookup_context) {
            const auto context = find(parent);
            if (!context) {
                return {};
            }
            GrammarContext updated = *context;
            updated.lookup_context = lookup_context;
            return append(updated);
        }

      private:
        std::vector<GrammarContext> _contexts;
    };

    struct GrammarRuleId {
        ProductionId production;
        std::vector<std::uint32_t> structural_path;

        bool operator==(const GrammarRuleId&) const = default;
    };

    struct TokenCursor {
        frontend::SourceFile::ID source_file;
        SourceLeaseId source_lease;
        const void* token_buffer_identity = nullptr;
        usize raw_token_index = 0;
        usize fragment_index = 0;
        usize fragment_count = 1;
        std::uint32_t decomposition_rule = 0;
        TokenViewId view;

        bool operator==(const TokenCursor&) const = default;
    };

    enum class FamilyCommit : unsigned char { speculative, committed };
    enum class ParseFailureKind : unsigned char { syntax, resource_limit, pending_lookup, invalid_grammar };

    struct ParseFailureTrace {
        ParseFailureKind kind = ParseFailureKind::syntax;
        std::optional<ProductionId> family;
        FamilyCommit commit = FamilyCommit::speculative;
        TokenCursor cursor;
        std::vector<frontend::Token::Kind> expected;
        std::string message;
    };

    enum class CaptureValueKind : unsigned char { token, production, plan_node };
    enum class CaptureCardinality : unsigned char { optional, exactly_one, repeated };
    enum class CapturedListCardinality : unsigned char { none, zero_or_more, one_or_more };
    enum class ProductionCompleteness : unsigned char { complete, incomplete, unresolved };

    struct CaptureSchema {
        CaptureId id;
        CaptureValueKind kind;
        CaptureCardinality cardinality;
        CapturedListCardinality list_cardinality = CapturedListCardinality::none;
    };

    struct ProductionSchema {
        ProductionId id;
        std::string_view name;
        std::vector<CaptureSchema> captures;
        ProductionCompleteness completeness = ProductionCompleteness::unresolved;
        std::vector<ProductionId> dependencies;
        std::string completeness_note;
    };

    struct SyntaxPlanNode {
        using ID = identifier<SyntaxPlanNode>;

        struct TokenProvenance {
            frontend::SourceFile::ID source_file;
            SourceLeaseId source_lease;
            const void* token_buffer_identity = nullptr;
            usize raw_token_index = 0;
            usize fragment_index = 0;
            usize fragment_count = 1;
            std::uint32_t decomposition_rule = 0;
            TokenViewId view;
            frontend::Token token;
            std::string_view spelling;

            core::SourceSpan span() const noexcept { return {token.offset, token.length, source_file}; }
        };

        struct Token {
            TokenProvenance provenance;
        };

        struct Production {
            ProductionId production;
            LookupContextId lookup_context;
            core::SourceSpan source_span;
            std::vector<ID> children;
        };

        struct Structure {
            enum class Kind : unsigned char { sequence, alternative, optional, repeat, delimited_list, capture };

            Kind kind = Kind::sequence;
            std::optional<CaptureId> capture;
            std::optional<std::uint32_t> selected_alternative;
            std::vector<ID> children;
            usize list_element_count = 0;
        };

        struct SequencePrefix {
            std::optional<ID> prefix;
            ID next;
            std::uint32_t length = 1;
        };

        struct Choice {
            struct Alternative {
                ID plan;
                TokenCursor endpoint;
                GrammarContextId grammar_context;
                LookupContextId lookup_context;
                std::optional<ProductionId> family;
                FamilyCommit commit = FamilyCommit::speculative;
            };

            core::SourceSpan source_span;
            std::vector<Alternative> alternatives;
            std::vector<ParseFailureTrace> failures;
        };

        struct Incomplete {
            enum class Recovery : unsigned char { production, declaration, statement, expression, file_scope };

            ParseFailureTrace failure;
            Recovery recovery = Recovery::production;
        };

        using Content = std::variant<Token, Production, Structure, SequencePrefix, Choice, Incomplete>;

        Content content;
        core::SourceSpan source_span;
    };

    // The arena owns source leases as well as plans. A lease owner must keep the
    // token buffer and its interner alive for every token captured from that source.
    // The arena is append-only; deferred lookup can append alternatives without
    // changing published nodes, and IDs remain stable across vector reallocations.
    class SyntaxPlanArena {
      public:
        using ID = SyntaxPlanNode::ID;

        struct AppendResult {
            enum class Status : unsigned char { appended, resource_limit, invalid_source_lease, invalid_reference };
            Status status = Status::resource_limit;
            ID id{};
            explicit operator bool() const noexcept { return status == Status::appended; }
        };

        SourceLeaseId retain_source(std::shared_ptr<const void> owner, frontend::SourceFile::ID source_file,
                                    const frontend::TokenBuffer& token_buffer) {
            if (!owner || !source_file || _sources.size() >= std::numeric_limits<std::uint32_t>::max()) {
                return {};
            }
            _sources.push_back(SourceLease{std::move(owner), source_file, &token_buffer});
            return SourceLeaseId{static_cast<std::uint32_t>(_sources.size())};
        }

        const frontend::TokenBuffer* source_buffer(SourceLeaseId id) const noexcept {
            if (id.value == 0 || id.value > _sources.size()) {
                return nullptr;
            }
            return _sources[id.value - 1].token_buffer;
        }

        frontend::SourceFile::ID source_file(SourceLeaseId id) const noexcept {
            if (id.value == 0 || id.value > _sources.size()) {
                return {};
            }
            return _sources[id.value - 1].source_file;
        }

        bool retains(const SyntaxPlanNode::TokenProvenance& provenance) const noexcept { return valid_token_provenance(provenance); }
        bool accepts(const TokenCursor& cursor) const noexcept { return valid_cursor(cursor); }

        AppendResult append(SyntaxPlanNode node) {
            if (_nodes.size() >= std::numeric_limits<std::uint32_t>::max()) {
                return {};
            }
            bool valid_references = true;
            bool valid_source_lease = true;
            const auto prior_node = [&](ID id) { return id && id.index() < _nodes.size(); };
            std::visit(
                [&](const auto& content) {
                    using Content = std::remove_cvref_t<decltype(content)>;
                    if constexpr (std::is_same_v<Content, SyntaxPlanNode::Token>) {
                        valid_source_lease = valid_token_provenance(content.provenance);
                    } else if constexpr (std::is_same_v<Content, SyntaxPlanNode::Production>) {
                        for (const ID child : content.children) {
                            valid_references = valid_references && prior_node(child);
                        }
                    } else if constexpr (std::is_same_v<Content, SyntaxPlanNode::Structure>) {
                        for (const ID child : content.children) {
                            valid_references = valid_references && prior_node(child);
                        }
                    } else if constexpr (std::is_same_v<Content, SyntaxPlanNode::SequencePrefix>) {
                        valid_references = prior_node(content.next) && (!content.prefix || prior_node(*content.prefix));
                    } else if constexpr (std::is_same_v<Content, SyntaxPlanNode::Choice>) {
                        for (const auto& alternative : content.alternatives) {
                            valid_references = valid_references && prior_node(alternative.plan);
                            valid_source_lease = valid_source_lease && valid_cursor(alternative.endpoint);
                        }
                        for (const ParseFailureTrace& failure : content.failures) {
                            valid_source_lease = valid_source_lease && valid_cursor(failure.cursor);
                        }
                    } else if constexpr (std::is_same_v<Content, SyntaxPlanNode::Incomplete>) {
                        valid_source_lease = valid_cursor(content.failure.cursor);
                    }
                },
                node.content);
            if (!valid_source_lease) {
                return {AppendResult::Status::invalid_source_lease, {}};
            }
            if (!valid_references) {
                return {AppendResult::Status::invalid_reference, {}};
            }
            _nodes.push_back(std::move(node));
            return {AppendResult::Status::appended, ID{static_cast<std::uint32_t>(_nodes.size())}};
        }

        const SyntaxPlanNode* find(ID id) const noexcept {
            if (!id || id.index() >= _nodes.size()) {
                return nullptr;
            }
            return &_nodes[id.index()];
        }

        const SyntaxPlanNode& get(ID id) const {
            const SyntaxPlanNode* node = find(id);
            if (node == nullptr) {
                throw std::out_of_range("Invalid syntax-plan ID");
            }
            return *node;
        }

        usize size() const noexcept { return _nodes.size(); }

      private:
        struct SourceLease {
            std::shared_ptr<const void> owner;
            frontend::SourceFile::ID source_file;
            const frontend::TokenBuffer* token_buffer;
        };

        bool valid_token_provenance(const SyntaxPlanNode::TokenProvenance& provenance) const noexcept {
            return provenance.source_file && provenance.token_buffer_identity != nullptr &&
                   source_file(provenance.source_lease) == provenance.source_file &&
                   source_buffer(provenance.source_lease) == provenance.token_buffer_identity;
        }

        bool valid_cursor(const TokenCursor& cursor) const noexcept {
            return cursor.source_file && cursor.token_buffer_identity != nullptr && source_file(cursor.source_lease) == cursor.source_file &&
                   source_buffer(cursor.source_lease) == cursor.token_buffer_identity;
        }

        std::vector<SourceLease> _sources;
        std::deque<SyntaxPlanNode> _nodes;
    };

    class SyntaxPlanCatalog {
      public:
        struct SelectionEligibility {
            bool selectable = false;
            std::vector<ProductionId> unresolved;
            std::string message;
        };

        explicit SyntaxPlanCatalog(std::vector<ProductionSchema> productions) : _productions(std::move(productions)) {}

        const ProductionSchema* find(ProductionId id) const noexcept {
            for (const ProductionSchema& production : _productions) {
                if (production.id == id) {
                    return &production;
                }
            }
            return nullptr;
        }

        std::span<const ProductionSchema> productions() const noexcept { return _productions; }

        bool valid() const noexcept {
            for (usize index = 0; index < _productions.size(); ++index) {
                for (usize other = index + 1; other < _productions.size(); ++other) {
                    if (_productions[index].id == _productions[other].id) {
                        return false;
                    }
                }
                const auto& captures = _productions[index].captures;
                for (usize capture = 0; capture < captures.size(); ++capture) {
                    if (captures[capture].id.name.empty()) {
                        return false;
                    }
                    for (usize other = capture + 1; other < captures.size(); ++other) {
                        if (captures[capture].id == captures[other].id) {
                            return false;
                        }
                    }
                }
                const auto& dependencies = _productions[index].dependencies;
                for (usize dependency = 0; dependency < dependencies.size(); ++dependency) {
                    if (dependencies[dependency].value == 0) {
                        return false;
                    }
                    for (usize other = dependency + 1; other < dependencies.size(); ++other) {
                        if (dependencies[dependency] == dependencies[other]) {
                            return false;
                        }
                    }
                }
            }
            return true;
        }

        SelectionEligibility selection_eligibility(ProductionId id) const {
            SelectionEligibility result;
            if (!valid()) {
                result.message = "The syntax production catalog is structurally invalid";
                return result;
            }
            std::vector<ProductionId> active;
            std::function<bool(ProductionId)> inspect = [&](ProductionId current) {
                const ProductionSchema* schema = find(current);
                if (schema == nullptr) {
                    append_unresolved(current, result);
                    if (result.message.empty()) {
                        result.message = "A syntax production depends on an unknown grammar rule";
                    }
                    return false;
                }
                if (std::find(active.begin(), active.end(), current) != active.end()) {
                    append_unresolved(current, result);
                    if (result.message.empty()) {
                        result.message = "A syntax production has a recursive dependency that is not proven complete";
                    }
                    return false;
                }
                if (schema->completeness != ProductionCompleteness::complete) {
                    append_unresolved(current, result);
                    if (result.message.empty()) {
                        result.message = schema->completeness == ProductionCompleteness::incomplete
                                             ? "A syntax production or one of its dependencies is explicitly incomplete"
                                             : "A syntax production or one of its dependencies has unresolved completeness";
                        if (!schema->completeness_note.empty()) {
                            result.message += ": ";
                            result.message += schema->completeness_note;
                        }
                    }
                }
                active.push_back(current);
                bool dependencies_complete = true;
                for (const ProductionId dependency : schema->dependencies) {
                    dependencies_complete = inspect(dependency) && dependencies_complete;
                }
                active.pop_back();
                return schema->completeness == ProductionCompleteness::complete && dependencies_complete;
            };
            result.selectable = inspect(id);
            if (result.selectable) {
                result.message.clear();
            }
            return result;
        }

        bool validate(const SyntaxPlanNode::Production& plan, const SyntaxPlanArena& arena) const {
            if (!valid()) {
                return false;
            }
            const ProductionSchema* schema = find(plan.production);
            if (schema == nullptr || !selection_eligibility(plan.production).selectable) {
                return false;
            }
            std::vector<CaptureId> present_captures;
            for (const SyntaxPlanNode::ID child : plan.children) {
                collect_capture_names(child, arena, present_captures);
            }
            for (const CaptureId present : present_captures) {
                if (std::find_if(schema->captures.begin(), schema->captures.end(),
                                 [&](const CaptureSchema& candidate) { return candidate.id == present; }) == schema->captures.end()) {
                    return false;
                }
            }
            std::vector<SyntaxPlanNode::ID> capture_nodes;
            for (const CaptureSchema& capture : schema->captures) {
                capture_nodes.clear();
                for (const SyntaxPlanNode::ID child : plan.children) {
                    collect_capture_nodes(child, capture.id, arena, capture_nodes);
                }
                if (capture.cardinality == CaptureCardinality::exactly_one && capture_nodes.size() != 1) {
                    return false;
                }
                if (capture.cardinality == CaptureCardinality::optional && capture_nodes.size() > 1) {
                    return false;
                }
                for (const SyntaxPlanNode::ID capture_node : capture_nodes) {
                    const auto* structure = std::get_if<SyntaxPlanNode::Structure>(&arena.get(capture_node).content);
                    if (structure == nullptr || structure->children.size() != 1) {
                        return false;
                    }
                    const SyntaxPlanNode* value = arena.find(structure->children.front());
                    if (value == nullptr || !validate_node(structure->children.front(), arena) || !matches_kind(capture.kind, *value)) {
                        return false;
                    }
                    if (capture.list_cardinality != CapturedListCardinality::none) {
                        const auto* list = std::get_if<SyntaxPlanNode::Structure>(&value->content);
                        if (list == nullptr || list->kind != SyntaxPlanNode::Structure::Kind::delimited_list ||
                            (capture.list_cardinality == CapturedListCardinality::one_or_more && list->list_element_count == 0)) {
                            return false;
                        }
                    }
                }
            }
            for (const SyntaxPlanNode::ID child : plan.children) {
                if (!validate_node(child, arena)) {
                    return false;
                }
            }
            return true;
        }

      private:
        void append_unresolved(ProductionId id, SelectionEligibility& result) const {
            if (std::find(result.unresolved.begin(), result.unresolved.end(), id) == result.unresolved.end()) {
                result.unresolved.push_back(id);
            }
        }

        void collect_capture_names(SyntaxPlanNode::ID id, const SyntaxPlanArena& arena, std::vector<CaptureId>& result) const {
            const SyntaxPlanNode* node = arena.find(id);
            if (node == nullptr || std::holds_alternative<SyntaxPlanNode::Production>(node->content)) {
                return;
            }
            if (const auto* prefix = std::get_if<SyntaxPlanNode::SequencePrefix>(&node->content)) {
                if (prefix->prefix) {
                    collect_capture_names(*prefix->prefix, arena, result);
                }
                collect_capture_names(prefix->next, arena, result);
                return;
            }
            const auto* structure = std::get_if<SyntaxPlanNode::Structure>(&node->content);
            if (structure == nullptr) {
                return;
            }
            if (structure->kind == SyntaxPlanNode::Structure::Kind::capture) {
                if (!structure->capture) {
                    return;
                }
                result.push_back(*structure->capture);
            }
            for (const SyntaxPlanNode::ID child : structure->children) {
                collect_capture_names(child, arena, result);
            }
        }

        void collect_capture_nodes(SyntaxPlanNode::ID id, CaptureId capture, const SyntaxPlanArena& arena,
                                   std::vector<SyntaxPlanNode::ID>& result) const {
            const SyntaxPlanNode* node = arena.find(id);
            if (node == nullptr || std::holds_alternative<SyntaxPlanNode::Production>(node->content)) {
                return;
            }
            if (const auto* prefix = std::get_if<SyntaxPlanNode::SequencePrefix>(&node->content)) {
                if (prefix->prefix) {
                    collect_capture_nodes(*prefix->prefix, capture, arena, result);
                }
                collect_capture_nodes(prefix->next, capture, arena, result);
                return;
            }
            const auto* structure = std::get_if<SyntaxPlanNode::Structure>(&node->content);
            if (structure == nullptr) {
                return;
            }
            if (structure->kind == SyntaxPlanNode::Structure::Kind::capture && structure->capture == capture) {
                result.push_back(id);
            }
            for (const SyntaxPlanNode::ID child : structure->children) {
                collect_capture_nodes(child, capture, arena, result);
            }
        }

        bool validate_node(SyntaxPlanNode::ID id, const SyntaxPlanArena& arena) const {
            const SyntaxPlanNode* node = arena.find(id);
            if (node == nullptr) {
                return false;
            }
            if (const auto* production = std::get_if<SyntaxPlanNode::Production>(&node->content)) {
                return validate(*production, arena);
            }
            if (std::holds_alternative<SyntaxPlanNode::Choice>(node->content) || std::holds_alternative<SyntaxPlanNode::Incomplete>(node->content)) {
                return false;
            }
            if (const auto* prefix = std::get_if<SyntaxPlanNode::SequencePrefix>(&node->content)) {
                if (!validate_node(prefix->next, arena) || (prefix->prefix && !validate_node(*prefix->prefix, arena))) {
                    return false;
                }
                return true;
            }
            if (const auto* structure = std::get_if<SyntaxPlanNode::Structure>(&node->content)) {
                if ((structure->kind == SyntaxPlanNode::Structure::Kind::alternative) != structure->selected_alternative.has_value() ||
                    (structure->kind == SyntaxPlanNode::Structure::Kind::capture) != structure->capture.has_value() ||
                    (structure->kind == SyntaxPlanNode::Structure::Kind::optional && structure->children.size() > 1) ||
                    (structure->kind != SyntaxPlanNode::Structure::Kind::delimited_list && structure->list_element_count != 0)) {
                    return false;
                }
                if (structure->kind == SyntaxPlanNode::Structure::Kind::delimited_list) {
                    if (structure->list_element_count == 0) {
                        if (structure->children.size() != 1) {
                            return false;
                        }
                    } else if (structure->list_element_count > std::numeric_limits<usize>::max() / 2 ||
                               structure->children.size() != structure->list_element_count * 2) {
                        return false;
                    }
                }
                for (const SyntaxPlanNode::ID child : structure->children) {
                    if (!validate_node(child, arena)) {
                        return false;
                    }
                }
            } else if (const auto* prefix = std::get_if<SyntaxPlanNode::SequencePrefix>(&node->content)) {
                if (prefix->length == 0 || !validate_node(prefix->next, arena) || (prefix->prefix && !validate_node(*prefix->prefix, arena))) {
                    return false;
                }
            }
            return true;
        }

        static bool matches_kind(CaptureValueKind kind, const SyntaxPlanNode& node) noexcept {
            switch (kind) {
            case CaptureValueKind::token:
                return std::holds_alternative<SyntaxPlanNode::Token>(node.content);
            case CaptureValueKind::production:
                return std::holds_alternative<SyntaxPlanNode::Production>(node.content);
            case CaptureValueKind::plan_node:
                return true;
            }
            return false;
        }

        std::vector<ProductionSchema> _productions;
    };

    class SyntaxPlanView {
      public:
        struct CaptureOccurrence {
            SyntaxPlanNode::ID node;
            std::vector<std::uint32_t> structural_path;
        };

        SyntaxPlanView(const SyntaxPlanArena& arena, const SyntaxPlanCatalog& catalog, SyntaxPlanNode::ID id) : _arena(arena), _catalog(catalog) {
            const SyntaxPlanNode* node = arena.find(id);
            if (node == nullptr) {
                return;
            }
            _production = std::get_if<SyntaxPlanNode::Production>(&node->content);
            if (_production == nullptr || !catalog.validate(*_production, arena)) {
                _production = nullptr;
            }
        }

        explicit operator bool() const noexcept { return _production != nullptr; }
        ProductionId production() const noexcept { return _production == nullptr ? ProductionId{} : _production->production; }
        LookupContextId lookup_context() const noexcept { return _production == nullptr ? LookupContextId{} : _production->lookup_context; }
        core::SourceSpan source_span() const noexcept { return _production == nullptr ? core::SourceSpan{} : _production->source_span; }
        std::span<const SyntaxPlanNode::ID> children() const noexcept {
            return _production == nullptr ? std::span<const SyntaxPlanNode::ID>{} : std::span<const SyntaxPlanNode::ID>(_production->children);
        }

        std::optional<std::vector<CaptureOccurrence>> capture(CaptureId id, CaptureValueKind expected_kind) const {
            std::vector<CaptureOccurrence> result;
            if (_production == nullptr) {
                return std::nullopt;
            }
            const ProductionSchema* schema = _catalog.find(_production->production);
            if (schema == nullptr) {
                return std::nullopt;
            }
            const auto descriptor =
                std::find_if(schema->captures.begin(), schema->captures.end(), [&](const CaptureSchema& item) { return item.id == id; });
            if (descriptor == schema->captures.end() || descriptor->kind != expected_kind) {
                return std::nullopt;
            }
            std::vector<std::uint32_t> path;
            for (usize index = 0; index < _production->children.size(); ++index) {
                path.push_back(static_cast<std::uint32_t>(index));
                collect_occurrences(_production->children[index], id, path, result);
                path.pop_back();
            }
            return result;
        }

        std::optional<std::vector<const SyntaxPlanNode::TokenProvenance*>> captured_tokens(CaptureId id) const {
            const auto occurrences = capture(id, CaptureValueKind::plan_node);
            if (!occurrences) {
                return std::nullopt;
            }
            std::vector<const SyntaxPlanNode::TokenProvenance*> result;
            for (const CaptureOccurrence& occurrence : *occurrences) {
                const SyntaxPlanNode* capture_node = _arena.find(occurrence.node);
                const auto* structure = capture_node == nullptr ? nullptr : std::get_if<SyntaxPlanNode::Structure>(&capture_node->content);
                if (structure == nullptr || structure->kind != SyntaxPlanNode::Structure::Kind::capture || structure->children.size() != 1 ||
                    !collect_tokens(structure->children.front(), result)) {
                    return std::nullopt;
                }
            }
            return result;
        }

        const SyntaxPlanNode::TokenProvenance* token(SyntaxPlanNode::ID id) const noexcept {
            const SyntaxPlanNode* node = _arena.find(id);
            if (node == nullptr) {
                return nullptr;
            }
            const auto* token_node = std::get_if<SyntaxPlanNode::Token>(&node->content);
            return token_node == nullptr ? nullptr : &token_node->provenance;
        }

      private:
        bool collect_tokens(SyntaxPlanNode::ID id, std::vector<const SyntaxPlanNode::TokenProvenance*>& result) const {
            const SyntaxPlanNode* node = _arena.find(id);
            if (node == nullptr || std::holds_alternative<SyntaxPlanNode::Production>(node->content) ||
                std::holds_alternative<SyntaxPlanNode::Choice>(node->content) || std::holds_alternative<SyntaxPlanNode::Incomplete>(node->content)) {
                return false;
            }
            if (const auto* token_node = std::get_if<SyntaxPlanNode::Token>(&node->content)) {
                result.push_back(&token_node->provenance);
                return true;
            }
            if (const auto* prefix = std::get_if<SyntaxPlanNode::SequencePrefix>(&node->content)) {
                return (!prefix->prefix || collect_tokens(*prefix->prefix, result)) && collect_tokens(prefix->next, result);
            }
            const auto* structure = std::get_if<SyntaxPlanNode::Structure>(&node->content);
            if (structure == nullptr) {
                return false;
            }
            for (const SyntaxPlanNode::ID child : structure->children) {
                if (!collect_tokens(child, result)) {
                    return false;
                }
            }
            return true;
        }

        void collect_occurrences(SyntaxPlanNode::ID id, CaptureId capture, std::vector<std::uint32_t>& path,
                                 std::vector<CaptureOccurrence>& result) const {
            const SyntaxPlanNode* node = _arena.find(id);
            if (node == nullptr || std::holds_alternative<SyntaxPlanNode::Production>(node->content)) {
                return;
            }
            if (const auto* prefix = std::get_if<SyntaxPlanNode::SequencePrefix>(&node->content)) {
                if (prefix->prefix) {
                    path.push_back(0);
                    collect_occurrences(*prefix->prefix, capture, path, result);
                    path.pop_back();
                }
                path.push_back(prefix->length - 1);
                collect_occurrences(prefix->next, capture, path, result);
                path.pop_back();
                return;
            }
            const auto* structure = std::get_if<SyntaxPlanNode::Structure>(&node->content);
            if (structure == nullptr) {
                return;
            }
            if (structure->kind == SyntaxPlanNode::Structure::Kind::capture && structure->capture == capture) {
                result.push_back(CaptureOccurrence{id, path});
            }
            for (usize index = 0; index < structure->children.size(); ++index) {
                path.push_back(static_cast<std::uint32_t>(index));
                collect_occurrences(structure->children[index], capture, path, result);
                path.pop_back();
            }
        }

        const SyntaxPlanArena& _arena;
        const SyntaxPlanCatalog& _catalog;
        const SyntaxPlanNode::Production* _production = nullptr;
    };

} // namespace intermediate
