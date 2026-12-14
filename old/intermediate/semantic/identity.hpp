#pragma once

#include "core/builtin_type.hpp"
#include "intermediate/cinnabar_ast.hpp"
#include "intermediate/constraint_logic.hpp"
#include "intermediate/declaration_visibility.hpp"
#include "intermediate/ir/canonical_type.hpp"
#include "intermediate/ir/program.hpp"
#include "core/string_interner.hpp"
#include "intermediate/template_instantiation.hpp"

#include <algorithm>
#include <cassert>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace intermediate::detail {

    using core::BuiltinType;
    using ir::CanonicalTypeKey;

    using ClassIds = std::unordered_map<frontend::Token::Symbol, ir::Class::ID, frontend::Token::Symbol::Hash>;

struct CanonicalClassSpecializationKey {
    ClassEntity::ID primary_class;
    std::vector<CanonicalTypeKey> arguments;

    bool operator==(const CanonicalClassSpecializationKey&) const = default;
    struct Hash {
        usize operator()(const CanonicalClassSpecializationKey& key) const noexcept {
            usize result = ClassEntity::ID::Hash{}(key.primary_class);
            for (const CanonicalTypeKey& argument : key.arguments) {
                result ^= CanonicalTypeKey::Hash{}(argument) + static_cast<usize>(0x9e3779b9) + (result << 6) + (result >> 2);
            }
            return result;
        }
    };
};

class TypeIdentity {
  public:
    TypeIdentity(ir::Program& program, const ClassIds& class_ids, const StringInterner& interner)
        : program(program), class_ids(class_ids), interner(interner) {}

    ir::Type::ID intern(const TypeSyntax& syntax) {
        assert(syntax.has_valid_base());
        ir::Type type;
        if (syntax.base_kind == TypeSyntax::BaseKind::null_pointer) {
            type.kind = ir::TypeKind::null_pointer;
        } else if (syntax.base_kind == TypeSyntax::BaseKind::template_parameter) {
            type.kind = ir::TypeKind::template_parameter;
            type.template_parameter = syntax.template_parameter;
        } else if (syntax.base_kind == TypeSyntax::BaseKind::intrinsic) {
            type.kind = ir::TypeKind::intrinsic;
            type.intrinsic_type = syntax.intrinsic_type;
            type.type_arguments.reserve(syntax.type_arguments.size());
            for (const TypeSyntax& argument : syntax.type_arguments) {
                type.type_arguments.push_back(intern(argument));
            }
        } else if (syntax.base_kind == TypeSyntax::BaseKind::named &&
                   class_ids.find(syntax.symbol) != class_ids.end()) {
            const auto class_type = class_ids.find(syntax.symbol);
            const ir::Class* declaration = program.find_class(class_type->second);
            bool matching_specialization = declaration && declaration->template_parameter_count == 0 && syntax.type_arguments.empty();
            std::vector<ir::Type::ID> canonical_arguments;
            std::vector<CanonicalTypeKey> canonical_argument_keys;
            canonical_arguments.reserve(syntax.type_arguments.size());
            canonical_argument_keys.reserve(syntax.type_arguments.size());
            for (const TypeSyntax& argument : syntax.type_arguments) {
                const ir::Type::ID argument_id = intern(argument);
                canonical_arguments.push_back(argument_id);
                const auto key = canonical_key(argument_id);
                if (!key) {
                    canonical_argument_keys.clear();
                    break;
                }
                canonical_argument_keys.push_back(*key);
            }
            if (declaration && declaration->primary_template && syntax.type_arguments.size() == declaration->template_arguments.size()) {
                matching_specialization = true;
                for (usize index = 0; index < syntax.type_arguments.size(); ++index) {
                    matching_specialization = matching_specialization && canonical_arguments[index] == declaration->template_arguments[index];
                }
            }
            if (!matching_specialization && declaration != nullptr && declaration->template_parameter_count != 0 &&
                canonical_arguments.size() == declaration->template_parameter_count &&
                canonical_argument_keys.size() == canonical_arguments.size() && declaration->semantic_entity) {
                CanonicalClassSpecializationKey requested{*declaration->semantic_entity, canonical_argument_keys};
                for (const ir::Class& candidate : program.classes) {
                    if (candidate.primary_template != std::optional<ir::Class::ID>{class_type->second} ||
                        candidate.template_arguments.size() != canonical_arguments.size()) {
                        continue;
                    }
                    CanonicalClassSpecializationKey candidate_key;
                    if (!candidate.semantic_entity || *candidate.semantic_entity != requested.primary_class) continue;
                    candidate_key.primary_class = *candidate.semantic_entity;
                    for (const ir::Type::ID argument : candidate.template_arguments) {
                        const auto key = canonical_key(argument);
                        if (!key) {
                            candidate_key.arguments.clear();
                            break;
                        }
                        candidate_key.arguments.push_back(*key);
                    }
                    if (candidate_key == requested) {
                        type.kind = ir::TypeKind::class_type;
                        type.class_type = candidate.id;
                        matching_specialization = true;
                        break;
                    }
                }
            }
            if (matching_specialization) {
                if (type.kind != ir::TypeKind::class_type) {
                    type.kind = ir::TypeKind::class_type;
                    type.class_type = class_type->second;
                }
            } else {
                type.kind = ir::TypeKind::unresolved;
                type.unresolved_name = syntax.symbol;
            }
        } else {
            type.kind = syntax.base_kind == TypeSyntax::BaseKind::builtin ? ir::TypeKind::builtin : ir::TypeKind::unresolved;
            type.builtin = syntax.builtin;
            type.unresolved_name = syntax.symbol;
        }
        type.pointer_depth = syntax.pointer_depth;
        type.reference_kind = syntax.reference_kind;
        type.qualifiers.object_constness = syntax.qualifiers.object_constness;
        type.qualifiers.access = syntax.qualifiers.access;
        type.qualifiers.shape = syntax.qualifiers.shape;
        type.array_extents = syntax.array_extents;
        return program.intern_type(std::move(type));
    }

    bool same_type(const TypeSyntax& left, const TypeSyntax& right) {
        return intern(normalize_for_comparison(left)) == intern(normalize_for_comparison(right));
    }

