#include "core/arena_allocator.hpp"
#include "core/string_interner.hpp"
#include "frontend/lexer.hpp"
#include "frontend/source_file.hpp"
#include "intermediate/cinnabar_ast.hpp"
#include "intermediate/ir/external_type_identity.hpp"
#include "intermediate/template_instantiation.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <string>
#include <string_view>
#include <unordered_map>

namespace {

    using namespace intermediate;
    using namespace intermediate::template_detail;

    bool require(bool condition, std::string_view message) {
        if (!condition) {
            std::cerr << message << '\n';
            return false;
        }
        return true;
    }

    struct FixtureEntityId {
        u32 value = 0;
        bool operator==(const FixtureEntityId&) const = default;
    };

    struct LookupEntry {
        frontend::Token::Symbol name;
        FixtureEntityId entity;
        Expr::ID declaration;
    };

    struct LookupSnapshot {
        frontend::SourceFile::ID source;
        std::vector<LookupEntry> declarations;

        const LookupEntry* find(frontend::Token::Symbol name) const {
            for (const LookupEntry& entry : declarations) {
                if (entry.name == name) {
                    return &entry;
                }
            }
            return nullptr;
        }
    };

    // The fixture owns the source, interner, token buffer, AST and source-only
    // declaration lookup for one immutable inspection session.
    class ParsedSession {
      public:
        explicit ParsedSession(std::string source) : _source(std::move(source)), _tokens(_interner) {
            frontend::TokenBuffer lexed = frontend::lex(_source, _interner);
            for (const frontend::Token& token : lexed) {
                _tokens.push_back(token);
            }
            parse_cinnabar_into(_tokens, _ast, _diagnostics, _source_id);
            if (!_diagnostics.ok()) {
                return;
            }
            _lookup.source = _source_id;
            u32 next_entity = 1;
            for (const Expr::ID declaration : _ast.top_level_declarations) {
                if (!_ast.is<ClassDecl>(declaration)) {
                    continue;
                }
                const ClassDecl& class_decl = _ast.get<ClassDecl>(declaration);
                _lookup.declarations.push_back(LookupEntry{class_decl.symbol, FixtureEntityId{next_entity++}, declaration});
                for (const MemberFunctionDecl& member : class_decl.member_functions) {
                    const FunctionDecl& function = _ast.get<FunctionDecl>(member.function);
                    _lookup.declarations.push_back(LookupEntry{function.name, FixtureEntityId{next_entity++}, member.function});
                }
            }
        }

        bool valid() const noexcept { return _diagnostics.ok() && !_lookup.declarations.empty(); }
        const CinnabarAST& ast() const noexcept { return _ast; }
        const StringInterner& interner() const noexcept { return _interner; }
        const frontend::TokenBuffer& tokens() const noexcept { return _tokens; }
        const std::string& source() const noexcept { return _source; }
        const LookupSnapshot& lookup() const noexcept { return _lookup; }
        const core::Diagnostics& diagnostics() const noexcept { return _diagnostics; }
        Expr::ID class_declaration() const { return _ast.top_level_declarations.at(0); }

      private:
        StringInterner _interner;
        std::string _source;
        frontend::SourceFile::ID _source_id{1};
        frontend::TokenBuffer _tokens;
        CinnabarAST _ast;
        core::Diagnostics _diagnostics;
        LookupSnapshot _lookup;
    };

    struct FixtureSpecializationKey {
        const ParsedSession* owner = nullptr;
        FixtureEntityId primary_entity;
        std::vector<std::vector<u08>> arguments;

        bool operator==(const FixtureSpecializationKey&) const = default;

        struct Hash {
            usize operator()(const FixtureSpecializationKey& key) const noexcept {
                usize value = reinterpret_cast<usize>(key.owner) ^ key.primary_entity.value;
                for (const auto& argument : key.arguments) {
                    for (const u08 byte : argument) {
                        value ^= static_cast<usize>(byte) + static_cast<usize>(0x9e3779b9) + (value << 6) + (value >> 2);
                    }
                }
                return value;
            }
        };
    };

    enum class FixtureInstanceState : unsigned char { in_progress, complete, failed };

    struct FixtureInstanceId {
        u32 value = 0;
        bool operator==(const FixtureInstanceId&) const = default;
    };

    struct FixtureInstance {
        FixtureInstanceId id;
        FixtureInstanceState state = FixtureInstanceState::in_progress;
    };

    class FixtureInstanceCache {
      public:
        FixtureInstance reserve(FixtureSpecializationKey key) {
            if (const auto found = _instances.find(key); found != _instances.end()) {
                return found->second;
            }
            FixtureInstance instance{FixtureInstanceId{static_cast<u32>(_instances.size() + 1)}, FixtureInstanceState::in_progress};
            _instances.emplace(std::move(key), instance);
            return instance;
        }

        void complete(FixtureInstanceId id) {
            for (auto& [key, instance] : _instances) {
                (void)key;
                if (instance.id == id) {
                    instance.state = FixtureInstanceState::complete;
                    return;
                }
            }
        }

      private:
        std::unordered_map<FixtureSpecializationKey, FixtureInstance, FixtureSpecializationKey::Hash> _instances;
    };

    template <typename AST, usize... Indices>
    auto pool_sizes(const AST& ast, std::index_sequence<Indices...>) {
        return std::array<usize, sizeof...(Indices)>{ast.template pool<std::tuple_element_t<Indices, typename AST::Types>>().size()...};
    }

    template <typename AST>
    auto pool_sizes(const AST& ast) {
        return pool_sizes(ast, std::make_index_sequence<std::tuple_size_v<typename AST::Types>>{});
    }

