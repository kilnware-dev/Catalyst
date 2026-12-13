#include "frontend/lexer.hpp"
#include "intermediate/cinnabar_ast.hpp"
#include "intermediate/expr/function_decl.hpp"
#include "intermediate/grammar/catalog.hpp"
#include "intermediate/grammar/matcher.hpp"
#include "intermediate/grammar/statement_rules.hpp"
#include "intermediate/grammar/syntax_schema.hpp"
#include "intermediate/ir/body_verifier.hpp"

#include "core/integer_type.hpp"

#include <algorithm>
#include <deque>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

    using namespace intermediate;

    struct SessionTag {};
    struct SemanticOwnerTag {};
    struct SemanticContextTag {};
    struct LookupSnapshotTag {};

    template <typename Tag>
    struct SessionScopedId {
        const void* _owner = nullptr;
        u32 _value = 0;

        explicit operator bool() const noexcept { return _owner != nullptr && _value != 0; }
        bool operator==(const SessionScopedId&) const = default;
    };

    using SessionId = SessionScopedId<SessionTag>;
    using SemanticOwnerId = SessionScopedId<SemanticOwnerTag>;
    using SemanticContextId = SessionScopedId<SemanticContextTag>;
    using LookupSnapshotId = SessionScopedId<LookupSnapshotTag>;

    enum class LookupFactKind : unsigned char { found, absent, ambiguous, inaccessible, unavailable, dependent, error };

    struct LookupFact {
        LookupFactKind kind = LookupFactKind::error;
        std::optional<FunctionDecl::ID> declaration;
        std::vector<frontend::SourceFile::ID> dependencies;

        bool operator==(const LookupFact&) const = default;
    };

    struct ParsedSourceFile {
        ParsedSourceFile(frontend::SourceFile::ID id, std::string source, StringInterner& interner)
            : _id(id), _contents(std::move(source)), _tokens(frontend::lex(_contents, interner)) {}

        frontend::SourceFile::ID _id;
        std::string _contents;
        frontend::TokenBuffer _tokens;
    };

    struct JumpPlanSource {
        explicit JumpPlanSource(frontend::SourceFile::ID source_id, std::string source)
            : _source_id(source_id), _contents(std::move(source)), _tokens(_interner) {
            frontend::TokenBuffer lexed = frontend::lex(_contents, _interner);
            for (const frontend::Token& token : lexed) {
                _tokens.push_back(token);
            }
        }

        frontend::SourceFile::ID _source_id;
        std::string _contents;
        StringInterner _interner;
        frontend::TokenBuffer _tokens;
    };

    struct SemanticContext {
        SemanticContextId _id;
        SemanticOwnerId _semantic_owner;
    };

    struct SemanticOwner {
        SemanticOwnerId _id;
        FunctionDecl::ID _source_declaration;
    };

    struct LookupSnapshot {
        LookupSnapshotId _id;
        u64 _source_graph_revision = 0;
        LookupPoint _lookup_point;
        frontend::SourceFile::ID _lexical_source;
        SemanticOwnerId _lexical_owner;
        std::vector<frontend::SourceFile::ID> _registered_sources;
        std::vector<frontend::SourceFile::ID> _pending_sources;
        std::vector<frontend::SourceFile::ID> _imported_sources;
        std::vector<FunctionDecl::ID> _lexical_declarations;
        std::optional<FunctionDecl::ID> _class_owner;
        MemberAccess _class_access = MemberAccess::none;
        std::vector<TemplateParameterId> _binders;
    };

    struct FactKey {
        SemanticContextId _context;
        LookupSnapshotId _snapshot;
        Expr::ID _occurrence;

        bool operator==(const FactKey& other) const noexcept {
            return _context == other._context && _snapshot == other._snapshot && _occurrence.kind == other._occurrence.kind &&
                   _occurrence.index == other._occurrence.index;
        }

        struct Hash {
            usize operator()(const FactKey& key) const noexcept {
                usize result = reinterpret_cast<usize>(key._context._owner);
                result ^= static_cast<usize>(key._context._value) + static_cast<usize>(0x9e3779b9) + (result << 6) + (result >> 2);
                result ^= reinterpret_cast<usize>(key._snapshot._owner) + static_cast<usize>(0x9e3779b9) + (result << 6) + (result >> 2);
                result ^= static_cast<usize>(key._snapshot._value) + static_cast<usize>(0x9e3779b9) + (result << 6) + (result >> 2);
                result ^= Expr::Kind::Hash{}(key._occurrence.kind) + static_cast<usize>(0x9e3779b9) + (result << 6) + (result >> 2);
                result ^= Expr::Index::Hash{}(key._occurrence.index) + static_cast<usize>(0x9e3779b9) + (result << 6) + (result >> 2);
                return result;
            }
        };
    };

    class SemanticFactFixture {
      public:
        SemanticFactFixture(const CinnabarAST& ast, const StringInterner& interner, const std::deque<ParsedSourceFile>& sources)
            : _ast(ast), _interner(interner), _sources(sources) {}

        SemanticFactFixture(const SemanticFactFixture&) = delete;
        SemanticFactFixture& operator=(const SemanticFactFixture&) = delete;
        SemanticFactFixture(SemanticFactFixture&&) = delete;
        SemanticFactFixture& operator=(SemanticFactFixture&&) = delete;

        SessionId session_id() const noexcept { return SessionId{&_owner_token, 1}; }

        SemanticOwnerId add_owner(FunctionDecl::ID source_declaration) {
            if (!is_function(source_declaration)) {
                return {};
            }
            const SemanticOwnerId id{&_owner_token, static_cast<u32>(_owners.size() + 1)};
            _owners.push_back(SemanticOwner{id, source_declaration});
            return id;
        }

        SemanticContextId add_context(SemanticOwnerId semantic_owner) {
            if (!valid_owner(semantic_owner)) {
                return {};
            }
            const SemanticContextId id{&_owner_token, static_cast<u32>(_contexts.size() + 1)};
            _contexts.push_back(SemanticContext{id, semantic_owner});
            return id;
        }

        std::optional<FunctionDecl::ID> source_declaration(SemanticOwnerId id) const {
            if (!valid_owner(id)) {
                return std::nullopt;
            }
            return _owners[id._value - 1]._source_declaration;
        }

        std::optional<SemanticOwnerId> context_owner(SemanticContextId id) const {
            if (id._owner != &_owner_token || !id || id._value > _contexts.size()) {
                return std::nullopt;
            }
            return _contexts[id._value - 1]._semantic_owner;
        }

        LookupSnapshotId add_snapshot(LookupSnapshot snapshot) {
            if (!valid_owner(snapshot._lexical_owner) || !_source_exists(snapshot._lexical_source) ||
                snapshot._lookup_point.file != snapshot._lexical_source || snapshot._source_graph_revision == 0) {
                return {};
            }
            const FunctionDecl::ID owner_declaration = _owners[snapshot._lexical_owner._value - 1]._source_declaration;
            if (_ast.pool<FunctionDecl>().at(owner_declaration.index()).name_span.file != snapshot._lexical_source) {
                return {};
            }
            const auto registered = [&](frontend::SourceFile::ID source) {
                return std::find(snapshot._registered_sources.begin(), snapshot._registered_sources.end(), source) !=
                       snapshot._registered_sources.end();
            };
            if (!registered(snapshot._lexical_source) ||
                std::any_of(snapshot._registered_sources.begin(), snapshot._registered_sources.end(),
                            [&](frontend::SourceFile::ID source) { return !_source_exists(source); }) ||
                std::any_of(snapshot._pending_sources.begin(), snapshot._pending_sources.end(),
                            [&](frontend::SourceFile::ID source) { return !_source_exists(source) || registered(source); }) ||
                std::any_of(snapshot._imported_sources.begin(), snapshot._imported_sources.end(),
                            [&](frontend::SourceFile::ID source) { return !_source_exists(source) || !registered(source); })) {
                return {};
            }
            const LookupSnapshotId id{&_owner_token, static_cast<u32>(_snapshots.size() + 1)};
            snapshot._id = id;
            _snapshots.push_back(std::move(snapshot));
            return id;
        }

        std::optional<LookupFact> query(FactKey key) {
            if (!valid(key)) {
                return std::nullopt;
            }
            if (const auto found = _facts.find(key); found != _facts.end()) {
                return found->second;
            }
            const LookupSnapshot& snapshot = _snapshots[key._snapshot._value - 1];
            const NameExpr& occurrence = _ast.get<NameExpr>(key._occurrence);
            std::vector<FunctionDecl::ID> matches;
            for (usize index = 0; index < _ast.pool<FunctionDecl>().size(); ++index) {
                const FunctionDecl::ID candidate{static_cast<u32>(index + 1)};
                const FunctionDecl& declaration = _ast.pool<FunctionDecl>().at(index);
                const bool source_registered = std::find(snapshot._registered_sources.begin(), snapshot._registered_sources.end(),
                                                         declaration.name_span.file) != snapshot._registered_sources.end();
                const bool source_visible = declaration.name_span.file == snapshot._lexical_source ||
                                            std::find(snapshot._imported_sources.begin(), snapshot._imported_sources.end(),
                                                      declaration.name_span.file) != snapshot._imported_sources.end();
                if (declaration.name != occurrence.name || !source_registered || !source_visible) {
                    continue;
                }
                matches.push_back(candidate);
            }

            LookupFact fact;
            if (matches.size() == 1) {
                fact.kind = LookupFactKind::found;
                fact.declaration = matches.front();
            } else if (matches.size() > 1) {
                fact.kind = LookupFactKind::ambiguous;
            } else {
                for (const frontend::SourceFile::ID pending_source : snapshot._pending_sources) {
                    const auto declaration = declaration_in_source(occurrence.name, pending_source);
                    if (declaration) {
                        fact.kind = LookupFactKind::unavailable;
                        fact.dependencies.push_back(pending_source);
                    }
                }
                if (fact.kind != LookupFactKind::unavailable) {
                    fact.kind = LookupFactKind::absent;
                }
            }
            _facts.emplace(key, fact);
            return fact;
        }

      private:
        bool is_function(FunctionDecl::ID id) const noexcept { return id && id.index() < _ast.pool<FunctionDecl>().size(); }

        bool valid_owner(SemanticOwnerId id) const noexcept { return id._owner == &_owner_token && id && id._value <= _owners.size(); }

        bool _source_exists(frontend::SourceFile::ID id) const noexcept {
            return id &&
                   std::find_if(_sources.begin(), _sources.end(), [&](const ParsedSourceFile& source) { return source._id == id; }) != _sources.end();
        }

        std::optional<FunctionDecl::ID> declaration_in_source(frontend::Token::Symbol name, frontend::SourceFile::ID source) const {
            for (usize index = 0; index < _ast.pool<FunctionDecl>().size(); ++index) {
                const FunctionDecl& declaration = _ast.pool<FunctionDecl>().at(index);
                if (declaration.name == name && declaration.name_span.file == source) {
                    return FunctionDecl::ID{static_cast<u32>(index + 1)};
                }
            }
            return std::nullopt;
        }

        bool valid(FactKey key) const noexcept {
            if (key._context._owner != &_owner_token || key._snapshot._owner != &_owner_token || !key._context || !key._snapshot ||
                !key._occurrence || !_ast.is<NameExpr>(key._occurrence) || key._context._value > _contexts.size() ||
                key._snapshot._value > _snapshots.size() || key._occurrence.index.index() >= _ast.pool<NameExpr>().size()) {
                return false;
            }
            const SemanticContext& context = _contexts[key._context._value - 1];
            const LookupSnapshot& snapshot = _snapshots[key._snapshot._value - 1];
            const NameExpr& occurrence = _ast.get<NameExpr>(key._occurrence);
            return valid_owner(context._semantic_owner) && context._semantic_owner == snapshot._lexical_owner &&
                   occurrence.span.file == snapshot._lookup_point.file && occurrence.span.offset == snapshot._lookup_point.offset;
        }

        const CinnabarAST& _ast;
        const StringInterner& _interner;
        const std::deque<ParsedSourceFile>& _sources;
        char _owner_token = 0;
        std::vector<SemanticOwner> _owners;
        std::vector<SemanticContext> _contexts;
        std::vector<LookupSnapshot> _snapshots;
        std::unordered_map<FactKey, LookupFact, FactKey::Hash> _facts;
    };

    void mix(usize& seed, usize value) noexcept { seed ^= value + static_cast<usize>(0x9e3779b9) + (seed << 6) + (seed >> 2); }

    void fingerprint_span(usize& seed, core::SourceSpan span) noexcept {
        mix(seed, span.offset);
        mix(seed, span.length);
        mix(seed, identifier<frontend::SourceFile>::Hash{}(span.file));
    }

    void fingerprint_type(usize& seed, const TypeSyntax& type, const StringInterner& interner) {
        mix(seed, static_cast<usize>(type.builtin));
        mix(seed, std::hash<std::string_view>{}(type.name));
        mix(seed, StringInterner::Symbol::Hash{}(type.symbol));
        mix(seed, type.pointer_depth);
        mix(seed, static_cast<usize>(type.reference_kind));
        mix(seed, static_cast<usize>(type.qualifiers.object_constness));
        mix(seed, static_cast<usize>(type.qualifiers.access));
        mix(seed, static_cast<usize>(type.qualifiers.shape));
        mix(seed, static_cast<usize>(type.binding_constness));
        mix(seed, type.template_pack_expansion);
        mix(seed, type.has_template_argument_list);
        mix(seed, type.intrinsic_type ? static_cast<usize>(*type.intrinsic_type) + 1 : 0);
        mix(seed, type.template_parameter ? TemplateParameterId::Hash{}(*type.template_parameter) : 0);
        mix(seed, std::hash<std::string_view>{}(type.alias_spelling));
        mix(seed, type.array_extents.size());
        for (const usize extent : type.array_extents) {
            mix(seed, extent);
        }
        mix(seed, type.type_arguments.size());
        for (const TypeSyntax& argument : type.type_arguments) {
            fingerprint_type(seed, argument, interner);
        }
        mix(seed, type.alias_arguments.size());
        for (const TypeSyntax& argument : type.alias_arguments) {
            fingerprint_type(seed, argument, interner);
        }
        mix(seed, type.alias_provenance.size());
        for (const TypeAliasDeclId alias : type.alias_provenance) {
            mix(seed, TypeAliasDeclId::Hash{}(alias));
        }
        if (type.symbol) {
            mix(seed, std::hash<std::string_view>{}(interner.find(type.symbol)));
        }
    }

    template <typename... Nodes>
    void fingerprint_pool_sizes(usize& seed, const CinnabarAST& ast, std::tuple<Nodes...>*) {
        (mix(seed, ast.pool<Nodes>().size()), ...);
    }

    template <typename Node>
    usize expected_fixture_pool_size(const CinnabarAST& ast) {
        if constexpr (std::is_same_v<Node, FunctionDecl>) {
            return 2;
        } else if constexpr (std::is_same_v<Node, ReturnStmt>) {
            return 2;
        } else if constexpr (std::is_same_v<Node, IntegerExpr> || std::is_same_v<Node, NameExpr>) {
            return 1;
        } else {
            return 0;
        }
    }

    template <typename... Nodes>
    bool has_fixture_pool_shape(const CinnabarAST& ast, std::tuple<Nodes...>*) {
        return ((ast.pool<Nodes>().size() == expected_fixture_pool_size<Nodes>(ast)) && ...);
    }

    // This proof fixture deliberately uses only file-scope ordinary functions with
    // integer/name return expressions. Unsupported reachable syntax fails the
    // fingerprint instead of being silently represented by a placeholder.
    std::optional<usize> source_ast_fingerprint(const CinnabarAST& ast, const StringInterner& interner) {
        usize result = 0x43494e4e;
        fingerprint_pool_sizes(result, ast, static_cast<CinnabarAST::Types*>(nullptr));
        for (const Expr::ID declaration_id : ast.top_level_declarations) {
            mix(result, Expr::Kind::Hash{}(declaration_id.kind));
            mix(result, Expr::Index::Hash{}(declaration_id.index));
            fingerprint_span(result, declaration_id.span);
            if (!ast.is<FunctionDecl>(declaration_id)) {
                return std::nullopt;
            }
            const FunctionDecl& declaration = ast.get<FunctionDecl>(declaration_id);
            mix(result, StringInterner::Symbol::Hash{}(declaration.name));
            mix(result, std::hash<std::string_view>{}(interner.find(declaration.name)));
            fingerprint_span(result, declaration.name_span);
            fingerprint_type(result, declaration.return_type, interner);
            mix(result, static_cast<usize>(declaration.declaration_state));
            mix(result, static_cast<usize>(declaration.return_discardability));
            mix(result, declaration.is_template_instance);
            mix(result, declaration.is_exported);
            mix(result, declaration.is_deleted());
            mix(result, declaration.c_linkage);
            mix(result, declaration.is_variadic);
            mix(result, declaration.has_object_parameter);
            mix(result, declaration.object_is_mutable);
            mix(result, declaration.is_implicit);
            mix(result, declaration.form.index());
            mix(result, declaration.template_origin ? FunctionDecl::ID::Hash{}(*declaration.template_origin) : 0);
            mix(result, declaration.declaration_entity ? FunctionEntity::ID::Hash{}(*declaration.declaration_entity) : 0);
            mix(result, declaration.owner_class ? StringInterner::Symbol::Hash{}(*declaration.owner_class) : 0);
            mix(result, declaration.c_linkage_name ? StringInterner::Symbol::Hash{}(declaration.c_linkage_name) : 0);
            mix(result, std::hash<std::string>{}(declaration.template_instance_link_name));
            mix(result, std::hash<std::string>{}(declaration.operator_link_name));
            mix(result, std::hash<std::string>{}(declaration.constraint_link_suffix));
            mix(result, declaration.class_method_origin.has_value());
            mix(result, declaration.constraint.has_value());
            mix(result, declaration.template_parameters.size());
            mix(result, declaration.parameters.size());
            mix(result, declaration.template_arguments.size());
            mix(result, declaration.return_alternatives.size());
            mix(result, declaration.constructor_failures.size());
            mix(result, declaration.member_initializers.size());
            mix(result, declaration.member_initialization_plan.size());
            mix(result, declaration.base_initializers.size());
            mix(result, declaration.base_initialization_plan.size());
            mix(result, declaration.body.size());
            for (const Expr::ID statement_id : declaration.body) {
                mix(result, Expr::Kind::Hash{}(statement_id.kind));
                mix(result, Expr::Index::Hash{}(statement_id.index));
                fingerprint_span(result, statement_id.span);
                if (!ast.is<ReturnStmt>(statement_id)) {
                    return std::nullopt;
                }
                const ReturnStmt& statement = ast.get<ReturnStmt>(statement_id);
                mix(result, statement.value.has_value());
                if (!statement.value) {
                    continue;
                }
                const Expr::ID value_id = *statement.value;
                mix(result, Expr::Kind::Hash{}(value_id.kind));
                mix(result, Expr::Index::Hash{}(value_id.index));
                fingerprint_span(result, value_id.span);
                if (ast.is<NameExpr>(value_id)) {
                    const NameExpr& name = ast.get<NameExpr>(value_id);
                    mix(result, StringInterner::Symbol::Hash{}(name.name));
                    mix(result, std::hash<std::string_view>{}(interner.find(name.name)));
                    fingerprint_span(result, name.span);
                } else if (ast.is<IntegerExpr>(value_id)) {
                    mix(result, static_cast<usize>(ast.get<IntegerExpr>(value_id).value));
                } else {
                    return std::nullopt;
                }
            }
        }
        return result;
    }

    bool require(bool condition, std::string_view message) {
        if (!condition) {
            std::cerr << message << '\n';
            return false;
        }
        return true;
    }

    std::optional<Expr::ID> lower_jump_plan(const SyntaxPlanView& plan, const SyntaxPlanArena& arena, CinnabarAST& ast,
                                            SourceLeaseId expected_lease) {
        if (!plan || plan.production() != ProductionId{grammar::JumpStatementTag::rule_id}) {
            return std::nullopt;
        }
        const auto break_tokens = plan.capture(CaptureId{"break-keyword"}, CaptureValueKind::token);
        const auto continue_tokens = plan.capture(CaptureId{"continue-keyword"}, CaptureValueKind::token);
        const auto semicolon_tokens = plan.capture(CaptureId{"jump-semicolon"}, CaptureValueKind::token);
        if (!break_tokens || !continue_tokens || !semicolon_tokens || semicolon_tokens->size() != 1 ||
            (break_tokens->size() == 1) == (continue_tokens->size() == 1)) {
            return std::nullopt;
        }
        const auto captured_token = [&](const SyntaxPlanView::CaptureOccurrence& capture) -> const SyntaxPlanNode::TokenProvenance* {
            const auto* node = arena.find(capture.node);
            const auto* structure = node == nullptr ? nullptr : std::get_if<SyntaxPlanNode::Structure>(&node->content);
            if (structure == nullptr || structure->kind != SyntaxPlanNode::Structure::Kind::capture || structure->children.size() != 1) {
                return nullptr;
            }
            const auto* token = arena.find(structure->children.front());
            const auto* token_node = token == nullptr ? nullptr : std::get_if<SyntaxPlanNode::Token>(&token->content);
            return token_node == nullptr ? nullptr : &token_node->provenance;
        };
        const bool is_continue = break_tokens->empty();
        const auto* keyword = captured_token(is_continue ? continue_tokens->front() : break_tokens->front());
        const auto* semicolon = captured_token(semicolon_tokens->front());
        if (keyword == nullptr || semicolon == nullptr || keyword->source_file != plan.source_span().file ||
            semicolon->source_file != plan.source_span().file || keyword->source_lease != expected_lease ||
            semicolon->source_lease != expected_lease ||
            keyword->token.kind != (is_continue ? frontend::Token::Kind::kw_continue : frontend::Token::Kind::kw_break) ||
            semicolon->token.kind != frontend::Token::Kind::punc_semicolon || keyword->span().offset != plan.source_span().offset ||
            semicolon->span().offset + semicolon->span().length != plan.source_span().offset + plan.source_span().length) {
            return std::nullopt;
        }
        Expr::ID result = ast.emplace<JumpStmt>(JumpStmt{is_continue});
        result.span = plan.source_span();
        return result;
    }

    bool verify_jump_plan(std::string source, bool should_parse, bool is_continue = false) {
        auto source_owner = std::make_shared<JumpPlanSource>(frontend::SourceFile::ID{91}, std::move(source));
        SyntaxPlanArena arena;
        const SourceLeaseId lease =
            arena.retain_source(std::static_pointer_cast<const void>(source_owner), source_owner->_source_id, source_owner->_tokens);
        GrammarContextArena contexts;
        const GrammarContextId grammar_context = contexts.append(GrammarContext{LookupContextId{1}, false});
        const grammar::ImmutableTokenViewReader token_reader(source_owner->_tokens, source_owner->_source_id, lease, contexts);
        const auto schema = grammar::make_syntax_schema(ProductionId{grammar::JumpStatementTag::rule_id}, "jump-statement",
                                                        grammar::jump_statement_rule, ProductionCompleteness::complete);
        if (!schema) {
            return false;
        }
        const grammar::GrammarCatalog grammar_catalog({grammar::ProductionDescriptor{ProductionId{grammar::JumpStatementTag::rule_id},
                                                                                     "jump-statement",
                                                                                     {grammar::SelectionRole::statement},
                                                                                     {grammar::ContainmentContext::function_body}}},
                                                      SyntaxPlanCatalog({schema.production}));
        grammar::PlanMatcher matcher(
            arena, contexts, grammar_catalog, [&](const TokenCursor& cursor, GrammarContextId context) { return token_reader(cursor, context); },
            [&](const TokenCursor& cursor) { return token_reader.point_span(cursor); });
        const grammar::MatchResult matched = matcher.match_production(ProductionId{grammar::JumpStatementTag::rule_id}, grammar::jump_statement_rule,
                                                                      token_reader.begin(), grammar_context, LookupContextId{1});
        const std::span<const grammar::MatchAlternative> alternatives = matched.candidate_alternatives();
        const usize eof_index = source_owner->_tokens.size() - 1;
        const auto exact = std::find_if(alternatives.begin(), alternatives.end(), [&](const grammar::MatchAlternative& alternative) {
            return alternative.endpoint.raw_token_index == eof_index;
        });
        const usize exact_count =
            static_cast<usize>(std::count_if(alternatives.begin(), alternatives.end(), [&](const grammar::MatchAlternative& alternative) {
                return alternative.endpoint.raw_token_index == eof_index;
            }));
        if (matched.exhausted() || should_parse != (exact != alternatives.end()) || (should_parse && exact_count != 1)) {
            return false;
        }
        if (!should_parse) {
            return true;
        }
        if (arena.size() < 3 || arena.find(SyntaxPlanNode::ID{}) != nullptr || arena.find(SyntaxPlanNode::ID{1}) == nullptr ||
            arena.find(SyntaxPlanNode::ID{static_cast<std::uint32_t>((arena.size() + 1) / 2)}) == nullptr ||
            arena.find(SyntaxPlanNode::ID{static_cast<std::uint32_t>(arena.size())}) == nullptr ||
            arena.find(SyntaxPlanNode::ID{static_cast<std::uint32_t>(arena.size() + 1)}) != nullptr) {
            return false;
        }
        const auto forward_reference =
            arena.append(SyntaxPlanNode{SyntaxPlanNode::Structure{SyntaxPlanNode::Structure::Kind::sequence,
                                                                  std::nullopt,
                                                                  std::nullopt,
                                                                  {SyntaxPlanNode::ID{static_cast<std::uint32_t>(arena.size() + 1)}},
                                                                  0},
                                        core::SourceSpan{}});
        if (forward_reference.status != SyntaxPlanArena::AppendResult::Status::invalid_reference) {
            return false;
        }
        const SyntaxPlanCatalog& catalog = grammar_catalog.schemas();
        const SyntaxPlanNode& root = arena.get(exact->plan);
        const auto appended = arena.append(SyntaxPlanNode{
            SyntaxPlanNode::Production{ProductionId{grammar::JumpStatementTag::rule_id}, LookupContextId{1}, root.source_span, {exact->plan}},
            root.source_span});
        if (!appended) {
            return false;
        }
        SyntaxPlanView view(arena, catalog, appended.id);
        CinnabarAST ast;
        const auto lowered = lower_jump_plan(view, arena, ast, lease);
        return lowered && ast.is<JumpStmt>(*lowered) && ast.get<JumpStmt>(*lowered).is_continue == is_continue &&
               lowered->span.file == source_owner->_source_id && lowered->span.offset == 0 && lowered->span.length == source_owner->_contents.size();
    }

    bool same_span(core::SourceSpan left, core::SourceSpan right) noexcept {
        return left.file == right.file && left.offset == right.offset && left.length == right.length;
    }

    bool same_syntax_id(Expr::ID left, Expr::ID right) noexcept {
        return left.kind == right.kind && left.index == right.index && same_span(left.span, right.span);
    }

    std::optional<Expr::ID> function_syntax_id(const CinnabarAST& ast, FunctionDecl::ID function) {
        for (const Expr::ID declaration : ast.top_level_declarations) {
            if (ast.is<FunctionDecl>(declaration) && FunctionDecl::ID{static_cast<u32>(declaration.index.index() + 1)} == function) {
                return declaration;
            }
        }
        return std::nullopt;
    }

    struct ScalarReturnContext {
        SemanticContextId _semantic_context;
        SemanticOwnerId _semantic_owner;
        FunctionDecl::ID _source_function;
        ir::Type::ID _return_type;
        ir::FunctionInstance::ID _instance;
    };

    std::optional<ir::FunctionBody> lower_scalar_integer_return(const CinnabarAST& ast, const SemanticFactFixture& session,
                                                                const ScalarReturnContext& context, const ir::Program& program) {
        if (session.context_owner(context._semantic_context) != context._semantic_owner ||
            session.source_declaration(context._semantic_owner) != context._source_function) {
            return std::nullopt;
        }
        const ir::FunctionInstance* instance = program.find_function_instance(context._instance);
        const ir::Type* semantic_return_type = program.find_type(context._return_type);
        if (instance == nullptr || instance->source_declaration != context._source_function || semantic_return_type == nullptr ||
            semantic_return_type->kind != ir::TypeKind::builtin || semantic_return_type->builtin != core::BuiltinType::i32) {
            return std::nullopt;
        }
        const FunctionDecl& function = ast.pool<FunctionDecl>().at(context._source_function.index());
        if (function.template_parameters.size() != 0 || function.return_type.builtin != semantic_return_type->builtin ||
            function.return_type.pointer_depth != 0 || function.return_type.reference_kind != ReferenceKind::none ||
            !function.return_type.array_extents.empty() || function.body.size() != 1 || !ast.is<ReturnStmt>(function.body.front())) {
            return std::nullopt;
        }
        const Expr::ID return_id = function.body.front();
        const ReturnStmt& return_statement = ast.get<ReturnStmt>(return_id);
        if (!return_statement.value || !ast.is<IntegerExpr>(*return_statement.value)) {
            return std::nullopt;
        }
        const Expr::ID literal_id = *return_statement.value;
        const IntegerExpr& literal = ast.get<IntegerExpr>(literal_id);
        const auto integer_type = core::find_integer_type(semantic_return_type->builtin);
        if (!integer_type || integer_type->bit_width == 0 || integer_type->bit_width % 8 != 0 || !integer_type->can_represent(literal.value)) {
            return std::nullopt;
        }

        std::vector<u08> representation;
        representation.reserve(integer_type->bit_width / 8);
        u64 remaining = literal.value;
        for (unsigned byte = 0; byte < integer_type->bit_width / 8; ++byte) {
            representation.push_back(static_cast<u08>(remaining & 0xff));
            remaining >>= 8;
        }
        if (remaining != 0) {
            return std::nullopt;
        }

        const ir::Value::ID value_id{1};
        ir::FunctionBody body;
        body.function = context._instance;
        body.entry = ir::BasicBlock::ID{1};
        body.values.push_back(ir::Value{value_id, context._return_type, literal_id.span});

        ir::BasicBlock block;
        block.id = body.entry;
        block.source_span = return_id.span;
        ir::BasicBlock::Instruction instruction;
        instruction.source_span = literal_id.span;
        instruction.operation = ir::BasicBlock::Instruction::Constant{value_id, std::move(representation)};
        block.instructions.push_back(std::move(instruction));
        block.terminator.source_span = return_id.span;
        block.terminator.control = ir::BasicBlock::Terminator::Return{value_id};
        body.blocks.push_back(std::move(block));
        return body;
    }

    std::optional<FunctionDecl::ID> find_function(const CinnabarAST& ast, const StringInterner& interner, std::string_view name,
                                                  frontend::SourceFile::ID source) {
        for (usize index = 0; index < ast.pool<FunctionDecl>().size(); ++index) {
            const FunctionDecl& function = ast.pool<FunctionDecl>().at(index);
            if (interner.find(function.name) == name && function.name_span.file == source) {
                return FunctionDecl::ID{static_cast<u32>(index + 1)};
            }
        }
        return std::nullopt;
    }

} // namespace