    bool same_base_type(const TypeSyntax& left, const TypeSyntax& right) {
        return intern(normalize_base(left)) == intern(normalize_base(right));
    }

    bool is_public_unambiguous_base(const TypeSyntax& derived, const TypeSyntax& base) const {
        const auto derived_id = class_ids.find(derived.symbol);
        const auto base_id = class_ids.find(base.symbol);
        if (derived_id == class_ids.end() || base_id == class_ids.end()) {
            return false;
        }
        usize paths = 0;
        bool every_path_public = true;
        std::unordered_set<ir::Class::ID, ir::Class::ID::Hash> active;
        auto visit = [&](auto&& self, ir::Class::ID current, bool public_path) -> void {
            if (!active.insert(current).second) {
                return;
            }
            const ir::Class* declaration = program.find_class(current);
            if (!declaration) {
                active.erase(current);
                return;
            }
            for (const ir::ClassBase& direct : declaration->bases) {
                const bool next_public = public_path && direct.is_public;
                if (direct.class_type == base_id->second) {
                    ++paths;
                    every_path_public = every_path_public && next_public;
                } else {
                    self(self, direct.class_type, next_public);
                }
            }
            active.erase(current);
        };
        visit(visit, derived_id->second, true);
        return paths == 1 && every_path_public;
    }

    std::optional<TypeSyntax> syntax(ir::Type::ID id) const {
        const ir::Type* type = program.find_type(id);
        if (type == nullptr) {
            return std::nullopt;
        }

        TypeSyntax result;
        if (type->kind == ir::TypeKind::null_pointer) {
            result.name = "nullptr";
            result.set_null_pointer_base();
        } else if (type->kind == ir::TypeKind::builtin) {
            result = TypeSyntax(type->builtin);
        } else if (type->kind == ir::TypeKind::class_type && type->class_type) {
            const ir::Class* class_type = program.find_class(*type->class_type);
            if (class_type == nullptr) {
                return std::nullopt;
            }
            const ir::Class* primary = class_type->primary_template ? program.find_class(*class_type->primary_template) : nullptr;
            result.name = primary ? primary->name : class_type->name;
            result.symbol = class_type->symbol;
            result.base_kind = TypeSyntax::BaseKind::named;
            for (const ir::Type::ID argument : class_type->template_arguments) {
                const auto converted = syntax(argument);
                if (!converted) {
                    return std::nullopt;
                }
                result.type_arguments.push_back(*converted);
            }
        } else if (type->kind == ir::TypeKind::intrinsic && type->intrinsic_type) {
            const IntrinsicTypeDescriptor* intrinsic = find_intrinsic_type(*type->intrinsic_type);
            if (intrinsic == nullptr) {
                return std::nullopt;
            }
            result.name = intrinsic->name;
            result.set_intrinsic_base(*type->intrinsic_type);
        } else if (type->kind == ir::TypeKind::unresolved) {
            result = TypeSyntax(interner.find(type->unresolved_name), type->unresolved_name);
        } else {
            return std::nullopt;
        }

        result.pointer_depth = type->pointer_depth;
        result.reference_kind = type->reference_kind;
        result.qualifiers = type->qualifiers;
        result.array_extents = type->array_extents;
        result.type_arguments.reserve(type->type_arguments.size());
        for (const ir::Type::ID argument : type->type_arguments) {
            const auto converted = syntax(argument);
            if (!converted) {
                return std::nullopt;
            }
            result.type_arguments.push_back(*converted);
        }
        return result;
    }

    std::optional<CanonicalTypeKey> canonical_key(ir::Type::ID id) const { return ir::canonical_type_key(program, id); }

    std::string linkage_encoding(ir::Type::ID id) const {
        const ir::Type* type = program.find_type(id);
        if (type == nullptr) {
            return "invalid";
        }

        std::string result =
            std::format("k{}b{}p{}q{}{}{}a{}", static_cast<unsigned>(type->kind), static_cast<unsigned>(type->builtin), type->pointer_depth,
                        static_cast<unsigned>(type->qualifiers.object_constness), static_cast<unsigned>(type->qualifiers.access),
                        static_cast<unsigned>(type->qualifiers.shape), type->array_extents.size());
        if (type->kind == ir::TypeKind::class_type && type->class_type) {
            if (const ir::Class* class_type = program.find_class(*type->class_type)) {
                if (class_type->primary_template) {
                    const ir::Class* primary = program.find_class(*class_type->primary_template);
                    const std::string_view primary_name = primary ? std::string_view(primary->name) : std::string_view(class_type->name);
                    result += std::format("c{}_{}g{}", primary_name.size(), primary_name, class_type->template_arguments.size());
                    for (const ir::Type::ID argument : class_type->template_arguments) {
                        const std::string nested = linkage_encoding(argument);
                        result += std::format("n{}_{}", nested.size(), nested);
                    }
                } else {
                    result += std::format("c{}_{}", class_type->name.size(), class_type->name);
                }
            } else {
                result += std::format("c{}", type->class_type->index() + 1);
            }
        } else if (type->kind == ir::TypeKind::intrinsic && type->intrinsic_type) {
            result += std::format("i{}", static_cast<unsigned>(*type->intrinsic_type));
        } else if (type->kind == ir::TypeKind::template_parameter && type->template_parameter) {
            result += std::format("t{}", type->template_parameter->index() + 1);
        } else if (type->kind == ir::TypeKind::tagged_result) {
            result += std::format("r{}", type->result_alternatives.size());
            for (const ir::Type::ID alternative : type->result_alternatives) {
                const std::string nested = linkage_encoding(alternative);
                result += std::format("n{}_{}", nested.size(), nested);
            }
        } else if (type->kind == ir::TypeKind::unresolved) {
            const std::string_view name = interner.find(type->unresolved_name);
            result += std::format("u{}_{}", name.size(), name);
        }
        for (const usize extent : type->array_extents) {
            result += std::format("x{}", extent);
        }
        result += std::format("g{}", type->type_arguments.size());
        for (const ir::Type::ID argument : type->type_arguments) {
            const std::string nested = linkage_encoding(argument);
            result += std::format("n{}_{}", nested.size(), nested);
        }
        return result;
    }

