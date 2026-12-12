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

    struct ResolvedFileImport {
        core::SourceFileId importer;
        core::SourceFileId imported;
        core::SourceSpan span;
        // @GPT : why reexported and not exported, and this should be a part of any declaration really if its exported
        bool reexported = false;
        // @GPT : dont call things after keywords
        std::optional<frontend::Token::Symbol> module;
    };

    struct UnresolvedModuleImport {
        core::SourceFileId importer;
        frontend::Token::Symbol name;
        core::SourceSpan span;
        bool reexported = false;
        std::optional<frontend::Token::Symbol> module;
    };
    // @GPT : enum union etc all missing
    enum class DeclarationKind : unsigned char { function, class_type, type_alias, concept_type, variable };

    struct DeclarationKey {
        enum class Kind : unsigned char { identifier, operator_token };

        Kind kind = Kind::identifier;
        frontend::Token::Symbol identifier{};
        frontend::Token::Kind operator_token = frontend::Token::Kind::none;

        static DeclarationKey named(frontend::Token::Symbol name) {
            return DeclarationKey{Kind::identifier, name, frontend::Token::Kind::none};
        }

        static DeclarationKey operated(frontend::Token::Kind token) {
            // @GPT : operator got changed no ? no op = anymore but fn operator=
            return DeclarationKey{Kind::operator_token, {}, token};
        }

        bool operator==(const DeclarationKey&) const = default;

        struct Hash {
            usize operator()(const DeclarationKey& key) const noexcept {
                const usize value = key.kind == Kind::identifier
                                        ? frontend::Token::Symbol::Hash{}(key.identifier)
                                        : static_cast<usize>(key.operator_token);
                return (value << 1) ^ static_cast<usize>(key.kind);
            }
        };
    };

    struct DeclaredTypeUse {
        TypeSyntax type;
        core::SourceSpan span;
        bool requires_definition = false;
    };

    struct OpaqueTypeExposure {
        // @GPT : same thing as before. SourceDecl::ID
        SourceDeclId exposing_declaration;
        SourceDeclId class_declaration;
        std::vector<SourceDeclId> alias_path;
        std::vector<SourceDeclId> exposure_path;
        ReferenceKind reference_kind = ReferenceKind::none;
        // @GPT : all these bools are just weird
        bool uses_pointer = false;
    };

    struct DeclarationOccurrence {
        SourceDeclId id;
        DeclarationKind kind = DeclarationKind::function;
        Expr::ID syntax;
        std::optional<Expr::ID> parent_group;
        std::optional<usize> group_element;
        DeclarationKey key;
        core::SourceSpan name_span;
        std::optional<frontend::Token::Symbol> scope;
        bool directly_exported = false;
        bool is_definition = false; // @GPT : it shouldnt be a bool is definition. it should be a declaration that has an optional definition. all the time
        std::vector<DeclaredTypeUse> type_uses;
    };

    // @GPT : isnt it type lookup?
    struct ClassLookup {
        frontend::Token::Symbol entity;
        std::vector<const DeclarationOccurrence*> declarations;
        std::vector<OpaqueTypeExposure> opaque_exposures;
        const DeclarationOccurrence* definition = nullptr;

        bool has_visible_declaration() const noexcept { return !declarations.empty(); }
        bool has_opaque_identity() const noexcept { return !opaque_exposures.empty(); }
        static bool exposure_matches(const OpaqueTypeExposure& exposure, const TypeSyntax& type) noexcept {
            const bool composition_matches =
                // @GPT : unreadable magic cnumbers
                (type.pointer_depth == 1 && type.reference_kind == ReferenceKind::none && exposure.uses_pointer &&
                 exposure.reference_kind == ReferenceKind::none) ||
                (type.pointer_depth == 0 && type.reference_kind != ReferenceKind::none && !exposure.uses_pointer &&
                 exposure.reference_kind == type.reference_kind);
            return composition_matches && type.type_arguments.empty() && !type.has_template_argument_list;
        }
        bool exposes_opaque_type(const TypeSyntax& type) const noexcept {
            if (!type.array_extents.empty() || type.qualifiers.is_slice()) {
                return false;
            }
            return std::any_of(opaque_exposures.begin(), opaque_exposures.end(),
                               [&](const OpaqueTypeExposure& exposure) { return exposure_matches(exposure, type); });
        }
    };

    class DeclarationCatalog {
      public:
        explicit DeclarationCatalog(const CinnabarAST& ast) { collect(ast); }
        DeclarationCatalog() = default;

        std::span<const DeclarationOccurrence> occurrences() const noexcept { return occurrences_; }

        const DeclarationOccurrence* find(SourceDeclId id) const noexcept {
            if (!id || id.index() >= occurrences_.size()) {
                return nullptr;
            }
            return &occurrences_[id.index()];
        }

        std::optional<SourceDeclId> source_id(Expr::ID syntax) const {
            const auto found = by_syntax_.find(key(syntax));
            return found == by_syntax_.end() ? std::nullopt : std::optional<SourceDeclId>(found->second);
        }

        std::optional<SourceDeclId> source_id(FunctionDeclId declaration) const {
            const auto found = by_function_id_.find(declaration);
            return found == by_function_id_.end() ? std::nullopt : std::optional<SourceDeclId>(found->second);
        }

        std::span<const SourceDeclId> named(DeclarationKey name) const noexcept {
            const auto found = by_key_.find(name);
            return found == by_key_.end() ? std::span<const SourceDeclId>{} : std::span<const SourceDeclId>(found->second);
        }

      private:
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
            std::optional<frontend::Token::Symbol> scope;
            bool directly_exported;
            // @GPT : again bad bool
            bool is_definition;
            std::optional<FunctionDeclId> function_id;
            std::vector<DeclaredTypeUse> type_uses;
        };

        static SyntaxKey key(Expr::ID syntax) { return SyntaxKey{syntax.kind, syntax.index}; }
        static usize file_order(core::SourceFileId file) { return file ? file.index() : 0; }

        static void append_type_use(const TypeSyntax& type, core::SourceSpan span, bool requires_definition,
                                    std::vector<DeclaredTypeUse>& result) {
            result.push_back(DeclaredTypeUse{type, span, requires_definition});
        }

        static bool pending_before(const PendingOccurrence& left, const PendingOccurrence& right) {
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

        void collect(const CinnabarAST& ast) {
            std::unordered_map<SyntaxKey, frontend::Token::Symbol, SyntaxKeyHash> scopes;
            const auto record_scope = [&](auto&& self, Expr::ID declaration,
                                          std::optional<frontend::Token::Symbol> scope) -> void {
                if (ast.is<NamespaceDecl>(declaration)) {
                    const NamespaceDecl& name_space = ast.get<NamespaceDecl>(declaration);
                    for (const Expr::ID child : name_space.declarations) {
                        self(self, child, name_space.name);
                    }
                    return;
                }
                scopes.try_emplace(key(declaration), scope.value_or(frontend::Token::Symbol{}));
                if (ast.is<ExportDecl>(declaration)) {
                    const Expr::ID target = ast.get<ExportDecl>(declaration).declaration;
                    scopes.try_emplace(key(target), scope.value_or(frontend::Token::Symbol{}));
                    if (ast.is<VariableDeclGroup>(target)) {
                        for (const Expr::ID member : ast.get<VariableDeclGroup>(target).declarations) {
                            scopes.try_emplace(key(member), scope.value_or(frontend::Token::Symbol{}));
                        }
                    }
                } else if (ast.is<VariableDeclGroup>(declaration)) {
                    for (const Expr::ID member : ast.get<VariableDeclGroup>(declaration).declarations) {
                        scopes.try_emplace(key(member), scope.value_or(frontend::Token::Symbol{}));
                    }
                }
            };
            for (const Expr::ID declaration : ast.top_level_declarations) {
                if (ast.is<NamespaceDecl>(declaration)) {
                    record_scope(record_scope, declaration, std::nullopt);
                }
            }
            for (const Expr::ID declaration : ast.top_level_declarations) {
                if (!ast.is<NamespaceDecl>(declaration)) {
                    record_scope(record_scope, declaration, std::nullopt);
                }
            }

            std::vector<PendingOccurrence> pending;
            std::unordered_map<SyntaxKey, usize, SyntaxKeyHash> pending_by_syntax;
            // @GPT : geez unreadable lambda. make functions ffs
            const auto append = [&](Expr::ID syntax, DeclarationKind kind, DeclarationKey name,
                                    core::SourceSpan name_span, bool directly_exported, bool is_definition,
                                    std::optional<FunctionDeclId> function_id = std::nullopt,
                                    std::optional<Expr::ID> parent_group = std::nullopt,
                                    std::optional<usize> group_element = std::nullopt) {
                const SyntaxKey syntax_key = key(syntax);
                if (const auto found = pending_by_syntax.find(syntax_key); found != pending_by_syntax.end()) {
                    pending[found->second].directly_exported =
                        pending[found->second].directly_exported || directly_exported;
                    return;
                }
                const auto scope = scopes.find(syntax_key);
                const std::optional<frontend::Token::Symbol> scope_name =
                    scope == scopes.end() || !scope->second ? std::nullopt
                                                             : std::optional<frontend::Token::Symbol>(scope->second);
                std::vector<DeclaredTypeUse> type_uses;
                if (ast.is<FunctionDecl>(syntax)) {
                    const FunctionDecl& declaration = ast.get<FunctionDecl>(syntax);
                    append_type_use(declaration.return_type, declaration.name_span, false, type_uses);
                    for (const TypeSyntax& alternative : declaration.return_alternatives) {
                        append_type_use(alternative, declaration.name_span, false, type_uses);
                    }
                    for (const FunctionParameter& parameter : declaration.parameters) {
                        append_type_use(parameter.type, parameter.span, false, type_uses);
                    }
                    for (const TemplateParameterDecl& parameter : declaration.template_parameters) {
                        if (parameter.default_type) {
                            append_type_use(*parameter.default_type, parameter.span, false, type_uses);
                        }
                    }
                } else if (ast.is<ClassDecl>(syntax)) {
                    const ClassDecl& declaration = ast.get<ClassDecl>(syntax);
                    for (const TemplateParameterDecl& parameter : declaration.template_parameters) {
                        if (parameter.default_type) {
                            append_type_use(*parameter.default_type, parameter.span, false, type_uses);
                        }
                    }
                    for (const BaseClassDecl& base : declaration.base_classes) {
                        append_type_use(base.type, base.span, true, type_uses);
                    }
                    for (const DataMemberDecl& member : declaration.data_members) {
                        const bool needs_definition = !member.is_static && member.type.pointer_depth == 0 &&
                                                      member.type.reference_kind == ReferenceKind::none;
                        append_type_use(member.type, member.span, needs_definition, type_uses);
                    }
                    for (const MemberFunctionDecl& method : declaration.member_functions) {
                        const FunctionDecl& function = ast.get<FunctionDecl>(method.function);
                        append_type_use(function.return_type, function.name_span, false, type_uses);
                        for (const TypeSyntax& alternative : function.return_alternatives) {
                            append_type_use(alternative, function.name_span, false, type_uses);
                        }
                        for (const FunctionParameter& parameter : function.parameters) {
                            append_type_use(parameter.type, parameter.span, false, type_uses);
                        }
                    }
                } else if (ast.is<TypeAliasDecl>(syntax)) {
                    const TypeAliasDecl& declaration = ast.get<TypeAliasDecl>(syntax);
                    append_type_use(declaration.target, declaration.name_span, false, type_uses);
                    for (const TemplateParameterDecl& parameter : declaration.template_parameters) {
                        if (parameter.default_type) {
                            append_type_use(*parameter.default_type, parameter.span, false, type_uses);
                        }
                    }
                } else if (ast.is<VariableDecl>(syntax)) {
                    const VariableDecl& declaration = ast.get<VariableDecl>(syntax);
                    const bool needs_definition = declaration.type.pointer_depth == 0 &&
                                                  declaration.type.reference_kind == ReferenceKind::none;
                    append_type_use(declaration.type, declaration.name_span, needs_definition, type_uses);
                } else if (ast.is<ConceptDecl>(syntax)) {
                    const ConceptDecl& declaration = ast.get<ConceptDecl>(syntax);
                    for (const TemplateParameterDecl& parameter : declaration.template_parameters) {
                        if (parameter.default_type) {
                            append_type_use(*parameter.default_type, parameter.span, false, type_uses);
                        }
                    }
                    for (const OperationRequirement& requirement : declaration.requirements) {
                        if (requirement.member_owner) {
                            append_type_use(*requirement.member_owner, requirement.span, false, type_uses);
                        }
                        for (const TypeSyntax& parameter_type : requirement.parameter_types) {
                            append_type_use(parameter_type, requirement.span, false, type_uses);
                        }
                        if (requirement.return_type) {
                            append_type_use(*requirement.return_type, requirement.span, false, type_uses);
                        }
                    }
                }
                pending_by_syntax.emplace(syntax_key, pending.size());
                pending.push_back(PendingOccurrence{syntax, kind, parent_group, group_element, name, name_span, scope_name,
                                                    directly_exported, is_definition, function_id,
                                                    std::move(type_uses)});
            };

            const auto collect_declaration = [&](auto&& self, Expr::ID syntax, bool directly_exported,
                                                 std::optional<Expr::ID> parent_group,
                                                 std::optional<usize> group_element) -> void {
                // @GPT : std::visit ?
                if (ast.is<ExportDecl>(syntax)) {
                    self(self, ast.get<ExportDecl>(syntax).declaration, true, std::nullopt, std::nullopt);
                } else if (ast.is<VariableDeclGroup>(syntax)) {
                    const auto& declarations = ast.get<VariableDeclGroup>(syntax).declarations;
                    for (usize index = 0; index < declarations.size(); ++index) {
                        self(self, declarations[index], directly_exported, syntax, index);
                    }
                } else if (ast.is<FunctionDecl>(syntax)) {
                    const FunctionDecl& declaration = ast.get<FunctionDecl>(syntax);
                    if (declaration.owner_class) {
                        return;
                    }
                    const FunctionDeclId id{static_cast<u32>(syntax.index.index() + 1)};
                    const DeclarationKey name = declaration.operator_token()
                                                    ? DeclarationKey::operated(*declaration.operator_token())
                                                    : DeclarationKey::named(declaration.name);
                    append(syntax, DeclarationKind::function, name, declaration.name_span,
                           directly_exported || declaration.is_exported, declaration.is_definition(), id,
                           parent_group, group_element);
                } else if (ast.is<ClassDecl>(syntax)) {
                    const ClassDecl& declaration = ast.get<ClassDecl>(syntax);
                    append(syntax, DeclarationKind::class_type, DeclarationKey::named(declaration.symbol),
                           declaration.name_span, directly_exported || declaration.is_exported,
                           declaration.is_definition);
                } else if (ast.is<TypeAliasDecl>(syntax)) {
                    const TypeAliasDecl& declaration = ast.get<TypeAliasDecl>(syntax);
                    append(syntax, DeclarationKind::type_alias, DeclarationKey::named(declaration.symbol),
                           declaration.name_span, directly_exported, true);
                } else if (ast.is<ConceptDecl>(syntax)) {
                    const ConceptDecl& declaration = ast.get<ConceptDecl>(syntax);
                    append(syntax, DeclarationKind::concept_type, DeclarationKey::named(declaration.name),
                           declaration.name_span, directly_exported, true);
                } else if (ast.is<VariableDecl>(syntax)) {
                    const VariableDecl& declaration = ast.get<VariableDecl>(syntax);
                    append(syntax, DeclarationKind::variable, DeclarationKey::named(declaration.name),
                           declaration.name_span, directly_exported, true, std::nullopt, parent_group,
                           group_element);
                }
            };

            for (const Expr::ID declaration : ast.top_level_declarations) {
                collect_declaration(collect_declaration, declaration, false, std::nullopt, std::nullopt);
            }

            std::sort(pending.begin(), pending.end(), pending_before);
            occurrences_.reserve(pending.size());
            for (const PendingOccurrence& source : pending) {
                if (occurrences_.size() >= std::numeric_limits<u32>::max()) {
                    throw std::overflow_error("Source declaration catalog exhausted");
                }
                const SourceDeclId id{static_cast<u32>(occurrences_.size() + 1)};
                occurrences_.push_back(DeclarationOccurrence{id, source.kind, source.syntax, source.parent_group,
                                                             source.group_element, source.key, source.name_span, source.scope,
                                                             source.directly_exported, source.is_definition,
                                                             source.type_uses});
                by_syntax_.emplace(key(source.syntax), id);
                by_key_[source.key].push_back(id);
                if (source.function_id) {
                    by_function_id_.emplace(*source.function_id, id);
                }
            }
        }

        std::vector<DeclarationOccurrence> occurrences_;
        std::unordered_map<SyntaxKey, SourceDeclId, SyntaxKeyHash> by_syntax_;
        std::unordered_map<FunctionDeclId, SourceDeclId, FunctionDeclId::Hash> by_function_id_;
        std::unordered_map<DeclarationKey, std::vector<SourceDeclId>, DeclarationKey::Hash> by_key_;
    };

    class DeclarationVisibilityIndex {
      public:
        using ExportSet = std::unordered_set<SourceDeclId, SourceDeclId::Hash>;
        using FileExports = std::unordered_map<usize, ExportSet>;
        using ModuleExports = std::unordered_map<frontend::Token::Symbol, ExportSet,
                                                 frontend::Token::Symbol::Hash>;

        DeclarationVisibilityIndex() = default;
        DeclarationVisibilityIndex(const CinnabarAST& ast, DeclarationCatalog declarations,
                                   std::vector<ResolvedFileImport> file_imports,
                                   std::vector<UnresolvedModuleImport> module_imports, FileExports exported_by_file,
                                   ModuleExports exported_by_module)
            : declarations_(std::move(declarations)), file_imports_(std::move(file_imports)),
              module_imports_(std::move(module_imports)), exported_by_file_(std::move(exported_by_file)),
              exported_by_module_(std::move(exported_by_module)) {
            build_opaque_exposures(ast);
        }

        std::optional<SourceDeclId> source_id(FunctionDeclId declaration) const {
            // @GPT : again with the _ suffix i never asked for bruh
            return declarations_.source_id(declaration);
        }
        // @GPT : should be ordered by const and kind of access etc etc
        const DeclarationCatalog& declarations() const noexcept { return declarations_; }
        const std::vector<ResolvedFileImport>& file_imports() const noexcept { return file_imports_; }
        const std::vector<UnresolvedModuleImport>& module_imports() const noexcept { return module_imports_; }

        bool visible(SourceDeclId declaration, LookupPoint point) const {
            if (!point.file) {
                return true;
            }
            const DeclarationOccurrence* occurrence = declarations_.find(declaration);
            if (occurrence == nullptr) {
                return false;
            }
            if (occurrence->name_span.file == point.file) {
                return true;
            }
            for (const ResolvedFileImport& import : file_imports_) {
                if (import.importer != point.file || import.module || import.span.offset > point.offset) {
                    continue;
                }
                const auto exported = exported_by_file_.find(import.imported.index());
                if (exported != exported_by_file_.end() && exported->second.contains(declaration)) {
                    return true;
                }
            }
            // @GPT : no keywords import
            for (const UnresolvedModuleImport& import : module_imports_) {
                if (import.importer != point.file || import.module || import.span.offset > point.offset) {
                    continue;
                }
                const auto exported = exported_by_module_.find(import.name);
                if (exported != exported_by_module_.end() && exported->second.contains(declaration)) {
                    return true;
                }
            }
            return false;
        }

        std::vector<const DeclarationOccurrence*> visible_candidates(
            DeclarationKey key, std::optional<DeclarationKind> kind, LookupPoint point) const {
            std::vector<const DeclarationOccurrence*> result;
            for (const SourceDeclId id : declarations_.named(key)) {
                const DeclarationOccurrence* candidate = declarations_.find(id);
                if (candidate == nullptr || (kind && candidate->kind != *kind) || !visible(id, point)) {
                    continue;
                }
                // @GPT : y not emplace and modify?
                result.push_back(candidate);
            }
            return result;
        }

        std::vector<const DeclarationOccurrence*> visible_candidates(DeclarationKey key, LookupPoint point) const {
            return visible_candidates(key, std::nullopt, point);
        }
        // @GPT : is type lookup, no?
        ClassLookup class_lookup(frontend::Token::Symbol entity, LookupPoint point,
                                 std::optional<SourceDeclId> excluded_exposure = std::nullopt) const {
            ClassLookup result;
            result.entity = entity;
            result.declarations = visible_candidates(DeclarationKey::named(entity), DeclarationKind::class_type, point);
            const auto definition = std::find_if(result.declarations.begin(), result.declarations.end(),
                                                 [](const DeclarationOccurrence* declaration) {
                                                     return declaration->is_definition;
                                                 });
            if (definition != result.declarations.end()) {
                result.definition = *definition;
            }
            const auto exposures = opaque_exposures_.find(entity);
            if (exposures != opaque_exposures_.end()) {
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

        bool any_visible(std::span<const SourceDeclId> declarations, LookupPoint point) const {
            return std::any_of(declarations.begin(), declarations.end(),
                               [&](SourceDeclId declaration) { return visible(declaration, point); });
        }

      private:
        struct TypeComposition {
            usize pointer_depth = 0;
            ReferenceKind reference_kind = ReferenceKind::none;
            bool valid = true;
        };

        struct ResolvedOpaqueType {
            SourceDeclId class_declaration;
            std::vector<SourceDeclId> alias_path;
            std::vector<SourceDeclId> exposure_path;
            TypeComposition composition;
        };

        // @GPT : the id thing is really bugging me
        using ActiveAliases = std::unordered_set<SourceDeclId, SourceDeclId::Hash>;

        // @GPT : i hate the idea of a function returning bool and acting on a reference.
        bool append_type_composition(const TypeSyntax& type, TypeComposition& composition) const {
            if (!type.array_extents.empty() || type.qualifiers.is_slice() || type.intrinsic_type ||
                type.template_parameter || !type.type_arguments.empty() || type.has_template_argument_list) {
                composition.valid = false;
                return false;
            }
            composition.pointer_depth += type.pointer_depth;
            if (composition.pointer_depth > 1 ||
                (composition.pointer_depth != 0 && composition.reference_kind != ReferenceKind::none)) {
                composition.valid = false;
                return false;
            }
            if (type.reference_kind != ReferenceKind::none) {
                if (composition.reference_kind != ReferenceKind::none || composition.pointer_depth != 0) {
                    composition.valid = false;
                    return false;
                }
                composition.reference_kind = type.reference_kind;
            }
            return true;
        }
        // @GPT : unreadable function declaration as you dont see where the arguments end, vector copy instead of span ??
        std::optional<ResolvedOpaqueType> resolve_opaque_type(
            const CinnabarAST& ast, const TypeSyntax& type, LookupPoint point,
            SourceDeclId validating_declaration, std::vector<SourceDeclId> alias_path,
            TypeComposition composition, ActiveAliases& active_aliases) const {
            if (!append_type_composition(type, composition) || !type.symbol ||
                type.builtin != core::BuiltinType::none) {
                return std::nullopt;
            }

            const DeclarationKey key = DeclarationKey::named(type.symbol);
            const std::span<const SourceDeclId> named = declarations_.named(key);
            const bool is_class_entity = std::any_of(named.begin(), named.end(), [&](SourceDeclId id) {
                const DeclarationOccurrence* occurrence = declarations_.find(id);
                return occurrence != nullptr && occurrence->kind == DeclarationKind::class_type;
            });
            if (is_class_entity) {
                if (!type.type_arguments.empty() || type.has_template_argument_list) {
                    return std::nullopt;
                }
                const auto visible_classes = visible_candidates(key, DeclarationKind::class_type, point);
                if (!visible_classes.empty()) {
                    const DeclarationOccurrence& class_occurrence = *visible_classes.front();
                    const ClassDecl& declaration = ast.get<ClassDecl>(class_occurrence.syntax);
                    if (!declaration.template_parameters.empty() || declaration.specialization_origin) {
                        return std::nullopt;
                    }
                    return ResolvedOpaqueType{class_occurrence.id, std::move(alias_path), {}, composition};
                }

                const ClassLookup prior = class_lookup(type.symbol, point, validating_declaration);
                for (const OpaqueTypeExposure& exposure : prior.opaque_exposures) {
                    if (!ClassLookup::exposure_matches(exposure, type)) {
                        continue;
                    }
                    if (std::find(exposure.exposure_path.begin(), exposure.exposure_path.end(),
                                  validating_declaration) != exposure.exposure_path.end()) {
                        continue;
                    }
                    std::vector<SourceDeclId> resolved_alias_path = std::move(alias_path);
                    resolved_alias_path.insert(resolved_alias_path.end(), exposure.alias_path.begin(),
                                               exposure.alias_path.end());
                    std::vector<SourceDeclId> exposure_path{exposure.exposing_declaration};
                    exposure_path.insert(exposure_path.end(), exposure.exposure_path.begin(),
                                         exposure.exposure_path.end());
                    return ResolvedOpaqueType{exposure.class_declaration, std::move(resolved_alias_path),
                                              std::move(exposure_path), composition};
                }
                return std::nullopt;
            }

            const auto aliases = visible_candidates(key, DeclarationKind::type_alias, point);
            if (aliases.size() != 1 || !type.type_arguments.empty() || type.has_template_argument_list) {
                return std::nullopt;
            }
            const DeclarationOccurrence& alias_occurrence = *aliases.front();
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
            auto resolved = resolve_opaque_type(ast, alias.target, alias_point, alias_occurrence.id,
                                                std::move(alias_path), composition, active_aliases);
            active_aliases.erase(alias_occurrence.id);
            return resolved;
        }

        bool is_opaque_composition(const TypeComposition& composition) const {
            // @GPT : you arent using clang format correctly. its 150 char
            return composition.valid &&
                   (composition.pointer_depth == 1 ||
                    (composition.pointer_depth == 0 && composition.reference_kind != ReferenceKind::none));
        }

        void add_opaque_exposure(SourceDeclId declaration, const ResolvedOpaqueType& resolved) {
            const DeclarationOccurrence* class_declaration = declarations_.find(resolved.class_declaration);
            if (class_declaration == nullptr || class_declaration->kind != DeclarationKind::class_type) {
                return;
            }
            OpaqueTypeExposure exposure{declaration, resolved.class_declaration, resolved.alias_path,
                                        resolved.exposure_path, resolved.composition.reference_kind,
                                        resolved.composition.pointer_depth != 0};
            auto& exposures = opaque_exposures_[class_declaration->key.identifier];
            const bool exists = std::any_of(exposures.begin(), exposures.end(), [&](const OpaqueTypeExposure& current) {
                return current.exposing_declaration == exposure.exposing_declaration &&
                       current.class_declaration == exposure.class_declaration &&
                       current.alias_path == exposure.alias_path &&
                       current.exposure_path == exposure.exposure_path &&
                       current.reference_kind == exposure.reference_kind && current.uses_pointer == exposure.uses_pointer;
            });
            if (!exists) {
                exposures.push_back(std::move(exposure));
            }
        }

        void build_opaque_exposures(const CinnabarAST& ast) {
            bool changed = true;
            usize pass = 0;
            const usize max_passes = declarations_.occurrences().size() + 1;
            while (changed && pass++ < max_passes) {
                changed = false;
                for (const DeclarationOccurrence& occurrence : declarations_.occurrences()) {
                    for (const DeclaredTypeUse& type_use : occurrence.type_uses) {
                        ActiveAliases active_aliases;
                        const LookupPoint point{type_use.span.file, type_use.span.offset};
                        auto resolved = resolve_opaque_type(ast, type_use.type, point, occurrence.id, {}, {},
                                                           active_aliases);
                        if (!resolved || !is_opaque_composition(resolved->composition)) {
                            continue;
                        }
                        const DeclarationOccurrence* class_declaration =
                            declarations_.find(resolved->class_declaration);
                        if (class_declaration == nullptr || class_declaration->kind != DeclarationKind::class_type) {
                            continue;
                        }
                        auto& exposures = opaque_exposures_[class_declaration->key.identifier];
                        const usize before = exposures.size();
                        add_opaque_exposure(occurrence.id, *resolved);
                        changed = changed || before != exposures.size();
                    }
                }
            }
        }
        // @GPT : again the suffix thing ugh
        DeclarationCatalog declarations_;
        std::vector<ResolvedFileImport> file_imports_;
        std::vector<UnresolvedModuleImport> module_imports_;
        FileExports exported_by_file_;
        ModuleExports exported_by_module_;
        std::unordered_map<frontend::Token::Symbol, std::vector<OpaqueTypeExposure>,
                           frontend::Token::Symbol::Hash> opaque_exposures_;
    };

} // namespace intermediate
