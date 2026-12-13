#pragma once

#include "declaration_identity.hpp"
#include "intermediate/cinnabar_ast.hpp"

#include <algorithm>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace intermediate {

    enum class ImportMode : unsigned char { direct, reexport };

    enum class OpaqueTypeComposition : unsigned char { identity, pointer, ordinary_reference, temporary_reference };

    // The specification declares these forms, but leaves their body syntax open; this catalog cannot index them yet.
    enum class DeclarationKind : unsigned char { namespace_scope, function, class_type, type_alias, concept_type, variable };

    struct ResolvedFileImport {
        identifier<frontend::SourceFile> importer;
        identifier<frontend::SourceFile> imported;
        core::SourceSpan span;
        ImportMode mode = ImportMode::direct;
        std::optional<frontend::Token::Symbol> enclosing_module;
    };

    struct UnresolvedModuleImport {
        identifier<frontend::SourceFile> importer;
        frontend::Token::Symbol name;
        core::SourceSpan span;
        ImportMode mode = ImportMode::direct;
        std::optional<frontend::Token::Symbol> enclosing_module;
    };
    struct DeclarationKey {
        enum class Kind : unsigned char { identifier, operator_token };

        Kind kind = Kind::identifier;
        frontend::Token::Symbol identifier{};
        frontend::Token::Kind operator_token = frontend::Token::Kind::none;

        static DeclarationKey named(frontend::Token::Symbol name) { return DeclarationKey{Kind::identifier, name, frontend::Token::Kind::none}; }

        static DeclarationKey operated(frontend::Token::Kind token) { return DeclarationKey{Kind::operator_token, {}, token}; }

        bool operator==(const DeclarationKey&) const = default;

        struct Hash {
            usize operator()(const DeclarationKey& key) const noexcept {
                const usize value =
                    key.kind == Kind::identifier ? frontend::Token::Symbol::Hash{}(key.identifier) : static_cast<usize>(key.operator_token);
                return (value << 1) ^ static_cast<usize>(key.kind);
            }
        };
    };

    struct DeclaredTypeUse {
        TypeSyntax type;
        core::SourceSpan span;
        bool requires_definition = false;
    };

    struct SourceDecl {
        using ID = identifier<SourceDecl>;

        ID id;
        DeclarationKind kind = DeclarationKind::function;
        Expr::ID syntax;
        std::optional<Expr::ID> parent_group;
        std::optional<usize> group_element;
        DeclarationKey key;
        core::SourceSpan name_span;
        std::vector<frontend::Token::Symbol> namespace_path;
        bool directly_exported = false;
        std::vector<DeclaredTypeUse> type_uses;
        std::optional<ID> owning_class_occurrence;
        std::optional<MemberAccess> member_access;
    };

    struct OpaqueTypeExposure {
        SourceDecl::ID exposing_declaration;
        SourceDecl::ID class_declaration;
        std::vector<SourceDecl::ID> alias_path;
        std::vector<SourceDecl::ID> exposure_path;
        OpaqueTypeComposition composition = OpaqueTypeComposition::identity;
    };

    inline std::optional<OpaqueTypeComposition> compose_opaque_type(const TypeSyntax& type, OpaqueTypeComposition inner_composition) noexcept {
        if (!type.array_extents.empty() || type.qualifiers.is_slice() || type.intrinsic_type || type.template_parameter ||
            !type.type_arguments.empty() || type.has_template_argument_list) {
            return std::nullopt;
        }
        if (type.pointer_depth != 0) {
            if (type.pointer_depth != 1 || type.reference_kind != ReferenceKind::none || inner_composition != OpaqueTypeComposition::identity) {
                return std::nullopt;
            }
            return OpaqueTypeComposition::pointer;
        }
        if (type.reference_kind == ReferenceKind::ordinary) {
            if (inner_composition != OpaqueTypeComposition::identity) {
                return std::nullopt;
            }
            return OpaqueTypeComposition::ordinary_reference;
        }
        if (type.reference_kind == ReferenceKind::temporary) {
            if (inner_composition != OpaqueTypeComposition::identity) {
                return std::nullopt;
            }
            return OpaqueTypeComposition::temporary_reference;
        }
        if (type.reference_kind != ReferenceKind::none) {
            return std::nullopt;
        }
        return inner_composition;
    }

    struct ClassLookup {
        frontend::Token::Symbol entity;
        std::vector<const SourceDecl*> declarations;
        std::vector<OpaqueTypeExposure> opaque_exposures;
        const SourceDecl* definition = nullptr;

        bool has_visible_declaration() const noexcept { return !declarations.empty(); }
        bool has_opaque_identity() const noexcept { return !opaque_exposures.empty(); }
        static bool exposure_matches(const OpaqueTypeExposure& exposure, const TypeSyntax& type) noexcept {
            const auto composition = compose_opaque_type(type, OpaqueTypeComposition::identity);
            return composition && *composition == exposure.composition;
        }
        bool exposes_opaque_type(const TypeSyntax& type) const noexcept {
            return std::any_of(opaque_exposures.begin(), opaque_exposures.end(),
                               [&](const OpaqueTypeExposure& exposure) { return exposure_matches(exposure, type); });
        }
    };

    class DeclarationCatalog {
      public:
        explicit DeclarationCatalog(const CinnabarAST& ast);
        DeclarationCatalog() = default;

        std::span<const SourceDecl> occurrences() const noexcept { return _entries; }

        const SourceDecl* find(SourceDecl::ID id) const noexcept {
            if (!id || id.index() >= _entries.size()) {
                return nullptr;
            }
            return &_entries[id.index()];
        }

        std::optional<SourceDecl::ID> source_id(Expr::ID syntax) const {
            const auto found = _occurrence_by_syntax.find(key(syntax));
            return found == _occurrence_by_syntax.end() ? std::nullopt : std::optional<SourceDecl::ID>(found->second);
        }

        std::optional<SourceDecl::ID> source_id(FunctionDecl::ID declaration) const {
            const auto found = _occurrence_by_function.find(declaration);
            return found == _occurrence_by_function.end() ? std::nullopt : std::optional<SourceDecl::ID>(found->second);
        }

        std::span<const SourceDecl::ID> named(DeclarationKey name) const noexcept {
            const auto found = _occurrences_by_name.find(name);
            return found == _occurrences_by_name.end() ? std::span<const SourceDecl::ID>{} : std::span<const SourceDecl::ID>(found->second);
        }

      private:
        class Builder;
        friend class Builder;

        struct SyntaxKey {
            Expr::Kind kind;
            Expr::Index index;
            bool operator==(const SyntaxKey&) const = default;
        };

        struct SyntaxKeyHash {
            usize operator()(const SyntaxKey& value) const noexcept {
                return (Expr::Kind::Hash{}(value.kind) << 1) ^ Expr::Index::Hash{}(value.index);
            }
        };

        struct PendingOccurrence {
            Expr::ID syntax;
            DeclarationKind kind;
            std::optional<Expr::ID> parent_group;
            std::optional<usize> group_element;
            DeclarationKey key;
            core::SourceSpan name_span;
            std::vector<frontend::Token::Symbol> namespace_path;
            bool directly_exported;
            std::optional<FunctionDecl::ID> function_id;
            std::vector<DeclaredTypeUse> type_uses;
            std::optional<Expr::ID> owning_class_syntax;
            std::optional<MemberAccess> member_access;
        };

        static SyntaxKey key(Expr::ID syntax);
        static usize file_order(identifier<frontend::SourceFile> file);
        static void append_type_use(const TypeSyntax& type, core::SourceSpan span, bool requires_definition, std::vector<DeclaredTypeUse>& result);
        static bool pending_before(const PendingOccurrence& left, const PendingOccurrence& right);

        std::vector<SourceDecl> _entries;
        std::unordered_map<SyntaxKey, SourceDecl::ID, SyntaxKeyHash> _occurrence_by_syntax;
        std::unordered_map<FunctionDecl::ID, SourceDecl::ID, FunctionDecl::ID::Hash> _occurrence_by_function;
        std::unordered_map<DeclarationKey, std::vector<SourceDecl::ID>, DeclarationKey::Hash> _occurrences_by_name;
    };

    struct NamespaceScopeNode {
        using ID = identifier<NamespaceScopeNode>;

        ID id;
        std::optional<ID> parent;
        frontend::Token::Symbol component{};
        std::vector<SourceDecl::ID> declarations;
    };

    class DeclarationScopeIndex {
      public:
        using NamespaceScopeId = NamespaceScopeNode::ID;

        DeclarationScopeIndex();
        DeclarationScopeIndex(const CinnabarAST& ast, const DeclarationCatalog& catalog);

        NamespaceScopeId global_scope() const noexcept { return NamespaceScopeId{1}; }
        std::span<const NamespaceScopeNode> namespace_scopes() const noexcept { return _namespace_scopes; }
        const NamespaceScopeNode* find_scope(NamespaceScopeId id) const noexcept;
        std::optional<NamespaceScopeId> scope_for(SourceDecl::ID declaration) const noexcept;
        std::optional<NamespaceScopeId> declared_scope(SourceDecl::ID namespace_declaration) const noexcept;
        std::optional<NamespaceScopeId> find_scope(std::span<const frontend::Token::Symbol> qualified_path) const noexcept;
        std::span<const SourceDecl::ID> namespace_candidates(NamespaceScopeId scope, DeclarationKind kind, DeclarationKey key) const noexcept;
        std::span<const SourceDecl::ID> member_candidates(SourceDecl::ID owner_occurrence, DeclarationKey key) const noexcept;

      private:
        struct ScopeChildKey {
            NamespaceScopeId parent;
            frontend::Token::Symbol component;
            bool operator==(const ScopeChildKey&) const = default;
        };

        struct ScopeChildKeyHash {
            usize operator()(const ScopeChildKey& key) const noexcept;
        };

        struct NamespaceCandidateKey {
            NamespaceScopeId scope;
            DeclarationKind kind;
            DeclarationKey name;
            bool operator==(const NamespaceCandidateKey&) const = default;
        };

        struct NamespaceCandidateKeyHash {
            usize operator()(const NamespaceCandidateKey& key) const noexcept;
        };

        struct MemberCandidateKey {
            SourceDecl::ID owner_occurrence;
            DeclarationKey name;
            bool operator==(const MemberCandidateKey&) const = default;
        };

        struct MemberCandidateKeyHash {
            usize operator()(const MemberCandidateKey& key) const noexcept;
        };

        NamespaceScopeId ensure_path(std::span<const frontend::Token::Symbol> path);
        std::vector<NamespaceScopeNode> _namespace_scopes;
        std::unordered_map<ScopeChildKey, NamespaceScopeId, ScopeChildKeyHash> _scope_by_parent_and_component;
        std::vector<std::optional<NamespaceScopeId>> _scope_by_declaration;
        std::vector<std::optional<NamespaceScopeId>> _declared_scope_by_occurrence;
        std::unordered_map<NamespaceCandidateKey, std::vector<SourceDecl::ID>, NamespaceCandidateKeyHash> _namespace_candidates;
        std::unordered_map<MemberCandidateKey, std::vector<SourceDecl::ID>, MemberCandidateKeyHash> _member_candidates;
    };

    enum class ClassEntityRelation : unsigned char { proven, pending, conflicting };

    struct ClassEntityRecord {
        ClassEntity::ID id;
        DeclarationScopeIndex::NamespaceScopeId scope;
        DeclarationKey key;
        std::vector<SourceDecl::ID> occurrences;
    };

    class ClassEntityIndex {
      public:
        ClassEntityIndex() = default;
        ClassEntityIndex(const CinnabarAST& ast, const DeclarationCatalog& catalog, const DeclarationScopeIndex& scopes);

        std::optional<ClassEntity::ID> entity_for(SourceDecl::ID occurrence) const noexcept;
        ClassEntityRelation relation_for(SourceDecl::ID occurrence) const noexcept;
        const ClassEntityRecord* find(ClassEntity::ID id) const noexcept;

      private:
        std::vector<ClassEntityRecord> _entities;
        std::vector<std::optional<ClassEntity::ID>> _entity_by_occurrence;
        std::vector<ClassEntityRelation> _relation_by_occurrence;
    };

    class DeclarationVisibilityIndex {
      public:
        using ExportSet = std::unordered_set<SourceDecl::ID, SourceDecl::ID::Hash>;
        using FileExports = std::unordered_map<usize, ExportSet>;
        using ModuleExports = std::unordered_map<frontend::Token::Symbol, ExportSet, frontend::Token::Symbol::Hash>;

        DeclarationVisibilityIndex() = default;
        DeclarationVisibilityIndex(const CinnabarAST& ast, DeclarationCatalog declarations, std::vector<ResolvedFileImport> file_imports,
                                   std::vector<UnresolvedModuleImport> module_imports, FileExports exported_by_file, ModuleExports exported_by_module)
            : _catalog(std::move(declarations)), _scopes(ast, _catalog), _class_entities(ast, _catalog, _scopes),
              _file_imports(std::move(file_imports)), _module_imports(std::move(module_imports)), _file_exports(std::move(exported_by_file)),
              _module_exports(std::move(exported_by_module)) {
            build_opaque_exposures(ast);
        }

        std::optional<SourceDecl::ID> source_id(FunctionDecl::ID declaration) const { return _catalog.source_id(declaration); }
        const DeclarationCatalog& declarations() const noexcept { return _catalog; }
        const DeclarationScopeIndex& scopes() const noexcept { return _scopes; }
        const ClassEntityIndex& class_entities() const noexcept { return _class_entities; }
        const std::vector<ResolvedFileImport>& file_imports() const noexcept { return _file_imports; }
        const std::vector<UnresolvedModuleImport>& module_imports() const noexcept { return _module_imports; }

        bool visible(SourceDecl::ID declaration, LookupPoint point) const {
            if (!point.file) {
                return true;
            }
            const SourceDecl* occurrence = _catalog.find(declaration);
            if (occurrence == nullptr) {
                return false;
            }
            if (occurrence->name_span.file == point.file) {
                return true;
            }
            for (const ResolvedFileImport& import : _file_imports) {
                if (import.importer != point.file || import.enclosing_module || import.span.offset > point.offset) {
                    continue;
                }
                const auto exported = _file_exports.find(import.imported.index());
                if (exported != _file_exports.end() && exported->second.contains(declaration)) {
                    return true;
                }
            }
            for (const UnresolvedModuleImport& import : _module_imports) {
                if (import.importer != point.file || import.enclosing_module || import.span.offset > point.offset) {
                    continue;
                }
                const auto exported = _module_exports.find(import.name);
                if (exported != _module_exports.end() && exported->second.contains(declaration)) {
                    return true;
                }
            }
            return false;
        }

        std::vector<const SourceDecl*> visible_candidates(DeclarationKey key, std::optional<DeclarationKind> kind, LookupPoint point) const {
            std::vector<const SourceDecl*> result;
            for (const SourceDecl::ID id : _catalog.named(key)) {
                const SourceDecl* candidate = _catalog.find(id);
                if (candidate == nullptr || (kind && candidate->kind != *kind) || !visible(id, point)) {
                    continue;
                }
                result.push_back(candidate);
            }
            return result;
        }

        std::vector<const SourceDecl*> visible_candidates(DeclarationKey key, LookupPoint point) const {
            return visible_candidates(key, std::nullopt, point);
        }
        ClassLookup class_lookup(const CinnabarAST& ast, frontend::Token::Symbol entity, LookupPoint point,
                                 std::optional<SourceDecl::ID> excluded_exposure = std::nullopt) const {
            ClassLookup result;
            result.entity = entity;
            result.declarations = visible_candidates(DeclarationKey::named(entity), DeclarationKind::class_type, point);
            const auto definition = std::find_if(result.declarations.begin(), result.declarations.end(), [&](const SourceDecl* declaration) {
                return ast.is<ClassDecl>(declaration->syntax) && ast.get<ClassDecl>(declaration->syntax).is_definition;
            });
            if (definition != result.declarations.end()) {
                result.definition = *definition;
            }
            const auto exposures = _opaque_exposures.find(entity);
            if (exposures != _opaque_exposures.end()) {
                for (const OpaqueTypeExposure& exposure : exposures->second) {
                    if (excluded_exposure && exposure.exposing_declaration == *excluded_exposure) {
                        continue;
                    }
                    if (!visible(exposure.exposing_declaration, point)) {
                        continue;
                    }
                    result.opaque_exposures.push_back(exposure);
                }
            }
            return result;
        }

        bool any_visible(std::span<const SourceDecl::ID> declarations, LookupPoint point) const {
            return std::any_of(declarations.begin(), declarations.end(), [&](SourceDecl::ID declaration) { return visible(declaration, point); });
        }

      private:
        struct ResolvedOpaqueType {
            SourceDecl::ID class_declaration;
            std::vector<SourceDecl::ID> alias_path;
            std::vector<SourceDecl::ID> exposure_path;
            OpaqueTypeComposition composition;
        };

        using ActiveAliases = std::unordered_set<SourceDecl::ID, SourceDecl::ID::Hash>;

        // Alias resolution returns owned provenance paths, so each recursive branch carries its own path value.
        std::optional<ResolvedOpaqueType> resolve_opaque_type(const CinnabarAST& ast, const TypeSyntax& type, LookupPoint point,
                                                              SourceDecl::ID validating_declaration, std::vector<SourceDecl::ID> alias_path,
                                                              OpaqueTypeComposition inner_composition, ActiveAliases& active_aliases) const {
            const auto composition = compose_opaque_type(type, inner_composition);
            if (!composition || !type.symbol || type.builtin != core::BuiltinType::none) {
                return std::nullopt;
            }

            const DeclarationKey key = DeclarationKey::named(type.symbol);
            const std::span<const SourceDecl::ID> named = _catalog.named(key);
            const bool is_class_entity = std::any_of(named.begin(), named.end(), [&](SourceDecl::ID id) {
                const SourceDecl* occurrence = _catalog.find(id);
                return occurrence != nullptr && occurrence->kind == DeclarationKind::class_type;
            });
            if (is_class_entity) {
                if (!type.type_arguments.empty() || type.has_template_argument_list) {
                    return std::nullopt;
                }
                const auto visible_classes = visible_candidates(key, DeclarationKind::class_type, point);
                if (!visible_classes.empty()) {
                    const SourceDecl& class_occurrence = *visible_classes.front();
                    const ClassDecl& declaration = ast.get<ClassDecl>(class_occurrence.syntax);
                    if (!declaration.template_parameters.empty() || declaration.specialization_origin) {
                        return std::nullopt;
                    }
                    return ResolvedOpaqueType{class_occurrence.id, std::move(alias_path), {}, *composition};
                }

                const ClassLookup prior = class_lookup(ast, type.symbol, point, validating_declaration);
                for (const OpaqueTypeExposure& exposure : prior.opaque_exposures) {
                    if (!ClassLookup::exposure_matches(exposure, type)) {
                        continue;
                    }
                    if (std::find(exposure.exposure_path.begin(), exposure.exposure_path.end(), validating_declaration) !=
                        exposure.exposure_path.end()) {
                        continue;
                    }
                    std::vector<SourceDecl::ID> resolved_alias_path = std::move(alias_path);
                    resolved_alias_path.insert(resolved_alias_path.end(), exposure.alias_path.begin(), exposure.alias_path.end());
                    std::vector<SourceDecl::ID> exposure_path{exposure.exposing_declaration};
                    exposure_path.insert(exposure_path.end(), exposure.exposure_path.begin(), exposure.exposure_path.end());
                    return ResolvedOpaqueType{exposure.class_declaration, std::move(resolved_alias_path), std::move(exposure_path), *composition};
                }
                return std::nullopt;
            }

            const auto aliases = visible_candidates(key, DeclarationKind::type_alias, point);
            if (aliases.size() != 1 || !type.type_arguments.empty() || type.has_template_argument_list) {
                return std::nullopt;
            }
            const SourceDecl& alias_occurrence = *aliases.front();
            if (!active_aliases.insert(alias_occurrence.id).second) {
                return std::nullopt;
            }
            const TypeAliasDecl& alias = ast.get<TypeAliasDecl>(alias_occurrence.syntax);
            if (!alias.template_parameters.empty()) {
                active_aliases.erase(alias_occurrence.id);
                return std::nullopt;
            }
            alias_path.push_back(alias_occurrence.id);
            const LookupPoint alias_point{alias.name_span.file, alias.name_span.offset};
            auto resolved =
                resolve_opaque_type(ast, alias.target, alias_point, alias_occurrence.id, std::move(alias_path), *composition, active_aliases);
            active_aliases.erase(alias_occurrence.id);
            return resolved;
        }

        bool is_opaque_composition(OpaqueTypeComposition composition) const { return composition != OpaqueTypeComposition::identity; }

        void add_opaque_exposure(SourceDecl::ID declaration, const ResolvedOpaqueType& resolved) {
            const SourceDecl* class_declaration = _catalog.find(resolved.class_declaration);
            if (class_declaration == nullptr || class_declaration->kind != DeclarationKind::class_type) {
                return;
            }
            OpaqueTypeExposure exposure{declaration, resolved.class_declaration, resolved.alias_path, resolved.exposure_path, resolved.composition};
            auto& exposures = _opaque_exposures[class_declaration->key.identifier];
            const bool exists = std::any_of(exposures.begin(), exposures.end(), [&](const OpaqueTypeExposure& current) {
                return current.exposing_declaration == exposure.exposing_declaration && current.class_declaration == exposure.class_declaration &&
                       current.alias_path == exposure.alias_path && current.exposure_path == exposure.exposure_path &&
                       current.composition == exposure.composition;
            });
            if (!exists) {
                exposures.push_back(std::move(exposure));
            }
        }

        void build_opaque_exposures(const CinnabarAST& ast) {
            bool changed = true;
            usize pass = 0;
            const usize top_level_declaration_count =
                static_cast<usize>(std::count_if(_catalog.occurrences().begin(), _catalog.occurrences().end(), [](const SourceDecl& occurrence) {
                    return occurrence.kind != DeclarationKind::namespace_scope && !occurrence.owning_class_occurrence;
                }));
            const usize max_passes = top_level_declaration_count + 1;
            while (changed && pass++ < max_passes) {
                changed = false;
                for (const SourceDecl& occurrence : _catalog.occurrences()) {
                    for (const DeclaredTypeUse& type_use : occurrence.type_uses) {
                        ActiveAliases active_aliases;
                        const LookupPoint point{type_use.span.file, type_use.span.offset};
                        auto resolved =
                            resolve_opaque_type(ast, type_use.type, point, occurrence.id, {}, OpaqueTypeComposition::identity, active_aliases);
                        if (!resolved || !is_opaque_composition(resolved->composition)) {
                            continue;
                        }
                        const SourceDecl* class_declaration = _catalog.find(resolved->class_declaration);
                        if (class_declaration == nullptr || class_declaration->kind != DeclarationKind::class_type) {
                            continue;
                        }
                        auto& exposures = _opaque_exposures[class_declaration->key.identifier];
                        const usize before = exposures.size();
                        add_opaque_exposure(occurrence.id, *resolved);
                        changed = changed || before != exposures.size();
                    }
                }
            }
        }
        DeclarationCatalog _catalog;
        DeclarationScopeIndex _scopes;
        ClassEntityIndex _class_entities;
        std::vector<ResolvedFileImport> _file_imports;
        std::vector<UnresolvedModuleImport> _module_imports;
        FileExports _file_exports;
        ModuleExports _module_exports;
        std::unordered_map<frontend::Token::Symbol, std::vector<OpaqueTypeExposure>, frontend::Token::Symbol::Hash> _opaque_exposures;
    };

} // namespace intermediate