  private:
    static TypeSyntax normalize_for_comparison(TypeSyntax type) {
        type.binding_constness = BindingConstness::mutable_binding;
        type.qualifiers.access = AccessQualification::read_only;
        if (type.pointer_depth == 0 && !type.qualifiers.is_slice()) {
            type.qualifiers.object_constness = ObjectConstness::mutable_object;
        }
        for (TypeSyntax& argument : type.type_arguments) {
            argument = normalize_for_comparison(std::move(argument));
        }
        return type;
    }

    static TypeSyntax normalize_base(TypeSyntax type) {
        type.pointer_depth = 0;
        type.reference_kind = ReferenceKind::none;
        type.qualifiers = {};
        type.binding_constness = BindingConstness::mutable_binding;
        type.array_extents.clear();
        type.type_arguments.clear();
        return type;
    }

    ir::Program& program;
    const ClassIds& class_ids;
    const StringInterner& interner;
};

struct TemplateParameterPattern {
    enum class Scope : unsigned char { enclosing_class, function };

    Scope scope = Scope::function;
    ir::Class::ID enclosing_class{};
    FunctionDecl::ID owner_function;
    usize position = 0;
    bool is_pack = false;
    bool operator==(const TemplateParameterPattern&) const = default;
};

struct TypePatternIdentity {
    TypeSyntax::BaseKind base_kind = TypeSyntax::BaseKind::unresolved;
    BuiltinType builtin = BuiltinType::none;
    frontend::Token::Symbol symbol{};
    std::optional<ir::Class::ID> class_entity;
    std::optional<IntrinsicTypeId> intrinsic_type;
    std::optional<TemplateParameterPattern> template_parameter;
    usize pointer_depth = 0;
    ReferenceKind reference_kind = ReferenceKind::none;
    std::optional<TypeQualifiers> qualifiers;
    BindingConstness binding_constness = BindingConstness::mutable_binding;
    std::vector<usize> array_extents;
    bool template_pack_expansion = false;
    bool has_template_argument_list = false;
    std::vector<TypePatternIdentity> type_arguments;
    std::vector<TypePatternIdentity> result_alternatives;
    bool operator==(const TypePatternIdentity&) const = default;
};

struct ConstraintAtomIdentity {
    ir::Concept::ID concept_declaration{};
    std::vector<TypePatternIdentity> arguments;
};

struct FunctionIdentityContext {
    const FunctionDecl* function = nullptr;
    FunctionDecl::ID declaration;
};

struct TemplateParameterShape {
    bool is_pack = false;
    bool operator==(const TemplateParameterShape&) const = default;
};

struct FunctionDeclarationScope {
    DeclarationScopeIndex::NamespaceScopeId namespace_scope{};
    std::optional<ir::Class::ID> owner_class;
    MemberAccess access = MemberAccess::none;
    bool operator==(const FunctionDeclarationScope&) const = default;
};

struct PrimaryFunctionSignature {
    FunctionDeclarationScope scope;
    DeclarationKey name;
    std::optional<TypePatternIdentity> type_associated_owner;
    FunctionForm form = OrdinaryFunctionForm{};
    bool has_object_parameter = false;
    bool object_is_mutable = false;
    bool is_variadic = false;
    std::vector<TemplateParameterShape> template_parameters;
    std::vector<TypePatternIdentity> parameters;
};
class FunctionDeclarationIdentityService {
  public:
    FunctionDeclarationIdentityService(const CinnabarAST& ast, const DeclarationVisibilityIndex* visibility, const ClassIds& class_ids,
                                       const ir::Program& program)
        : _ast(ast), _visibility(visibility), _class_ids(class_ids), _program(program) {}

    std::optional<PrimaryFunctionSignature> primary_function_signature(const FunctionDecl& function, FunctionDecl::ID function_id,
                                                                       FunctionDeclarationScope scope, DeclarationKey name) const {
        PrimaryFunctionSignature signature;
        signature.scope = scope;
        signature.name = name;
        signature.form = function.form;
        if (function.type_associated_owner) {
            const auto owner = type_pattern(*function.type_associated_owner, function, function_id, function.name_span);
            if (!owner) {
                return std::nullopt;
            }
            signature.type_associated_owner = *owner;
        }
        signature.has_object_parameter = function.has_object_parameter;
        signature.object_is_mutable = function.object_is_mutable;
        signature.is_variadic = function.is_variadic;
        for (const TemplateParameterDecl& parameter : function.template_parameters) {
            signature.template_parameters.push_back(TemplateParameterShape{parameter.is_pack});
        }
        signature.parameters.reserve(function.parameters.size());
        for (const FunctionParameter& parameter : function.parameters) {
            const auto pattern = type_pattern(parameter.type, function, function_id, function.name_span);
            if (!pattern) {
                return std::nullopt;
            }
            signature.parameters.push_back(*pattern);
        }
        return signature;
    }

    std::optional<bool> equivalent_primary_function_signatures(const PrimaryFunctionSignature& left_signature, const FunctionDecl& left,
                                                               FunctionDecl::ID left_id, const PrimaryFunctionSignature& right_signature,
                                                               const FunctionDecl& right, FunctionDecl::ID right_id) const {
        if (left_signature.scope != right_signature.scope || left_signature.name != right_signature.name ||
            left_signature.type_associated_owner.has_value() != right_signature.type_associated_owner.has_value() ||
            left_signature.form != right_signature.form || left_signature.has_object_parameter != right_signature.has_object_parameter ||
            left_signature.object_is_mutable != right_signature.object_is_mutable ||
            left_signature.is_variadic != right_signature.is_variadic ||
            left_signature.template_parameters != right_signature.template_parameters ||
            left_signature.parameters.size() != right_signature.parameters.size()) {
            return false;
        }
        const FunctionIdentityContext left_context{&left, left_id};
        const FunctionIdentityContext right_context{&right, right_id};
        if (left_signature.type_associated_owner) {
            const auto equivalent_owner = equivalent_type_patterns(*left_signature.type_associated_owner, left_context,
                                                                    *right_signature.type_associated_owner, right_context);
            if (!equivalent_owner || !*equivalent_owner) {
                return equivalent_owner;
            }
        }
        for (usize index = 0; index < left_signature.parameters.size(); ++index) {
            const auto equivalent =
                equivalent_type_patterns(left_signature.parameters[index], left_context, right_signature.parameters[index], right_context);
            if (!equivalent) {
                return std::nullopt;
            }
            if (!*equivalent) {
                return false;
            }
        }
        return true;
    }