    std::vector<u08> encode_builtin(core::BuiltinType type) {
        intermediate::ir::Program program;
        intermediate::ir::Type ir_type;
        ir_type.kind = intermediate::ir::TypeKind::builtin;
        ir_type.builtin = type;
        const auto identity = intermediate::ir::external_type_identity(program, program.intern_type(std::move(ir_type)));
        const auto* descriptor = std::get_if<intermediate::ir::ExternalTypeDescriptor>(&identity);
        if (descriptor == nullptr) {
            return {};
        }
        const auto bytes = descriptor->encode();
        return bytes ? *bytes : std::vector<u08>{};
    }

} // namespace

int main() {
    ParsedSession session(R"(
        template<typename T>
        class Box {
            T value;
            template<typename U>
            requires concept { fn U::identity(U) -> U; }
            fn convert(U input) -> U { return input; }
        };
    )");
    if (!require(session.valid(), "the parsed class and member-template fixture must be valid")) {
        for (const core::Error& error : session.diagnostics().errors) {
            std::cerr << error.message() << '\n';
        }
        return 1;
    }

    const CinnabarAST& ast = session.ast();
    const Expr::ID root = session.class_declaration();
    const auto pools_before = pool_sizes(ast);
    const std::vector<Expr::ID> declarations_before = ast.top_level_declarations;
    const auto graph = inspect_syntax_graph(ast, root);
    if (!require(graph.has_value(), "the read-only schema walk must cover the real parsed template graph")) {
        return 1;
    }
    const auto repeated_graph = inspect_syntax_graph(ast, root);
    if (!require(repeated_graph == graph, "repeated inspection must preserve node IDs, edge order, binders and source spans")) {
        return 1;
    }
    if (!require(pool_sizes(ast) == pools_before && ast.top_level_declarations.size() == declarations_before.size() &&
                     same_syntax_id(ast.top_level_declarations.front(), declarations_before.front()),
                 "inspection must not mutate AST pools or declaration IDs")) {
        return 1;
    }

    const ClassDecl& class_decl = ast.get<ClassDecl>(root);
    if (!require(graph->nodes.size() >= 4 && graph->binders.size() == 2 && graph->type_uses.size() >= 3 && !graph->constraints.empty() &&
                     !graph->references.empty() && !graph->provenance.empty() &&
                     std::any_of(graph->edges.begin(), graph->edges.end(),
                                 [](const SyntaxGraphEdge& edge) { return edge.kind == SyntaxGraphEdgeKind::owned; }),
                 "inspection must retain nested function syntax, constraints, references, provenance, binders and dependent type uses")) {
        return 1;
    }
    if (!require(std::any_of(graph->provenance.begin(), graph->provenance.end(),
                             [](const SyntaxGraphProvenance& provenance) {
                                 return provenance.span.file == frontend::SourceFile::ID{1} && provenance.span.length != 0;
                             }) &&
                     std::any_of(graph->constraints.begin(), graph->constraints.end(),
                                 [](const SyntaxGraphConstraint& constraint) {
                                     return constraint.definition_binders.size() >= 2 && constraint.span.length != 0;
                                 }),
                 "graph nodes and captured definition contexts must keep their original source spans and binder IDs")) {
        return 1;
    }
    const auto class_binding = session.lookup().find(class_decl.symbol);
    const FunctionDecl& method = ast.get<FunctionDecl>(class_decl.member_functions.at(0).function);
    const auto method_binding = session.lookup().find(method.name);
    if (!require(class_binding != nullptr && method_binding != nullptr && class_binding->entity != method_binding->entity &&
                     !same_syntax_id(class_binding->declaration, method_binding->declaration),
                 "the fixture lookup snapshot must distinguish semantic entities from AST occurrences")) {
        return 1;
    }

    FixtureInstanceCache cache;
    const FixtureSpecializationKey first_key{
        &session, method_binding->entity, {encode_builtin(core::BuiltinType::i32), encode_builtin(core::BuiltinType::u08)}};
    const FixtureInstance first = cache.reserve(first_key);
    const FixtureInstance recursive = cache.reserve(first_key);
    cache.complete(first.id);
    const FixtureInstance completed = cache.reserve(first_key);
    const FixtureSpecializationKey nested_environment{
        &session, method_binding->entity, {encode_builtin(core::BuiltinType::i32), encode_builtin(core::BuiltinType::u16)}};
    const FixtureInstance distinct_environment = cache.reserve(nested_environment);
    const FixtureSpecializationKey outer_environment{
        &session, method_binding->entity, {encode_builtin(core::BuiltinType::u08), encode_builtin(core::BuiltinType::u08)}};
    const FixtureInstance distinct_outer_environment = cache.reserve(outer_environment);
    ParsedSession other_session(R"(
        template<typename T>
        class Box { T value; template<typename U> requires concept { fn U::identity(U) -> U; } fn convert(U input) -> U { return input; } };
    )");
    const FixtureSpecializationKey other_owner{
        &other_session, method_binding->entity, {encode_builtin(core::BuiltinType::i32), encode_builtin(core::BuiltinType::u08)}};
    const FixtureInstance other_owner_instance = cache.reserve(other_owner);
    if (!require(first.id == recursive.id && recursive.state == FixtureInstanceState::in_progress && first.id == completed.id &&
                     completed.state == FixtureInstanceState::complete && first.id != distinct_environment.id &&
                     first.id != distinct_outer_environment.id && first.id != other_owner_instance.id && other_session.valid(),
                 "the bounded fixture cache must reuse recursion, separate nested environments and isolate session owners")) {
        return 1;
    }

    return 0;
}
