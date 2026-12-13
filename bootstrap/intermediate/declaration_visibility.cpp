#include "intermediate/declaration_visibility.hpp"

#include "intermediate/expr/class.hpp"
#include "intermediate/expr/concept.hpp"
#include "intermediate/expr/function.hpp"
#include "intermediate/expr/namespace.hpp"
#include "intermediate/expr/type_alias.hpp"
#include "intermediate/expr/variable.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace intermediate {

    DeclarationCatalog::SyntaxKey DeclarationCatalog::key(Expr::ID syntax) { return SyntaxKey{syntax.kind, syntax.index}; }

    usize DeclarationCatalog::file_order(identifier<frontend::SourceFile> file) { return file ? file.index() : 0; }

    void DeclarationCatalog::append_type_use(const TypeSyntax& type, core::SourceSpan span, bool requires_definition,
                                             std::vector<DeclaredTypeUse>& result) {
        result.push_back(DeclaredTypeUse{type, type.name_span.length != 0 ? type.name_span : (type.span.length != 0 ? type.span : span),
                                         requires_definition});
    }

    bool DeclarationCatalog::pending_before(const PendingOccurrence& left, const PendingOccurrence& right) {
        if (file_order(left.name_span.file) != file_order(right.name_span.file)) {
            return file_order(left.name_span.file) < file_order(right.name_span.file);
        }
        if (left.name_span.offset != right.name_span.offset) {
            return left.name_span.offset < right.name_span.offset;
        }
        if (left.kind != right.kind) {
            return static_cast<unsigned char>(left.kind) < static_cast<unsigned char>(right.kind);
        }
        if (left.syntax.kind != right.syntax.kind) {
            return left.syntax.kind.index() < right.syntax.kind.index();
        }
        if (left.syntax.index != right.syntax.index) {
            return left.syntax.index.index() < right.syntax.index.index();
        }
        return left.group_element.value_or(0) < right.group_element.value_or(0);
    }

    class DeclarationCatalog::Builder {
      public:
        Builder(DeclarationCatalog& catalog, const CinnabarAST& ast) : _catalog(catalog), _ast(ast) {}

        void build() {
            collect_scope_paths();
            collect_source_occurrences();
            assign_occurrence_ids();
            connect_member_owners();
        }

      private:
        struct SyntaxIdentity {
            Expr::Kind kind;
            Expr::Index index;
            bool operator==(const SyntaxIdentity&) const = default;
        };

        struct SyntaxIdentityHash {
            usize operator()(const SyntaxIdentity& value) const noexcept {
                return (Expr::Kind::Hash{}(value.kind) << 1) ^ Expr::Index::Hash{}(value.index);
            }
        };

        static SyntaxIdentity syntax_identity(Expr::ID syntax) { return SyntaxIdentity{syntax.kind, syntax.index}; }

        void record_scope_path(Expr::ID declaration, std::vector<frontend::Token::Symbol> namespace_path) {
            const SyntaxIdentity identity = syntax_identity(declaration);
            if (!_scoped_syntax.insert(identity).second) {
                return;
            }

            if (_ast.is<NamespaceDecl>(declaration)) {
                const NamespaceDecl& name_space = _ast.get<NamespaceDecl>(declaration);
                namespace_path = name_space.qualified_path;
                if (!namespace_path.empty()) {
                    namespace_path.pop_back();
                }
            }
            _scope_paths.emplace(DeclarationCatalog::key(declaration), namespace_path);

            if (_ast.is<NamespaceDecl>(declaration)) {
                const NamespaceDecl& name_space = _ast.get<NamespaceDecl>(declaration);
                for (const Expr::ID child : name_space.declarations) {
                    record_scope_path(child, name_space.qualified_path);
                }
            } else if (_ast.is<ExportDecl>(declaration)) {
                record_scope_path(_ast.get<ExportDecl>(declaration).declaration, std::move(namespace_path));
            } else if (_ast.is<VariableDeclGroup>(declaration)) {
                const auto& declarations = _ast.get<VariableDeclGroup>(declaration).declarations;
                for (const Expr::ID member : declarations) {
                    record_scope_path(member, namespace_path);
                }
            }
        }

        void collect_scope_paths() {
            for (const Expr::ID declaration : _ast.top_level_declarations) {
                if (_ast.is<NamespaceDecl>(declaration)) {
                    record_scope_path(declaration, {});
                }
            }
            for (const Expr::ID declaration : _ast.top_level_declarations) {
                if (!_ast.is<NamespaceDecl>(declaration)) {
                    record_scope_path(declaration, {});
                }
            }
        }

        void append_occurrence(Expr::ID syntax, DeclarationKind kind, DeclarationKey name, core::SourceSpan name_span, bool directly_exported,
                               std::optional<FunctionDecl::ID> function_id = std::nullopt, std::optional<Expr::ID> parent_group = std::nullopt,
                               std::optional<usize> group_element = std::nullopt, std::optional<Expr::ID> owning_class_syntax = std::nullopt,
                               std::optional<MemberAccess> member_access = std::nullopt) {
            const DeclarationCatalog::SyntaxKey syntax_key = DeclarationCatalog::key(syntax);
            if (const auto found = _pending_by_syntax.find(syntax_key); found != _pending_by_syntax.end()) {
                _pending[found->second].directly_exported = _pending[found->second].directly_exported || directly_exported;
                return;
            }

            const Expr::ID scope_syntax = owning_class_syntax.value_or(syntax);
            const auto scope = _scope_paths.find(DeclarationCatalog::key(scope_syntax));
            const std::vector<frontend::Token::Symbol> namespace_path =
                scope == _scope_paths.end() ? std::vector<frontend::Token::Symbol>{} : scope->second;
            std::vector<DeclaredTypeUse> type_uses;
            if (_ast.is<FunctionDecl>(syntax) && !owning_class_syntax) {
                collect_function_type_uses(_ast.get<FunctionDecl>(syntax), type_uses);
            } else if (_ast.is<ClassDecl>(syntax)) {
                collect_class_type_uses(_ast.get<ClassDecl>(syntax), type_uses);
            } else if (_ast.is<TypeAliasDecl>(syntax)) {
                collect_alias_type_uses(_ast.get<TypeAliasDecl>(syntax), type_uses);
            } else if (_ast.is<VariableDecl>(syntax)) {
                collect_variable_type_uses(_ast.get<VariableDecl>(syntax), type_uses);
            } else if (_ast.is<ConceptDecl>(syntax)) {
                collect_concept_type_uses(_ast.get<ConceptDecl>(syntax), type_uses);
            }

            _pending_by_syntax.emplace(syntax_key, _pending.size());
            _pending.push_back(DeclarationCatalog::PendingOccurrence{syntax, kind, parent_group, group_element, name, name_span, namespace_path,
                                                                     directly_exported, function_id, std::move(type_uses), owning_class_syntax,
                                                                     member_access});
        }

        void collect_function_type_uses(const FunctionDecl& declaration, std::vector<DeclaredTypeUse>& type_uses) const {
            if (declaration.type_associated_owner) {
                DeclarationCatalog::append_type_use(*declaration.type_associated_owner, declaration.name_span, false, type_uses);
            }
            DeclarationCatalog::append_type_use(declaration.return_type, declaration.name_span, false, type_uses);
            for (const TypeSyntax& alternative : declaration.return_alternatives) {
                DeclarationCatalog::append_type_use(alternative, declaration.name_span, false, type_uses);
            }
            for (const FunctionParameter& parameter : declaration.parameters) {
                DeclarationCatalog::append_type_use(parameter.type, parameter.span, false, type_uses);
            }
            for (const TemplateParameterDecl& parameter : declaration.template_parameters) {
                if (parameter.default_type) {
                    DeclarationCatalog::append_type_use(*parameter.default_type, parameter.span, false, type_uses);
                }
            }
        }

        void collect_class_type_uses(const ClassDecl& declaration, std::vector<DeclaredTypeUse>& type_uses) const {
            for (const TemplateParameterDecl& parameter : declaration.template_parameters) {
                if (parameter.default_type) {
                    DeclarationCatalog::append_type_use(*parameter.default_type, parameter.span, false, type_uses);
                }
            }
            for (const BaseClassDecl& base : declaration.base_classes) {
                DeclarationCatalog::append_type_use(base.type, base.span, true, type_uses);
            }
            for (const DataMemberDecl& member : declaration.data_members) {
                const bool requires_definition =
                    !member.is_static && member.type.pointer_depth == 0 && member.type.reference_kind == ReferenceKind::none;
                DeclarationCatalog::append_type_use(member.type, member.span, requires_definition, type_uses);
            }
            for (const MemberFunctionDecl& method : declaration.member_functions) {
                collect_function_type_uses(_ast.get<FunctionDecl>(method.function), type_uses);
            }
        }

        void collect_alias_type_uses(const TypeAliasDecl& declaration, std::vector<DeclaredTypeUse>& type_uses) const {
            DeclarationCatalog::append_type_use(declaration.target, declaration.name_span, false, type_uses);
            for (const TemplateParameterDecl& parameter : declaration.template_parameters) {
                if (parameter.default_type) {
                    DeclarationCatalog::append_type_use(*parameter.default_type, parameter.span, false, type_uses);
                }
            }
        }

        void collect_variable_type_uses(const VariableDecl& declaration, std::vector<DeclaredTypeUse>& type_uses) const {
            const bool requires_definition = declaration.type.pointer_depth == 0 && declaration.type.reference_kind == ReferenceKind::none;
            DeclarationCatalog::append_type_use(declaration.type, declaration.name_span, requires_definition, type_uses);
        }

        void collect_concept_type_uses(const ConceptDecl& declaration, std::vector<DeclaredTypeUse>& type_uses) const {
            for (const TemplateParameterDecl& parameter : declaration.template_parameters) {
                if (parameter.default_type) {
                    DeclarationCatalog::append_type_use(*parameter.default_type, parameter.span, false, type_uses);
                }
            }
            for (const OperationRequirement& requirement : declaration.requirements) {
                if (requirement.member_owner) {
                    DeclarationCatalog::append_type_use(*requirement.member_owner, requirement.span, false, type_uses);
                }
                for (const TypeSyntax& parameter_type : requirement.parameter_types) {
                    DeclarationCatalog::append_type_use(parameter_type, requirement.span, false, type_uses);
                }
                if (requirement.return_type) {
                    DeclarationCatalog::append_type_use(*requirement.return_type, requirement.span, false, type_uses);
                }
            }
        }

        void append_class_members(Expr::ID class_syntax, const ClassDecl& declaration) {
            for (const MemberFunctionDecl& member : declaration.member_functions) {
                const FunctionDecl& function = _ast.get<FunctionDecl>(member.function);
                const FunctionDecl::ID function_id{static_cast<u32>(member.function.index.index() + 1)};
                const DeclarationKey key =
                    function.operator_token() ? DeclarationKey::operated(*function.operator_token()) : DeclarationKey::named(function.name);
                append_occurrence(member.function, DeclarationKind::function, key, function.name_span, false, function_id, std::nullopt, std::nullopt,
                                  class_syntax, member.access);
            }
        }

        void collect_declaration(Expr::ID syntax, bool directly_exported, std::optional<Expr::ID> parent_group = std::nullopt,
                                 std::optional<usize> group_element = std::nullopt) {
            if (_ast.is<ExportDecl>(syntax)) {
                collect_declaration(_ast.get<ExportDecl>(syntax).declaration, true);
            } else if (_ast.is<NamespaceDecl>(syntax)) {
                const NamespaceDecl& declaration = _ast.get<NamespaceDecl>(syntax);
                append_occurrence(syntax, DeclarationKind::namespace_scope, DeclarationKey::named(declaration.name), declaration.name_span, false);
                for (const Expr::ID child : declaration.declarations) {
                    collect_declaration(child, false);
                }
            } else if (_ast.is<VariableDeclGroup>(syntax)) {
                const auto& declarations = _ast.get<VariableDeclGroup>(syntax).declarations;
                for (usize index = 0; index < declarations.size(); ++index) {
                    collect_declaration(declarations[index], directly_exported, syntax, index);
                }
            } else if (_ast.is<FunctionDecl>(syntax)) {
                const FunctionDecl& declaration = _ast.get<FunctionDecl>(syntax);
                if (declaration.owner_class) {
                    return;
                }
                const FunctionDecl::ID id{static_cast<u32>(syntax.index.index() + 1)};
                const DeclarationKey key =
                    declaration.operator_token() ? DeclarationKey::operated(*declaration.operator_token()) : DeclarationKey::named(declaration.name);
                append_occurrence(syntax, DeclarationKind::function, key, declaration.name_span, directly_exported || declaration.is_exported, id,
                                  parent_group, group_element);
            } else if (_ast.is<ClassDecl>(syntax)) {
                const ClassDecl& declaration = _ast.get<ClassDecl>(syntax);
                append_occurrence(syntax, DeclarationKind::class_type, DeclarationKey::named(declaration.symbol), declaration.name_span,
                                  directly_exported || declaration.is_exported);
                append_class_members(syntax, declaration);
            } else if (_ast.is<TypeAliasDecl>(syntax)) {
                const TypeAliasDecl& declaration = _ast.get<TypeAliasDecl>(syntax);
                append_occurrence(syntax, DeclarationKind::type_alias, DeclarationKey::named(declaration.symbol), declaration.name_span,
                                  directly_exported);
            } else if (_ast.is<ConceptDecl>(syntax)) {
                const ConceptDecl& declaration = _ast.get<ConceptDecl>(syntax);
                append_occurrence(syntax, DeclarationKind::concept_type, DeclarationKey::named(declaration.name), declaration.name_span,
                                  directly_exported);
            } else if (_ast.is<VariableDecl>(syntax)) {
                const VariableDecl& declaration = _ast.get<VariableDecl>(syntax);
                append_occurrence(syntax, DeclarationKind::variable, DeclarationKey::named(declaration.name), declaration.name_span,
                                  directly_exported, std::nullopt, parent_group, group_element);
            }
        }

        void collect_source_occurrences() {
            for (const Expr::ID declaration : _ast.top_level_declarations) {
                collect_declaration(declaration, false);
            }
        }

        void assign_occurrence_ids() {
            std::sort(_pending.begin(), _pending.end(), DeclarationCatalog::pending_before);
            _catalog._entries.reserve(_pending.size());
            for (const DeclarationCatalog::PendingOccurrence& source : _pending) {
                if (_catalog._entries.size() >= std::numeric_limits<u32>::max()) {
                    throw std::overflow_error("Source declaration catalog exhausted");
                }
                const SourceDecl::ID id{static_cast<u32>(_catalog._entries.size() + 1)};
                _catalog._entries.push_back(SourceDecl{id, source.kind, source.syntax, source.parent_group, source.group_element, source.key,
                                                       source.name_span, source.namespace_path, source.directly_exported, source.type_uses,
                                                       std::nullopt, source.member_access});
                _catalog._occurrence_by_syntax.emplace(DeclarationCatalog::key(source.syntax), id);
                if (source.kind != DeclarationKind::namespace_scope && !source.owning_class_syntax) {
                    _catalog._occurrences_by_name[source.key].push_back(id);
                }
                if (source.function_id) {
                    _catalog._occurrence_by_function.emplace(*source.function_id, id);
                }
            }
        }

        void connect_member_owners() {
            for (usize index = 0; index < _pending.size(); ++index) {
                const std::optional<Expr::ID> owner_syntax = _pending[index].owning_class_syntax;
                if (!owner_syntax) {
                    continue;
                }
                const auto owner = _catalog._occurrence_by_syntax.find(DeclarationCatalog::key(*owner_syntax));
                if (owner == _catalog._occurrence_by_syntax.end()) {
                    throw std::logic_error("Member function source occurrence has no owning class occurrence");
                }
                _catalog._entries[index].owning_class_occurrence = owner->second;
            }
        }

        DeclarationCatalog& _catalog;
        const CinnabarAST& _ast;
        std::unordered_map<DeclarationCatalog::SyntaxKey, std::vector<frontend::Token::Symbol>, DeclarationCatalog::SyntaxKeyHash> _scope_paths;
        std::unordered_set<SyntaxIdentity, SyntaxIdentityHash> _scoped_syntax;
        std::vector<DeclarationCatalog::PendingOccurrence> _pending;
        std::unordered_map<DeclarationCatalog::SyntaxKey, usize, DeclarationCatalog::SyntaxKeyHash> _pending_by_syntax;
    };

    DeclarationCatalog::DeclarationCatalog(const CinnabarAST& ast) {
        Builder builder{*this, ast};
        builder.build();
    }

    DeclarationScopeIndex::DeclarationScopeIndex() { _namespace_scopes.push_back(NamespaceScopeNode{NamespaceScopeId{1}, std::nullopt, {}, {}}); }

    usize DeclarationScopeIndex::ScopeChildKeyHash::operator()(const ScopeChildKey& key) const noexcept {
        usize value = NamespaceScopeId::Hash{}(key.parent);
        value ^= frontend::Token::Symbol::Hash{}(key.component) + static_cast<usize>(0x9e3779b9) + (value << 6) + (value >> 2);
        return value;
    }

    usize DeclarationScopeIndex::NamespaceCandidateKeyHash::operator()(const NamespaceCandidateKey& key) const noexcept {
        usize value = NamespaceScopeId::Hash{}(key.scope);
        value ^= static_cast<usize>(key.kind) + static_cast<usize>(0x9e3779b9) + (value << 6) + (value >> 2);
        value ^= DeclarationKey::Hash{}(key.name) + static_cast<usize>(0x9e3779b9) + (value << 6) + (value >> 2);
        return value;
    }

    usize DeclarationScopeIndex::MemberCandidateKeyHash::operator()(const MemberCandidateKey& key) const noexcept {
        usize value = SourceDecl::ID::Hash{}(key.owner_occurrence);
        value ^= DeclarationKey::Hash{}(key.name) + static_cast<usize>(0x9e3779b9) + (value << 6) + (value >> 2);
        return value;
    }

    DeclarationScopeIndex::NamespaceScopeId DeclarationScopeIndex::ensure_path(std::span<const frontend::Token::Symbol> path) {
        NamespaceScopeId current{1};
        for (const frontend::Token::Symbol component : path) {
            const ScopeChildKey key{current, component};
            const auto found = _scope_by_parent_and_component.find(key);
            if (found != _scope_by_parent_and_component.end()) {
                current = found->second;
                continue;
            }

            if (_namespace_scopes.size() >= std::numeric_limits<u32>::max()) {
                throw std::overflow_error("Namespace scope index exhausted");
            }
            current = NamespaceScopeId{static_cast<u32>(_namespace_scopes.size() + 1)};
            _namespace_scopes.push_back(NamespaceScopeNode{current, key.parent, component, {}});
            _scope_by_parent_and_component.emplace(key, current);
        }
        return current;
    }

    DeclarationScopeIndex::DeclarationScopeIndex(const CinnabarAST& ast, const DeclarationCatalog& catalog) : DeclarationScopeIndex() {
        _scope_by_declaration.resize(catalog.occurrences().size());
        _declared_scope_by_occurrence.resize(catalog.occurrences().size());

        for (const SourceDecl& occurrence : catalog.occurrences()) {
            if (occurrence.kind != DeclarationKind::namespace_scope) {
                continue;
            }
            const NamespaceDecl& declaration = ast.get<NamespaceDecl>(occurrence.syntax);
            const NamespaceScopeId scope = ensure_path(declaration.qualified_path);
            _declared_scope_by_occurrence[occurrence.id.index()] = scope;
            _namespace_scopes[scope.index()].declarations.push_back(occurrence.id);
        }

        for (const SourceDecl& occurrence : catalog.occurrences()) {
            const NamespaceScopeId scope = ensure_path(occurrence.namespace_path);
            _scope_by_declaration[occurrence.id.index()] = scope;
            if (occurrence.kind == DeclarationKind::namespace_scope) {
                continue;
            }
            if (occurrence.owning_class_occurrence || occurrence.member_access) {
                if (occurrence.owning_class_occurrence) {
                    _member_candidates[MemberCandidateKey{*occurrence.owning_class_occurrence, occurrence.key}].push_back(occurrence.id);
                }
                continue;
            }
            _namespace_candidates[NamespaceCandidateKey{scope, occurrence.kind, occurrence.key}].push_back(occurrence.id);
        }
    }

    ClassEntityIndex::ClassEntityIndex(const CinnabarAST& ast, const DeclarationCatalog& catalog, const DeclarationScopeIndex& scopes)
        : _entity_by_occurrence(catalog.occurrences().size()), _relation_by_occurrence(catalog.occurrences().size(), ClassEntityRelation::pending) {
        struct CandidateKey {
            DeclarationScopeIndex::NamespaceScopeId scope;
            DeclarationKey name;
            bool operator==(const CandidateKey&) const = default;
        };
        struct CandidateKeyHash {
            usize operator()(const CandidateKey& key) const noexcept {
                const usize scope = DeclarationScopeIndex::NamespaceScopeId::Hash{}(key.scope);
                const usize name = DeclarationKey::Hash{}(key.name);
                return (scope << 1) ^ name;
            }
        };

        std::vector<std::vector<SourceDecl::ID>> buckets;
        std::unordered_map<CandidateKey, usize, CandidateKeyHash> bucket_indices;
        for (const SourceDecl& occurrence : catalog.occurrences()) {
            if (occurrence.kind != DeclarationKind::class_type) {
                continue;
            }
            const auto scope = scopes.scope_for(occurrence.id);
            if (!scope) {
                continue;
            }
            const ClassDecl& declaration = ast.get<ClassDecl>(occurrence.syntax);
            if (declaration.specialization_origin) {
                continue;
            }
            const CandidateKey key{*scope, occurrence.key};
            const auto [found, inserted] = bucket_indices.emplace(key, buckets.size());
            if (inserted) {
                buckets.emplace_back();
            }
            buckets[found->second].push_back(occurrence.id);
        }

        for (const std::vector<SourceDecl::ID>& bucket : buckets) {
            ClassEntityRelation relation = ClassEntityRelation::proven;
            const ClassDecl& first = ast.get<ClassDecl>(catalog.find(bucket.front())->syntax);
            usize definitions = first.is_definition ? 1 : 0;
            for (usize index = 1; index < bucket.size(); ++index) {
                const SourceDecl* occurrence = catalog.find(bucket[index]);
                if (occurrence == nullptr) {
                    relation = ClassEntityRelation::pending;
                    break;
                }
                const ClassDecl& declaration = ast.get<ClassDecl>(occurrence->syntax);
                definitions += declaration.is_definition ? 1 : 0;
                if (declaration.specialization_origin || declaration.template_parameters.size() != first.template_parameters.size()) {
                    relation = ClassEntityRelation::conflicting;
                    break;
                }
                for (usize parameter = 0; parameter < first.template_parameters.size(); ++parameter) {
                    if (declaration.template_parameters[parameter].is_pack != first.template_parameters[parameter].is_pack) {
                        relation = ClassEntityRelation::conflicting;
                        break;
                    }
                    // Defaults do not establish template identity. Their compatibility is checked by
                    // semantic analysis; until that check is available here, don't merge this bucket.
                    if (declaration.template_parameters[parameter].default_type || first.template_parameters[parameter].default_type) {
                        relation = ClassEntityRelation::pending;
                    }
                }
                if (relation != ClassEntityRelation::proven && relation != ClassEntityRelation::pending) {
                    break;
                }
            }
            if (definitions > 1) {
                relation = ClassEntityRelation::conflicting;
            }

            if (relation != ClassEntityRelation::proven) {
                for (const SourceDecl::ID occurrence : bucket) {
                    _relation_by_occurrence[occurrence.index()] = relation;
                }
                continue;
            }

            const ClassEntity::ID entity{static_cast<u32>(_entities.size() + 1)};
            const SourceDecl* first_occurrence = catalog.find(bucket.front());
            _entities.push_back(ClassEntityRecord{entity, *scopes.scope_for(bucket.front()), first_occurrence->key, bucket});
            for (const SourceDecl::ID occurrence : bucket) {
                _entity_by_occurrence[occurrence.index()] = entity;
                _relation_by_occurrence[occurrence.index()] = ClassEntityRelation::proven;
            }
        }
    }

    std::optional<ClassEntity::ID> ClassEntityIndex::entity_for(SourceDecl::ID occurrence) const noexcept {
        if (!occurrence || occurrence.index() >= _entity_by_occurrence.size()) {
            return std::nullopt;
        }
        return _entity_by_occurrence[occurrence.index()];
    }

    ClassEntityRelation ClassEntityIndex::relation_for(SourceDecl::ID occurrence) const noexcept {
        if (!occurrence || occurrence.index() >= _relation_by_occurrence.size()) {
            return ClassEntityRelation::pending;
        }
        return _relation_by_occurrence[occurrence.index()];
    }

    const ClassEntityRecord* ClassEntityIndex::find(ClassEntity::ID id) const noexcept {
        if (!id || id.index() >= _entities.size()) {
            return nullptr;
        }
        return &_entities[id.index()];
    }

    const NamespaceScopeNode* DeclarationScopeIndex::find_scope(NamespaceScopeId id) const noexcept {
        if (!id || id.index() >= _namespace_scopes.size()) {
            return nullptr;
        }
        return &_namespace_scopes[id.index()];
    }

    std::optional<DeclarationScopeIndex::NamespaceScopeId> DeclarationScopeIndex::scope_for(SourceDecl::ID declaration) const noexcept {
        if (!declaration || declaration.index() >= _scope_by_declaration.size()) {
            return std::nullopt;
        }
        return _scope_by_declaration[declaration.index()];
    }

    std::optional<DeclarationScopeIndex::NamespaceScopeId>
    DeclarationScopeIndex::declared_scope(SourceDecl::ID namespace_declaration) const noexcept {
        if (!namespace_declaration || namespace_declaration.index() >= _declared_scope_by_occurrence.size()) {
            return std::nullopt;
        }
        return _declared_scope_by_occurrence[namespace_declaration.index()];
    }

    std::optional<DeclarationScopeIndex::NamespaceScopeId>
    DeclarationScopeIndex::find_scope(std::span<const frontend::Token::Symbol> qualified_path) const noexcept {
        NamespaceScopeId current = global_scope();
        for (const frontend::Token::Symbol component : qualified_path) {
            const auto found = _scope_by_parent_and_component.find(ScopeChildKey{current, component});
            if (found == _scope_by_parent_and_component.end()) {
                return std::nullopt;
            }
            current = found->second;
        }
        return current;
    }

    std::span<const SourceDecl::ID> DeclarationScopeIndex::namespace_candidates(NamespaceScopeId scope, DeclarationKind kind,
                                                                                DeclarationKey key) const noexcept {
        const auto found = _namespace_candidates.find(NamespaceCandidateKey{scope, kind, key});
        return found == _namespace_candidates.end() ? std::span<const SourceDecl::ID>{} : std::span<const SourceDecl::ID>{found->second};
    }

    std::span<const SourceDecl::ID> DeclarationScopeIndex::member_candidates(SourceDecl::ID owner_occurrence, DeclarationKey key) const noexcept {
        const auto found = _member_candidates.find(MemberCandidateKey{owner_occurrence, key});
        return found == _member_candidates.end() ? std::span<const SourceDecl::ID>{} : std::span<const SourceDecl::ID>{found->second};
    }

} // namespace intermediate