    std::optional<bool> equivalent_constraints(const FunctionDecl& left, FunctionDecl::ID left_id, const FunctionDecl& right,
                                               FunctionDecl::ID right_id) const {
        const auto left_context = std::make_shared<FunctionIdentityContext>(FunctionIdentityContext{&left, left_id});
        const auto right_context = std::make_shared<FunctionIdentityContext>(FunctionIdentityContext{&right, right_id});
        const auto left_identity = constraint_formula(left, left_context);
        const auto right_identity = constraint_formula(right, right_context);
        if (!left_identity || !right_identity || left_identity->kind == ConstraintFormulaView::Kind::invalid ||
            right_identity->kind == ConstraintFormulaView::Kind::invalid) {
            return std::nullopt;
        }
        const ConstraintAtomEquivalence equivalent_atoms = [&](ConstraintAtomView lhs, ConstraintAtomView rhs) {
            return equivalent_constraint_atoms(lhs, rhs);
        };
        return constraints_equivalent(*left_identity, *right_identity, equivalent_atoms);
    }

    std::optional<bool> compatible_function_redeclarations(const FunctionDecl& left, FunctionDecl::ID left_id, const FunctionDecl& right,
                                                           FunctionDecl::ID right_id) const {
        if (left.c_linkage != right.c_linkage || left.is_implicit != right.is_implicit || left.is_deleted() != right.is_deleted() ||
            left.return_discardability != right.return_discardability ||
            left.return_alternatives.size() != right.return_alternatives.size() || left.parameters.size() != right.parameters.size() ||
            left.template_parameters.size() != right.template_parameters.size()) {
            return false;
        }

        const FunctionIdentityContext left_context{&left, left_id};
        const FunctionIdentityContext right_context{&right, right_id};
        const auto equivalent_type = [&](const TypeSyntax& left_type, const TypeSyntax& right_type) -> std::optional<bool> {
            const auto left_pattern = type_pattern(left_type, left, left_id, left.name_span);
            const auto right_pattern = type_pattern(right_type, right, right_id, right.name_span);
            if (!left_pattern || !right_pattern) {
                return std::nullopt;
            }
            return equivalent_type_patterns(*left_pattern, left_context, *right_pattern, right_context);
        };

        const auto return_type_matches = equivalent_type(left.return_type, right.return_type);
        if (!return_type_matches || !*return_type_matches) {
            return return_type_matches;
        }
        for (usize index = 0; index < left.return_alternatives.size(); ++index) {
            const auto alternative_matches = equivalent_type(left.return_alternatives[index], right.return_alternatives[index]);
            if (!alternative_matches || !*alternative_matches) {
                return alternative_matches;
            }
        }
        for (usize index = 0; index < left.parameters.size(); ++index) {
            if (left.parameters[index].default_value && right.parameters[index].default_value) {
                return false;
            }
        }
        for (usize index = 0; index < left.template_parameters.size(); ++index) {
            const auto& left_default = left.template_parameters[index].default_type;
            const auto& right_default = right.template_parameters[index].default_type;
            if (left_default && right_default) {
                const auto default_matches = equivalent_type(*left_default, *right_default);
                if (!default_matches || !*default_matches) {
                    return default_matches;
                }
            }
        }
        return true;
    }

    std::optional<FunctionDecl::ID> function_id(const FunctionDecl& function) const {
        const auto& declarations = _ast.pool<FunctionDecl>();
        for (usize index = 0; index < declarations.size(); ++index) {
            if (&declarations[index] == &function) {
                return FunctionDecl::ID{static_cast<u32>(index + 1)};
            }
        }
        return std::nullopt;
    }

    std::optional<ConstraintAtomIdentity> semantic_constraint_atom(const ir::ConceptPredicate& predicate,
                                                                   const FunctionIdentityContext& context) const {
        if (!context.function) {
            return std::nullopt;
        }
        ConstraintAtomIdentity atom;
        atom.concept_declaration = predicate.concept_id;
        atom.arguments.reserve(predicate.type_arguments.size());
        for (const ir::TypePattern& argument : predicate.type_arguments) {
            const auto pattern = type_pattern(argument, context);
            if (!pattern) {
                return std::nullopt;
            }
            atom.arguments.push_back(*pattern);
        }
        return atom;
    }

    std::optional<bool> equivalent_constraint_atoms(ConstraintAtomView lhs, ConstraintAtomView rhs) const {
        if (lhs.identity == nullptr || rhs.identity == nullptr || lhs.context == nullptr || rhs.context == nullptr) {
            return std::nullopt;
        }
        const auto& left_atom = *static_cast<const ConstraintAtomIdentity*>(lhs.identity);
        const auto& right_atom = *static_cast<const ConstraintAtomIdentity*>(rhs.identity);
        const auto& left_context = *static_cast<const FunctionIdentityContext*>(lhs.context);
        const auto& right_context = *static_cast<const FunctionIdentityContext*>(rhs.context);
        if (!left_context.function || !right_context.function || left_atom.concept_declaration != right_atom.concept_declaration ||
            left_atom.arguments.size() != right_atom.arguments.size()) {
            return false;
        }
        for (usize index = 0; index < left_atom.arguments.size(); ++index) {
            const auto equivalent =
                equivalent_type_patterns(left_atom.arguments[index], left_context, right_atom.arguments[index], right_context);
            if (!equivalent) {
                return std::nullopt;
            }
            if (!*equivalent) {
                return false;
            }
        }
        return true;
    }

  private:
    std::optional<Expr::ID> class_declaration(frontend::Token::Symbol name, core::SourceSpan use) const {
        if (_visibility != nullptr && use.file) {
            const ClassLookup lookup = _visibility->class_lookup(_ast, name, LookupPoint{use.file, use.offset});
            if (lookup.definition != nullptr) {
                return lookup.definition->syntax;
            }
            if (!lookup.declarations.empty()) {
                return lookup.declarations.front()->syntax;
            }
            return std::nullopt;
        }
        const auto& declarations = _ast.pool<ClassDecl>();
        for (usize index = 0; index < declarations.size(); ++index) {
            if (declarations[index].symbol == name) {
                return Expr::ID{CinnabarAST::kind<ClassDecl>(), Expr::Index{static_cast<u32>(index + 1)}};
            }
        }
        return std::nullopt;
    }

