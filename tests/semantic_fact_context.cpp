#include "frontend/lexer.hpp"
#include "intermediate/cinnabar_ast.hpp"

#include <iostream>
#include <string_view>
#include <unordered_map>

namespace {

    using namespace intermediate;

    enum class LookupFactKind : unsigned char { unavailable, found, absent, ambiguous, inaccessible, invalid };

    struct LookupFact {
        LookupFactKind kind = LookupFactKind::unavailable;
        std::optional<FunctionDeclId> declaration;
        std::optional<FunctionDeclId> dependency;

        bool operator==(const LookupFact&) const = default;
    };

    struct SemanticContext {
        using ID = identifier<SemanticContext>;

        ID id;
        FunctionDeclId source_function;
    };

    struct LookupSnapshot {
        using ID = identifier<LookupSnapshot>;

        ID id;
        u64 source_graph_revision = 0;
        LookupPoint lookup_point;
    };

    struct FactKey {
        SemanticContext::ID context;
        LookupSnapshot::ID snapshot;
        Expr::ID occurrence;

        bool operator==(const FactKey& other) const noexcept {
            return context == other.context && snapshot == other.snapshot && occurrence.kind == other.occurrence.kind &&
                   occurrence.index == other.occurrence.index;
        }

        struct Hash {
            usize operator()(const FactKey& key) const noexcept {
                usize result = SemanticContext::ID::Hash{}(key.context);
                result ^= LookupSnapshot::ID::Hash{}(key.snapshot) + static_cast<usize>(0x9e3779b9) + (result << 6) + (result >> 2);
                result ^= Expr::Kind::Hash{}(key.occurrence.kind) + static_cast<usize>(0x9e3779b9) + (result << 6) + (result >> 2);
                result ^= Expr::Index::Hash{}(key.occurrence.index) + static_cast<usize>(0x9e3779b9) + (result << 6) + (result >> 2);
                return result;
            }
        };
    };

    class SemanticFactFixture {
      public:
        explicit SemanticFactFixture(const CinnabarAST& _ast) : _ast(_ast) {}

        SemanticContext::ID add_context(FunctionDeclId source_function) {
            if (!source_function || source_function.index() >= _ast.pool<FunctionDecl>().size()) {
                return {};
            }
            SemanticContext context;
            context.id = SemanticContext::ID{static_cast<u32>(_contexts.size() + 1)};
            context.source_function = source_function;
            _contexts.push_back(context);
            return context.id;
        }

        LookupSnapshot::ID add_snapshot(u64 source_graph_revision, LookupPoint lookup_point) {
            LookupSnapshot snapshot;
            snapshot.id = LookupSnapshot::ID{static_cast<u32>(_snapshots.size() + 1)};
            snapshot.source_graph_revision = source_graph_revision;
            snapshot.lookup_point = lookup_point;
            _snapshots.push_back(snapshot);
            return snapshot.id;
        }

        bool record(FactKey key, LookupFact fact) {
            if (!valid(key) || !_ast.is<NameExpr>(key.occurrence)) {
                return false;
            }
            _facts.insert_or_assign(key, std::move(fact));
            return true;
        }

        const LookupFact* find(FactKey key) const {
            if (!valid(key)) {
                return nullptr;
            }
            const auto found = _facts.find(key);
            return found == _facts.end() ? nullptr : &found->second;
        }

      private:
        bool valid(FactKey key) const noexcept {
            return key.context && key.context.index() < _contexts.size() && key.snapshot && key.snapshot.index() < _snapshots.size() &&
                   key.occurrence && _ast.is<NameExpr>(key.occurrence);
        }

        const CinnabarAST& _ast;
        std::vector<SemanticContext> _contexts;
        std::vector<LookupSnapshot> _snapshots;
        std::unordered_map<FactKey, LookupFact, FactKey::Hash> _facts;
    };

    bool require(bool condition, std::string_view message) {
        if (!condition) {
            std::cerr << message << '\n';
            return false;
        }
        return true;
    }

} // namespace