int main() {
    using namespace intermediate;

    const auto jump_schema = grammar::make_syntax_schema(ProductionId{grammar::JumpStatementTag::rule_id}, "jump-statement",
                                                         grammar::jump_statement_rule, ProductionCompleteness::complete);
    if (!require(static_cast<bool>(jump_schema), "the jump-statement rule must produce a valid syntax schema")) {
        return 1;
    }
    SyntaxPlanCatalog jump_catalog({jump_schema.production});
    const auto jump_eligibility = jump_catalog.selection_eligibility(ProductionId{grammar::JumpStatementTag::rule_id});
    const auto has_capture = [&](std::string_view name) {
        return std::find_if(jump_schema.production.captures.begin(), jump_schema.production.captures.end(),
                            [&](const CaptureSchema& capture) { return capture.id.name == name; }) != jump_schema.production.captures.end();
    };
    const auto statement_schema = grammar::make_syntax_schema(ProductionId{grammar::StatementTag::rule_id}, "statement", grammar::statement_rule,
                                                              ProductionCompleteness::incomplete);
    if (!require(jump_eligibility.selectable && has_capture("break-keyword") && has_capture("continue-keyword") && has_capture("jump-semicolon"),
                 "the complete jump leaf must expose both keyword branches and the terminating semicolon") ||
        !require(statement_schema &&
                     std::find(statement_schema.production.dependencies.begin(), statement_schema.production.dependencies.end(),
                               ProductionId{grammar::JumpStatementTag::rule_id}) != statement_schema.production.dependencies.end() &&
                     statement_schema.production.completeness == ProductionCompleteness::incomplete,
                 "the enclosing statement rule must depend on the leaf without inheriting its completeness")) {
        return 1;
    }

    if (!require(verify_jump_plan("break;", true) && verify_jump_plan("continue;", true, true),
                 "both selected jump productions must lower from their captured grammar plans") ||
        !require(verify_jump_plan("break", false) && verify_jump_plan("continue x;", false) && verify_jump_plan("return;", false),
                 "missing terminators, trailing tokens, and unrelated keywords must not select a jump plan")) {
        return 1;
    }

    StringInterner interner;
    std::deque<ParsedSourceFile> sources;
    sources.emplace_back(frontend::SourceFile::ID{1}, "fn target() -> i32 { return 1; }\n", interner);
    sources.emplace_back(frontend::SourceFile::ID{2}, "fn run() -> i32 { return target; }\n", interner);
    CinnabarAST ast;
    core::Diagnostics diagnostics;
    for (const ParsedSourceFile& source : sources) {
        parse_cinnabar_into(source._tokens, ast, diagnostics, source._id);
    }
    if (!require(diagnostics.ok(), "fixture source files must parse")) {
        return 1;
    }

    const auto target = find_function(ast, interner, "target", sources[0]._id);
    const auto run = find_function(ast, interner, "run", sources[1]._id);
    if (!require(target && run, "fixture must contain source declarations in two files")) {
        return 1;
    }
    if (!require(ast.top_level_declarations.size() == 2 && has_fixture_pool_shape(ast, static_cast<CinnabarAST::Types*>(nullptr)),
                 "the fingerprint fixture must contain only its documented function, return, integer, and name nodes")) {
        return 1;
    }
    const FunctionDecl& run_declaration = ast.pool<FunctionDecl>().at(run->index());
    if (!require(run_declaration.template_parameters.empty(), "run must be an ordinary non-template function") ||
        !require(run_declaration.body.size() == 1 && ast.is<ReturnStmt>(run_declaration.body.front()), "run must have one return statement")) {
        return 1;
    }
    const ReturnStmt& return_statement = ast.get<ReturnStmt>(run_declaration.body.front());
    if (!require(return_statement.value.has_value() && ast.is<NameExpr>(*return_statement.value), "run must contain a source name lookup")) {
        return 1;
    }
    const Expr::ID occurrence = *return_statement.value;
    const NameExpr& name = ast.get<NameExpr>(occurrence);
    for (const FunctionDecl& function : ast.pool<FunctionDecl>()) {
        if (!require(function.template_parameters.empty() && function.parameters.empty() && !function.constraint && !function.class_method_origin &&
                         !function.owner_class && !function.is_template_instance && !function.is_exported && !function.c_linkage &&
                         !function.is_variadic && !function.has_object_parameter && !function.object_is_mutable && !function.is_implicit &&
                         !function.template_origin && function.template_instance_link_name.empty() && function.operator_link_name.empty() &&
                         function.constraint_link_suffix.empty() && function.template_arguments.empty() && function.return_alternatives.empty() &&
                         function.declaration_state == FunctionDeclarationState::definition &&
                         std::holds_alternative<OrdinaryFunctionForm>(function.form) && function.constructor_failures.empty() &&
                         function.member_initializers.empty() && function.member_initialization_plan.empty() && function.base_initializers.empty() &&
                         function.base_initialization_plan.empty(),
                     "fingerprint fixture must remain within its documented ordinary-function subset")) {
            return 1;
        }
    }
    const auto fingerprint_before = source_ast_fingerprint(ast, interner);
    if (!require(fingerprint_before.has_value(), "fingerprint must cover every syntax node reachable from the fixture")) {
        return 1;
    }
    const usize function_count_before = ast.pool<FunctionDecl>().size();
    const usize name_count_before = ast.pool<NameExpr>().size();

    SemanticFactFixture session(ast, interner, sources);
    const SemanticOwnerId run_owner = session.add_owner(*run);
    const SemanticContextId context = session.add_context(run_owner);
    LookupSnapshot pending;
    pending._source_graph_revision = 1;
    pending._lookup_point = LookupPoint{name.span.file, name.span.offset};
    pending._lexical_source = name.span.file;
    pending._lexical_owner = run_owner;
    pending._registered_sources = {sources[1]._id};
    pending._pending_sources = {sources[0]._id};
    const LookupSnapshotId pending_snapshot = session.add_snapshot(std::move(pending));

    LookupSnapshot complete;
    complete._source_graph_revision = 2;
    complete._lookup_point = LookupPoint{name.span.file, name.span.offset};
    complete._lexical_source = name.span.file;
    complete._lexical_owner = run_owner;
    complete._registered_sources = {sources[0]._id, sources[1]._id};
    complete._imported_sources = {sources[0]._id};
    const LookupSnapshotId complete_snapshot = session.add_snapshot(std::move(complete));

    const FactKey pending_key{context, pending_snapshot, occurrence};
    const FactKey complete_key{context, complete_snapshot, occurrence};
    LookupSnapshot isolated_scope;
    isolated_scope._source_graph_revision = 2;
    isolated_scope._lookup_point = LookupPoint{name.span.file, name.span.offset};
    isolated_scope._lexical_source = name.span.file;
    isolated_scope._lexical_owner = run_owner;
    isolated_scope._registered_sources = {sources[1]._id};
    const LookupSnapshotId isolated_scope_id = session.add_snapshot(std::move(isolated_scope));
    const FactKey isolated_scope_key{context, isolated_scope_id, occurrence};
    const auto unavailable = session.query(pending_key);
    const auto resolved = session.query(complete_key);
    if (!require(session.session_id()._owner == pending_snapshot._owner && pending_snapshot._owner == complete_snapshot._owner,
                 "contexts and snapshots must be owned by the parsed source session") ||
        !require(unavailable && unavailable->kind == LookupFactKind::unavailable && unavailable->dependencies.size() == 1 &&
                     unavailable->dependencies.front() == sources[0]._id,
                 "an unavailable result must retain its actual pending source dependency") ||
        !require(resolved && resolved->kind == LookupFactKind::found && resolved->declaration == target,
                 "the later immutable source graph snapshot must resolve the actual declaration") ||
        !require(session.query(pending_key) == unavailable && session.query(complete_key) == resolved,
                 "repeated queries must be deterministic within each immutable snapshot") ||
        !require(session.query(isolated_scope_key) && session.query(isolated_scope_key)->kind == LookupFactKind::absent &&
                     session.query(complete_key)->kind == LookupFactKind::found,
                 "facts from a different source-closure snapshot must not leak across scopes") ||
        !require(session.query(FactKey{context, complete_snapshot, Expr::ID{CinnabarAST::kind<NameExpr>(), Expr::Index{2}}}) == std::nullopt,
                 "an unknown occurrence must not be interpreted as an absent lookup")) {
        return 1;
    }

    const SemanticOwnerId target_owner = session.add_owner(*target);
    const SemanticContextId different_owner = session.add_context(target_owner);
    if (!require(session.query(FactKey{different_owner, complete_snapshot, occurrence}) == std::nullopt,
                 "facts must not be reused across semantic owners")) {
        return 1;
    }

    const FactKey old_revision_key{context, pending_snapshot, occurrence};
    if (!require(session.query(old_revision_key)->kind == LookupFactKind::unavailable,
                 "a retained old snapshot must not be upgraded by a later graph revision")) {
        return 1;
    }

    const SemanticContextId target_context = session.add_context(target_owner);
    const FunctionDecl& target_declaration = ast.pool<FunctionDecl>().at(target->index());
    const auto target_syntax = function_syntax_id(ast, *target);
    if (!require(target_syntax.has_value() && target_declaration.body.size() == 1 && ast.is<ReturnStmt>(target_declaration.body.front()),
                 "the scalar-return proof must use the actual target function AST")) {
        return 1;
    }
    const Expr::ID target_return_id = target_declaration.body.front();
    const ReturnStmt& target_return = ast.get<ReturnStmt>(target_return_id);
    if (!require(target_return.value.has_value() && ast.is<IntegerExpr>(*target_return.value),
                 "the target function must return its parsed integer literal")) {
        return 1;
    }
    const Expr::ID target_literal_id = *target_return.value;
    const IntegerExpr& target_literal = ast.get<IntegerExpr>(target_literal_id);
    if (!require(target_literal.value == 1 && target_declaration.return_type.builtin == core::BuiltinType::i32,
                 "the scalar-return fixture must be exactly an i32 return of 1")) {
        return 1;
    }

    ir::Program program;
    ir::Type result_type;
    result_type.kind = ir::TypeKind::builtin;
    result_type.builtin = core::BuiltinType::i32;
    const ir::Type::ID result_type_id = program.intern_type(std::move(result_type));
    const auto result_pattern = program.make_type_pattern(result_type_id);
    if (!require(result_pattern.has_value(), "the i32 function result must have a concrete IR type pattern")) {
        return 1;
    }

    // The isolated fixture establishes one semantic function entity for the
    // actual parsed declaration; this is not the production entity resolver.
    const FunctionEntity::ID target_entity{1};
    ir::Function target_signature;
    target_signature.id = *target;
    target_signature.syntax_declaration = *target_syntax;
    target_signature.entity = target_entity;
    target_signature.contract = ir::OrdinaryResultContract{result_type_id, *result_pattern};
    target_signature.is_definition = target_declaration.is_definition();
    program.functions.push_back(std::move(target_signature));

    ir::FunctionInstanceKey instance_key;
    instance_key.entity = target_entity;
    instance_key.definition_lookup = LookupPoint{target_declaration.name_span.file, target_declaration.name_span.offset};
    const auto target_instance = program.get_or_create_function_instance(std::move(instance_key), *target);
    if (!require(target_instance.has_value(), "the actual target declaration must reserve an IR function instance")) {
        return 1;
    }

    const ScalarReturnContext lowering_context{target_context, target_owner, *target, result_type_id, *target_instance};
    auto lowered_body = lower_scalar_integer_return(ast, session, lowering_context, program);
    if (!require(lowered_body.has_value(), "the fixture scalar-return lowerer must consume the immutable source AST") ||
        !require(lowered_body->function == *target_instance && lowered_body->entry == ir::BasicBlock::ID{1} && lowered_body->blocks.size() == 1 &&
                     lowered_body->values.size() == 1,
                 "the source function must lower to one typed value and one entry block")) {
        return 1;
    }
    const ir::BasicBlock& lowered_block = lowered_body->blocks.front();
    if (!require(lowered_block.instructions.size() == 1 && lowered_block.terminator.control.has_value(),
                 "the scalar CFG must contain one constant and one terminator")) {
        return 1;
    }
    const auto* lowered_constant = std::get_if<ir::BasicBlock::Instruction::Constant>(&lowered_block.instructions.front().operation);
    const auto* lowered_return = std::get_if<ir::BasicBlock::Terminator::Return>(&*lowered_block.terminator.control);
    if (!require(lowered_constant != nullptr && lowered_return != nullptr && lowered_return->value == lowered_constant->result &&
                     lowered_constant->result == ir::Value::ID{1} && lowered_body->values.front().type == result_type_id &&
                     lowered_body->values.front().type == std::get<ir::OrdinaryResultContract>(program.functions.front().contract).type &&
                     lowered_constant->representation == std::vector<u08>{0x01, 0x00, 0x00, 0x00},
                 "the exact i32 return value must use the reviewed canonical integer encoding") ||
        !require(same_span(lowered_body->values.front().source_span, target_literal_id.span) &&
                     same_span(lowered_block.instructions.front().source_span, target_literal_id.span) &&
                     same_span(lowered_block.terminator.source_span, target_return_id.span),
                 "IR values and control flow must retain their original source spans")) {
        return 1;
    }

    ir::FunctionInstance* reserved_instance = program.find_function_instance(*target_instance);
    if (!require(reserved_instance != nullptr && reserved_instance->source_declaration == *target && program.find_function(*target) != nullptr &&
                     same_syntax_id(program.find_function(*target)->syntax_declaration, *target_syntax),
                 "the reserved IR function instance and signature must resolve to the parsed source declaration")) {
        return 1;
    }
    reserved_instance->set_body(std::make_shared<ir::FunctionBody>(std::move(*lowered_body)));
    reserved_instance->state = ir::FunctionInstance::State::complete;
    const ir::FunctionBody* stored_body = reserved_instance->body();
    if (!require(stored_body != nullptr && stored_body->function == *target_instance, "the reserved instance must own the lowered body")) {
        return 1;
    }
    const ir::FunctionBodyVerificationReport verification = ir::verify_function_body_structure(program, *stored_body);
    const auto reports_unsupported = [&](std::string_view capability) {
        return std::find(verification.unsupported_checks.begin(), verification.unsupported_checks.end(), capability) !=
               verification.unsupported_checks.end();
    };
    if (!require(verification.supported_checks_passed(), "the scalar CFG must pass the checks implemented by the IR verifier") ||
        !require(reports_unsupported("SSA definition uniqueness and dominance") && reports_unsupported("per-operation type and ABI compatibility") &&
                     reports_unsupported("object lifetime and destruction-responsibility dataflow") && reports_unsupported("backend readiness"),
                 "the proof must report that the verifier does not establish full IR or backend correctness")) {
        return 1;
    }

    StringInterner other_interner;
    std::deque<ParsedSourceFile> other_sources;
    other_sources.emplace_back(frontend::SourceFile::ID{1}, "fn target() -> i32 { return 1; }\n", other_interner);
    other_sources.emplace_back(frontend::SourceFile::ID{2}, "fn run() -> i32 { return target; }\n", other_interner);
    CinnabarAST other_ast;
    core::Diagnostics other_diagnostics;
    for (const ParsedSourceFile& source : other_sources) {
        parse_cinnabar_into(source._tokens, other_ast, other_diagnostics, source._id);
    }
    SemanticFactFixture other_session(other_ast, other_interner, other_sources);
    const auto other_run = find_function(other_ast, other_interner, "run", other_sources[1]._id);
    const auto other_return = other_run ? other_ast.pool<FunctionDecl>().at(other_run->index()).body.front() : Expr::ID{};
    const auto other_occurrence =
        other_return && other_ast.is<ReturnStmt>(other_return) ? other_ast.get<ReturnStmt>(other_return).value : std::nullopt;
    const auto escaped_fact = other_occurrence ? other_session.query(FactKey{context, complete_snapshot, *other_occurrence}) : std::nullopt;
    if (!require(other_diagnostics.ok() && other_session.session_id()._owner != session.session_id()._owner && !escaped_fact,
                 "equal numeric syntax IDs from another session must not access the first session's facts")) {
        return 1;
    }

    const auto fingerprint_after = source_ast_fingerprint(ast, interner);
    return require(fingerprint_after.has_value() && fingerprint_before == fingerprint_after &&
                       ast.pool<FunctionDecl>().size() == function_count_before && ast.pool<NameExpr>().size() == name_count_before,
                   "contextual lookup must preserve the fixture's fingerprinted source AST without cloning")
               ? 0
               : 1;
}