    std::optional<Expr::ID> concept_declaration(frontend::Token::Symbol name, core::SourceSpan use) const {
        if (_visibility != nullptr && use.file) {
            const auto candidates = _visibility->visible_candidates(DeclarationKey::named(name), DeclarationKind::concept_type,
                                                                    LookupPoint{use.file, use.offset});
            if (candidates.size() != 1) {
                return std::nullopt;
            }
            return candidates.front()->syntax;
        }
        const auto& declarations = _ast.pool<ConceptDecl>();
        for (usize index = 0; index < declarations.size(); ++index) {
            if (declarations[index].name == name) {
                return Expr::ID{CinnabarAST::kind<ConceptDecl>(), Expr::Index{static_cast<u32>(index + 1)}};
            }
        }
        return std::nullopt;
    }

    std::optional<ir::Class::ID> class_entity(Expr::ID syntax) const {
        const auto found = _class_ids.find(get<ClassDecl>(_ast, syntax).symbol);
        return found == _class_ids.end() ? std::nullopt : std::optional<ir::Class::ID>(found->second);
    }

    std::optional<ir::Concept::ID> concept_entity(Expr::ID syntax) const {
        if (syntax.kind != CinnabarAST::kind<ConceptDecl>()) {
            return std::nullopt;
        }
        const auto& declarations = _ast.pool<ConceptDecl>();
        if (!syntax.index || syntax.index.index() >= declarations.size()) {
            return std::nullopt;
        }
        return ir::Concept::ID{static_cast<u32>(syntax.index.index() + 1)};
    }

    std::optional<TemplateParameterPattern> template_parameter_pattern(const FunctionDecl& function, FunctionDecl::ID function_id,
                                                                       TemplateParameterId id) const {
        if (function.owner_class) {
            const auto owner_id = class_declaration(*function.owner_class, function.name_span);
            if (owner_id) {
                const ClassDecl& owner = get<ClassDecl>(_ast, *owner_id);
                const auto owner_entity = class_entity(*owner_id);
                if (!owner_entity) {
                    return std::nullopt;
                }
                for (usize index = 0; index < owner.template_parameters.size(); ++index) {
                    if (owner.template_parameters[index].id == id) {
                        return TemplateParameterPattern{TemplateParameterPattern::Scope::enclosing_class,
                                                        *owner_entity,
                                                        {},
                                                        index,
                                                        owner.template_parameters[index].is_pack};
                    }
                }
            }
        }
        for (usize index = 0; index < function.template_parameters.size(); ++index) {
            if (function.template_parameters[index].id == id) {
                ir::Class::ID owner{};
                if (function.owner_class) {
                    if (const auto owner_id = class_declaration(*function.owner_class, function.name_span)) {
                        const auto owner_entity = class_entity(*owner_id);
                        if (!owner_entity) {
                            return std::nullopt;
                        }
                        owner = *owner_entity;
                    }
                }
                return TemplateParameterPattern{TemplateParameterPattern::Scope::function, owner, function_id, index,
                                                function.template_parameters[index].is_pack};
            }
        }
        return std::nullopt;
    }

    std::optional<bool> equivalent_template_parameters(const TemplateParameterPattern& left, const FunctionIdentityContext& left_context,
                                                       const TemplateParameterPattern& right,
                                                       const FunctionIdentityContext& right_context) const {
        if (left.scope != right.scope || left.enclosing_class != right.enclosing_class || left.position != right.position ||
            left.is_pack != right.is_pack) {
            return false;
        }
        if (left.scope == TemplateParameterPattern::Scope::enclosing_class) {
            return static_cast<bool>(left.enclosing_class);
        }
        if (left.owner_function == left_context.declaration && right.owner_function == right_context.declaration &&
            left.owner_function == right.owner_function) {
            return true;
        }
        if (left.owner_function != left_context.declaration || right.owner_function != right_context.declaration || !left_context.function ||
            !right_context.function) {
            return std::nullopt;
        }
        const FunctionDecl& left_function = *left_context.function;
        const FunctionDecl& right_function = *right_context.function;
        if (left_function.name != right_function.name || left_function.form != right_function.form ||
            left_function.template_parameters.size() != right_function.template_parameters.size()) {
            return std::nullopt;
        }
        for (usize index = 0; index < left_function.template_parameters.size(); ++index) {
            if (left_function.template_parameters[index].is_pack != right_function.template_parameters[index].is_pack) {
                return std::nullopt;
            }
        }
        if (left_function.owner_class.has_value() != right_function.owner_class.has_value()) {
            return std::nullopt;
        }
        if (left_function.owner_class) {
            const auto left_owner = _class_ids.find(*left_function.owner_class);
            const auto right_owner = _class_ids.find(*right_function.owner_class);
            if (left_owner == _class_ids.end() || right_owner == _class_ids.end()) {
                return std::nullopt;
            }
            if (left_owner->second != right_owner->second) {
                return false;
            }
        }
        return true;
    }

    std::optional<bool> equivalent_type_patterns(const TypePatternIdentity& left, const FunctionIdentityContext& left_context,
                                                 const TypePatternIdentity& right, const FunctionIdentityContext& right_context) const {
        if (left.base_kind != right.base_kind || left.builtin != right.builtin || left.intrinsic_type != right.intrinsic_type ||
            left.pointer_depth != right.pointer_depth ||
            left.reference_kind != right.reference_kind || left.qualifiers != right.qualifiers ||
            left.binding_constness != right.binding_constness || left.array_extents != right.array_extents ||
            left.template_pack_expansion != right.template_pack_expansion ||
            left.template_parameter.has_value() != right.template_parameter.has_value() ||
            left.class_entity.has_value() != right.class_entity.has_value() || left.type_arguments.size() != right.type_arguments.size()) {
            return false;
        }
        if (left.template_parameter) {
            const auto equivalent =
                equivalent_template_parameters(*left.template_parameter, left_context, *right.template_parameter, right_context);
            if (!equivalent || !*equivalent) {
                return equivalent;
            }
        } else if (left.class_entity) {
            if (*left.class_entity != *right.class_entity) {
                return false;
            }
        } else if (left.symbol != right.symbol) {
            return false;
        }
        for (usize index = 0; index < left.type_arguments.size(); ++index) {
            const auto equivalent =
                equivalent_type_patterns(left.type_arguments[index], left_context, right.type_arguments[index], right_context);
            if (!equivalent || !*equivalent) {
                return equivalent;
            }
        }
        return true;
    }