int main() {
    using namespace intermediate;

    StringInterner interner;
    constexpr std::string_view source = "fn target() -> i32 { return 1; }\nfn run() -> i32 { return target; }\n";
    frontend::TokenBuffer tokens = frontend::lex(source, interner);
    ParseResult<CinnabarAST> parsed = parse_cinnabar(tokens, frontend::SourceFile::ID{1});
    if (!require(static_cast<bool>(parsed), "fixture source must parse")) {
        return 1;
    }

    FunctionDeclId target;
    FunctionDeclId run;
    for (const Expr::ID declaration : parsed.ast.top_level_declarations) {
        if (!parsed.ast.is<FunctionDecl>(declaration)) {
            continue;
        }
        const FunctionDecl& function = parsed.ast.get<FunctionDecl>(declaration);
        if (interner.find(function.name) == "target") {
            target = FunctionDeclId{static_cast<u32>(declaration.index.index() + 1)};
        } else if (interner.find(function.name) == "run") {
            run = FunctionDeclId{static_cast<u32>(declaration.index.index() + 1)};
        }
    }
    if (!require(target && run, "fixture must contain both non-template function declarations")) {
        return 1;
    }

    const FunctionDecl& run_declaration = parsed.ast.pool<FunctionDecl>().at(run.index());
    if (!require(run_declaration.template_parameters.empty(), "run must be an ordinary non-template function") ||
        !require(run_declaration.body.size() == 1 && parsed.ast.is<ReturnStmt>(run_declaration.body.front()), "run must have one return statement")) {
        return 1;
    }
    const ReturnStmt& return_statement = parsed.ast.get<ReturnStmt>(run_declaration.body.front());
    if (!require(return_statement.value.has_value() && parsed.ast.is<NameExpr>(*return_statement.value), "run must contain a source name lookup")) {
        return 1;
    }
    const Expr::ID occurrence = *return_statement.value;

    const usize function_count_before = parsed.ast.pool<FunctionDecl>().size();
    const usize name_count_before = parsed.ast.pool<NameExpr>().size();
    const FunctionDeclId body_id_before = run;
    const Expr::ID occurrence_before = occurrence;

    SemanticFactFixture first_session(parsed.ast);
    const SemanticContext::ID context = first_session.add_context(run);
    const LookupPoint point{occurrence.span.file, occurrence.span.offset};
    const LookupSnapshot::ID incomplete_graph = first_session.add_snapshot(1, point);
    const LookupSnapshot::ID complete_graph = first_session.add_snapshot(2, point);
    const FactKey unavailable_key{context, incomplete_graph, occurrence};
    const FactKey resolved_key{context, complete_graph, occurrence};

    if (!require(first_session.record(unavailable_key, LookupFact{LookupFactKind::unavailable, std::nullopt, target}),
                 "incomplete lookup fact must be recorded") ||
        !require(first_session.record(resolved_key, LookupFact{LookupFactKind::found, target, std::nullopt}),
                 "resolved lookup fact must be recorded") ||
        !require(first_session.find(unavailable_key)->kind == LookupFactKind::unavailable &&
                     first_session.find(unavailable_key)->dependency == target,
                 "an unavailable result must retain its dependency") ||
        !require(first_session.find(resolved_key)->kind == LookupFactKind::found && first_session.find(resolved_key)->declaration == target,
                 "a later source-graph snapshot must resolve the declaration") ||
        !require(first_session.find(unavailable_key)->kind != LookupFactKind::absent,
                 "unavailable must never be treated as a completed negative lookup") ||
        !require(first_session.find(resolved_key) == first_session.find(resolved_key), "the same complete snapshot must return a stable fact")) {
        return 1;
    }

    SemanticFactFixture second_session(parsed.ast);
    if (!require(second_session.find(resolved_key) == nullptr, "facts must not escape their owning session")) {
        return 1;
    }

    return require(parsed.ast.pool<FunctionDecl>().size() == function_count_before && parsed.ast.pool<NameExpr>().size() == name_count_before &&
                       run == body_id_before && occurrence.kind == occurrence_before.kind && occurrence.index == occurrence_before.index,
                   "contextual lookup must preserve source AST nodes without cloning")
               ? 0
               : 1;
}