    std::optional<TypePatternIdentity> type_pattern(const TypeSyntax& type, const FunctionDecl& function, FunctionDecl::ID function_id,
                                                    core::SourceSpan use) const {
        TypePatternIdentity pattern;
        pattern.base_kind = type.base_kind;
        pattern.builtin = type.builtin;
        pattern.symbol = type.symbol;
        pattern.intrinsic_type = type.intrinsic_type;
        pattern.pointer_depth = type.pointer_depth;
        pattern.reference_kind = type.reference_kind;
        if (type.qualifiers != TypeQualifiers{}) {
            pattern.qualifiers = type.qualifiers;
        }
        pattern.binding_constness = type.binding_constness;
        pattern.array_extents = type.array_extents;
        pattern.template_pack_expansion = type.template_pack_expansion;
                if (type.base_kind == TypeSyntax::BaseKind::template_parameter && type.template_parameter) {
            pattern.template_parameter = template_parameter_pattern(function, function_id, *type.template_parameter);
            if (!pattern.template_parameter) {
                return std::nullopt;
            }
        } else if (type.base_kind == TypeSyntax::BaseKind::named && type.symbol) {
            const auto declaration = class_declaration(type.symbol, use);
            if (!declaration || !class_entity(*declaration)) {
                return std::nullopt;
            }
            pattern.class_entity = class_entity(*declaration);
        }
        pattern.type_arguments.reserve(type.type_arguments.size());
        for (const TypeSyntax& argument : type.type_arguments) {
            const auto nested = type_pattern(argument, function, function_id, use);
            if (!nested) {
                return std::nullopt;
            }
            pattern.type_arguments.push_back(*nested);
        }
        return pattern;
    }

    std::optional<TypePatternIdentity> type_pattern(const ir::TypePattern& type, const FunctionIdentityContext& context) const {
        if (!context.function) {
            return std::nullopt;
        }
        TypePatternIdentity pattern;
        pattern.pointer_depth = type.pointer_depth;
        pattern.reference_kind = type.reference_kind;
        pattern.qualifiers = type.qualifiers;
        pattern.array_extents = type.array_extents;
        if (const auto* parameter = std::get_if<TemplateParameterId>(&type.base)) {
            pattern.base_kind = TypeSyntax::BaseKind::template_parameter;
            pattern.template_parameter = template_parameter_pattern(*context.function, context.declaration, *parameter);
            if (!pattern.template_parameter) {
                return std::nullopt;
            }
        } else {
            const ir::Type* base = _program.find_type(std::get<ir::Type::ID>(type.base));
            if (base == nullptr) {
                return std::nullopt;
            }
            switch (base->kind) {
            case ir::TypeKind::builtin:
                pattern.base_kind = TypeSyntax::BaseKind::builtin;
                pattern.builtin = base->builtin;
                break;
            case ir::TypeKind::null_pointer:
                pattern.base_kind = TypeSyntax::BaseKind::null_pointer;
                break;
            case ir::TypeKind::class_type: {
                pattern.base_kind = TypeSyntax::BaseKind::named;
                if (!base->class_type) {
                    return std::nullopt;
                }
                const ir::Class* class_type = _program.find_class(*base->class_type);
                if (class_type == nullptr) {
                    return std::nullopt;
                }
                pattern.class_entity = *base->class_type;
                pattern.symbol = class_type->symbol;
                break;
            }
            case ir::TypeKind::intrinsic:
                pattern.base_kind = TypeSyntax::BaseKind::intrinsic;
                pattern.intrinsic_type = base->intrinsic_type;
                break;
            case ir::TypeKind::tagged_result:
                break;
            case ir::TypeKind::template_parameter:
                pattern.base_kind = TypeSyntax::BaseKind::template_parameter;
                if (!base->template_parameter) {
                    return std::nullopt;
                }
                pattern.template_parameter = template_parameter_pattern(*context.function, context.declaration, *base->template_parameter);
                if (!pattern.template_parameter) {
                    return std::nullopt;
                }
                break;
            case ir::TypeKind::unresolved:
                return std::nullopt;
            }
        }
        pattern.type_arguments.reserve(type.type_arguments.size());
        for (const ir::TypePattern& argument : type.type_arguments) {
            const auto nested = type_pattern(argument, context);
            if (!nested) {
                return std::nullopt;
            }
            pattern.type_arguments.push_back(*nested);
        }
        pattern.result_alternatives.reserve(type.result_alternatives.size());
        for (const ir::TypePattern& alternative : type.result_alternatives) {
            const auto nested = type_pattern(alternative, context);
            if (!nested) {
                return std::nullopt;
            }
            pattern.result_alternatives.push_back(*nested);
        }
        return pattern;
    }

    std::optional<ConstraintAtomIdentity> constraint_atom(ir::Concept::ID semantic_entity, std::span<const TypeSyntax> source_arguments,
                                                          const FunctionIdentityContext& context, core::SourceSpan use) const {
        if (!context.function || !semantic_entity || semantic_entity.index() >= _ast.pool<ConceptDecl>().size()) {
            return std::nullopt;
        }
        const FunctionDecl& function = *context.function;
        const auto& declarations = _ast.pool<ConceptDecl>();
        const ConceptDecl& declaration = declarations[semantic_entity.index()];

        const auto pack_parameter = std::find_if(declaration.template_parameters.begin(), declaration.template_parameters.end(),
                                                 [](const TemplateParameterDecl& parameter) { return parameter.is_pack; });
        const usize fixed_count = static_cast<usize>(std::distance(declaration.template_parameters.begin(), pack_parameter));
        if (pack_parameter == declaration.template_parameters.end() && source_arguments.size() > declaration.template_parameters.size()) {
            return std::nullopt;
        }
        const usize supplied_fixed = std::min(source_arguments.size(), fixed_count);
        template_detail::TypeSubstitution substitution;
        template_detail::TypePackSubstitution pack_substitution;
        std::vector<TypeSyntax> arguments;
        arguments.reserve(declaration.template_parameters.size());
        for (usize index = 0; index < supplied_fixed; ++index) {
            arguments.push_back(source_arguments[index]);
            substitution.emplace(declaration.template_parameters[index].id, arguments.back());
        }
        for (usize index = supplied_fixed; index < fixed_count; ++index) {
            if (!declaration.template_parameters[index].default_type) {
                return std::nullopt;
            }
            TypeSyntax argument = *declaration.template_parameters[index].default_type;
            if (!template_detail::substitute_type(argument, substitution, pack_substitution)) {
                return std::nullopt;
            }
            arguments.push_back(std::move(argument));
            substitution.emplace(declaration.template_parameters[index].id, arguments.back());
        }
        if (pack_parameter != declaration.template_parameters.end()) {
            std::vector<TypeSyntax> pack_arguments;
            pack_arguments.assign(source_arguments.begin() + static_cast<std::ptrdiff_t>(supplied_fixed), source_arguments.end());
            pack_substitution.emplace(pack_parameter->id, pack_arguments);
            arguments.insert(arguments.end(), pack_arguments.begin(), pack_arguments.end());
        } else if (arguments.size() < declaration.template_parameters.size()) {
            for (usize index = arguments.size(); index < declaration.template_parameters.size(); ++index) {
                if (!declaration.template_parameters[index].default_type) {
                    return std::nullopt;
                }
                TypeSyntax argument = *declaration.template_parameters[index].default_type;
                if (!template_detail::substitute_type(argument, substitution, pack_substitution)) {
                    return std::nullopt;
                }
                arguments.push_back(std::move(argument));
                substitution.emplace(declaration.template_parameters[index].id, arguments.back());
            }
        }
        ConstraintAtomIdentity atom;
        atom.concept_declaration = semantic_entity;
        atom.arguments.reserve(arguments.size());
        for (const TypeSyntax& argument : arguments) {
            const auto pattern = type_pattern(argument, function, context.declaration, use);
            if (!pattern) {
                return std::nullopt;
            }
            atom.arguments.push_back(*pattern);
        }
        return atom;
    }

    std::optional<ConstraintAtomIdentity> constraint_atom(const ConstraintExpression& expression,
                                                          const FunctionIdentityContext& context) const {
        if (!expression.predicate) {
            return std::nullopt;
        }
        Expr::ID syntax;
        std::span<const TypeSyntax> arguments;
        if (const auto* named = std::get_if<NamedConceptReference>(&*expression.predicate)) {
            if (named->qualified_name.size() != 1) {
                return std::nullopt;
            }
            const auto declaration = concept_declaration(named->qualified_name.front(), expression.span);
            if (!declaration) {
                return std::nullopt;
            }
            syntax = *declaration;
            arguments = named->type_arguments;
        } else {
            const InlineConceptReference& inline_concept = std::get<InlineConceptReference>(*expression.predicate);
            if (!inline_concept.definition || inline_concept.definition.kind != CinnabarAST::kind<ConceptDecl>()) {
                return std::nullopt;
            }
            syntax = inline_concept.definition;
            arguments = inline_concept.captured_arguments;
        }
        const auto declaration = std::optional<Expr::ID>(syntax);
        const auto entity = declaration ? concept_entity(*declaration) : std::nullopt;
        return entity ? constraint_atom(*entity, arguments, context, expression.span) : std::nullopt;
    }

    std::shared_ptr<const ConstraintFormulaView> constraint_formula(const ConstraintExpression& expression,
                                                                    const std::shared_ptr<const FunctionIdentityContext>& context,
                                                                    usize depth) const {
        auto result = std::make_shared<ConstraintFormulaView>();
        result->context_owner = context;
        if (depth > 256) {
            result->kind = ConstraintFormulaView::Kind::invalid;
            return result;
        }
        if (expression.kind == ConstraintExpression::Kind::predicate) {
            if (!expression.predicate) {
                result->kind = ConstraintFormulaView::Kind::invalid;
                return result;
            }
            const auto atom = constraint_atom(expression, *context);
            if (!atom) {
                result->kind = ConstraintFormulaView::Kind::invalid;
                return result;
            }
            auto atom_owner = std::make_shared<ConstraintAtomIdentity>(*atom);
            result->kind = ConstraintFormulaView::Kind::predicate;
            result->atom.identity = atom_owner.get();
            result->atom.context = context.get();
            result->identity_owner = std::move(atom_owner);
            return result;
        }
        if (!expression.left || !expression.right) {
            result->kind = ConstraintFormulaView::Kind::invalid;
            return result;
        }
        result->kind = expression.kind == ConstraintExpression::Kind::conjunction ? ConstraintFormulaView::Kind::conjunction
                                                                                  : ConstraintFormulaView::Kind::disjunction;
        result->left = constraint_formula(*expression.left, context, depth + 1);
        result->right = constraint_formula(*expression.right, context, depth + 1);
        return result;
    }

    std::shared_ptr<const ConstraintFormulaView> constraint_formula(const FunctionDecl& function,
                                                                    const std::shared_ptr<const FunctionIdentityContext>& context) const {
        if (!function.constraint) {
            auto result = std::make_shared<ConstraintFormulaView>();
            result->context_owner = context;
            return result;
        }
        return constraint_formula(*function.constraint, context, 0);
    }

    const CinnabarAST& _ast;
    const DeclarationVisibilityIndex* _visibility;
    const ClassIds& _class_ids;
    const ir::Program& _program;
};

struct FunctionEntityRecord {
    FunctionEntity::ID id;
    PrimaryFunctionSignature signature;
    FunctionDecl::ID primary_declaration;
    std::vector<FunctionDecl::ID> declarations;
    std::vector<SourceDecl::ID> occurrences;
    bool resolved = true;
};
class FunctionEntityIndex {
  public:
    FunctionEntityIndex(CinnabarAST& ast, const DeclarationCatalog& catalog, const DeclarationScopeIndex& scopes, const ClassIds& class_ids,
                        const ir::Program& program, const DeclarationVisibilityIndex* visibility)
        : _ast(ast), _declaration_by_function(ast.pool<FunctionDecl>().size()),
          _unresolved_by_function(ast.pool<FunctionDecl>().size(), false) {
        FunctionDeclarationIdentityService identity(ast, visibility, class_ids, program);
        for (const SourceDecl& occurrence : catalog.occurrences()) {
            if (occurrence.kind == DeclarationKind::function && occurrence.syntax.kind == CinnabarAST::kind<FunctionDecl>() &&
                occurrence.syntax.index && occurrence.syntax.index.index() < _ast.pool<FunctionDecl>().size()) {
                _ast.pool<FunctionDecl>()[occurrence.syntax.index.index()].declaration_entity.reset();
            }
        }
        for (const SourceDecl& occurrence : catalog.occurrences()) {
            if (occurrence.kind != DeclarationKind::function || occurrence.syntax.kind != CinnabarAST::kind<FunctionDecl>()) {
                continue;
            }
            const FunctionDecl::ID function_id{static_cast<u32>(occurrence.syntax.index.index() + 1)};
            if (!function_id || function_id.index() >= _ast.pool<FunctionDecl>().size()) {
                continue;
            }
            FunctionDecl& function = _ast.pool<FunctionDecl>()[function_id.index()];
            const auto namespace_scope = scopes.scope_for(occurrence.id);
            if (!namespace_scope) {
                _unresolved_by_function[function_id.index()] = true;
                continue;
            }

            FunctionDeclarationScope scope;
            scope.namespace_scope = *namespace_scope;
            scope.access = occurrence.member_access.value_or(MemberAccess::none);
            if (occurrence.owning_class_occurrence) {
                const SourceDecl* owner_occurrence = catalog.find(*occurrence.owning_class_occurrence);
                if (owner_occurrence == nullptr || owner_occurrence->kind != DeclarationKind::class_type) {
                    _unresolved_by_function[function_id.index()] = true;
                    continue;
                }
                const ClassDecl& owner = get<ClassDecl>(_ast, owner_occurrence->syntax);
                const auto owner_entity = class_ids.find(owner.symbol);
                if (owner_entity == class_ids.end()) {
                    _unresolved_by_function[function_id.index()] = true;
                    continue;
                }
                scope.owner_class = owner_entity->second;
            }

            const auto signature = identity.primary_function_signature(function, function_id, scope, occurrence.key);
            if (!signature) {
                _unresolved_by_function[function_id.index()] = true;
                continue;
            }

            std::optional<usize> matching_entity;
            bool comparison_unknown = false;
            for (usize index = 0; index < _entities.size(); ++index) {
                FunctionEntityRecord& entity = _entities[index];
                const FunctionDecl& primary = _ast.pool<FunctionDecl>().at(entity.primary_declaration.index());
                const auto same_signature = identity.equivalent_primary_function_signatures(
                    entity.signature, primary, entity.primary_declaration, *signature, function, function_id);
                if (!same_signature) {
                    comparison_unknown = true;
                    _unresolved_by_function[function_id.index()] = true;
                    entity.resolved = false;
                    for (const FunctionDecl::ID declaration : entity.declarations) {
                        _unresolved_by_function[declaration.index()] = true;
                        _declaration_by_function[declaration.index()].reset();
                    }
                    continue;
                }
                if (!*same_signature) {
                    continue;
                }

                if (!entity.resolved) {
                    comparison_unknown = true;
                    _unresolved_by_function[function_id.index()] = true;
                    continue;
                }

                const auto same_constraints = identity.equivalent_constraints(primary, entity.primary_declaration, function, function_id);
                if (!same_constraints) {
                    comparison_unknown = true;
                    _unresolved_by_function[function_id.index()] = true;
                    entity.resolved = false;
                    for (const FunctionDecl::ID declaration : entity.declarations) {
                        _unresolved_by_function[declaration.index()] = true;
                        _declaration_by_function[declaration.index()].reset();
                    }
                    continue;
                }
                if (*same_constraints) {
                    matching_entity = index;
                    break;
                }
            }

            if (comparison_unknown) {
                continue;
            }
            if (!matching_entity) {
                if (_entities.size() >= std::numeric_limits<u32>::max()) {
                    _unresolved_by_function[function_id.index()] = true;
                    continue;
                }
                const FunctionEntity::ID id{static_cast<u32>(_entities.size() + 1)};
                _entities.push_back(FunctionEntityRecord{id, *signature, function_id, {function_id}, {occurrence.id}, true});
                matching_entity = _entities.size() - 1;
            } else {
                FunctionEntityRecord& entity = _entities[*matching_entity];
                entity.declarations.push_back(function_id);
                entity.occurrences.push_back(occurrence.id);
            }

            const FunctionEntityRecord& entity = _entities[*matching_entity];
            _declaration_by_function[function_id.index()] = entity.id;
            function.declaration_entity = entity.id;
        }
    }

    const FunctionEntityRecord* find(FunctionEntity::ID id) const noexcept {
        if (!id || id.index() >= _entities.size()) {
            return nullptr;
        }
        return &_entities[id.index()];
    }

    std::optional<FunctionEntity::ID> entity_for(FunctionDecl::ID declaration) const noexcept {
        if (!declaration || declaration.index() >= _declaration_by_function.size() || _unresolved_by_function[declaration.index()]) {
            return std::nullopt;
        }
        return _declaration_by_function[declaration.index()];
    }

    bool unresolved(FunctionDecl::ID declaration) const noexcept {
        return declaration && declaration.index() < _unresolved_by_function.size() && _unresolved_by_function[declaration.index()];
    }

  private:
    CinnabarAST& _ast;
    std::vector<FunctionEntityRecord> _entities;
    std::vector<std::optional<FunctionEntity::ID>> _declaration_by_function;
    std::vector<bool> _unresolved_by_function;
};

enum class FunctionEntityResolutionState : unsigned char { available, unavailable, invalid };

struct FunctionEntityResolution {
    FunctionEntityResolutionState state = FunctionEntityResolutionState::unavailable;
    std::optional<FunctionEntity::ID> entity;
};
FunctionEntityResolution resolve_function_entity(const CinnabarAST& ast, FunctionDecl::ID declaration);

} // namespace intermediate::detail
