#include "intermediate/semantic.hpp"
#include "intermediate/cinnabar_ast.hpp"

#include "core/diagnostic.hpp"
#include "core/integer_type.hpp"
#include "expr/assignment.hpp"
#include "expr/binary.hpp"
#include "expr/call.hpp"
#include "expr/class.hpp"
#include "expr/concept.hpp"
#include "expr/conditional.hpp"
#include "expr/external_function.hpp"
#include "expr/function.hpp"
#include "expr/integer.hpp"
#include "expr/member.hpp"
#include "expr/name.hpp"
#include "expr/new.hpp"
#include "expr/return.hpp"
#include "expr/string.hpp"
#include "expr/unary.hpp"
#include "expr/variable.hpp"
#include "intermediate/constant_expression.hpp"
#include "intermediate/constraint_logic.hpp"
#include "intermediate/declaration_visibility.hpp"
#include "intermediate/ir/canonical_type.hpp"
#include "intermediate/ir/program.hpp"
#include "intermediate/ir/body_verifier.hpp"
#include "intermediate/ir/source_lowering.hpp"
#include "intermediate/template_instantiation.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <format>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

namespace intermediate {

    using core::BuiltinType;

    namespace detail {
        using ClassDeclarations = std::unordered_map<frontend::Token::Symbol, const ClassDecl*, frontend::Token::Symbol::Hash>;

        using ClassIds = std::unordered_map<frontend::Token::Symbol, ir::Class::ID, frontend::Token::Symbol::Hash>;
        using ClassEntityIds = std::unordered_map<frontend::Token::Symbol, ClassEntity::ID, frontend::Token::Symbol::Hash>;

        struct ParameterSignature {
            ir::Type::ID type;
            std::vector<BindingConstness> binding_constness;
            bool requires_mutable_access = false;
            bool operator==(const ParameterSignature&) const = default;
        };

        struct FunctionSignature {
            std::optional<ir::Class::ID> owner;
            std::optional<ir::Type::ID> type_associated_owner;
            frontend::Token::Symbol name;
            MemberAccess access = MemberAccess::none;
            FunctionForm form = OrdinaryFunctionForm{};
            std::vector<ParameterSignature> parameters;
            bool has_object_parameter = false;
            bool object_is_mutable = false;
            bool is_variadic = false;
            usize template_parameter_count = 0;
            std::optional<FunctionEntity::ID> declaration_entity;
            bool operator==(const FunctionSignature&) const = default;
        };

        using ir::CanonicalTypeKey;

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

        struct FunctionSignatureHash {
            usize operator()(const FunctionSignature& signature) const noexcept {
                usize result = frontend::Token::Symbol::Hash{}(signature.name);
                combine(result, signature.owner ? ir::Class::ID::Hash{}(*signature.owner) : 0);
                combine(result, signature.type_associated_owner ? ir::Type::ID::Hash{}(*signature.type_associated_owner) : 0);
                combine(result, static_cast<usize>(signature.access));
                combine(result, signature.form.index());
                if (const auto* token_operator = std::get_if<TokenOperatorFunctionForm>(&signature.form)) {
                    combine(result, static_cast<usize>(token_operator->token));
                }
                combine(result, signature.has_object_parameter);
                combine(result, signature.object_is_mutable);
                combine(result, signature.is_variadic);
                combine(result, signature.template_parameter_count);
                combine(result, signature.declaration_entity ? FunctionEntity::ID::Hash{}(*signature.declaration_entity) : 0);
                for (const ParameterSignature& parameter : signature.parameters) {
                    combine(result, ir::Type::ID::Hash{}(parameter.type));
                    for (const BindingConstness binding : parameter.binding_constness) {
                        combine(result, static_cast<usize>(binding));
                    }
                    combine(result, parameter.requires_mutable_access);
                }
                return result;
            }

          private:
            static void combine(usize& seed, usize value) noexcept { seed ^= value + static_cast<usize>(0x9e3779b9) + (seed << 6) + (seed >> 2); }
        };

        class TypeIdentity {
          public:
            TypeIdentity(ir::Program& program, const ClassIds& class_ids, const StringInterner& interner)
                : program(program), class_ids(class_ids), interner(interner) {}

            ir::Type::ID intern(const TypeSyntax& syntax) {
                ir::Type type;
                if (syntax.is_null_pointer) {
                    type.kind = ir::TypeKind::null_pointer;
                } else if (syntax.template_parameter) {
                    type.kind = ir::TypeKind::template_parameter;
                    type.template_parameter = syntax.template_parameter;
                } else if (syntax.intrinsic_type) {
                    type.kind = ir::TypeKind::intrinsic;
                    type.intrinsic_type = syntax.intrinsic_type;
                    type.type_arguments.reserve(syntax.type_arguments.size());
                    for (const TypeSyntax& argument : syntax.type_arguments) {
                        type.type_arguments.push_back(intern(argument));
                    }
                } else if (const auto class_type = class_ids.find(syntax.symbol); class_type != class_ids.end()) {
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
                    type.kind = syntax.builtin != BuiltinType::none ? ir::TypeKind::builtin : ir::TypeKind::unresolved;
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
                    result.is_null_pointer = true;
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
                    result.intrinsic_type = type->intrinsic_type;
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
            BuiltinType builtin = BuiltinType::none;
            bool is_null_pointer = false;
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
                if (left.builtin != right.builtin || left.is_null_pointer != right.is_null_pointer || left.intrinsic_type != right.intrinsic_type || left.pointer_depth != right.pointer_depth ||
                    left.reference_kind != right.reference_kind || left.qualifiers != right.qualifiers ||
                    left.binding_constness != right.binding_constness || left.array_extents != right.array_extents ||
                    left.template_pack_expansion != right.template_pack_expansion ||
                    left.has_template_argument_list != right.has_template_argument_list ||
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
                pattern.builtin = type.builtin;
                pattern.is_null_pointer = type.is_null_pointer;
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
                pattern.has_template_argument_list = type.has_template_argument_list;
                if (type.template_parameter) {
                    pattern.template_parameter = template_parameter_pattern(function, function_id, *type.template_parameter);
                    if (!pattern.template_parameter) {
                        return std::nullopt;
                    }
                } else if (type.builtin == BuiltinType::none && !type.intrinsic_type && type.symbol) {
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
                        pattern.builtin = base->builtin;
                        break;
                    case ir::TypeKind::null_pointer:
                        pattern.is_null_pointer = true;
                        break;
                    case ir::TypeKind::class_type: {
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
                        pattern.intrinsic_type = base->intrinsic_type;
                        break;
                    case ir::TypeKind::tagged_result:
                        break;
                    case ir::TypeKind::template_parameter:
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
        FunctionEntityResolution resolve_function_entity(const CinnabarAST& ast, FunctionDecl::ID declaration) {
            std::vector<FunctionDecl::ID> active_declarations;
            const auto resolve = [&](const auto& self, FunctionDecl::ID current) -> FunctionEntityResolution {
                const auto& declarations = ast.pool<FunctionDecl>();
                if (!current || current.index() >= declarations.size()) {
                    return {FunctionEntityResolutionState::invalid, std::nullopt};
                }
                if (std::find(active_declarations.begin(), active_declarations.end(), current) != active_declarations.end()) {
                    return {FunctionEntityResolutionState::invalid, std::nullopt};
                }
                active_declarations.push_back(current);
                struct PopDeclaration {
                    std::vector<FunctionDecl::ID>& declarations;
                    ~PopDeclaration() { declarations.pop_back(); }
                } pop{active_declarations};

                const FunctionDecl& function = declarations[current.index()];
                std::optional<FunctionEntity::ID> entity;
                const auto include = [&](FunctionEntityResolution resolution) -> FunctionEntityResolutionState {
                    if (resolution.state != FunctionEntityResolutionState::available || !resolution.entity) {
                        return resolution.state;
                    }
                    if (entity && *entity != *resolution.entity) {
                        return FunctionEntityResolutionState::invalid;
                    }
                    entity = resolution.entity;
                    return FunctionEntityResolutionState::available;
                };

                if (function.class_method_origin) {
                    const ClassMethodSpecializationOrigin& origin = *function.class_method_origin;
                    if (!origin.primary_entity || !origin.source_function) {
                        return {FunctionEntityResolutionState::invalid, std::nullopt};
                    }
                    entity = origin.primary_entity;
                    const FunctionEntityResolution source_entity = self(self, origin.source_function);
                    const FunctionEntityResolutionState source_state = include(source_entity);
                    if (source_state != FunctionEntityResolutionState::available) {
                        return {source_state, std::nullopt};
                    }
                }

                if (!function.class_method_origin) {
                    if (!function.declaration_entity) {
                        return {FunctionEntityResolutionState::unavailable, std::nullopt};
                    }
                    if (!*function.declaration_entity) {
                        return {FunctionEntityResolutionState::invalid, std::nullopt};
                    }
                    entity = function.declaration_entity;
                } else if (function.declaration_entity) {
                    const FunctionEntityResolutionState declaration_state =
                        include(FunctionEntityResolution{FunctionEntityResolutionState::available, function.declaration_entity});
                    if (declaration_state != FunctionEntityResolutionState::available) {
                        return {declaration_state, std::nullopt};
                    }
                }

                return entity ? FunctionEntityResolution{FunctionEntityResolutionState::available, entity}
                              : FunctionEntityResolution{FunctionEntityResolutionState::unavailable, std::nullopt};
            };
            return resolve(resolve, declaration);
        }

        struct TemplateInstantiationRequest {
            FunctionDecl::ID origin;
            Expr::ID source_declaration;
            std::vector<CanonicalTypeKey> canonical_arguments;
            std::optional<CanonicalTypeKey> type_associated_owner;
            std::vector<ir::Type::ID> type_arguments;
            ClassEntity::ID primary_class;
            std::vector<CanonicalTypeKey> class_arguments;
            std::vector<ir::Type::ID> class_type_arguments;
            bool class_member_template = false;
            template_detail::TypeSubstitution substitution;
            std::vector<TypeSyntax> arguments;
            std::string link_name;
            FunctionEntity::ID entity;
            LookupPoint definition_lookup;
            core::SourceSpan use_span;
        };

        struct FunctionBodySemanticView {
            FunctionDecl& source;
            FunctionDecl::Name name;
            core::SourceSpan name_span;
            std::optional<FunctionDecl::Name> owner_class;
            std::optional<TypeSyntax> type_associated_owner;
            FunctionBodyValidation body_validation;
            std::optional<ClassMethodSpecializationOrigin> class_method_origin;
            std::vector<TypeSyntax> template_arguments;
            const std::vector<TemplateParameterDecl>& template_parameters;
            const std::optional<ConstraintExpression>& constraint;
            TypeSyntax return_type;
            std::vector<TypeSyntax> return_alternatives;
            std::vector<FunctionParameter> parameters;
            std::vector<MemberInitializer>& member_initializers;
            std::vector<MemberInitializationPlan> member_initialization_plan;
            std::vector<BaseInitializer>& base_initializers;
            std::vector<BaseInitializationPlan> base_initialization_plan;
            std::vector<Expr::ID>& body;
            bool valid = true;

            FunctionBodySemanticView(FunctionDecl& declaration, const template_detail::TypeSubstitution* substitution,
                                     const std::vector<TypeSyntax>* concrete_arguments)
                : source(declaration), name(declaration.name), name_span(declaration.name_span), owner_class(declaration.owner_class),
                  type_associated_owner(declaration.type_associated_owner),
                  body_validation(declaration.body_validation), class_method_origin(declaration.class_method_origin),
                  template_arguments(concrete_arguments != nullptr ? *concrete_arguments : declaration.template_arguments),
                  template_parameters(declaration.template_parameters), constraint(declaration.constraint),
                  return_type(declaration.return_type), return_alternatives(declaration.return_alternatives),
                  parameters(declaration.parameters), member_initializers(declaration.member_initializers),
                  base_initializers(declaration.base_initializers), body(declaration.body) {
                if (substitution != nullptr) {
                    valid = template_detail::substitute_type(return_type, *substitution);
                    if (type_associated_owner) {
                        valid = template_detail::substitute_type(*type_associated_owner, *substitution) && valid;
                    }
                    for (TypeSyntax& alternative : return_alternatives) {
                        valid = template_detail::substitute_type(alternative, *substitution) && valid;
                    }
                    for (FunctionParameter& parameter : parameters) {
                        valid = template_detail::substitute_type(parameter.type, *substitution) && valid;
                    }
                }
            }

            bool is_definition() const noexcept { return source.is_definition(); }
            bool is_constructor() const noexcept { return source.is_constructor(); }
            bool is_destructor() const noexcept { return source.is_destructor(); }
        };

        struct ActiveFunctionInstanceContext {
            FunctionDecl::ID source_declaration;
            ir::FunctionInstance::ID instance;
            const template_detail::TypeSubstitution* substitution = nullptr;
            const std::vector<TypeSyntax>* concrete_arguments = nullptr;
        };

        enum class SemanticWorkKind : unsigned char { function_template, class_method_body, member_function_template };
        enum class SemanticWorkState : unsigned char { pending, in_progress, materialized, analyzed, failed };

        struct SemanticWorkKey {
            SemanticWorkKind kind = SemanticWorkKind::function_template;
            FunctionEntity::ID entity;
            ClassEntity::ID primary_class;
            std::vector<CanonicalTypeKey> class_arguments;
            std::vector<CanonicalTypeKey> function_arguments;
            std::optional<CanonicalTypeKey> type_associated_owner;
            LookupPoint definition_lookup;

            bool operator==(const SemanticWorkKey&) const = default;
        };

        struct DeferredMethodBodyRequest {
            FunctionDecl::ID specialized_function;
        };

        using SemanticWorkPayload = std::variant<TemplateInstantiationRequest, DeferredMethodBodyRequest>;

        struct SemanticWorkItem {
            ir::FunctionInstance::ID function_instance;
            SemanticWorkKey key;
            SemanticWorkState state = SemanticWorkState::pending;
            SemanticWorkPayload payload;
            FunctionDecl::ID materialized_function;
            core::SourceSpan use_span;
        };

        class SemanticWorkRegistry {
          public:
            usize request(ir::FunctionInstance::ID function_instance, SemanticWorkKey key, SemanticWorkPayload payload, core::SourceSpan use_span) {
                if (const auto found = _by_instance.find(function_instance); found != _by_instance.end()) {
                    return found->second;
                }
                const usize index = _items.size();
                _items.push_back(SemanticWorkItem{function_instance, std::move(key), SemanticWorkState::pending, std::move(payload), {}, use_span});
                _by_instance.emplace(function_instance, index);
                return index;
            }

            std::vector<usize> pending_items() const {
                std::vector<usize> pending;
                for (usize index = 0; index < _items.size(); ++index) {
                    if (_items[index].state == SemanticWorkState::pending) {
                        pending.push_back(index);
                    }
                }
                return pending;
            }

            SemanticWorkItem& at(usize index) { return _items.at(index); }
            std::span<SemanticWorkItem> items() noexcept { return _items; }
            bool has_pending() const noexcept {
                return std::any_of(_items.begin(), _items.end(),
                                   [](const SemanticWorkItem& item) { return item.state == SemanticWorkState::pending; });
            }

          private:
            std::vector<SemanticWorkItem> _items;
            std::unordered_map<ir::FunctionInstance::ID, usize, ir::FunctionInstance::ID::Hash> _by_instance;
        };

        inline void add_semantic_error(core::Diagnostics& diagnostics, core::SourceSpan span, std::string message) {
            diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, span, std::move(message));
        }
        core::Diagnostics specialize_class_template_types(CinnabarAST& ast, frontend::TokenBuffer& tokens, ir::Program& program, ClassIds& class_ids,
                                                          usize& specialization_count, const DeclarationVisibilityIndex* declaration_visibility,
                                                          const DeclarationCatalog& source_declarations,
                                                          const DeclarationScopeIndex& declaration_scopes) {
            using ClassKey = CanonicalClassSpecializationKey;
            core::Diagnostics diagnostics;
            StringInterner& interner = tokens.string_interner();
            using AliasMap = std::unordered_map<frontend::Token::Symbol, std::vector<usize>, frontend::Token::Symbol::Hash>;
            AliasMap aliases;
            const auto& alias_declarations = ast.pool<TypeAliasDecl>();
            for (usize index = 0; index < alias_declarations.size(); ++index) {
                const TypeAliasDecl& declaration = alias_declarations[index];
                if (!aliases[declaration.symbol].empty()) {
                    add_semantic_error(diagnostics, declaration.name_span, "Duplicate type alias: " + std::string(interner.find(declaration.name)));
                }
                aliases[declaration.symbol].push_back(index);
            }
            for (const ClassDecl& declaration : ast.pool<ClassDecl>()) {
                if (aliases.contains(declaration.symbol)) {
                    add_semantic_error(diagnostics, declaration.name_span,
                                       "A type alias and class cannot have the same name: " + std::string(interner.find(declaration.name)));
                }
            }

            std::unordered_set<TemplateParameterId, TemplateParameterId::Hash> pack_parameters;
            const auto collect_pack_parameters = [&](const auto& declarations) {
                for (const auto& declaration : declarations) {
                    for (const TemplateParameterDecl& parameter : declaration.template_parameters) {
                        if (parameter.is_pack) {
                            pack_parameters.insert(parameter.id);
                        }
                    }
                }
            };
            collect_pack_parameters(ast.pool<ClassDecl>());
            collect_pack_parameters(ast.pool<TypeAliasDecl>());
            collect_pack_parameters(ast.pool<FunctionDecl>());
            collect_pack_parameters(ast.pool<ConceptDecl>());
            if (!diagnostics.errors.empty()) {
                return diagnostics;
            }

            std::unordered_map<usize, TypeSyntax> resolved_aliases;
            std::unordered_set<usize> active_aliases;
            std::function<bool(TypeSyntax&, core::SourceSpan, usize)> canonicalize_type;
            std::function<std::optional<TypeSyntax>(usize, usize)> resolve_alias;
            resolve_alias = [&](usize index, usize depth) -> std::optional<TypeSyntax> {
                if (const auto found = resolved_aliases.find(index); found != resolved_aliases.end()) {
                    return found->second;
                }
                if (!active_aliases.insert(index).second) {
                    const TypeAliasDecl& declaration = alias_declarations[index];
                    add_semantic_error(diagnostics, declaration.name_span,
                                       "Cyclic type alias involving '" + std::string(interner.find(declaration.name)) + "'");
                    return std::nullopt;
                }
                const TypeAliasDecl& declaration = alias_declarations[index];
                TypeSyntax target = declaration.target;
                if (!canonicalize_type(target, declaration.name_span, depth + 1)) {
                    active_aliases.erase(index);
                    return std::nullopt;
                }
                target.alias_provenance.push_back(TypeAliasDeclId{static_cast<u32>(index + 1)});
                active_aliases.erase(index);
                resolved_aliases.emplace(index, target);
                return target;
            };
            canonicalize_type = [&](TypeSyntax& type, core::SourceSpan span, usize depth) {
                if (depth > 64) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, span, "Type alias expansion depth exceeded");
                    return false;
                }
                for (TypeSyntax& argument : type.type_arguments) {
                    if (!canonicalize_type(argument, span, depth + 1)) {
                        return false;
                    }
                }
                if (type.template_parameter) {
                    if (pack_parameters.contains(*type.template_parameter) && !type.template_pack_expansion) {
                        diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span,
                                                        "A type parameter pack must be expanded in a type argument list");
                        return false;
                    }
                    return true;
                }
                if (type.template_pack_expansion) {
                    diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span, "Only a type parameter pack can be expanded");
                    return false;
                }
                std::optional<usize> alias_index;
                if (declaration_visibility != nullptr && span.file) {
                    const auto visible_aliases = declaration_visibility->visible_candidates(
                        DeclarationKey::named(type.symbol), DeclarationKind::type_alias, LookupPoint{span.file, span.offset});
                    if (!visible_aliases.empty()) {
                        alias_index = visible_aliases.front()->syntax.index.index();
                    }
                } else if (declaration_visibility == nullptr) {
                    const auto alias = aliases.find(type.symbol);
                    if (alias != aliases.end() && !alias->second.empty()) {
                        alias_index = alias->second.front();
                    }
                }
                if (!alias_index) {
                    return true;
                }
                const std::string alias_name = type.name;
                const TypeSyntax usage = type;
                const usize selected_alias_index = *alias_index;
                const TypeAliasDecl& declaration = alias_declarations[selected_alias_index];
                TypeSyntax canonical;
                std::vector<TypeSyntax> resolved_arguments;
                if (declaration.template_parameters.empty()) {
                    if (usage.has_template_argument_list || !usage.type_arguments.empty()) {
                        add_semantic_error(diagnostics, span, "A non-template type alias cannot have type arguments");
                        return false;
                    }
                    auto resolved = resolve_alias(selected_alias_index, depth);
                    if (!resolved) {
                        return false;
                    }
                    canonical = std::move(*resolved);
                } else {
                    const auto pack_parameter = std::find_if(declaration.template_parameters.begin(), declaration.template_parameters.end(),
                                                             [](const TemplateParameterDecl& parameter) { return parameter.is_pack; });
                    const usize fixed_parameter_count = static_cast<usize>(std::distance(declaration.template_parameters.begin(), pack_parameter));
                    if (pack_parameter == declaration.template_parameters.end() &&
                        usage.type_arguments.size() > declaration.template_parameters.size()) {
                        add_semantic_error(diagnostics, span,
                                           std::format("Alias template '{}' accepts at most {} type argument(s)", alias_name,
                                                       declaration.template_parameters.size()));
                        return false;
                    }
                    if (!active_aliases.insert(selected_alias_index).second) {
                        add_semantic_error(diagnostics, span, "Recursive type alias template involving '" + alias_name + "'");
                        return false;
                    }
                    template_detail::TypeSubstitution substitution;
                    template_detail::TypePackSubstitution pack_substitution;
                    const usize explicit_fixed_count = std::min(usage.type_arguments.size(), fixed_parameter_count);
                    resolved_arguments.assign(usage.type_arguments.begin(), usage.type_arguments.begin() + explicit_fixed_count);
                    for (usize index = 0; index < explicit_fixed_count; ++index) {
                        substitution.emplace(declaration.template_parameters[index].id, resolved_arguments[index]);
                    }
                    bool valid = true;
                    for (usize index = resolved_arguments.size(); index < fixed_parameter_count; ++index) {
                        const auto& default_type = declaration.template_parameters[index].default_type;
                        if (!default_type) {
                            add_semantic_error(diagnostics, span,
                                               std::format("Alias template '{}' is missing type argument {}", alias_name, index + 1));
                            valid = false;
                            break;
                        }
                        TypeSyntax argument = *default_type;
                        if (!template_detail::substitute_type(argument, substitution, pack_substitution) ||
                            !canonicalize_type(argument, declaration.name_span, depth + 1)) {
                            valid = false;
                            break;
                        }
                        substitution.emplace(declaration.template_parameters[index].id, argument);
                        resolved_arguments.push_back(std::move(argument));
                    }
                    if (valid && pack_parameter != declaration.template_parameters.end()) {
                        std::vector<TypeSyntax> pack_arguments;
                        pack_arguments.assign(usage.type_arguments.begin() + explicit_fixed_count, usage.type_arguments.end());
                        const TemplateParameterId pack_id = pack_parameter->id;
                        pack_substitution.emplace(pack_id, std::move(pack_arguments));
                        resolved_arguments.insert(resolved_arguments.end(), usage.type_arguments.begin() + explicit_fixed_count,
                                                  usage.type_arguments.end());
                    }
                    if (valid) {
                        canonical = declaration.target;
                        valid = template_detail::substitute_type(canonical, substitution, pack_substitution) &&
                                canonicalize_type(canonical, declaration.name_span, depth + 1);
                    }
                    active_aliases.erase(selected_alias_index);
                    if (!valid) {
                        return false;
                    }
                    canonical.alias_provenance.push_back(TypeAliasDeclId{static_cast<u32>(selected_alias_index + 1)});
                }
                canonical.pointer_depth += usage.pointer_depth;
                canonical.array_extents.insert(canonical.array_extents.end(), usage.array_extents.begin(), usage.array_extents.end());
                if (usage.qualifiers.object_is_const()) {
                    canonical.qualifiers.object_constness = ObjectConstness::const_object;
                }
                if (usage.qualifiers.has_mutable_access()) {
                    canonical.qualifiers.access = AccessQualification::mutable_access;
                }
                if (usage.qualifiers.is_slice()) {
                    canonical.qualifiers.shape = TypeShape::slice;
                }
                if (usage.binding_constness == BindingConstness::const_binding) {
                    canonical.binding_constness = BindingConstness::const_binding;
                }
                canonical.alias_spelling = alias_name;
                canonical.alias_arguments = std::move(resolved_arguments);
                type = std::move(canonical);
                return true;
            };

            for (TypeAliasDecl& declaration : ast.pool<TypeAliasDecl>()) {
                if (!declaration.template_parameters.empty()) {
                    continue;
                }
                for (TemplateParameterDecl& parameter : declaration.template_parameters) {
                    if (parameter.default_type && !canonicalize_type(*parameter.default_type, parameter.span, 0)) {
                        return diagnostics;
                    }
                }
                if (!canonicalize_type(declaration.target, declaration.name_span, 0)) {
                    return diagnostics;
                }
            }
            const auto type_has_template_parameter = [](auto&& self, const TypeSyntax& type) -> bool {
                return type.template_parameter.has_value() || std::any_of(type.type_arguments.begin(), type.type_arguments.end(),
                                                                          [&](const TypeSyntax& argument) { return self(self, argument); });
            };
            for (ClassDecl& declaration : ast.pool<ClassDecl>()) {
                for (TemplateParameterDecl& parameter : declaration.template_parameters) {
                    if (parameter.default_type && !canonicalize_type(*parameter.default_type, parameter.span, 0)) {
                        return diagnostics;
                    }
                }
                for (TypeSyntax& argument : declaration.specialization_arguments) {
                    if (!canonicalize_type(argument, declaration.name_span, 0)) {
                        return diagnostics;
                    }
                }
                for (DataMemberDecl& member : declaration.data_members) {
                    if (!declaration.template_parameters.empty() && type_has_template_parameter(type_has_template_parameter, member.type)) {
                        continue;
                    }
                    if (!canonicalize_type(member.type, member.span, 0)) {
                        return diagnostics;
                    }
                }
            }
            const auto canonicalize_constraint = [&](auto&& self, ConstraintExpression& constraint, core::SourceSpan span) -> bool {
                if (constraint.kind == ConstraintExpression::Kind::predicate) {
                    if (!constraint.predicate) {
                        return false;
                    }
                    const auto canonicalize_arguments = [&](std::vector<TypeSyntax>& arguments) {
                        return std::all_of(arguments.begin(), arguments.end(),
                                           [&](TypeSyntax& argument) { return canonicalize_type(argument, span, 0); });
                    };
                    if (auto* named = std::get_if<NamedConceptReference>(&*constraint.predicate)) {
                        return canonicalize_arguments(named->type_arguments);
                    }
                    return canonicalize_arguments(std::get<InlineConceptReference>(*constraint.predicate).captured_arguments);
                }
                return (!constraint.left || self(self, *constraint.left, span)) && (!constraint.right || self(self, *constraint.right, span));
            };
            for (FunctionDecl& declaration : ast.pool<FunctionDecl>()) {
                for (TemplateParameterDecl& parameter : declaration.template_parameters) {
                    if (parameter.default_type && !canonicalize_type(*parameter.default_type, parameter.span, 0)) {
                        return diagnostics;
                    }
                }
                if (declaration.constraint && !canonicalize_constraint(canonicalize_constraint, *declaration.constraint, declaration.name_span)) {
                    return diagnostics;
                }
                for (TypeSyntax& argument : declaration.template_arguments) {
                    if (!canonicalize_type(argument, declaration.name_span, 0)) {
                        return diagnostics;
                    }
                }
                if (!canonicalize_type(declaration.return_type, declaration.name_span, 0)) {
                    return diagnostics;
                }
                for (TypeSyntax& alternative : declaration.return_alternatives) {
                    if (!canonicalize_type(alternative, declaration.name_span, 0)) {
                        return diagnostics;
                    }
                }
                for (TypeSyntax& failure : declaration.constructor_failures) {
                    if (!canonicalize_type(failure, declaration.name_span, 0)) {
                        return diagnostics;
                    }
                }
                for (FunctionParameter& parameter : declaration.parameters) {
                    if (!canonicalize_type(parameter.type, parameter.span, 0)) {
                        return diagnostics;
                    }
                }
            }
            for (VariableDecl& declaration : ast.pool<VariableDecl>()) {
                if (!canonicalize_type(declaration.type, declaration.name_span, 0)) {
                    return diagnostics;
                }
            }
            for (usize cast_index = 0; cast_index < ast.pool<CastExpr>().size(); ++cast_index) {
                CastExpr& expression = ast.pool<CastExpr>()[cast_index];
                if (!canonicalize_type(expression.target_type, expression.target_type_span, 0)) {
                    return diagnostics;
                }
            }
            for (ResultDispatchExpr& expression : ast.pool<ResultDispatchExpr>()) {
                const core::SourceSpan span = expression.operand.span;
                if (expression.abbreviated_type && !canonicalize_type(*expression.abbreviated_type, span, 0)) {
                    return diagnostics;
                }
                if (expression.explicit_result_type && !canonicalize_type(*expression.explicit_result_type, span, 0)) {
                    return diagnostics;
                }
                for (ResultDispatchExpr::Branch& branch : expression.branches) {
                    if (branch.alternative && !canonicalize_type(*branch.alternative, span, 0)) {
                        return diagnostics;
                    }
                }
            }
            for (ConceptDecl& declaration : ast.pool<ConceptDecl>()) {
                for (TemplateParameterDecl& parameter : declaration.template_parameters) {
                    if (parameter.default_type && !canonicalize_type(*parameter.default_type, parameter.span, 0)) {
                        return diagnostics;
                    }
                }
                for (OperationRequirement& requirement : declaration.requirements) {
                    if (requirement.member_owner && !canonicalize_type(*requirement.member_owner, requirement.span, 0)) {
                        return diagnostics;
                    }
                    for (TypeSyntax& parameter : requirement.parameter_types) {
                        if (!canonicalize_type(parameter, requirement.span, 0)) {
                            return diagnostics;
                        }
                    }
                    if (requirement.return_type && !canonicalize_type(*requirement.return_type, requirement.span, 0)) {
                        return diagnostics;
                    }
                    for (TypeSyntax& alternative : requirement.return_alternatives) {
                        if (!canonicalize_type(alternative, requirement.span, 0)) {
                            return diagnostics;
                        }
                    }
                }
            }

            std::unordered_map<frontend::Token::Symbol, Expr::ID, frontend::Token::Symbol::Hash> class_templates;
            std::unordered_map<frontend::Token::Symbol, Expr::ID, frontend::Token::Symbol::Hash> class_declarations;
            const auto template_parameter_index = [](const std::vector<TemplateParameterDecl>& parameters,
                                                     TemplateParameterId id) -> std::optional<usize> {
                for (usize index = 0; index < parameters.size(); ++index) {
                    if (parameters[index].id == id) {
                        return index;
                    }
                }
                return std::nullopt;
            };
            const auto same_default_type = [&](auto&& self, const TypeSyntax& left, const std::vector<TemplateParameterDecl>& left_parameters,
                                               const TypeSyntax& right, const std::vector<TemplateParameterDecl>& right_parameters) -> bool {
                const auto left_parameter =
                    left.template_parameter ? template_parameter_index(left_parameters, *left.template_parameter) : std::nullopt;
                const auto right_parameter =
                    right.template_parameter ? template_parameter_index(right_parameters, *right.template_parameter) : std::nullopt;
                if (left_parameter != right_parameter || left.template_parameter.has_value() != right.template_parameter.has_value()) {
                    return false;
                }
                if (!left.template_parameter &&
                    (left.builtin != right.builtin || left.symbol != right.symbol || left.intrinsic_type != right.intrinsic_type)) {
                    return false;
                }
                if (left.pointer_depth != right.pointer_depth || left.qualifiers != right.qualifiers ||
                    left.binding_constness != right.binding_constness || left.array_extents != right.array_extents ||
                    left.type_arguments.size() != right.type_arguments.size()) {
                    return false;
                }
                for (usize index = 0; index < left.type_arguments.size(); ++index) {
                    if (!self(self, left.type_arguments[index], left_parameters, right.type_arguments[index], right_parameters)) {
                        return false;
                    }
                }
                return true;
            };
            for (usize index = 0; index < ast.pool<ClassDecl>().size(); ++index) {
                const ClassDecl& declaration = ast.pool<ClassDecl>()[index];
                if (declaration.specialization_origin) {
                    continue;
                }
                const Expr::ID id{CinnabarAST::kind<ClassDecl>(), Expr::Index{static_cast<u32>(index + 1)}};
                const auto existing = class_declarations.find(declaration.symbol);
                if (existing != class_declarations.end()) {
                    const ClassDecl& previous = get<ClassDecl>(ast, existing->second);
                    if (previous.template_parameters.size() != declaration.template_parameters.size()) {
                        add_semantic_error(diagnostics, declaration.name_span, "Conflicting class template parameter lists");
                    } else {
                        for (usize parameter_index = 0; parameter_index < declaration.template_parameters.size(); ++parameter_index) {
                            if (previous.template_parameters[parameter_index].is_pack != declaration.template_parameters[parameter_index].is_pack) {
                                add_semantic_error(diagnostics, declaration.name_span, "Conflicting class template parameter lists");
                                break;
                            }
                            const auto& previous_default = previous.template_parameters[parameter_index].default_type;
                            const auto& current_default = declaration.template_parameters[parameter_index].default_type;
                            if (previous_default.has_value() != current_default.has_value() ||
                                (previous_default && !same_default_type(same_default_type, *previous_default, previous.template_parameters,
                                                                        *current_default, declaration.template_parameters))) {
                                add_semantic_error(diagnostics, declaration.name_span, "Conflicting default type arguments for class template");
                            }
                        }
                    }
                }
                if (existing == class_declarations.end() || (!get<ClassDecl>(ast, existing->second).is_definition && declaration.is_definition)) {
                    class_declarations[declaration.symbol] = id;
                }
                if (!declaration.template_parameters.empty()) {
                    const auto template_existing = class_templates.find(declaration.symbol);
                    if (template_existing == class_templates.end() ||
                        (!get<ClassDecl>(ast, template_existing->second).is_definition && declaration.is_definition)) {
                        class_templates[declaration.symbol] = id;
                    }
                }
            }

            TypeIdentity type_identity(program, class_ids, interner);
            FunctionDeclarationIdentityService declaration_identity(ast, declaration_visibility, class_ids, program);
            FunctionEntityIndex function_entities(ast, source_declarations, declaration_scopes, class_ids, program, declaration_visibility);
            std::unordered_map<ClassKey, ir::Class::ID, ClassKey::Hash> specializations;
            std::unordered_set<ClassKey, ClassKey::Hash> active_default_resolutions;
            for (usize index = 0; index < ast.pool<ClassDecl>().size(); ++index) {
                const ClassDecl& declaration = ast.pool<ClassDecl>()[index];
                if (!declaration.specialization_origin) {
                    continue;
                }
                const auto primary = class_ids.find(declaration.specialization_origin);
                const auto instance = class_ids.find(declaration.symbol);
                if (primary == class_ids.end() || instance == class_ids.end()) {
                    add_semantic_error(diagnostics, declaration.name_span, "Could not resolve the primary class template for this specialization");
                    continue;
                }
                const ir::Class* primary_record = program.find_class(primary->second);
                if (primary_record == nullptr || !primary_record->semantic_entity) {
                    add_semantic_error(diagnostics, declaration.name_span, "Could not establish the primary class template identity");
                    continue;
                }
                ClassKey key;
                key.primary_class = *primary_record->semantic_entity;
                for (const TypeSyntax& argument : declaration.specialization_arguments) {
                    const auto canonical_argument = type_identity.canonical_key(type_identity.intern(argument));
                    if (!canonical_argument) {
                        diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, declaration.name_span,
                                                        "Could not establish a canonical class template argument identity");
                        break;
                    }
                    key.arguments.push_back(*canonical_argument);
                }
                if (key.arguments.size() != declaration.specialization_arguments.size()) {
                    continue;
                }
                specializations.emplace(key, instance->second);
                ir::Class& instance_record = program.classes[instance->second.index()];
                instance_record.primary_template = primary->second;
                instance_record.template_arguments.clear();
                for (const TypeSyntax& argument : declaration.specialization_arguments) {
                    instance_record.template_arguments.push_back(type_identity.intern(argument));
                }
            }

            usize next_synthetic_symbol = 1;
            struct TemplateDefinitionContext {
                std::vector<TemplateParameterId> parameters;
                std::optional<frontend::Token::Symbol> injected_class;
                bool operator==(const TemplateDefinitionContext&) const = default;
            };
            const auto context_for_function = [&](const FunctionDecl& function) {
                TemplateDefinitionContext context;
                for (const TemplateParameterDecl& parameter : function.template_parameters) {
                    context.parameters.push_back(parameter.id);
                }
                if (function.owner_class) {
                    const auto owner_template = class_templates.find(*function.owner_class);
                    if (owner_template != class_templates.end()) {
                        const ClassDecl& owner = get<ClassDecl>(ast, owner_template->second);
                        context.injected_class = owner.symbol;
                        for (const TemplateParameterDecl& parameter : owner.template_parameters) {
                            context.parameters.push_back(parameter.id);
                        }
                    }
                }
                std::sort(context.parameters.begin(), context.parameters.end(),
                          [](TemplateParameterId left, TemplateParameterId right) { return left.index() < right.index(); });
                context.parameters.erase(std::unique(context.parameters.begin(), context.parameters.end()), context.parameters.end());
                return context;
            };
            const auto is_dependent_type = [&](auto&& self, const TypeSyntax& type, const TemplateDefinitionContext* context) -> bool {
                if (type.template_parameter) {
                    return context == nullptr ||
                           std::find(context->parameters.begin(), context->parameters.end(), *type.template_parameter) != context->parameters.end();
                }
                if (context != nullptr && context->injected_class && type.symbol == *context->injected_class && type.type_arguments.empty() &&
                    !type.has_template_argument_list) {
                    return true;
                }
                return std::any_of(type.type_arguments.begin(), type.type_arguments.end(),
                                   [&](const TypeSyntax& argument) { return self(self, argument, context); }) ||
                       std::any_of(type.alias_arguments.begin(), type.alias_arguments.end(),
                                   [&](const TypeSyntax& argument) { return self(self, argument, context); });
            };
            std::function<bool(TypeSyntax&, core::SourceSpan, usize, const TemplateDefinitionContext*)> specialize_type;
            specialize_type = [&](TypeSyntax& type, core::SourceSpan span, usize depth, const TemplateDefinitionContext* context) {
                if (depth > 64) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, span, "Class template instantiation depth exceeded");
                    return false;
                }
                if (is_dependent_type(is_dependent_type, type, context) || type.template_parameter) {
                    return true;
                }
                for (TypeSyntax& argument : type.type_arguments) {
                    if (!specialize_type(argument, span, depth + 1, context)) {
                        return false;
                    }
                }
                const auto template_declaration = class_templates.find(type.symbol);
                std::optional<Expr::ID> visible_template_id;
                if (declaration_visibility != nullptr && span.file) {
                    const ClassLookup lookup = declaration_visibility->class_lookup(ast, type.symbol, LookupPoint{span.file, span.offset});
                    if (lookup.definition != nullptr) {
                        const Expr::ID visible_definition_id = lookup.definition->syntax;
                        const ClassDecl& visible_definition = get<ClassDecl>(ast, visible_definition_id);
                        if (visible_definition.specialization_origin) {
                            return true;
                        }
                        if (visible_definition.template_parameters.empty()) {
                            if (type.has_template_argument_list || !type.type_arguments.empty()) {
                                add_semantic_error(diagnostics, span, "Type is not a class template: " + type.name);
                                return false;
                            }
                            return true;
                        }
                        visible_template_id = visible_definition_id;
                    } else if (template_declaration != class_templates.end()) {
                        diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span,
                                                        "Class template use requires a visible definition");
                        return false;
                    }
                }
                if (template_declaration == class_templates.end() && !visible_template_id) {
                    if ((type.has_template_argument_list || !type.type_arguments.empty()) && class_declarations.contains(type.symbol)) {
                        add_semantic_error(diagnostics, span, "Type is not a class template: " + type.name);
                        return false;
                    }
                    return true;
                }

                const Expr::ID source_declaration_id = visible_template_id ? *visible_template_id : template_declaration->second;
                const ClassDecl source = get<ClassDecl>(ast, source_declaration_id);
                const auto pack_parameter = std::find_if(source.template_parameters.begin(), source.template_parameters.end(),
                                                         [](const TemplateParameterDecl& parameter) { return parameter.is_pack; });
                const usize fixed_parameter_count = static_cast<usize>(std::distance(source.template_parameters.begin(), pack_parameter));
                if (pack_parameter == source.template_parameters.end() && type.type_arguments.size() > source.template_parameters.size()) {
                    add_semantic_error(
                        diagnostics, span,
                        std::format("Class template '{}' accepts at most {} type argument(s)", type.name, source.template_parameters.size()));
                    return false;
                }
                if (!source.is_definition) {
                    diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span, "Class template use requires a visible definition");
                    return false;
                }
                const auto primary = class_ids.find(type.symbol);
                if (primary == class_ids.end()) {
                    add_semantic_error(diagnostics, span, "Could not resolve the primary class template: " + type.name);
                    return false;
                }
                const ir::Class* primary_record = program.find_class(primary->second);
                if (primary_record == nullptr || !primary_record->semantic_entity) {
                    add_semantic_error(diagnostics, span, "Could not establish the primary class template identity");
                    return false;
                }
                ClassKey key;
                key.primary_class = *primary_record->semantic_entity;
                template_detail::TypeSubstitution substitution;
                template_detail::TypePackSubstitution pack_substitution;
                std::vector<TypeSyntax> resolved_arguments;
                const usize explicit_fixed_count = std::min(type.type_arguments.size(), fixed_parameter_count);
                resolved_arguments.assign(type.type_arguments.begin(), type.type_arguments.begin() + explicit_fixed_count);
                for (usize index = 0; index < explicit_fixed_count; ++index) {
                    substitution.emplace(source.template_parameters[index].id, resolved_arguments[index]);
                }
                if (pack_parameter != source.template_parameters.end()) {
                    std::vector<TypeSyntax> pack_arguments;
                    pack_arguments.assign(type.type_arguments.begin() + explicit_fixed_count, type.type_arguments.end());
                    pack_substitution.emplace(pack_parameter->id, pack_arguments);
                    resolved_arguments.insert(resolved_arguments.end(), pack_arguments.begin(), pack_arguments.end());
                }
                const usize supplied_fixed_count =
                    resolved_arguments.size() -
                    (pack_parameter != source.template_parameters.end() ? pack_substitution.at(pack_parameter->id).size() : 0);
                if (supplied_fixed_count < fixed_parameter_count) {
                    ClassKey default_resolution_key;
                    default_resolution_key.primary_class = *primary_record->semantic_entity;
                    for (const TypeSyntax& argument : type.type_arguments) {
                        const auto canonical_argument = type_identity.canonical_key(type_identity.intern(argument));
                        if (!canonical_argument) {
                            diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span,
                                                            "Could not establish a canonical class template default argument identity");
                            return false;
                        }
                        default_resolution_key.arguments.push_back(*canonical_argument);
                    }
                    if (!active_default_resolutions.insert(default_resolution_key).second) {
                        diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, span, "Recursive class template default arguments");
                        return false;
                    }
                    bool defaults_valid = true;
                    for (usize index = supplied_fixed_count; index < fixed_parameter_count; ++index) {
                        const auto& default_type = source.template_parameters[index].default_type;
                        if (!default_type) {
                            add_semantic_error(diagnostics, span,
                                               std::format("Class template '{}' is missing type argument {}", type.name, index + 1));
                            defaults_valid = false;
                            break;
                        }
                        TypeSyntax argument = *default_type;
                        if (!template_detail::substitute_type(argument, substitution, pack_substitution) ||
                            !specialize_type(argument, span, depth + 1, context)) {
                            defaults_valid = false;
                            break;
                        }
                        const ir::Type::ID argument_id = type_identity.intern(argument);
                        const ir::Type* argument_record = program.find_type(argument_id);
                        if (argument_record == nullptr || argument_record->kind == ir::TypeKind::unresolved ||
                            argument_record->kind == ir::TypeKind::template_parameter) {
                            diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span,
                                                            "Class template defaults must resolve to fully resolved types");
                            defaults_valid = false;
                            break;
                        }
                        substitution.emplace(source.template_parameters[index].id, argument);
                        resolved_arguments.insert(resolved_arguments.begin() + index, std::move(argument));
                    }
                    active_default_resolutions.erase(default_resolution_key);
                    if (!defaults_valid) {
                        return false;
                    }
                }
                std::vector<ir::Type::ID> resolved_argument_ids;
                resolved_argument_ids.reserve(resolved_arguments.size());
                for (const TypeSyntax& argument : resolved_arguments) {
                    const ir::Type::ID argument_id = type_identity.intern(argument);
                    const ir::Type* argument_record = program.find_type(argument_id);
                    if (argument_record == nullptr || argument_record->kind == ir::TypeKind::unresolved ||
                        argument_record->kind == ir::TypeKind::template_parameter) {
                        diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span,
                                                        "Class template arguments must be fully resolved types in this compiler slice");
                        return false;
                    }
                    const auto canonical_argument = type_identity.canonical_key(argument_id);
                    if (!canonical_argument) {
                        diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span,
                                                        "Could not establish a canonical class template argument identity");
                        return false;
                    }
                    key.arguments.push_back(*canonical_argument);
                    resolved_argument_ids.push_back(argument_id);
                }

                ir::Class::ID instance_id;
                if (const auto found = specializations.find(key); found != specializations.end()) {
                    instance_id = found->second;
                } else {
                    if (specialization_count >= 256) {
                        diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, span, "Class template instantiation limit exceeded");
                        return false;
                    }
                    ++specialization_count;
                    frontend::Token::Symbol specialization_symbol;
                    while (true) {
                        const std::string internal_name = std::format("__cinnabar_class_specialization_{}", next_synthetic_symbol++);
                        const usize previous_size = interner.size();
                        const frontend::Token::Symbol synthetic = interner.intern(internal_name);
                        if (interner.size() != previous_size && !class_ids.contains(synthetic)) {
                            specialization_symbol = synthetic;
                            break;
                        }
                    }
                    TypeSyntax specialized_class_type(interner.find(specialization_symbol), specialization_symbol);
                    specialized_class_type.type_arguments = resolved_arguments;
                    template_detail::InstantiationEnvironment environment{substitution, pack_substitution, {{source.symbol, specialized_class_type}}};
                    std::vector<Expr::ID> associated_roots;
                    for (const MemberFunctionDecl& method : source.member_functions) {
                        const FunctionDecl::ID source_function{static_cast<u32>(method.function.index.index() + 1)};
                        const auto entity_id = function_entities.entity_for(source_function);
                        const FunctionEntityRecord* entity_record = entity_id ? function_entities.find(*entity_id) : nullptr;
                        if (entity_record == nullptr) {
                            continue;
                        }
                        for (const FunctionDecl::ID declaration : entity_record->declarations) {
                            associated_roots.emplace_back(CinnabarAST::kind<FunctionDecl>(), Expr::Index{static_cast<u32>(declaration.index() + 1)});
                        }
                    }
                    const template_detail::InstantiationUnit unit{source_declaration_id, std::move(associated_roots)};
                    const auto instantiated = template_detail::instantiate(ast, unit, environment);
                    if (!instantiated) {
                        diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, source.name_span,
                                                        "Could not instantiate the complete class template syntax graph");
                        return false;
                    }
                    const Expr::ID declaration_id = instantiated->root;
                    ClassDecl& specialization = get<ClassDecl>(ast, declaration_id);
                    specialization.symbol = specialization_symbol;
                    specialization.specialization_origin = type.symbol;
                    specialization.specialization_arguments = resolved_arguments;
                    for (DataMemberDecl& member : specialization.data_members) {
                        if (!canonicalize_type(member.type, member.span, depth + 1)) {
                            return false;
                        }
                    }
                    instance_id = ir::Class::ID{static_cast<u32>(program.classes.size() + 1)};
                    const ClassDecl& instance = get<ClassDecl>(ast, declaration_id);
                    ir::Class instance_record{instance_id, instance.symbol, std::string(interner.find(instance.name)), declaration_id, true, {}};
                    instance_record.primary_template = primary->second;
                    instance_record.template_arguments = resolved_argument_ids;
                    instance_record.semantic_entity = program.classes.at(primary->second.index()).semantic_entity;
                    program.classes.push_back(std::move(instance_record));
                    class_ids.emplace(instance.symbol, instance_id);
                    specializations.emplace(key, instance_id);

                    const usize specialized_member_count = get<ClassDecl>(ast, declaration_id).data_members.size();
                    for (usize member_index = 0; member_index < specialized_member_count; ++member_index) {
                        DataMemberDecl member = get<ClassDecl>(ast, declaration_id).data_members[member_index];
                        if (!specialize_type(member.type, member.span, depth + 1, nullptr)) {
                            return false;
                        }
                        get<ClassDecl>(ast, declaration_id).data_members[member_index].type = std::move(member.type);
                    }
                    const usize specialized_base_count = get<ClassDecl>(ast, declaration_id).base_classes.size();
                    for (usize base_index = 0; base_index < specialized_base_count; ++base_index) {
                        BaseClassDecl base = get<ClassDecl>(ast, declaration_id).base_classes[base_index];
                        if (!specialize_type(base.type, base.span, depth + 1, nullptr)) {
                            return false;
                        }
                        get<ClassDecl>(ast, declaration_id).base_classes[base_index].type = std::move(base.type);
                    }
                    ClassDecl& specialized_declaration = get<ClassDecl>(ast, declaration_id);
                    for (BaseUsingDecl& using_declaration : specialized_declaration.base_usings) {
                        for (usize base_index = 0; base_index < source.base_classes.size(); ++base_index) {
                            if (using_declaration.base == source.base_classes[base_index].type.symbol) {
                                using_declaration.base = specialized_declaration.base_classes[base_index].type.symbol;
                                break;
                            }
                        }
                    }

                    struct MethodEntity {
                        MemberAccess access = MemberAccess::none;
                        FunctionEntity::ID primary_entity;
                        FunctionDecl::ID selected_source;
                        std::vector<FunctionDecl::ID> source_declarations;
                    };
                    std::vector<MethodEntity> method_entities;
                    std::unordered_set<FunctionEntity::ID, FunctionEntity::ID::Hash> emitted_entities;
                    for (const MemberFunctionDecl& method : source.member_functions) {
                        const FunctionDecl::ID source_function{static_cast<u32>(method.function.index.index() + 1)};
                        const FunctionDecl& function = ast.pool<FunctionDecl>().at(source_function.index());
                        const auto entity_id = function_entities.entity_for(source_function);
                        if (!entity_id) {
                            const std::string message = function_entities.unresolved(source_function)
                                                            ? "Could not establish the semantic identity of this class-template member"
                                                            : "This class-template member has no declaration entity";
                            diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, function.name_span, message);
                            return false;
                        }
                        if (!emitted_entities.insert(*entity_id).second) {
                            continue;
                        }
                        const FunctionEntityRecord* entity_record = function_entities.find(*entity_id);
                        if (entity_record == nullptr || !entity_record->resolved || entity_record->declarations.empty()) {
                            diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, function.name_span,
                                                            "Could not resolve this class-template member declaration entity");
                            return false;
                        }

                        MethodEntity entity;
                        entity.access = method.access;
                        entity.primary_entity = entity_record->id;
                        entity.selected_source = entity_record->declarations.front();
                        entity.source_declarations = entity_record->declarations;
                        bool definition_found = false;
                        for (const FunctionDecl::ID declaration_id : entity.source_declarations) {
                            const FunctionDecl& declaration = ast.pool<FunctionDecl>().at(declaration_id.index());
                            if (!declaration.is_definition()) {
                                continue;
                            }
                            if (definition_found) {
                                diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, declaration.name_span,
                                                                "Duplicate member function definition in class template");
                                return false;
                            }
                            definition_found = true;
                            entity.selected_source = declaration_id;
                        }
                        method_entities.push_back(std::move(entity));
                    }

                    std::vector<MemberFunctionDecl> specialized_methods;
                    specialized_methods.reserve(method_entities.size());
                    for (const MethodEntity& entity : method_entities) {
                        const Expr::ID source_method_id{CinnabarAST::kind<FunctionDecl>(),
                                                        Expr::Index{static_cast<u32>(entity.selected_source.index() + 1)}};
                        const FunctionDecl source_method = ast.get<FunctionDecl>(source_method_id);
                        for (const FunctionDecl::ID occurrence_id : entity.source_declarations) {
                            if (occurrence_id == entity.selected_source) {
                                continue;
                            }
                            const FunctionDecl& occurrence = ast.pool<FunctionDecl>().at(occurrence_id.index());
                            const auto compatible = declaration_identity.compatible_function_redeclarations(source_method, entity.selected_source,
                                                                                                            occurrence, occurrence_id);
                            if (!compatible) {
                                diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, occurrence.name_span,
                                                                "Could not compare class-template member redeclarations");
                                return false;
                            }
                            if (!*compatible) {
                                diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, occurrence.name_span,
                                                                "Incompatible redeclaration of a class-template member");
                                return false;
                            }
                        }

                        const std::optional<Expr::ID> specialized_method = instantiated->instance_of(source_method_id);
                        if (!specialized_method || !ast.is<FunctionDecl>(*specialized_method)) {
                            diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, source_method.name_span,
                                                            "A class member was missing from its instantiated syntax graph");
                            return false;
                        }
                        FunctionDecl method = ast.get<FunctionDecl>(*specialized_method);
                        method.owner_class = specialization_symbol;
                        method.class_method_origin = ClassMethodSpecializationOrigin{
                            source.symbol, entity.selected_source, entity.source_declarations, resolved_arguments, entity.primary_entity};

                        const auto specialize_method_type = [&](TypeSyntax& method_type) {
                            return !method.template_parameters.empty() || specialize_type(method_type, method.name_span, depth + 1, nullptr);
                        };
                        bool valid_method = specialize_method_type(method.return_type);
                        for (TypeSyntax& alternative : method.return_alternatives) {
                            valid_method = specialize_method_type(alternative) && valid_method;
                        }
                        for (TypeSyntax& failure : method.constructor_failures) {
                            valid_method = specialize_method_type(failure) && valid_method;
                        }
                        for (FunctionParameter& parameter : method.parameters) {
                            valid_method = specialize_method_type(parameter.type) && valid_method;
                        }
                        for (TemplateParameterDecl& parameter : method.template_parameters) {
                            if (parameter.default_type) {
                                valid_method = specialize_method_type(*parameter.default_type) && valid_method;
                            }
                        }
                        if (method.constraint) {
                            const auto specialize_constraint = [&](auto&& self, ConstraintExpression& constraint) -> void {
                                if (constraint.kind == ConstraintExpression::Kind::predicate && constraint.predicate) {
                                    auto& arguments = std::visit(
                                        [](auto& predicate) -> std::vector<TypeSyntax>& {
                                            if constexpr (std::is_same_v<std::decay_t<decltype(predicate)>, NamedConceptReference>) {
                                                return predicate.type_arguments;
                                            } else {
                                                return predicate.captured_arguments;
                                            }
                                        },
                                        *constraint.predicate);
                                    for (TypeSyntax& argument : arguments) {
                                        valid_method = specialize_method_type(argument) && valid_method;
                                    }
                                }
                                if (constraint.left) {
                                    self(self, *constraint.left);
                                }
                                if (constraint.right) {
                                    self(self, *constraint.right);
                                }
                            };
                            specialize_constraint(specialize_constraint, *method.constraint);
                        }
                        if (!valid_method) {
                            diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, method.name_span,
                                                            "Could not specialize a class-template member signature");
                            return false;
                        }

                        if (method.is_definition()) {
                            method.body_validation = FunctionBodyValidation::deferred;
                        }
                        ast.get<FunctionDecl>(*specialized_method) = std::move(method);
                        specialized_methods.push_back(MemberFunctionDecl{*specialized_method, entity.access});
                    }
                    get<ClassDecl>(ast, declaration_id).member_functions = std::move(specialized_methods);
                }

                const ir::Class* class_record = program.find_class(instance_id);
                if (class_record == nullptr) {
                    add_semantic_error(diagnostics, span, "Could not materialize this class template specialization");
                    return false;
                }
                type.symbol = class_record->symbol;
                type.name = class_record->name;
                type.type_arguments = std::move(resolved_arguments);
                return true;
            };

            const auto contains_template_parameter = [](auto&& self, const TypeSyntax& type) -> bool {
                return type.template_parameter.has_value() || std::any_of(type.type_arguments.begin(), type.type_arguments.end(),
                                                                          [&](const TypeSyntax& argument) { return self(self, argument); });
            };
            for (TypeAliasDecl& declaration : ast.pool<TypeAliasDecl>()) {
                if (!contains_template_parameter(contains_template_parameter, declaration.target)) {
                    specialize_type(declaration.target, declaration.name_span, 0, nullptr);
                }
            }
            for (usize index = 0; index < ast.pool<ClassDecl>().size(); ++index) {
                const Expr::ID declaration_id{CinnabarAST::kind<ClassDecl>(), Expr::Index{static_cast<u32>(index + 1)}};
                const ClassDecl declaration = get<ClassDecl>(ast, declaration_id);
                if (!declaration.template_parameters.empty() && !declaration.specialization_origin) {
                    continue;
                }
                for (usize member_index = 0; member_index < declaration.data_members.size(); ++member_index) {
                    DataMemberDecl member = get<ClassDecl>(ast, declaration_id).data_members[member_index];
                    if (!specialize_type(member.type, member.span, 0, nullptr)) {
                        continue;
                    }
                    get<ClassDecl>(ast, declaration_id).data_members[member_index].type = std::move(member.type);
                }
            }

            const auto expression_key = [](Expr::ID expression) {
                return (static_cast<u64>(expression.kind.index()) << 32) | static_cast<u64>(expression.index.index());
            };
            std::unordered_map<u64, TemplateDefinitionContext> expression_contexts;
            std::unordered_map<u64, core::SourceSpan> expression_spans;
            std::unordered_set<u64> indexed_expressions;
            const auto index_expression_context = [&](auto&& self, Expr::ID expression, const TemplateDefinitionContext& context) -> void {
                if (!expression) {
                    return;
                }
                const u64 key = expression_key(expression);
                expression_spans.try_emplace(key, expression.span);
                const auto [context_entry, inserted] = expression_contexts.emplace(key, context);
                if (!inserted && context_entry->second != context) {
                    diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, expression.span,
                                                    "An AST type use has more than one template definition context");
                    return;
                }
                if (!indexed_expressions.insert(key).second) {
                    return;
                }

                const auto visit = [&](Expr::ID child) { self(self, child, context); };
                const auto visit_optional = [&](const std::optional<Expr::ID>& child) {
                    if (child) {
                        visit(*child);
                    }
                };
                if (ast.is<NewExpr>(expression)) {
                    const NewExpr& node = ast.get<NewExpr>(expression);
                    for (const Argument& argument : node.arguments) {
                        visit(argument.expression);
                    }
                    visit(node.storage);
                } else if (ast.is<CastExpr>(expression)) {
                    visit(ast.get<CastExpr>(expression).operand);
                } else if (ast.is<VariableDecl>(expression)) {
                    const VariableDecl& node = ast.get<VariableDecl>(expression);
                    visit_optional(node.initializer);
                } else if (ast.is<DirectInitExpr>(expression)) {
                    for (const Argument& argument : ast.get<DirectInitExpr>(expression).arguments) {
                        visit(argument.expression);
                    }
                } else if (ast.is<VariableDeclGroup>(expression)) {
                    for (const Expr::ID declaration : ast.get<VariableDeclGroup>(expression).declarations) {
                        visit(declaration);
                    }
                } else if (ast.is<CallExpr>(expression)) {
                    for (const Argument& argument : ast.get<CallExpr>(expression).arguments) {
                        visit(argument.expression);
                    }
                } else if (ast.is<MemberCallExpr>(expression)) {
                    const MemberCallExpr& node = ast.get<MemberCallExpr>(expression);
                    visit(node.object);
                    for (const Argument& argument : node.arguments) {
                        visit(argument.expression);
                    }
                } else if (ast.is<OperatorCallExpr>(expression)) {
                    const OperatorCallExpr& node = ast.get<OperatorCallExpr>(expression);
                    visit_optional(node.receiver);
                    for (const Argument& argument : node.arguments) {
                        visit(argument.expression);
                    }
                } else if (ast.is<BinaryExpr>(expression)) {
                    const BinaryExpr& node = ast.get<BinaryExpr>(expression);
                    visit(node.left);
                    visit(node.right);
                } else if (ast.is<UnaryExpr>(expression)) {
                    visit(ast.get<UnaryExpr>(expression).operand);
                } else if (ast.is<AssignmentExpr>(expression)) {
                    const AssignmentExpr& node = ast.get<AssignmentExpr>(expression);
                    visit(node.target);
                    visit(node.value);
                } else if (ast.is<SubscriptExpr>(expression)) {
                    const SubscriptExpr& node = ast.get<SubscriptExpr>(expression);
                    visit(node.object);
                    visit(node.index);
                } else if (ast.is<MemberExpr>(expression)) {
                    visit(ast.get<MemberExpr>(expression).object);
                } else if (ast.is<ConditionalExpr>(expression)) {
                    const ConditionalExpr& node = ast.get<ConditionalExpr>(expression);
                    visit(node.condition);
                    visit(node.when_true);
                    visit(node.when_false);
                } else if (ast.is<InitializerListExpr>(expression)) {
                    for (const Expr::ID element : ast.get<InitializerListExpr>(expression).elements) {
                        visit(element);
                    }
                } else if (ast.is<ReturnStmt>(expression)) {
                    visit_optional(ast.get<ReturnStmt>(expression).value);
                } else if (ast.is<BlockStmt>(expression)) {
                    for (const Expr::ID statement : ast.get<BlockStmt>(expression).statements) {
                        visit(statement);
                    }
                } else if (ast.is<IfStmt>(expression)) {
                    const IfStmt& node = ast.get<IfStmt>(expression);
                    visit(node.condition);
                    visit(node.then_branch);
                    visit_optional(node.else_branch);
                } else if (ast.is<WhileStmt>(expression)) {
                    const WhileStmt& node = ast.get<WhileStmt>(expression);
                    visit(node.condition);
                    visit(node.body);
                } else if (ast.is<DoWhileStmt>(expression)) {
                    const DoWhileStmt& node = ast.get<DoWhileStmt>(expression);
                    visit(node.body);
                    visit(node.condition);
                } else if (ast.is<ForStmt>(expression)) {
                    const ForStmt& node = ast.get<ForStmt>(expression);
                    visit_optional(node.initializer);
                    visit_optional(node.condition);
                    visit_optional(node.iteration);
                    visit(node.body);
                } else if (ast.is<SwitchStmt>(expression)) {
                    const SwitchStmt& node = ast.get<SwitchStmt>(expression);
                    visit(node.condition);
                    for (const SwitchStmt::Clause& clause : node.clauses) {
                        visit_optional(clause.value);
                        for (const Expr::ID statement : clause.statements) {
                            visit(statement);
                        }
                    }
                } else if (ast.is<DiscardStmt>(expression)) {
                    visit(ast.get<DiscardStmt>(expression).value);
                } else if (ast.is<AbandonStmt>(expression)) {
                    visit(ast.get<AbandonStmt>(expression).value);
                } else if (ast.is<RaiseStmt>(expression)) {
                    visit(ast.get<RaiseStmt>(expression).value);
                } else if (ast.is<YieldStmt>(expression)) {
                    visit_optional(ast.get<YieldStmt>(expression).value);
                } else if (ast.is<ResultDispatchExpr>(expression)) {
                    const ResultDispatchExpr& node = ast.get<ResultDispatchExpr>(expression);
                    visit(node.operand);
                    for (const ResultDispatchExpr::Branch& branch : node.branches) {
                        visit(branch.statement);
                    }
                }
            };
            for (usize function_index = 0; function_index < ast.pool<FunctionDecl>().size(); ++function_index) {
                const FunctionDecl function = ast.pool<FunctionDecl>().at(function_index);
                const TemplateDefinitionContext context = context_for_function(function);
                for (const FunctionParameter& parameter : function.parameters) {
                    if (parameter.default_value) {
                        index_expression_context(index_expression_context, *parameter.default_value, context);
                    }
                }
                for (const MemberInitializer& initializer : function.member_initializers) {
                    index_expression_context(index_expression_context, initializer.value, context);
                }
                for (const BaseInitializer& initializer : function.base_initializers) {
                    for (const Argument& argument : initializer.arguments) {
                        index_expression_context(index_expression_context, argument.expression, context);
                    }
                }
                for (const Expr::ID statement : function.body) {
                    index_expression_context(index_expression_context, statement, context);
                }
            }
            for (const ClassDecl& declaration : ast.pool<ClassDecl>()) {
                if (declaration.template_parameters.empty() || declaration.specialization_origin) {
                    continue;
                }
                TemplateDefinitionContext context;
                context.injected_class = declaration.symbol;
                for (const TemplateParameterDecl& parameter : declaration.template_parameters) {
                    context.parameters.push_back(parameter.id);
                }
                std::sort(context.parameters.begin(), context.parameters.end(),
                          [](TemplateParameterId left, TemplateParameterId right) { return left.index() < right.index(); });
                for (const DataMemberDecl& member : declaration.data_members) {
                    if (member.initializer) {
                        index_expression_context(index_expression_context, *member.initializer, context);
                    }
                }
            }

            for (usize dispatch_index = 0; dispatch_index < ast.pool<ResultDispatchExpr>().size(); ++dispatch_index) {
                ResultDispatchExpr& dispatch = ast.pool<ResultDispatchExpr>().at(dispatch_index);
                const Expr::ID dispatch_id{CinnabarAST::kind<ResultDispatchExpr>(), Expr::Index{static_cast<u32>(dispatch_index + 1)}};
                const auto span = expression_spans.find(expression_key(dispatch_id));
                const core::SourceSpan use_span = span == expression_spans.end() ? dispatch.operand.span : span->second;
                if (dispatch.abbreviated_type && !canonicalize_type(*dispatch.abbreviated_type, use_span, 0)) {
                    return diagnostics;
                }
                if (dispatch.explicit_result_type && !canonicalize_type(*dispatch.explicit_result_type, use_span, 0)) {
                    return diagnostics;
                }
                for (ResultDispatchExpr::Branch& branch : dispatch.branches) {
                    if (branch.alternative && !canonicalize_type(*branch.alternative, use_span, 0)) {
                        return diagnostics;
                    }
                }
            }

            for (usize function_index = 0; function_index < ast.pool<FunctionDecl>().size(); ++function_index) {
                const FunctionDecl function = ast.pool<FunctionDecl>().at(function_index);
                const TemplateDefinitionContext context = context_for_function(function);
                TypeSyntax return_type = function.return_type;
                specialize_type(return_type, function.name_span, 0, &context);
                ast.pool<FunctionDecl>().at(function_index).return_type = std::move(return_type);
                for (usize alternative_index = 0; alternative_index < function.return_alternatives.size(); ++alternative_index) {
                    TypeSyntax alternative = function.return_alternatives[alternative_index];
                    specialize_type(alternative, function.name_span, 0, &context);
                    ast.pool<FunctionDecl>().at(function_index).return_alternatives[alternative_index] = std::move(alternative);
                }
                for (usize failure_index = 0; failure_index < function.constructor_failures.size(); ++failure_index) {
                    TypeSyntax failure = function.constructor_failures[failure_index];
                    specialize_type(failure, function.name_span, 0, &context);
                    ast.pool<FunctionDecl>().at(function_index).constructor_failures[failure_index] = std::move(failure);
                }
                for (usize parameter_index = 0; parameter_index < function.parameters.size(); ++parameter_index) {
                    TypeSyntax parameter_type = function.parameters[parameter_index].type;
                    specialize_type(parameter_type, function.parameters[parameter_index].span, 0, &context);
                    ast.pool<FunctionDecl>().at(function_index).parameters[parameter_index].type = std::move(parameter_type);
                }
                for (usize template_parameter_index = 0; template_parameter_index < function.template_parameters.size(); ++template_parameter_index) {
                    const auto& default_type = function.template_parameters[template_parameter_index].default_type;
                    if (!default_type) {
                        continue;
                    }
                    TypeSyntax specialized_default = *default_type;
                    specialize_type(specialized_default, function.template_parameters[template_parameter_index].span, 0, &context);
                    ast.pool<FunctionDecl>().at(function_index).template_parameters[template_parameter_index].default_type =
                        std::move(specialized_default);
                }
            }
            for (usize variable_index = 0; variable_index < ast.pool<VariableDecl>().size(); ++variable_index) {
                const Expr::ID variable_id{CinnabarAST::kind<VariableDecl>(), Expr::Index{static_cast<u32>(variable_index + 1)}};
                VariableDecl& declaration = ast.pool<VariableDecl>().at(variable_index);
                TypeSyntax type = declaration.type;
                const auto context = expression_contexts.find(expression_key(variable_id));
                specialize_type(type, declaration.name_span, 0, context == expression_contexts.end() ? nullptr : &context->second);
                ast.pool<VariableDecl>().at(variable_index).type = std::move(type);
            }
            for (usize cast_index = 0; cast_index < ast.pool<CastExpr>().size(); ++cast_index) {
                const Expr::ID cast_id{CinnabarAST::kind<CastExpr>(), Expr::Index{static_cast<u32>(cast_index + 1)}};
                const CastExpr& expression = ast.pool<CastExpr>().at(cast_index);
                TypeSyntax target = expression.target_type;
                const auto context = expression_contexts.find(expression_key(cast_id));
                specialize_type(target, expression.target_type_span, 0, context == expression_contexts.end() ? nullptr : &context->second);
                ast.pool<CastExpr>().at(cast_index).target_type = std::move(target);
            }
            for (usize new_index = 0; new_index < ast.pool<NewExpr>().size(); ++new_index) {
                const Expr::ID new_id{CinnabarAST::kind<NewExpr>(), Expr::Index{static_cast<u32>(new_index + 1)}};
                TypeSyntax type = ast.pool<NewExpr>().at(new_index).type;
                const auto context = expression_contexts.find(expression_key(new_id));
                specialize_type(type, new_id.span, 0, context == expression_contexts.end() ? nullptr : &context->second);
                ast.pool<NewExpr>().at(new_index).type = std::move(type);
            }
            for (usize trait_index = 0; trait_index < ast.pool<TypeTraitExpr>().size(); ++trait_index) {
                const Expr::ID trait_id{CinnabarAST::kind<TypeTraitExpr>(), Expr::Index{static_cast<u32>(trait_index + 1)}};
                TypeSyntax type = ast.pool<TypeTraitExpr>().at(trait_index).type;
                const auto context = expression_contexts.find(expression_key(trait_id));
                specialize_type(type, trait_id.span, 0, context == expression_contexts.end() ? nullptr : &context->second);
                ast.pool<TypeTraitExpr>().at(trait_index).type = std::move(type);
            }
            for (usize dispatch_index = 0; dispatch_index < ast.pool<ResultDispatchExpr>().size(); ++dispatch_index) {
                const Expr::ID dispatch_id{CinnabarAST::kind<ResultDispatchExpr>(), Expr::Index{static_cast<u32>(dispatch_index + 1)}};
                const auto context = expression_contexts.find(expression_key(dispatch_id));
                const TemplateDefinitionContext* template_context = context == expression_contexts.end() ? nullptr : &context->second;
                ResultDispatchExpr& dispatch = ast.pool<ResultDispatchExpr>().at(dispatch_index);
                const auto span = expression_spans.find(expression_key(dispatch_id));
                const core::SourceSpan use_span = span == expression_spans.end() ? dispatch.operand.span : span->second;
                if (dispatch.abbreviated_type) {
                    TypeSyntax type = *dispatch.abbreviated_type;
                    specialize_type(type, use_span, 0, template_context);
                    ast.pool<ResultDispatchExpr>().at(dispatch_index).abbreviated_type = std::move(type);
                }
                if (dispatch.explicit_result_type) {
                    TypeSyntax type = *dispatch.explicit_result_type;
                    specialize_type(type, use_span, 0, template_context);
                    ast.pool<ResultDispatchExpr>().at(dispatch_index).explicit_result_type = std::move(type);
                }
                const usize branch_count = ast.pool<ResultDispatchExpr>().at(dispatch_index).branches.size();
                for (usize branch_index = 0; branch_index < branch_count; ++branch_index) {
                    const auto alternative = ast.pool<ResultDispatchExpr>().at(dispatch_index).branches[branch_index].alternative;
                    if (!alternative) {
                        continue;
                    }
                    TypeSyntax type = *alternative;
                    specialize_type(type, use_span, 0, template_context);
                    ast.pool<ResultDispatchExpr>().at(dispatch_index).branches[branch_index].alternative = std::move(type);
                }
            }
            for (ConceptDecl& declaration : ast.pool<ConceptDecl>()) {
                TemplateDefinitionContext context;
                for (const TemplateParameterDecl& parameter : declaration.template_parameters) {
                    context.parameters.push_back(parameter.id);
                }
                for (OperationRequirement& requirement : declaration.requirements) {
                    if (requirement.member_owner) {
                        specialize_type(*requirement.member_owner, requirement.span, 0, &context);
                    }
                    for (TypeSyntax& parameter : requirement.parameter_types) {
                        specialize_type(parameter, requirement.span, 0, &context);
                    }
                    if (requirement.return_type) {
                        specialize_type(*requirement.return_type, requirement.span, 0, &context);
                    }
                    for (TypeSyntax& alternative : requirement.return_alternatives) {
                        specialize_type(alternative, requirement.span, 0, &context);
                    }
                }
            }
            return diagnostics;
        }

        template <typename TypeResolver, typename DiscardabilityResolver>
        inline void validate_statement_expression_result(const CinnabarAST& ast, Expr::ID expression, TypeResolver&& resolve_type,
                                                         DiscardabilityResolver&& resolve_discardability, core::Diagnostics& diagnostics) {
            const auto type = resolve_type(expression);
            if (resolve_discardability(expression) == ExpressionDiscardability::may_be_discarded) {
                return;
            }
            if ((type && !type->is_void()) ||
                (!type && !ast.is<CallExpr>(expression) && !ast.is<MemberCallExpr>(expression) && !ast.is<OperatorCallExpr>(expression))) {
                add_semantic_error(diagnostics, expression.span, "A statement expression must have type void; use 'discard' to consume its value");
            }
        }

        inline std::string describe_type(const TypeSyntax& type) {
            std::string result = type.qualifiers.object_is_const() ? "const " : "";
            result += type.alias_spelling.empty() ? type.name : type.alias_spelling;
            const auto& arguments = type.alias_spelling.empty() ? type.type_arguments : type.alias_arguments;
            if (!arguments.empty()) {
                result += "<";
                for (usize index = 0; index < arguments.size(); ++index) {
                    if (index != 0) {
                        result += ", ";
                    }
                    result += describe_type(arguments[index]);
                }
                result += ">";
            }
            result.append(type.pointer_depth, '*');
            for (const usize extent : type.array_extents) {
                result += "[" + std::to_string(extent) + "]";
            }
            if (type.qualifiers.is_slice()) {
                result += "[]";
            }
            if (type.intrinsic_type) {
                const IntrinsicTypeDescriptor* intrinsic = find_intrinsic_type(*type.intrinsic_type);
                if (!intrinsic) {
                    return "<unknown intrinsic type>";
                }
                result = std::string(intrinsic->name) + "<";
                for (usize index = 0; index < type.type_arguments.size(); ++index) {
                    if (index != 0) {
                        result += ", ";
                    }
                    result += describe_type(type.type_arguments[index]);
                }
                result += ">";
            }
            return result;
        }
        inline bool supported_type(const CinnabarAST& ast, const TypeSyntax& type, bool allow_void, const ClassDeclarations& classes,
                                   const DeclarationVisibilityIndex* declaration_visibility = nullptr, core::SourceSpan use = {}) {
            if (type.is_null_pointer) {
                return type.builtin == BuiltinType::none && !type.symbol && !type.intrinsic_type && !type.template_parameter &&
                       type.pointer_depth == 0 && type.reference_kind == ReferenceKind::none && type.qualifiers == TypeQualifiers{} &&
                       type.array_extents.empty() && type.type_arguments.empty();
            }
            if (type.intrinsic_type) {
                const IntrinsicTypeDescriptor* intrinsic = find_intrinsic_type(*type.intrinsic_type);
                if (!intrinsic || !valid_intrinsic_type_application(*intrinsic, type.type_arguments.size(), type.qualifiers, type.pointer_depth,
                                                                    type.array_extents)) {
                    return false;
                }
                for (const TypeSyntax& argument : type.type_arguments) {
                    if ((!intrinsic->type_form.permits_intrinsic_arguments && argument.intrinsic_type) ||
                        !supported_type(ast, argument, false, classes, declaration_visibility, use)) {
                        return false;
                    }
                }
                return true;
            }
            if (!type.array_extents.empty()) {
                TypeSyntax element_type = type;
                element_type.array_extents.clear();
                return supported_type(ast, element_type, false, classes, declaration_visibility, use);
            }
            if (type.qualifiers.is_slice()) {
                TypeSyntax element_type = type;
                element_type.qualifiers.shape = TypeShape::scalar_or_array;
                return supported_type(ast, element_type, false, classes, declaration_visibility, use);
            }
            if (type.pointer_depth != 0) {
                const bool builtin_pointer = type.builtin == BuiltinType::char_type || type.builtin == BuiltinType::wchar_type ||
                                             type.builtin == BuiltinType::wwchar_type || type.builtin == BuiltinType::void_type ||
                                             core::find_integer_type(type.builtin).has_value() || type.builtin == BuiltinType::f32 ||
                                             type.builtin == BuiltinType::f64;
                if (builtin_pointer) {
                    return true;
                }
                if (declaration_visibility != nullptr) {
                    if (!use.file) {
                        return false;
                    }
                    const LookupPoint point{use.file, use.offset};
                    const ClassLookup lookup = declaration_visibility->class_lookup(ast, type.symbol, point);
                    if (!lookup.has_visible_declaration()) {
                        if (lookup.has_opaque_identity()) {
                            return lookup.exposes_opaque_type(type);
                        }
                        const auto synthetic = classes.find(type.symbol);
                        if (synthetic == classes.end() || !synthetic->second->specialization_origin) {
                            return false;
                        }
                        const ClassLookup origin_lookup = declaration_visibility->class_lookup(ast, synthetic->second->specialization_origin, point);
                        return origin_lookup.definition != nullptr &&
                               type.type_arguments.size() == synthetic->second->specialization_arguments.size();
                    }
                    const SourceDecl* declaration = lookup.definition != nullptr ? lookup.definition : lookup.declarations.front();
                    const ClassDecl& class_declaration = get<ClassDecl>(ast, declaration->syntax);
                    if (type.type_arguments.empty() && !type.has_template_argument_list) {
                        return class_declaration.template_parameters.empty();
                    }
                    return lookup.definition != nullptr && class_declaration.template_parameters.empty() && class_declaration.specialization_origin &&
                           type.type_arguments.size() == class_declaration.specialization_arguments.size();
                }
                return (type.type_arguments.empty() && classes.contains(type.symbol) && classes.at(type.symbol)->template_parameters.empty()) ||
                       (classes.contains(type.symbol) && classes.at(type.symbol)->specialization_origin &&
                        type.type_arguments.size() == classes.at(type.symbol)->specialization_arguments.size());
            }
            if (type.reference_kind != ReferenceKind::none && type.builtin == BuiltinType::none) {
                if (declaration_visibility != nullptr) {
                    if (!use.file) {
                        return false;
                    }
                    const ClassLookup lookup = declaration_visibility->class_lookup(ast, type.symbol, LookupPoint{use.file, use.offset});
                    if (lookup.has_visible_declaration()) {
                        if (type.pointer_depth != 0 || !type.type_arguments.empty() || type.has_template_argument_list ||
                            !type.array_extents.empty() || type.qualifiers.is_slice()) {
                            return false;
                        }
                        const SourceDecl* class_occurrence = lookup.definition != nullptr ? lookup.definition : lookup.declarations.front();
                        const ClassDecl& class_declaration = get<ClassDecl>(ast, class_occurrence->syntax);
                        return class_declaration.template_parameters.empty();
                    }
                    if (lookup.has_opaque_identity()) {
                        return lookup.exposes_opaque_type(type);
                    }
                    const auto synthetic = classes.find(type.symbol);
                    if (synthetic != classes.end() && synthetic->second->specialization_origin) {
                        const ClassLookup origin_lookup =
                            declaration_visibility->class_lookup(ast, synthetic->second->specialization_origin, LookupPoint{use.file, use.offset});
                        return origin_lookup.definition != nullptr &&
                               type.type_arguments.size() == synthetic->second->specialization_arguments.size();
                    }
                    return false;
                }
                const auto found = classes.find(type.symbol);
                return found != classes.end() && found->second->is_definition && found->second->template_parameters.empty() &&
                       type.type_arguments.empty();
            }
            if (type.builtin != BuiltinType::none) {
                return (allow_void && type.builtin == BuiltinType::void_type) || type.builtin == BuiltinType::bool_type ||
                       type.builtin == BuiltinType::char_type || type.builtin == BuiltinType::wchar_type ||
                       type.builtin == BuiltinType::wwchar_type || type.builtin == BuiltinType::f32 || type.builtin == BuiltinType::f64 ||
                       core::find_integer_type(type.builtin).has_value();
            }
            if (declaration_visibility != nullptr) {
                if (!use.file) {
                    return false;
                }
                const ClassLookup lookup = declaration_visibility->class_lookup(ast, type.symbol, LookupPoint{use.file, use.offset});
                if (lookup.definition != nullptr) {
                    const ClassDecl& declaration = get<ClassDecl>(ast, lookup.definition->syntax);
                    if (!declaration.template_parameters.empty()) {
                        return false;
                    }
                    return type.type_arguments.empty() ||
                           (declaration.specialization_origin && type.type_arguments.size() == declaration.specialization_arguments.size());
                }
                const auto synthetic = classes.find(type.symbol);
                if (synthetic != classes.end() && synthetic->second->specialization_origin) {
                    const ClassLookup origin =
                        declaration_visibility->class_lookup(ast, synthetic->second->specialization_origin, LookupPoint{use.file, use.offset});
                    return origin.definition != nullptr && type.type_arguments.size() == synthetic->second->specialization_arguments.size();
                }
                return false;
            }
            if (const auto found = classes.find(type.symbol); found != classes.end()) {
                return found->second->is_definition && found->second->template_parameters.empty() &&
                       (type.type_arguments.empty() ||
                        (found->second->specialization_origin && type.type_arguments.size() == found->second->specialization_arguments.size()));
            }
            return type.builtin == BuiltinType::bool_type || type.builtin == BuiltinType::char_type || type.builtin == BuiltinType::wchar_type ||
                   type.builtin == BuiltinType::wwchar_type || type.builtin == BuiltinType::f32 || type.builtin == BuiltinType::f64 ||
                   core::find_integer_type(type.builtin).has_value();
        }

        inline bool is_const_object(const TypeSyntax& type) {
            return type.binding_constness == BindingConstness::const_binding ||
                   (type.qualifiers.object_is_const() && type.pointer_depth == 0 && !type.qualifiers.is_slice());
        }

        inline bool requires_mutable_access(const TypeSyntax& type) { return type.qualifiers.has_mutable_access() && !type.qualifiers.is_slice(); }

        inline bool is_integer_promotion(const TypeSyntax& source, const TypeSyntax& target) {
            if (source.pointer_depth != 0 || target.pointer_depth != 0 || !source.array_extents.empty() || !target.array_extents.empty() ||
                source.qualifiers.is_slice() || target.qualifiers.is_slice()) {
                return false;
            }

            if (source.builtin == BuiltinType::bool_type) {
                const auto target_integer = core::find_integer_type(target.builtin);
                return target_integer && (target_integer->is_signed ? target_integer->bit_width > 1 : target_integer->bit_width >= 1);
            }

            const auto source_integer = core::find_integer_type(source.builtin);
            const auto target_integer = core::find_integer_type(target.builtin);
            if (!source_integer || !target_integer) {
                return false;
            }
            return core::can_represent_all_values(*source_integer, *target_integer);
        }

        inline std::optional<int> implicit_conversion_rank(const TypeSyntax& source, const TypeSyntax& target, TypeIdentity& types) {
            if (types.same_type(source, target)) {
                return 0;
            }
            if (source.is_null_pointer && !target.is_null_pointer && target.pointer_depth != 0 &&
                target.reference_kind == ReferenceKind::none && target.array_extents.empty() && !target.qualifiers.is_slice()) {
                return 2;
            }
            if (is_integer_promotion(source, target)) {
                return 1;
            }

            if (source.pointer_depth == 1 && target.pointer_depth == 1 && types.same_base_type(source, target) &&
                !source.qualifiers.object_is_const() && target.qualifiers.object_is_const()) {
                return 2;
            }
            if (source.pointer_depth == 1 && target.pointer_depth == 1 && source.array_extents.empty() && target.array_extents.empty() &&
                source.builtin == BuiltinType::none && target.builtin == BuiltinType::none &&
                source.qualifiers.object_is_const() <= target.qualifiers.object_is_const() && types.is_public_unambiguous_base(source, target)) {
                return 2;
            }
            if (target.qualifiers.is_slice() && source.array_extents.size() == target.array_extents.size() + 1 &&
                std::equal(target.array_extents.begin(), target.array_extents.end(), source.array_extents.begin() + 1) &&
                target.pointer_depth == source.pointer_depth && types.same_base_type(target, source) &&
                (!source.qualifiers.object_is_const() || target.qualifiers.object_is_const())) {
                return 2;
            }
            if (source.qualifiers.is_slice() && target.qualifiers.is_slice() && source.array_extents == target.array_extents &&
                source.pointer_depth == target.pointer_depth && types.same_base_type(source, target) &&
                (!source.qualifiers.object_is_const() || target.qualifiers.object_is_const())) {
                return 2;
            }
            const bool source_designates_object = source.pointer_depth > 1 || source.builtin != BuiltinType::void_type;
            if (source.pointer_depth > 0 && target.pointer_depth == 1 && source_designates_object && target.builtin == BuiltinType::void_type &&
                (source.qualifiers.object_is_const() == target.qualifiers.object_is_const() || target.qualifiers.object_is_const())) {
                return 2;
            }
            return std::nullopt;
        }

        inline bool implicitly_convertible(const TypeSyntax& source, const TypeSyntax& target, TypeIdentity& types) {
            return implicit_conversion_rank(source, target, types).has_value();
        }

        inline bool supported_explicit_cast(const TypeSyntax& source, const TypeSyntax& target, TypeIdentity& types) {
            if (types.same_type(source, target)) {
                return true;
            }
            if (source.pointer_depth > 0 && target.pointer_depth > 0) {
                const bool source_is_void_pointer = source.pointer_depth == 1 && source.builtin == BuiltinType::void_type;
                const bool target_is_void_pointer = target.pointer_depth == 1 && target.builtin == BuiltinType::void_type;
                const bool simple_pointer_types = source.pointer_depth == 1 && target.pointer_depth == 1 &&
                                                  source.reference_kind == ReferenceKind::none &&
                                                  target.reference_kind == ReferenceKind::none && source.array_extents.empty() &&
                                                  target.array_extents.empty() && !source.qualifiers.is_slice() &&
                                                  !target.qualifiers.is_slice();
                return simple_pointer_types && (source_is_void_pointer || target_is_void_pointer) &&
                       (!source.qualifiers.object_is_const() || target.qualifiers.object_is_const());
            }
            const bool source_is_pointer = source.pointer_depth > 0;
            const bool target_is_pointer = target.pointer_depth > 0;
            return (source_is_pointer && target.pointer_depth == 0 && target.builtin == BuiltinType::usize) ||
                   (target_is_pointer && source.pointer_depth == 0 && source.builtin == BuiltinType::usize);
        }
        bool prepare_class_layouts_and_destruction(CinnabarAST& ast, const StringInterner& interner, const ClassIds& class_ids, ir::Program& program,
                                                   core::Diagnostics& diagnostics) {
            TypeIdentity type_identity(program, class_ids, interner);
            for (ir::Class& class_type : program.classes) {
                if (!class_type.is_complete || class_type.template_parameter_count != 0) {
                    continue;
                }
                const ClassDecl& declaration = get<ClassDecl>(ast, class_type.syntax_declaration);
                class_type.fields.reserve(declaration.data_members.size());
                for (const DataMemberDecl& member : declaration.data_members) {
                    class_type.fields.push_back(
                        ir::ClassField{std::string(interner.find(member.name)), type_identity.intern(member.type), member.is_static});
                }
            }

            std::vector<unsigned char> destruction_states(program.classes.size(), 0);
            std::function<std::optional<bool>(ir::Type::ID)> type_requires_destruction;
            std::function<bool(ir::Class::ID)> build_destruction_plan;
            type_requires_destruction = [&](ir::Type::ID type_id) -> std::optional<bool> {
                const ir::Type* stored_type = program.find_type(type_id);
                if (stored_type == nullptr) {
                    return std::nullopt;
                }
                const ir::Type type = *stored_type;
                if (type.pointer_depth != 0 || type.reference_kind != ReferenceKind::none || type.qualifiers.is_slice() || type.intrinsic_type) {
                    return false;
                }
                if (!type.array_extents.empty()) {
                    ir::Type element_type = type;
                    element_type.id = {};
                    element_type.array_extents.clear();
                    return type_requires_destruction(program.intern_type(std::move(element_type)));
                }
                if (type.kind != ir::TypeKind::class_type || !type.class_type) {
                    return type.kind == ir::TypeKind::unresolved || type.kind == ir::TypeKind::template_parameter ? std::nullopt
                                                                                                                  : std::optional<bool>(false);
                }
                if (!build_destruction_plan(*type.class_type)) {
                    return std::nullopt;
                }
                const ir::Class* class_type = program.find_class(*type.class_type);
                return class_type == nullptr ? std::nullopt : std::optional<bool>(class_type->destruction_plan.requires_destruction);
            };
            build_destruction_plan = [&](ir::Class::ID class_id) {
                if (!class_id || class_id.index() >= program.classes.size()) {
                    return false;
                }
                const usize index = class_id.index();
                if (destruction_states[index] == 2) {
                    return true;
                }
                if (destruction_states[index] == 1) {
                    return false;
                }
                ir::Class& class_type = program.classes[index];
                if (!class_type.is_complete || class_type.template_parameter_count != 0) {
                    return false;
                }
                destruction_states[index] = 1;

                ir::ClassDestructionPlan plan;
                const ClassDecl& declaration = get<ClassDecl>(ast, class_type.syntax_declaration);
                for (const MemberFunctionDecl& method : declaration.member_functions) {
                    const FunctionDecl::ID function_id{static_cast<u32>(method.function.index.index() + 1)};
                    if (ast.pool<FunctionDecl>().at(function_id.index()).is_destructor()) {
                        plan.destructor = function_id;
                        break;
                    }
                }

                std::vector<ir::DestructionSubobject> data_members;
                usize layout_index = class_type.bases.size();
                for (const ir::ClassField& field : class_type.fields) {
                    if (field.is_static) {
                        continue;
                    }
                    const auto required = type_requires_destruction(field.type);
                    if (!required) {
                        diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, declaration.name_span,
                                                        "Could not establish a class member destruction dependency");
                        destruction_states[index] = 0;
                        return false;
                    }
                    if (*required) {
                        data_members.push_back(ir::DestructionSubobject{field.type, layout_index});
                    }
                    ++layout_index;
                }
                std::reverse(data_members.begin(), data_members.end());
                plan.subobjects = std::move(data_members);

                for (usize reverse_index = class_type.bases.size(); reverse_index > 0; --reverse_index) {
                    const usize base_index = reverse_index - 1;
                    ir::Type base_type;
                    base_type.kind = ir::TypeKind::class_type;
                    base_type.class_type = class_type.bases[base_index].class_type;
                    const ir::Type::ID base_type_id = program.intern_type(std::move(base_type));
                    const auto required = type_requires_destruction(base_type_id);
                    if (!required) {
                        diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, declaration.name_span,
                                                        "Could not establish a base-class destruction dependency");
                        destruction_states[index] = 0;
                        return false;
                    }
                    if (*required) {
                        plan.subobjects.push_back(ir::DestructionSubobject{base_type_id, base_index});
                    }
                }

                plan.requires_destruction = plan.destructor.has_value() || !plan.subobjects.empty();
                class_type.destruction_plan = std::move(plan);
                destruction_states[index] = 2;
                return true;
            };
            for (usize index = 0; index < program.classes.size(); ++index) {
                if (program.classes[index].is_complete && program.classes[index].template_parameter_count == 0 &&
                    !build_destruction_plan(program.classes[index].id)) {
                    if (diagnostics.errors.empty()) {
                        diagnostics.errors.emplace_back(core::ErrorCode::SemanticError,
                                                        get<ClassDecl>(ast, program.classes[index].syntax_declaration).name_span,
                                                        "Could not form a finite class destruction plan");
                    }
                    return false;
                }
            }
            return diagnostics.errors.empty();
        }
        core::Diagnostics analyze_semantics(CinnabarAST& ast, const frontend::TokenBuffer& tokens, ir::Program& program, const ClassIds& class_ids,
                                            std::vector<TemplateInstantiationRequest>& instantiations,
                                            std::unordered_set<FunctionDecl::ID, FunctionDecl::ID::Hash>& analyzed_function_bodies,
                                            const DeclarationVisibilityIndex* declaration_visibility,
                                            const ActiveFunctionInstanceContext* active_instance = nullptr) {
            core::Diagnostics diagnostics;
            const auto& interner = tokens.string_interner();
            const auto direct_initializer_arguments = [&](const VariableDecl& declaration) -> const ArgumentList* {
                if (!declaration.initializer || !ast.is<DirectInitExpr>(*declaration.initializer)) {
                    return nullptr;
                }
                return &ast.get<DirectInitExpr>(*declaration.initializer).arguments;
            };
            FunctionDeclarationIdentityService declaration_identity(ast, declaration_visibility, class_ids, program);
            ClassDeclarations classes;
            std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash> defined_classes;

            for (const ClassDecl& declaration : ast.pool<ClassDecl>()) {
                const std::string name(interner.find(declaration.name));
                const auto existing = classes.find(declaration.symbol);
                if (existing == classes.end() || (!existing->second->is_definition && declaration.is_definition)) {
                    classes[declaration.symbol] = &declaration;
                }
                if (declaration.is_definition && !defined_classes.insert(declaration.symbol).second) {
                    add_semantic_error(diagnostics, declaration.name_span, "Duplicate class definition: " + name);
                }
            }

            const auto class_definition_at = [&](frontend::Token::Symbol symbol, core::SourceSpan use) -> const ClassDecl* {
                if (declaration_visibility == nullptr) {
                    const auto declaration = classes.find(symbol);
                    return declaration != classes.end() && declaration->second->is_definition ? declaration->second : nullptr;
                }
                if (!use.file) {
                    return nullptr;
                }
                const LookupPoint point{use.file, use.offset};
                const ClassLookup lookup = declaration_visibility->class_lookup(ast, symbol, point);
                if (lookup.definition != nullptr) {
                    return &get<ClassDecl>(ast, lookup.definition->syntax);
                }
                const auto declaration = classes.find(symbol);
                if (declaration != classes.end() && declaration->second->is_definition && declaration->second->specialization_origin) {
                    const ClassLookup origin = declaration_visibility->class_lookup(ast, declaration->second->specialization_origin, point);
                    if (origin.definition != nullptr) {
                        return declaration->second;
                    }
                }
                return nullptr;
            };

            const auto check_complete_type = [&](const TypeSyntax& type, core::SourceSpan use, bool requires_definition) {
                if (!requires_definition || type.builtin != BuiltinType::none || type.template_parameter || type.pointer_depth != 0 ||
                    type.reference_kind != ReferenceKind::none) {
                    return;
                }
                if (class_definition_at(type.symbol, use) != nullptr || declaration_visibility == nullptr) {
                    return;
                }
                const ClassLookup lookup = declaration_visibility->class_lookup(ast, type.symbol, LookupPoint{use.file, use.offset});
                bool known_class = false;
                for (const SourceDecl::ID id : declaration_visibility->declarations().named(DeclarationKey::named(type.symbol))) {
                    const SourceDecl* occurrence = declaration_visibility->declarations().find(id);
                    known_class = known_class || (occurrence != nullptr && occurrence->kind == DeclarationKind::class_type);
                }
                if (known_class && (lookup.has_visible_declaration() || lookup.has_opaque_identity() || !type.alias_provenance.empty())) {
                    diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, use, "A complete class definition is not visible here");
                }
            };

            const auto is_nameable_without_definition = [&](const TypeSyntax& type, core::SourceSpan use) {
                if (declaration_visibility == nullptr || type.builtin != BuiltinType::none || type.template_parameter || !use.file) {
                    return false;
                }
                const ClassLookup lookup = declaration_visibility->class_lookup(ast, type.symbol, LookupPoint{use.file, use.offset});
                return lookup.has_visible_declaration() || lookup.has_opaque_identity();
            };

            const usize errors_before_completeness_validation = diagnostics.errors.size();
            for (const ClassDecl& declaration : ast.pool<ClassDecl>()) {
                for (const BaseClassDecl& base : declaration.base_classes) {
                    check_complete_type(base.type, base.span, true);
                }
                for (const DataMemberDecl& member : declaration.data_members) {
                    check_complete_type(member.type, member.span, !member.is_static);
                }
            }
            for (const VariableDecl& declaration : ast.pool<VariableDecl>()) {
                if (!declaration.is_inferred) {
                    check_complete_type(declaration.type, declaration.name_span, true);
                }
            }
            if (diagnostics.errors.size() != errors_before_completeness_validation) {
                return diagnostics;
            }

            for (const ClassDecl& declaration : ast.pool<ClassDecl>()) {
                std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash> direct_bases;
                for (const BaseClassDecl& base : declaration.base_classes) {
                    const auto target = classes.find(base.type.symbol);
                    if (target == classes.end() || !target->second->is_definition || !base.type.type_arguments.empty()) {
                        add_semantic_error(diagnostics, base.span, "A base type must name a defined, non-template class");
                    } else if (base.type.symbol == declaration.symbol) {
                        add_semantic_error(diagnostics, base.span, "A class cannot derive from itself");
                    } else if (!direct_bases.insert(base.type.symbol).second) {
                        add_semantic_error(diagnostics, base.span, "A base class may be listed only once");
                    }
                }
            }
            for (const ClassDecl& declaration : ast.pool<ClassDecl>()) {
                for (const BaseClassDecl& base : declaration.base_classes) {
                    const auto base_declaration = classes.find(base.type.symbol);
                    if (base_declaration == classes.end()) {
                        continue;
                    }
                    for (const MemberFunctionDecl& method : base_declaration->second->member_functions) {
                        const FunctionDecl& candidate = ast.get<FunctionDecl>(method.function);
                        if (candidate.is_destructor() && method.access == MemberAccess::private_access) {
                            add_semantic_error(diagnostics, base.span, "A direct base destructor must be accessible from the derived class");
                        }
                    }
                }
                for (const BaseUsingDecl& using_decl : declaration.base_usings) {
                    std::vector<std::vector<usize>> base_paths;
                    std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash> active_paths;
                    auto find_base_paths = [&](auto&& self, const ClassDecl& current, std::vector<usize>& path) -> void {
                        if (!active_paths.insert(current.symbol).second) {
                            return;
                        }
                        for (usize index = 0; index < current.base_classes.size(); ++index) {
                            const BaseClassDecl& base = current.base_classes[index];
                            path.push_back(index);
                            if (base.type.symbol == using_decl.base) {
                                base_paths.push_back(path);
                            } else if (const auto next = classes.find(base.type.symbol); next != classes.end()) {
                                self(self, *next->second, path);
                            }
                            path.pop_back();
                        }
                        active_paths.erase(current.symbol);
                    };
                    std::vector<usize> base_path;
                    find_base_paths(find_base_paths, declaration, base_path);
                    if (base_paths.empty()) {
                        add_semantic_error(diagnostics, using_decl.span, "A base using-declaration must name an accessible base class");
                        continue;
                    }
                    if (base_paths.size() != 1) {
                        add_semantic_error(diagnostics, using_decl.span, "The selected base subobject is ambiguous");
                        continue;
                    }
                    bool accessible_path = true;
                    const ClassDecl* path_owner = &declaration;
                    for (usize depth = 0; depth < base_paths.front().size(); ++depth) {
                        const usize index = base_paths.front()[depth];
                        if (depth > 0 && path_owner->base_classes[index].access == MemberAccess::private_access) {
                            accessible_path = false;
                        }
                        const auto next = classes.find(path_owner->base_classes[index].type.symbol);
                        path_owner = next == classes.end() ? nullptr : next->second;
                        if (!path_owner) {
                            break;
                        }
                    }
                    if (!accessible_path || !path_owner) {
                        add_semantic_error(diagnostics, using_decl.span, "The selected base class is inaccessible here");
                        continue;
                    }
                    const auto base = classes.find(using_decl.base);
                    if (base == classes.end()) {
                        continue;
                    }
                    if (interner.find(using_decl.member) == interner.find(base->second->name)) {
                        add_semantic_error(diagnostics, using_decl.span, "Constructor inheritance is not supported");
                        continue;
                    }
                    usize declarations_found = 0;
                    std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash> active_lookup;
                    auto count_named = [&](auto&& self, const ClassDecl& current) -> void {
                        if (!active_lookup.insert(current.symbol).second) {
                            return;
                        }
                        bool found_here = false;
                        for (const DataMemberDecl& member : current.data_members) {
                            found_here = found_here || (!member.is_static && member.name == using_decl.member);
                        }
                        for (const MemberFunctionDecl& method : current.member_functions) {
                            const FunctionDecl& candidate = ast.get<FunctionDecl>(method.function);
                            found_here =
                                found_here || (!candidate.is_constructor() && !candidate.is_destructor() && candidate.name == using_decl.member);
                        }
                        if (found_here) {
                            ++declarations_found;
                        } else {
                            for (const BaseClassDecl& parent : current.base_classes) {
                                const auto parent_entry = classes.find(parent.type.symbol);
                                if (parent_entry != classes.end()) {
                                    self(self, *parent_entry->second);
                                }
                            }
                        }
                        active_lookup.erase(current.symbol);
                    };
                    count_named(count_named, *base->second);
                    if (declarations_found == 0) {
                        add_semantic_error(diagnostics, using_decl.span, "The named member was not found in the selected base class");
                    } else if (declarations_found > 1) {
                        add_semantic_error(diagnostics, using_decl.span, "The named member is ambiguous in the selected base class");
                    }
                }
            }

            TypeIdentity type_identity(program, class_ids, interner);
            std::unordered_map<frontend::Token::Symbol, const TypeAliasDecl*, frontend::Token::Symbol::Hash> aliases;
            for (const TypeAliasDecl& declaration : ast.pool<TypeAliasDecl>()) {
                aliases.emplace(declaration.symbol, &declaration);
            }
            std::unordered_set<TemplateParameterId, TemplateParameterId::Hash> template_packs;
            const auto collect_template_packs = [&](const auto& declarations) {
                for (const auto& declaration : declarations) {
                    for (const TemplateParameterDecl& parameter : declaration.template_parameters) {
                        if (parameter.is_pack) {
                            template_packs.insert(parameter.id);
                        }
                    }
                }
            };
            collect_template_packs(ast.pool<ClassDecl>());
            collect_template_packs(ast.pool<TypeAliasDecl>());
            collect_template_packs(ast.pool<FunctionDecl>());
            collect_template_packs(ast.pool<ConceptDecl>());
            const auto contains_template_parameter = [](auto&& self, const TypeSyntax& type) -> bool {
                return type.template_parameter.has_value() || std::any_of(type.type_arguments.begin(), type.type_arguments.end(),
                                                                          [&](const TypeSyntax& argument) { return self(self, argument); });
            };
            const auto valid_pack_type_usage = [&](auto&& self, const TypeSyntax& type, bool is_type_argument) -> bool {
                if (type.template_pack_expansion) {
                    return is_type_argument && type.template_parameter && template_packs.contains(*type.template_parameter) &&
                           type.pointer_depth == 0 && type.type_arguments.empty() && type.array_extents.empty() &&
                           type.qualifiers == TypeQualifiers{} && type.binding_constness == BindingConstness::mutable_binding &&
                           type.alias_spelling.empty() && type.alias_arguments.empty() && type.alias_provenance.empty();
                }
                if (type.template_parameter && template_packs.contains(*type.template_parameter)) {
                    return false;
                }
                return std::all_of(type.type_arguments.begin(), type.type_arguments.end(),
                                   [&](const TypeSyntax& argument) { return self(self, argument, true); });
            };
            const auto type_syntax_is_resolved =
                [&](auto&& self, const TypeSyntax& type,
                    const std::unordered_set<TemplateParameterId, TemplateParameterId::Hash>& visible_parameters) -> bool {
                if (type.template_parameter) {
                    if (!visible_parameters.contains(*type.template_parameter)) {
                        return false;
                    }
                } else {
                    const ir::Type::ID id = type_identity.intern(type);
                    const ir::Type* resolved = program.find_type(id);
                    if (resolved == nullptr || resolved->kind == ir::TypeKind::unresolved) {
                        return false;
                    }
                }
                return std::all_of(type.type_arguments.begin(), type.type_arguments.end(),
                                   [&](const TypeSyntax& argument) { return self(self, argument, visible_parameters); });
            };
            const auto class_default_type_is_valid = [&](auto&& self, const TypeSyntax& type,
                                                         const std::unordered_set<TemplateParameterId, TemplateParameterId::Hash>& visible_parameters,
                                                         core::SourceSpan use) -> bool {
                if (type.template_parameter) {
                    const bool is_pack = template_packs.contains(*type.template_parameter);
                    if (!visible_parameters.contains(*type.template_parameter) || (is_pack && !type.template_pack_expansion) ||
                        (!is_pack && type.template_pack_expansion)) {
                        return false;
                    }
                } else if (type.template_pack_expansion) {
                    return false;
                } else {
                    const ClassDecl* class_declaration = nullptr;
                    const TypeAliasDecl* alias_declaration = nullptr;
                    if (declaration_visibility != nullptr) {
                        if (!use.file) {
                            return false;
                        }
                        const ClassLookup lookup = declaration_visibility->class_lookup(ast, type.symbol, LookupPoint{use.file, use.offset});
                        if (!lookup.declarations.empty()) {
                            class_declaration = &get<ClassDecl>(ast, lookup.declarations.front()->syntax);
                        }
                        if (class_declaration == nullptr && lookup.has_opaque_identity() && type.array_extents.empty() &&
                            !type.qualifiers.is_slice() && type.type_arguments.empty() && !type.has_template_argument_list &&
                            (type.pointer_depth == 1 || (type.pointer_depth == 0 && type.reference_kind != ReferenceKind::none))) {
                            return true;
                        }
                        const auto visible_aliases = declaration_visibility->visible_candidates(
                            DeclarationKey::named(type.symbol), DeclarationKind::type_alias, LookupPoint{use.file, use.offset});
                        if (!visible_aliases.empty()) {
                            alias_declaration = &ast.get<TypeAliasDecl>(visible_aliases.front()->syntax);
                        }
                        for (const SourceDecl::ID id : declaration_visibility->declarations().named(DeclarationKey::named(type.symbol))) {
                            const SourceDecl* occurrence = declaration_visibility->declarations().find(id);
                            if (occurrence != nullptr &&
                                (occurrence->kind == DeclarationKind::class_type || occurrence->kind == DeclarationKind::type_alias) &&
                                class_declaration == nullptr && alias_declaration == nullptr) {
                                return false;
                            }
                        }
                    } else {
                        if (const auto declaration = classes.find(type.symbol); declaration != classes.end()) {
                            class_declaration = declaration->second;
                        }
                        if (const auto alias = aliases.find(type.symbol); alias != aliases.end()) {
                            alias_declaration = alias->second;
                        }
                    }

                    if (class_declaration != nullptr &&
                        (!class_declaration->template_parameters.empty() ||
                         (type.has_template_argument_list && type.type_arguments.empty() && !class_declaration->specialization_origin))) {
                        const auto& parameters = class_declaration->template_parameters;
                        if (parameters.empty()) {
                            return false;
                        } else {
                            const auto pack_parameter = std::find_if(parameters.begin(), parameters.end(),
                                                                     [](const TemplateParameterDecl& parameter) { return parameter.is_pack; });
                            const usize fixed_count = static_cast<usize>(std::distance(parameters.begin(), pack_parameter));
                            if (pack_parameter == parameters.end() && type.type_arguments.size() > parameters.size()) {
                                return false;
                            }
                            const usize supplied_fixed_count = std::min(type.type_arguments.size(), fixed_count);
                            for (usize index = supplied_fixed_count; index < fixed_count; ++index) {
                                if (!parameters[index].default_type) {
                                    return false;
                                }
                            }
                        }
                    } else if (alias_declaration != nullptr) {
                        const auto& parameters = alias_declaration->template_parameters;
                        if (parameters.empty() && (type.has_template_argument_list || !type.type_arguments.empty())) {
                            return false;
                        }
                        const auto pack_parameter = std::find_if(parameters.begin(), parameters.end(),
                                                                 [](const TemplateParameterDecl& parameter) { return parameter.is_pack; });
                        const usize fixed_count = static_cast<usize>(std::distance(parameters.begin(), pack_parameter));
                        if (pack_parameter == parameters.end() && type.type_arguments.size() > parameters.size()) {
                            return false;
                        }
                        const usize supplied_fixed_count = std::min(type.type_arguments.size(), fixed_count);
                        for (usize index = supplied_fixed_count; index < fixed_count; ++index) {
                            if (!parameters[index].default_type) {
                                return false;
                            }
                        }
                    } else {
                        const ir::Type::ID id = type_identity.intern(type);
                        const ir::Type* resolved = program.find_type(id);
                        if (resolved == nullptr || resolved->kind == ir::TypeKind::unresolved) {
                            return false;
                        }
                    }
                }
                return std::all_of(type.type_arguments.begin(), type.type_arguments.end(),
                                   [&](const TypeSyntax& argument) { return self(self, argument, visible_parameters, use); });
            };
            for (const TypeAliasDecl& declaration : ast.pool<TypeAliasDecl>()) {
                std::unordered_set<TemplateParameterId, TemplateParameterId::Hash> visible_parameters;
                for (const TemplateParameterDecl& parameter : declaration.template_parameters) {
                    if (parameter.default_type &&
                        !class_default_type_is_valid(class_default_type_is_valid, *parameter.default_type, visible_parameters, parameter.span)) {
                        add_semantic_error(diagnostics, parameter.span, "An alias template default may only use earlier parameters and known types");
                    }
                    visible_parameters.insert(parameter.id);
                }
                const bool valid_pack_usage = valid_pack_type_usage(valid_pack_type_usage, declaration.target, false);
                if (!class_default_type_is_valid(class_default_type_is_valid, declaration.target, visible_parameters, declaration.name_span) &&
                    valid_pack_usage) {
                    add_semantic_error(diagnostics, declaration.name_span,
                                       "Unknown or out-of-scope type in alias '" + std::string(interner.find(declaration.name)) +
                                           "': " + describe_type(declaration.target));
                }
                if (!valid_pack_usage) {
                    diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, declaration.name_span,
                                                    "A type parameter pack must be expanded in a type argument list");
                }
            }
            for (const auto& entry : classes) {
                const ClassDecl* declaration = entry.second;
                if (declaration->template_parameters.empty() || declaration->specialization_origin) {
                    continue;
                }
                std::unordered_set<TemplateParameterId, TemplateParameterId::Hash> visible_parameters;
                for (const TemplateParameterDecl& parameter : declaration->template_parameters) {
                    if (parameter.default_type &&
                        !class_default_type_is_valid(class_default_type_is_valid, *parameter.default_type, visible_parameters, parameter.span)) {
                        add_semantic_error(diagnostics, parameter.span, "A class template default may only use earlier parameters and known types");
                    }
                    visible_parameters.insert(parameter.id);
                }
                for (const DataMemberDecl& member : declaration->data_members) {
                    if (!valid_pack_type_usage(valid_pack_type_usage, member.type, false)) {
                        diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, member.span,
                                                        "A type parameter pack must be expanded in a type argument list");
                    }
                }
            }
            const auto type_syntax_has_unresolved_type = [&](auto&& self, const TypeSyntax& type) -> bool {
                if (!type.template_parameter) {
                    const ir::Type::ID id = type_identity.intern(type);
                    const ir::Type* resolved = program.find_type(id);
                    if (resolved == nullptr || resolved->kind == ir::TypeKind::unresolved) {
                        return true;
                    }
                }
                return std::any_of(type.type_arguments.begin(), type.type_arguments.end(),
                                   [&](const TypeSyntax& argument) { return self(self, argument); });
            };
            std::unordered_map<frontend::Token::Symbol, ir::Concept::ID, frontend::Token::Symbol::Hash> concept_ids;
            const auto& concept_declarations = ast.pool<ConceptDecl>();
            concept_ids.reserve(concept_declarations.size());
            std::vector<std::optional<ir::Concept::ID>> concept_ids_by_declaration(concept_declarations.size());
            program.concepts.reserve(concept_declarations.size());
            std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash> declared_concepts;
            for (usize index = 0; index < concept_declarations.size(); ++index) {
                const ConceptDecl& declaration = concept_declarations[index];
                if (!declaration.is_inline && !declared_concepts.insert(declaration.name).second) {
                    add_semantic_error(diagnostics, declaration.name_span,
                                       "Duplicate concept declaration: " + std::string(interner.find(declaration.name)));
                    continue;
                }

                std::unordered_set<TemplateParameterId, TemplateParameterId::Hash> template_parameters;
                template_parameters.reserve(declaration.template_parameters.size());
                std::vector<TemplateParameterId> template_parameter_ids;
                template_parameter_ids.reserve(declaration.template_parameters.size());
                for (const TemplateParameterDecl& parameter : declaration.template_parameters) {
                    template_parameters.insert(parameter.id);
                    template_parameter_ids.push_back(parameter.id);
                }

                const auto make_requirement_type_pattern = [&](const TypeSyntax& type, bool allow_void, core::SourceSpan span,
                                                               bool member_owner) -> std::optional<ir::TypePattern> {
                    const auto is_known = [&](auto&& self, const TypeSyntax& current) -> bool {
                        if (current.template_parameter && !template_parameters.contains(*current.template_parameter)) {
                            return false;
                        }
                        if (!current.template_parameter) {
                            const ir::Type::ID current_id = type_identity.intern(current);
                            const ir::Type* record = program.find_type(current_id);
                            if (record == nullptr || record->kind == ir::TypeKind::unresolved) {
                                return false;
                            }
                        }
                        return std::all_of(current.type_arguments.begin(), current.type_arguments.end(),
                                           [&](const TypeSyntax& argument) { return self(self, argument); });
                    };
                    if (!is_known(is_known, type)) {
                        if (member_owner && !type.template_parameter) {
                            diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span,
                                                            "Namespace-qualified operation requirements are not supported");
                        } else {
                            add_semantic_error(diagnostics, span, "Unknown or out-of-scope type in concept requirement: " + describe_type(type));
                        }
                        return std::nullopt;
                    }
                    if (!allow_void && type.is_void()) {
                        add_semantic_error(diagnostics, span, "A concept operation parameter cannot have type void");
                        return std::nullopt;
                    }
                    if (member_owner && (type.pointer_depth != 0 || type.reference_kind != ReferenceKind::none ||
                                         !type.array_extents.empty() || type.qualifiers.is_slice() || type.intrinsic_type ||
                                         (!type.template_parameter && type.builtin == BuiltinType::none && !classes.contains(type.symbol)))) {
                        diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span,
                                                        "Operation requirement owner must be a built-in or class object type");
                        return std::nullopt;
                    }
                    if (type.intrinsic_type) {
                        const IntrinsicTypeDescriptor* intrinsic = find_intrinsic_type(*type.intrinsic_type);
                        if (!intrinsic || !valid_intrinsic_type_application(*intrinsic, type.type_arguments.size(), type.qualifiers,
                                                                            type.pointer_depth, type.array_extents)) {
                            add_semantic_error(diagnostics, span, "Invalid intrinsic type in concept requirement: " + describe_type(type));
                            return std::nullopt;
                        }
                    }
                    if (!member_owner && !contains_template_parameter(contains_template_parameter, type) &&
                        !supported_type(ast, type, allow_void, classes, declaration_visibility, span)) {
                        add_semantic_error(diagnostics, span, "Unsupported type in concept requirement: " + describe_type(type));
                        return std::nullopt;
                    }
                    const auto pattern = program.make_type_pattern(type_identity.intern(type));
                    if (!pattern) {
                        add_semantic_error(diagnostics, span, "Could not resolve type in concept requirement: " + describe_type(type));
                    }
                    return pattern;
                };

                bool valid = true;
                std::unordered_set<TemplateParameterId, TemplateParameterId::Hash> visible_parameters;
                std::vector<std::optional<ir::TypePattern>> default_type_arguments;
                default_type_arguments.reserve(declaration.template_parameters.size());
                for (const TemplateParameterDecl& parameter : declaration.template_parameters) {
                    if (!parameter.default_type) {
                        default_type_arguments.push_back(std::nullopt);
                    } else if (!type_syntax_is_resolved(type_syntax_is_resolved, *parameter.default_type, visible_parameters)) {
                        add_semantic_error(diagnostics, parameter.span, "A concept default type may only use earlier parameters and known types");
                        default_type_arguments.push_back(std::nullopt);
                        valid = false;
                    } else {
                        const auto pattern = program.make_type_pattern(type_identity.intern(*parameter.default_type));
                        default_type_arguments.push_back(pattern);
                        if (!pattern) {
                            add_semantic_error(diagnostics, parameter.span,
                                               "Could not resolve concept default type: " + describe_type(*parameter.default_type));
                            valid = false;
                        }
                    }
                    visible_parameters.insert(parameter.id);
                }

                std::vector<ir::OperationRequirement> requirements;
                requirements.reserve(declaration.requirements.size());
                for (const intermediate::OperationRequirement& source : declaration.requirements) {
                    ir::OperationRequirement requirement;
                    requirement.kind = source.kind == intermediate::OperationRequirement::Kind::function
                                           ? ir::OperationRequirement::Kind::function
                                           : ir::OperationRequirement::Kind::operator_overload;
                    requirement.name = source.name;
                    requirement.operator_kind = source.operator_kind;
                    requirement.namespace_owner = source.namespace_owner;
                    requirement.span = source.span;
                    if (source.member_owner) {
                        requirement.source_member_owner = source.member_owner;
                        requirement.member_owner = make_requirement_type_pattern(*source.member_owner, false, source.span, true);
                        valid = valid && requirement.member_owner.has_value();
                    }
                    requirement.source_parameter_types = source.parameter_types;
                    requirement.parameter_types.reserve(source.parameter_types.size());
                    for (const TypeSyntax& parameter_type : source.parameter_types) {
                        const auto pattern = make_requirement_type_pattern(parameter_type, false, source.span, false);
                        if (!pattern) {
                            valid = false;
                        } else {
                            requirement.parameter_types.push_back(*pattern);
                        }
                    }
                    requirement.source_return_type = source.return_type;
                    if (source.return_type) {
                        requirement.return_type = make_requirement_type_pattern(*source.return_type, true, source.span, false);
                        valid = valid && requirement.return_type.has_value();
                    } else {
                        add_semantic_error(diagnostics, source.span, "A concept operation requirement needs a return type");
                        valid = false;
                    }
                    requirement.source_return_alternatives = source.return_alternatives;
                    requirement.return_alternatives.reserve(source.return_alternatives.size());
                    for (const TypeSyntax& alternative : source.return_alternatives) {
                        const auto pattern = make_requirement_type_pattern(alternative, true, source.span, false);
                        if (!pattern) {
                            valid = false;
                        } else {
                            requirement.return_alternatives.push_back(*pattern);
                        }
                    }
                    requirements.push_back(std::move(requirement));
                }
                if (!valid) {
                    continue;
                }

                const ir::Concept::ID id{static_cast<u32>(program.concepts.size() + 1)};
                if (!declaration.is_inline) {
                    concept_ids.emplace(declaration.name, id);
                }
                concept_ids_by_declaration[index] = id;
                program.concepts.push_back(ir::Concept{
                    id, declaration.name, Expr::ID{CinnabarAST::kind<ConceptDecl>(), Expr::Index{static_cast<u32>(index + 1)}}, declaration.name_span,
                    std::move(template_parameter_ids), std::move(default_type_arguments), std::move(requirements)});
            }

            const auto resolve_constraint = [&](auto&& self, const ConstraintExpression& expression) -> std::optional<ir::ConstraintFormula> {
                ir::ConstraintFormula resolved;
                resolved.span = expression.span;
                if (expression.kind == ConstraintExpression::Kind::predicate) {
                    if (!expression.predicate) {
                        add_semantic_error(diagnostics, expression.span, "Malformed concept predicate");
                        return std::nullopt;
                    }
                    std::optional<ir::Concept::ID> selected_concept;
                    const std::vector<TypeSyntax>* expression_arguments = nullptr;
                    frontend::Token::Symbol named_concept{};
                    std::string concept_display_name;
                    if (const auto* named = std::get_if<NamedConceptReference>(&*expression.predicate)) {
                        if (named->qualified_name.size() != 1) {
                            diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, expression.span,
                                                            "Qualified concept lookup is not implemented yet");
                            return std::nullopt;
                        }
                        named_concept = named->qualified_name.front();
                        concept_display_name = std::string(interner.find(named_concept));
                        expression_arguments = &named->type_arguments;
                        if (declaration_visibility != nullptr && expression.span.file) {
                            const auto candidates =
                                declaration_visibility->visible_candidates(DeclarationKey::named(named_concept), DeclarationKind::concept_type,
                                                                           LookupPoint{expression.span.file, expression.span.offset});
                            if (candidates.size() > 1) {
                                add_semantic_error(diagnostics, expression.span, "Ambiguous concept name: " + concept_display_name);
                                return std::nullopt;
                            }
                            if (candidates.size() == 1) {
                                const Expr::ID syntax = candidates.front()->syntax;
                                if (syntax.kind == CinnabarAST::kind<ConceptDecl>() && syntax.index &&
                                    syntax.index.index() < concept_ids_by_declaration.size()) {
                                    selected_concept = concept_ids_by_declaration[syntax.index.index()];
                                }
                            }
                        } else if (const auto found = concept_ids.find(named_concept); found != concept_ids.end()) {
                            selected_concept = found->second;
                        }
                    } else {
                        const InlineConceptReference& inline_concept = std::get<InlineConceptReference>(*expression.predicate);
                        expression_arguments = &inline_concept.captured_arguments;
                        const Expr::ID syntax = inline_concept.definition;
                        if (syntax.kind == CinnabarAST::kind<ConceptDecl>() && syntax.index &&
                            syntax.index.index() < concept_ids_by_declaration.size()) {
                            const ConceptDecl& declaration = concept_declarations[syntax.index.index()];
                            if (declaration.is_inline) {
                                selected_concept = concept_ids_by_declaration[syntax.index.index()];
                                // The inline declaration has already emitted its primary validation
                                // diagnostic. Do not obscure it with an availability cascade.
                                if (!selected_concept) {
                                    return std::nullopt;
                                }
                            }
                        }
                        concept_display_name = "inline concept";
                    }
                    if (!selected_concept) {
                        if (named_concept) {
                            add_semantic_error(diagnostics, expression.span,
                                               "Concept is not visible at this declaration point: " + concept_display_name);
                        } else {
                            add_semantic_error(diagnostics, expression.span, "The inline concept definition is unavailable");
                        }
                        return std::nullopt;
                    }
                    const ir::Concept* concept_record = program.find_concept(*selected_concept);
                    if (concept_record == nullptr || expression_arguments == nullptr ||
                        expression_arguments->size() > concept_record->template_parameters.size()) {
                        add_semantic_error(diagnostics, expression.span, "Wrong number of template arguments for " + concept_display_name);
                        return std::nullopt;
                    }

                    const ConceptDecl& concept_declaration = ast.get<ConceptDecl>(concept_record->syntax_declaration);
                    template_detail::TypeSubstitution default_substitution;
                    std::vector<TypeSyntax> resolved_type_arguments;
                    std::vector<TypeSyntax> source_type_arguments;
                    resolved_type_arguments.reserve(concept_record->template_parameters.size());
                    source_type_arguments.reserve(concept_record->template_parameters.size());
                    for (usize index = 0; index < concept_record->template_parameters.size(); ++index) {
                        TypeSyntax argument;
                        TypeSyntax source_argument;
                        if (index < expression_arguments->size()) {
                            argument = (*expression_arguments)[index];
                            source_argument = argument;
                        } else if (concept_declaration.template_parameters[index].default_type) {
                            source_argument = *concept_declaration.template_parameters[index].default_type;
                            argument = source_argument;
                            if (!template_detail::substitute_type(argument, default_substitution)) {
                                add_semantic_error(diagnostics, expression.span, "Could not substitute a concept default type argument");
                                return std::nullopt;
                            }
                        } else {
                            add_semantic_error(diagnostics, expression.span, "Missing template argument for " + concept_display_name);
                            return std::nullopt;
                        }
                        if (type_syntax_has_unresolved_type(type_syntax_has_unresolved_type, argument)) {
                            add_semantic_error(diagnostics, expression.span, "Unknown type in concept argument: " + describe_type(argument));
                            return std::nullopt;
                        }
                        default_substitution.emplace(concept_record->template_parameters[index], argument);
                        resolved_type_arguments.push_back(std::move(argument));
                        source_type_arguments.push_back(std::move(source_argument));
                    }

                    ir::ConceptPredicate predicate;
                    predicate.concept_id = concept_record->id;
                    predicate.span = expression.span;
                    predicate.type_arguments.reserve(resolved_type_arguments.size());
                    predicate.source_type_arguments = std::move(source_type_arguments);
                    for (const TypeSyntax& argument : resolved_type_arguments) {
                        const ir::Type::ID type_id = type_identity.intern(argument);
                        const ir::Type* type = program.find_type(type_id);
                        if (type == nullptr || type->kind == ir::TypeKind::unresolved) {
                            add_semantic_error(diagnostics, expression.span, "Unknown type in concept argument: " + describe_type(argument));
                            return std::nullopt;
                        }
                        const auto pattern = program.make_type_pattern(type_id);
                        if (!pattern) {
                            add_semantic_error(diagnostics, expression.span, "Could not resolve concept argument type: " + describe_type(argument));
                            return std::nullopt;
                        }
                        predicate.type_arguments.push_back(*pattern);
                    }
                    resolved.predicate = std::move(predicate);
                    return resolved;
                }

                if (!expression.left || !expression.right) {
                    add_semantic_error(diagnostics, expression.span, "Malformed constraint expression");
                    return std::nullopt;
                }
                const auto left = self(self, *expression.left);
                const auto right = self(self, *expression.right);
                if (!left || !right) {
                    return std::nullopt;
                }
                resolved.kind = expression.kind == ConstraintExpression::Kind::conjunction ? ir::ConstraintFormula::Kind::conjunction
                                                                                           : ir::ConstraintFormula::Kind::disjunction;
                resolved.left = std::make_shared<ir::ConstraintFormula>(*left);
                resolved.right = std::make_shared<ir::ConstraintFormula>(*right);
                return resolved;
            };
            const auto constraint_contains_only_empty_concepts = [&](auto&& self, const ir::ConstraintFormula& formula) -> bool {
                if (formula.kind == ir::ConstraintFormula::Kind::predicate) {
                    if (!formula.predicate) {
                        return false;
                    }
                    const ir::Concept* concept_record = program.find_concept(formula.predicate->concept_id);
                    return concept_record != nullptr && concept_record->requirements.empty();
                }
                return formula.left && formula.right && self(self, *formula.left) && self(self, *formula.right);
            };
            const auto is_supported_binary_operator_requirement = [](const ir::OperationRequirement& requirement) {
                using Kind = frontend::Token::Kind;
                const bool supported_operator =
                    requirement.operator_kind == Kind::punc_plus || requirement.operator_kind == Kind::punc_equalequal ||
                    requirement.operator_kind == Kind::punc_exclamationequal || requirement.operator_kind == Kind::punc_lchevron ||
                    requirement.operator_kind == Kind::punc_rchevron || requirement.operator_kind == Kind::punc_lchevron_equal ||
                    requirement.operator_kind == Kind::punc_rchevron_equal;
                return requirement.kind == ir::OperationRequirement::Kind::operator_overload && supported_operator && !requirement.member_owner &&
                       requirement.return_type && requirement.parameter_types.size() == 2;
            };
            const auto concept_has_supported_shape = [&](ir::Concept::ID concept_id) {
                const ir::Concept* concept_record = program.find_concept(concept_id);
                if (concept_record == nullptr || concept_record->requirements.empty()) {
                    return concept_record != nullptr;
                }
                if (concept_record->template_parameters.empty()) {
                    return false;
                }
                return std::all_of(concept_record->requirements.begin(), concept_record->requirements.end(),
                                   [&](const ir::OperationRequirement& requirement) {
                                       if (requirement.kind == ir::OperationRequirement::Kind::operator_overload) {
                                           return is_supported_binary_operator_requirement(requirement);
                                       }
                                       if (requirement.kind != ir::OperationRequirement::Kind::function || !requirement.return_type) {
                                           return false;
                                       }
                                       if (!requirement.member_owner) {
                                           return true;
                                       }
                                       if (requirement.member_owner->pointer_depth != 0 || !requirement.member_owner->array_extents.empty() ||
                                           !requirement.member_owner->type_arguments.empty() || requirement.member_owner->qualifiers.has_value()) {
                                           return false;
                                       }
                                       const auto* owner_parameter = std::get_if<TemplateParameterId>(&requirement.member_owner->base);
                                       return owner_parameter != nullptr &&
                                              std::find(concept_record->template_parameters.begin(), concept_record->template_parameters.end(),
                                                        *owner_parameter) != concept_record->template_parameters.end();
                                   });
            };
            const auto constraint_has_supported_shape = [&](auto&& self, const ir::ConstraintFormula& formula) -> bool {
                if (formula.kind == ir::ConstraintFormula::Kind::predicate) {
                    return formula.predicate && concept_has_supported_shape(formula.predicate->concept_id);
                }
                return formula.left && formula.right && self(self, *formula.left) && self(self, *formula.right);
            };
            const auto constraint_has_template_parameter = [&](auto&& self, const ir::ConstraintFormula& formula) -> bool {
                const auto pattern_has_parameter = [&](auto&& pattern_self, const ir::TypePattern& pattern) -> bool {
                    return std::holds_alternative<TemplateParameterId>(pattern.base) ||
                           std::any_of(pattern.type_arguments.begin(), pattern.type_arguments.end(),
                                       [&](const ir::TypePattern& argument) { return pattern_self(pattern_self, argument); });
                };
                if (formula.kind == ir::ConstraintFormula::Kind::predicate) {
                    return !formula.predicate ||
                           std::any_of(formula.predicate->type_arguments.begin(), formula.predicate->type_arguments.end(),
                                       [&](const ir::TypePattern& argument) { return pattern_has_parameter(pattern_has_parameter, argument); });
                }
                return !formula.left || !formula.right || self(self, *formula.left) || self(self, *formula.right);
            };

            const auto same_type = [&](const TypeSyntax& left, const TypeSyntax& right) { return type_identity.same_type(left, right); };
            const auto ast_public_base_conversion = [&](const TypeSyntax& source, const TypeSyntax& target, core::SourceSpan use) {
                if (source.pointer_depth != 1 || target.pointer_depth != 1 || !source.array_extents.empty() || !target.array_extents.empty() ||
                    source.builtin != BuiltinType::none || target.builtin != BuiltinType::none ||
                    source.qualifiers.object_is_const() > target.qualifiers.object_is_const() || class_definition_at(source.symbol, use) == nullptr ||
                    class_definition_at(target.symbol, use) == nullptr) {
                    return false;
                }
                usize paths = 0;
                bool every_path_public = true;
                std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash> active;
                auto visit = [&](auto&& self, frontend::Token::Symbol current, bool public_path) -> void {
                    if (!active.insert(current).second) {
                        return;
                    }
                    const ClassDecl* declaration = class_definition_at(current, use);
                    if (declaration == nullptr) {
                        active.erase(current);
                        return;
                    }
                    for (const BaseClassDecl& base : declaration->base_classes) {
                        const bool next_public = public_path && base.access == MemberAccess::public_access;
                        if (base.type.symbol == target.symbol) {
                            if (class_definition_at(base.type.symbol, use) != nullptr) {
                                ++paths;
                                every_path_public = every_path_public && next_public;
                            }
                        } else {
                            self(self, base.type.symbol, next_public);
                        }
                    }
                    active.erase(current);
                };
                visit(visit, source.symbol, true);
                return paths == 1 && every_path_public;
            };
            const auto supported_explicit_cast = [&](const TypeSyntax& source, const TypeSyntax& target) {
                return detail::supported_explicit_cast(source, target, type_identity);
            };
            const auto normalize_signature_type = [](auto&& self, TypeSyntax type) -> TypeSyntax {
                if (type.pointer_depth == 0 && !type.qualifiers.is_slice()) {
                    type.qualifiers.object_constness = ObjectConstness::mutable_object;
                }
                for (TypeSyntax& argument : type.type_arguments) {
                    argument = self(self, std::move(argument));
                }
                return type;
            };
            const auto collect_binding_constness = [](auto&& self, const TypeSyntax& type, std::vector<BindingConstness>& result) -> void {
                result.push_back(type.binding_constness);
                for (const TypeSyntax& argument : type.type_arguments) {
                    self(self, argument, result);
                }
            };
            const auto canonicalize_template_parameters = [&](const FunctionDecl& function, TypeSyntax type) {
                std::unordered_map<TemplateParameterId, TemplateParameterId, TemplateParameterId::Hash> canonical_parameters;
                for (usize index = 0; index < function.template_parameters.size(); ++index) {
                    canonical_parameters.emplace(function.template_parameters[index].id, TemplateParameterId{static_cast<u32>(index + 1)});
                }
                const auto canonicalize = [&](auto&& self, TypeSyntax current) -> TypeSyntax {
                    if (current.template_parameter) {
                        const auto found = canonical_parameters.find(*current.template_parameter);
                        if (found != canonical_parameters.end()) {
                            current.template_parameter = found->second;
                        }
                    }
                    for (TypeSyntax& argument : current.type_arguments) {
                        argument = self(self, std::move(argument));
                    }
                    return current;
                };
                return canonicalize(canonicalize, std::move(type));
            };
            const auto make_constraint_formula_view =
                [&](auto&& self, const ir::ConstraintFormula* formula,
                    const std::shared_ptr<const FunctionIdentityContext>& context) -> std::shared_ptr<const ConstraintFormulaView> {
                auto result = std::make_shared<ConstraintFormulaView>();
                result->context_owner = context;
                if (formula == nullptr) {
                    return result;
                }
                if (formula->kind == ir::ConstraintFormula::Kind::predicate) {
                    if (!formula->predicate) {
                        result->kind = ConstraintFormulaView::Kind::invalid;
                    } else {
                        const auto atom = declaration_identity.semantic_constraint_atom(*formula->predicate, *context);
                        if (!atom) {
                            result->kind = ConstraintFormulaView::Kind::invalid;
                            return result;
                        }
                        auto atom_owner = std::make_shared<ConstraintAtomIdentity>(*atom);
                        result->kind = ConstraintFormulaView::Kind::predicate;
                        result->atom = ConstraintAtomView{atom_owner.get(), context.get()};
                        result->identity_owner = std::move(atom_owner);
                    }
                    return result;
                }
                if (!formula->left || !formula->right) {
                    result->kind = ConstraintFormulaView::Kind::invalid;
                    return result;
                }
                result->kind = formula->kind == ir::ConstraintFormula::Kind::conjunction ? ConstraintFormulaView::Kind::conjunction
                                                                                         : ConstraintFormulaView::Kind::disjunction;
                result->left = self(self, formula->left.get(), context);
                result->right = self(self, formula->right.get(), context);
                return result;
            };
            const auto constraint_implies = [&](const ir::ConstraintFormula* antecedent, FunctionDecl::ID antecedent_id,
                                                const ir::ConstraintFormula* consequent, FunctionDecl::ID consequent_id) -> std::optional<bool> {
                const auto& declarations = ast.pool<FunctionDecl>();
                if (!antecedent_id || !consequent_id || antecedent_id.index() >= declarations.size() ||
                    consequent_id.index() >= declarations.size()) {
                    return std::nullopt;
                }
                const FunctionDecl* left_function = &declarations.at(antecedent_id.index());
                const FunctionDecl* right_function = &declarations.at(consequent_id.index());
                const auto left_context = std::make_shared<FunctionIdentityContext>(FunctionIdentityContext{left_function, antecedent_id});
                const auto right_context = std::make_shared<FunctionIdentityContext>(FunctionIdentityContext{right_function, consequent_id});
                const auto antecedent_view = make_constraint_formula_view(make_constraint_formula_view, antecedent, left_context);
                const auto consequent_view = make_constraint_formula_view(make_constraint_formula_view, consequent, right_context);
                const ConstraintAtomEquivalence equivalent_atoms = [&](ConstraintAtomView lhs, ConstraintAtomView rhs) {
                    return declaration_identity.equivalent_constraint_atoms(lhs, rhs);
                };
                return intermediate::constraint_implies(*antecedent_view, *consequent_view, equivalent_atoms);
            };
            const auto same_template_constraint = [&](const FunctionDecl& left, const FunctionDecl& right) -> std::optional<bool> {
                const auto left_id = declaration_identity.function_id(left);
                const auto right_id = declaration_identity.function_id(right);
                if (!left_id || !right_id) {
                    return std::nullopt;
                }
                const ir::ConstraintFormula* left_formula =
                    program.resolved_function_constraints.contains(*left_id) ? &program.resolved_function_constraints.at(*left_id) : nullptr;
                const ir::ConstraintFormula* right_formula =
                    program.resolved_function_constraints.contains(*right_id) ? &program.resolved_function_constraints.at(*right_id) : nullptr;
                const auto left_implies_right = constraint_implies(left_formula, *left_id, right_formula, *right_id);
                const auto right_implies_left = constraint_implies(right_formula, *right_id, left_formula, *left_id);
                if (!left_implies_right || !right_implies_left) {
                    return std::nullopt;
                }
                return *left_implies_right && *right_implies_left;
            };
            const auto stable_constraint_suffix = [&](const FunctionDecl& function) -> std::optional<std::string> {
                using ConstraintTerm = std::vector<std::string>;
                using ConstraintTerms = std::vector<ConstraintTerm>;
                const auto declaration_id = [&](const FunctionDecl& declaration) {
                    const auto& declarations = ast.pool<FunctionDecl>();
                    const auto found = std::find_if(declarations.begin(), declarations.end(),
                                                    [&](const FunctionDecl& candidate) { return &candidate == &declaration; });
                    return FunctionDecl::ID{static_cast<u32>(std::distance(declarations.begin(), found) + 1)};
                };
                const auto constraint = program.resolved_function_constraints.find(declaration_id(function));
                if (constraint == program.resolved_function_constraints.end()) {
                    return std::string{};
                }
                const auto append_piece = [](std::string& output, std::string_view value) {
                    output += std::to_string(value.size());
                    output += ':';
                    output += value;
                };
                const auto append_type = [&](auto&& self, ir::Type::ID id, std::string& output, usize depth) -> bool {
                    if (depth > 256) {
                        return false;
                    }
                    const ir::Type* type = program.find_type(id);
                    if (type == nullptr) {
                        return false;
                    }
                    switch (type->kind) {
                    case ir::TypeKind::builtin:
                        output += 'b';
                        append_piece(output, core::builtin_type_name(type->builtin));
                        break;
                    case ir::TypeKind::null_pointer:
                        output += 'n';
                        break;
                    case ir::TypeKind::class_type: {
                        const ir::Class* class_type = type->class_type ? program.find_class(*type->class_type) : nullptr;
                        if (class_type == nullptr) {
                            return false;
                        }
                        const ir::Class* primary = class_type->primary_template ? program.find_class(*class_type->primary_template) : class_type;
                        if (primary == nullptr) {
                            return false;
                        }
                        output += 'c';
                        append_piece(output, primary->name);
                        output += 'g';
                        for (const ir::Type::ID argument : class_type->template_arguments) {
                            if (!self(self, argument, output, depth + 1)) {
                                return false;
                            }
                        }
                        break;
                    }
                    case ir::TypeKind::intrinsic:
                        if (!type->intrinsic_type) {
                            return false;
                        }
                        output += 'i';
                        output += std::to_string(static_cast<usize>(*type->intrinsic_type));
                        output += ';';
                        break;
                    case ir::TypeKind::tagged_result:
                        output += 'r';
                        for (const ir::Type::ID alternative : type->result_alternatives) {
                            if (!self(self, alternative, output, depth + 1)) {
                                return false;
                            }
                            output += ';';
                        }
                        break;
                    case ir::TypeKind::template_parameter:
                        if (!type->template_parameter) {
                            return false;
                        }
                        {
                            const auto parameter =
                                std::find_if(function.template_parameters.begin(), function.template_parameters.end(),
                                             [&](const TemplateParameterDecl& candidate) { return candidate.id == *type->template_parameter; });
                            if (parameter == function.template_parameters.end()) {
                                return false;
                            }
                            output += 't';
                            output += std::to_string(static_cast<usize>(std::distance(function.template_parameters.begin(), parameter)));
                        }
                        output += ';';
                        break;
                    case ir::TypeKind::unresolved:
                        if (!type->unresolved_name) {
                            return false;
                        }
                        output += 'u';
                        append_piece(output, interner.find(type->unresolved_name));
                        break;
                    }
                    output += 'p';
                    output += std::to_string(type->pointer_depth);
                    output += 'q';
                    output += std::to_string(static_cast<usize>(type->qualifiers.object_constness));
                    output += std::to_string(static_cast<usize>(type->qualifiers.access));
                    output += std::to_string(static_cast<usize>(type->qualifiers.shape));
                    output += 'a';
                    for (const usize extent : type->array_extents) {
                        output += std::to_string(extent);
                        output += ',';
                    }
                    output += '(';
                    for (const ir::Type::ID argument : type->type_arguments) {
                        if (!self(self, argument, output, depth + 1)) {
                            return false;
                        }
                    }
                    output += ')';
                    output += "r(";
                    for (const ir::Type::ID alternative : type->result_alternatives) {
                        if (!self(self, alternative, output, depth + 1)) {
                            return false;
                        }
                    }
                    output += ')';
                    return true;
                };
                const auto serialize_pattern = [&](auto&& self, const ir::TypePattern& pattern, std::string& output, usize depth) -> bool {
                    if (depth > 256) {
                        return false;
                    }
                    if (const auto* parameter = std::get_if<TemplateParameterId>(&pattern.base)) {
                        const auto found = std::find_if(function.template_parameters.begin(), function.template_parameters.end(),
                                                        [&](const TemplateParameterDecl& candidate) { return candidate.id == *parameter; });
                        if (found == function.template_parameters.end()) {
                            return false;
                        }
                        output += 'T';
                        output += std::to_string(static_cast<usize>(std::distance(function.template_parameters.begin(), found)));
                        output += ';';
                    } else if (!append_type(append_type, std::get<ir::Type::ID>(pattern.base), output, depth + 1)) {
                        return false;
                    }
                    output += 'p';
                    output += std::to_string(pattern.pointer_depth);
                    output += 'q';
                    if (pattern.qualifiers) {
                        output += std::to_string(static_cast<usize>(pattern.qualifiers->object_constness));
                        output += std::to_string(static_cast<usize>(pattern.qualifiers->access));
                        output += std::to_string(static_cast<usize>(pattern.qualifiers->shape));
                    } else {
                        output += '-';
                    }
                    output += 'a';
                    for (const usize extent : pattern.array_extents) {
                        output += std::to_string(extent);
                        output += ',';
                    }
                    output += '(';
                    for (const ir::TypePattern& argument : pattern.type_arguments) {
                        if (!self(self, argument, output, depth + 1)) {
                            return false;
                        }
                    }
                    output += ')';
                    output += "r(";
                    for (const ir::TypePattern& alternative : pattern.result_alternatives) {
                        if (!self(self, alternative, output, depth + 1)) {
                            return false;
                        }
                    }
                    output += ')';
                    return true;
                };
                const auto normalize_terms = [](ConstraintTerms terms) -> std::optional<ConstraintTerms> {
                    for (ConstraintTerm& term : terms) {
                        std::sort(term.begin(), term.end());
                        term.erase(std::unique(term.begin(), term.end()), term.end());
                    }
                    std::sort(terms.begin(), terms.end(), [](const ConstraintTerm& left, const ConstraintTerm& right) {
                        return left.size() == right.size() ? left < right : left.size() < right.size();
                    });
                    ConstraintTerms minimal;
                    for (ConstraintTerm& term : terms) {
                        const bool absorbed = std::any_of(minimal.begin(), minimal.end(), [&](const ConstraintTerm& kept) {
                            return kept.size() <= term.size() && std::includes(term.begin(), term.end(), kept.begin(), kept.end());
                        });
                        if (!absorbed) {
                            minimal.push_back(std::move(term));
                            if (minimal.size() > 4096) {
                                return std::nullopt;
                            }
                        }
                    }
                    std::sort(minimal.begin(), minimal.end());
                    return minimal;
                };
                const auto formula_terms = [&](auto&& self, const ir::ConstraintFormula& formula, usize depth) -> std::optional<ConstraintTerms> {
                    if (depth > 256) {
                        return std::nullopt;
                    }
                    if (formula.kind == ir::ConstraintFormula::Kind::predicate) {
                        if (!formula.predicate) {
                            return std::nullopt;
                        }
                        const ir::Concept* concept_record = program.find_concept(formula.predicate->concept_id);
                        if (concept_record == nullptr) {
                            return std::nullopt;
                        }
                        if (concept_record->requirements.empty()) {
                            return ConstraintTerms{ConstraintTerm{}};
                        }
                        std::string atom = "C";
                        const ConceptDecl& concept_declaration = ast.get<ConceptDecl>(concept_record->syntax_declaration);
                        if (concept_declaration.is_inline) {
                            atom += 'I';
                            atom += std::to_string(concept_declaration.name_span.file.index());
                            atom += ':';
                            atom += std::to_string(concept_declaration.name_span.offset);
                            atom += ':';
                            atom += std::to_string(concept_record->syntax_declaration.index.index());
                            atom += ';';
                        } else {
                            atom += 'N';
                            append_piece(atom, interner.find(concept_record->name));
                        }
                        atom += '(';
                        for (const ir::TypePattern& argument : formula.predicate->type_arguments) {
                            if (!serialize_pattern(serialize_pattern, argument, atom, 0)) {
                                return std::nullopt;
                            }
                        }
                        atom += ')';
                        return ConstraintTerms{ConstraintTerm{std::move(atom)}};
                    }
                    if (!formula.left || !formula.right) {
                        return std::nullopt;
                    }
                    const auto left = self(self, *formula.left, depth + 1);
                    const auto right = self(self, *formula.right, depth + 1);
                    if (!left || !right) {
                        return std::nullopt;
                    }
                    ConstraintTerms combined;
                    if (formula.kind == ir::ConstraintFormula::Kind::disjunction) {
                        combined = *left;
                        combined.insert(combined.end(), right->begin(), right->end());
                    } else {
                        if (left->size() != 0 && right->size() > 4096 / left->size()) {
                            return std::nullopt;
                        }
                        for (const ConstraintTerm& lhs : *left) {
                            for (const ConstraintTerm& rhs : *right) {
                                ConstraintTerm term = lhs;
                                term.insert(term.end(), rhs.begin(), rhs.end());
                                combined.push_back(std::move(term));
                            }
                        }
                    }
                    return normalize_terms(std::move(combined));
                };
                const auto terms = formula_terms(formula_terms, constraint->second, 0);
                if (!terms || (terms->size() == 1 && terms->front().empty())) {
                    return terms ? std::optional<std::string>(std::string{}) : std::nullopt;
                }
                std::string identity;
                for (const ConstraintTerm& term : *terms) {
                    identity += '[';
                    for (const std::string& atom : term) {
                        append_piece(identity, atom);
                    }
                    identity += ']';
                }
                u64 hash_one = 0xcbf29ce484222325ULL;
                u64 hash_two = 0x84222325cbf29ce4ULL;
                for (const unsigned char character : identity) {
                    hash_one = (hash_one ^ character) * 0x100000001b3ULL;
                    hash_two = (hash_two ^ static_cast<unsigned char>(character + 0x9d)) * 0x100000001b3ULL;
                }
                return std::format("_requires_{:016x}{:016x}", hash_one, hash_two);
            };
            const auto signature_of = [&](const FunctionDecl& function) {
                FunctionSignature signature;
                signature.template_parameter_count = function.template_parameters.size();
                if (function.owner_class) {
                    if (const auto owner = class_ids.find(*function.owner_class); owner != class_ids.end()) {
                        signature.owner = owner->second;
                    }
                }
                if (function.type_associated_owner) {
                    signature.type_associated_owner = type_identity.intern(*function.type_associated_owner);
                }
                signature.name = function.name;
                signature.form = function.form;
                signature.has_object_parameter = function.has_object_parameter;
                signature.object_is_mutable = function.object_is_mutable;
                signature.is_variadic = function.is_variadic;
                signature.declaration_entity = function.declaration_entity;
                signature.parameters.reserve(function.parameters.size());
                for (const FunctionParameter& parameter : function.parameters) {
                    std::vector<BindingConstness> binding_constness;
                    collect_binding_constness(collect_binding_constness, parameter.type, binding_constness);
                    signature.parameters.push_back(
                        ParameterSignature{type_identity.intern(normalize_signature_type(normalize_signature_type,
                                                                                         canonicalize_template_parameters(function, parameter.type))),
                                           std::move(binding_constness), requires_mutable_access(parameter.type)});
                }
                return signature;
            };
            const auto function_id = [&](const FunctionDecl& function) {
                const auto& declarations = ast.pool<FunctionDecl>();
                for (usize index = 0; index < declarations.size(); ++index) {
                    if (&declarations[index] == &function) {
                        return FunctionDecl::ID{static_cast<u32>(index + 1)};
                    }
                }
                throw std::logic_error("Function declaration is not in the AST pool");
            };
            const auto validate_template_defaults = [&](const FunctionDecl& function) {
                std::unordered_set<TemplateParameterId, TemplateParameterId::Hash> visible_parameters;
                bool valid = true;
                for (const TemplateParameterDecl& parameter : function.template_parameters) {
                    if (parameter.default_type) {
                        if (!type_syntax_is_resolved(type_syntax_is_resolved, *parameter.default_type, visible_parameters)) {
                            add_semantic_error(diagnostics, parameter.span,
                                               "A function template default may only use earlier parameters and known types");
                            valid = false;
                        }
                    }
                    visible_parameters.insert(parameter.id);
                }
                return valid;
            };

            for (const ClassDecl& declaration : ast.pool<ClassDecl>()) {
                if (!declaration.is_definition) {
                    continue;
                }
                if (!declaration.template_parameters.empty() && !declaration.specialization_origin) {
                    continue;
                }

                std::unordered_set<std::string> member_names;
                std::unordered_map<FunctionSignature, std::pair<const FunctionDecl*, MemberAccess>, FunctionSignatureHash> method_signatures;
                for (const DataMemberDecl& member : declaration.data_members) {
                    const std::string member_name(interner.find(member.name));
                    const std::string type_name = member.type.name;
                    const auto member_class = classes.find(member.type.symbol);

                    if (member.type.builtin == BuiltinType::void_type && member.type.pointer_depth == 0) {
                        add_semantic_error(diagnostics, member.span, "A data member cannot have type void");
                    } else if (member_class != classes.end() && member.type.pointer_depth == 0 && !member_class->second->is_definition) {
                        add_semantic_error(diagnostics, member.span, "A data member cannot have incomplete class type " + type_name);
                    } else if (!supported_type(ast, member.type, false, classes, declaration_visibility, member.span)) {
                        add_semantic_error(diagnostics, member.span, "Unsupported data member type: " + describe_type(member.type));
                    }

                    if (member.type.symbol == declaration.name && member.type.pointer_depth == 0) {
                        add_semantic_error(diagnostics, member.span, "A class cannot contain itself by value");
                    }
                    if (member.is_static) {
                        add_semantic_error(diagnostics, member.span, "Static data members are not supported by this bootstrap compiler");
                    }
                    if (member.initializer.has_value()) {
                        add_semantic_error(diagnostics, member.span, "Data member initializers are not supported by this bootstrap compiler");
                    }
                    if (!member_names.insert(member_name).second) {
                        add_semantic_error(diagnostics, member.span, "Duplicate data member: " + member_name);
                    }
                }

                for (const MemberFunctionDecl& method : declaration.member_functions) {
                    const FunctionDecl& function = ast.get<FunctionDecl>(method.function);
                    if (!function.template_parameters.empty() || function.constraint) {
                        continue;
                    }
                    if (!function.is_destructor()) {
                        FunctionSignature signature = signature_of(function);
                        signature.access = method.access;
                        const auto [existing, inserted] =
                            method_signatures.emplace(signature, std::pair<const FunctionDecl*, MemberAccess>(&function, method.access));
                        if (!inserted) {
                            const FunctionDecl& previous = *existing->second.first;
                            if (!same_type(previous.return_type, function.return_type) ||
                                previous.return_discardability != function.return_discardability || previous.is_implicit != function.is_implicit ||
                                existing->second.second != method.access) {
                                add_semantic_error(diagnostics, function.name_span,
                                                   "Redeclarations of a member function must agree in return type, "
                                                   "discardability, access, and implicit status");
                            }
                        }
                    }
                    if (!function.is_constructor()) {
                        continue;
                    }

                    std::unordered_set<std::string> initialized_members;
                    for (const MemberInitializer& initializer : function.member_initializers) {
                        const std::string member_name(interner.find(initializer.member));
                        std::string initialization_key = member_name;
                        initialization_key += initializer.access ? std::format("#{}", static_cast<unsigned>(*initializer.access)) : "#unqualified";
                        const auto member =
                            std::find_if(declaration.data_members.begin(), declaration.data_members.end(), [&](const DataMemberDecl& candidate) {
                                return interner.find(candidate.name) == member_name &&
                                       (!initializer.access || candidate.access == *initializer.access);
                            });
                        if (member == declaration.data_members.end()) {
                            add_semantic_error(diagnostics, initializer.span, "Constructor initializer names no data member: " + member_name);
                        } else if (member->is_static) {
                            add_semantic_error(diagnostics, initializer.span, "A constructor initializer must name a non-static data member");
                        }
                        if (!initialized_members.insert(std::move(initialization_key)).second) {
                            add_semantic_error(diagnostics, initializer.span, "A data member cannot be initialized more than once");
                        }
                    }
                    std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash> initialized_bases;
                    for (const BaseInitializer& initializer : function.base_initializers) {
                        const auto direct = std::find_if(declaration.base_classes.begin(), declaration.base_classes.end(),
                                                         [&](const BaseClassDecl& base) { return base.type.symbol == initializer.type.symbol; });
                        if (direct == declaration.base_classes.end()) {
                            add_semantic_error(diagnostics, initializer.span, "A base initializer must name a direct base class");
                        }
                        if (!initialized_bases.insert(initializer.type.symbol).second) {
                            add_semantic_error(diagnostics, initializer.span, "A direct base cannot be initialized more than once");
                        }
                    }
                }
            }

            std::unordered_map<frontend::Token::Symbol, unsigned char, frontend::Token::Symbol::Hash> layout_states;
            std::function<void(const ClassDecl&)> visit_layout = [&](const ClassDecl& declaration) {
                layout_states[declaration.symbol] = 1;
                for (const BaseClassDecl& base : declaration.base_classes) {
                    const auto dependency = classes.find(base.type.symbol);
                    if (dependency == classes.end() || !dependency->second->is_definition) {
                        continue;
                    }
                    const unsigned char state = layout_states[base.type.symbol];
                    if (state == 1) {
                        add_semantic_error(diagnostics, base.span, "Cyclic class inheritance involving " + base.type.name);
                    } else if (state == 0) {
                        visit_layout(*dependency->second);
                    }
                }
                for (const DataMemberDecl& member : declaration.data_members) {
                    if (member.type.pointer_depth != 0) {
                        continue;
                    }
                    const auto dependency = classes.find(member.type.symbol);
                    if (dependency == classes.end() || !dependency->second->is_definition) {
                        continue;
                    }

                    const unsigned char state = layout_states[member.type.symbol];
                    if (state == 1) {
                        add_semantic_error(diagnostics, member.span, "Cyclic by-value class member layout involving " + member.type.name);
                    } else if (state == 0) {
                        visit_layout(*dependency->second);
                    }
                }
                layout_states[declaration.symbol] = 2;
            };
            for (const auto& [name, declaration] : classes) {
                if (declaration->is_definition && declaration->template_parameters.empty() && layout_states[name] == 0) {
                    visit_layout(*declaration);
                }
            }

            std::unordered_map<FunctionSignature, std::vector<const FunctionDecl*>, FunctionSignatureHash> function_signatures;
            std::unordered_map<frontend::Token::Symbol, std::vector<const FunctionDecl*>, frontend::Token::Symbol::Hash> functions_by_name;
            std::unordered_map<const FunctionDecl*, std::vector<const FunctionDecl*>> function_entity_declarations;
            const auto register_entity_declaration = [&](const FunctionDecl* previous, const FunctionDecl* current) {
                auto [entity, inserted] = function_entity_declarations.try_emplace(previous);
                if (inserted) {
                    entity->second.push_back(previous);
                }
                if (std::find(entity->second.begin(), entity->second.end(), current) == entity->second.end()) {
                    entity->second.push_back(current);
                }
                const std::vector<const FunctionDecl*> declarations = entity->second;
                for (const FunctionDecl* occurrence : declarations) {
                    function_entity_declarations[occurrence] = declarations;
                }
            };
            const auto function_entity_is_visible = [&](const FunctionDecl& candidate, core::SourceSpan use) {
                if (declaration_visibility == nullptr || !use.file) {
                    return true;
                }

                const FunctionDecl* source_candidate = &candidate;
                if (source_candidate->owner_class) {
                    return class_definition_at(*source_candidate->owner_class, use) != nullptr;
                }
                const auto entity = function_entity_declarations.find(source_candidate);
                std::vector<SourceDecl::ID> source_declarations;
                if (entity != function_entity_declarations.end()) {
                    source_declarations.reserve(entity->second.size());
                    for (const FunctionDecl* occurrence : entity->second) {
                        if (const auto id = declaration_visibility->source_id(function_id(*occurrence))) {
                            source_declarations.push_back(*id);
                        } else {
                            if (occurrence->name_span.file == use.file) {
                                return true;
                            }
                            assert(occurrence->is_implicit || !occurrence->name_span.file);
                        }
                    }
                } else if (const auto id = declaration_visibility->source_id(function_id(*source_candidate))) {
                    source_declarations.push_back(*id);
                } else {
                    if (source_candidate->name_span.file == use.file) {
                        return true;
                    }
                    assert(source_candidate->is_implicit || !source_candidate->name_span.file);
                }
                return declaration_visibility->any_visible(source_declarations, LookupPoint{use.file, use.offset});
            };
            for (FunctionDecl& function : ast.pool<FunctionDecl>()) {
                if (function.owner_class && classes.contains(*function.owner_class) &&
                    !classes.at(*function.owner_class)->template_parameters.empty()) {
                    // Keep dependent class-template members in the AST. They are checked when the
                    // compiler can instantiate the owning class template.
                    continue;
                }
                if (!validate_template_defaults(function)) {
                    continue;
                }
                if (function.constraint) {
                    if (const auto resolved = resolve_constraint(resolve_constraint, *function.constraint)) {
                        program.resolved_function_constraints.emplace(function_id(function), *resolved);
                        if (!constraint_has_supported_shape(constraint_has_supported_shape, *resolved) ||
                            (function.template_parameters.empty() &&
                             constraint_has_template_parameter(constraint_has_template_parameter, *resolved)) ||
                            (function.owner_class && !function.class_method_origin) || function.is_constructor() || function.is_destructor() ||
                            function.c_linkage || function.is_variadic) {
                            diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, function.name_span,
                                                            "This function constraint form is not supported by the bootstrap compiler");
                            continue;
                        }
                    }
                    if (!program.resolved_function_constraints.contains(function_id(function))) {
                        continue;
                    }
                    const auto suffix = stable_constraint_suffix(function);
                    if (!suffix) {
                        diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, function.name_span,
                                                        "Could not create a stable identity for this function constraint within the compiler's "
                                                        "analysis budget");
                        continue;
                    }
                    function.constraint_link_suffix = *suffix;
                }
                const FunctionSignature signature = signature_of(function);
                if (!function.template_parameters.empty()) {
                    if (function.class_method_origin) {
                        const auto supported_member_template_type = [&](const TypeSyntax& source_type, bool allow_void,
                                                                        core::SourceSpan use) {
                            TypeSyntax checked_type = source_type;
                            template_detail::TypeSubstitution witnesses;
                            for (const TemplateParameterDecl& parameter : function.template_parameters) {
                                TypeSyntax witness{BuiltinType::i32};
                                witnesses.emplace(parameter.id, std::move(witness));
                            }
                            return template_detail::substitute_type(checked_type, witnesses) &&
                                   supported_type(ast, checked_type, allow_void, classes, declaration_visibility, use);
                        };
                        if (!supported_member_template_type(function.return_type, true, function.name_span)) {
                            add_semantic_error(diagnostics, function.name_span,
                                               "Unsupported member-template return type: " + describe_type(function.return_type));
                        }
                        for (const FunctionParameter& parameter : function.parameters) {
                            if (!supported_member_template_type(parameter.type, false, parameter.span)) {
                                add_semantic_error(diagnostics, parameter.span,
                                                   "Unsupported member-template parameter type: " + describe_type(parameter.type));
                            }
                        }
                        continue;
                    }
                    if (function.is_token_operator() || function.is_constructor() || function.is_destructor() || function.c_linkage ||
                        function.is_variadic) {
                        diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, function.name_span,
                                                        "Only fixed-arity Cinnabar function templates are supported");
                        continue;
                    }
                    auto& declarations = function_signatures[signature];
                    std::optional<usize> redeclaration_index;
                    bool equivalence_unsupported = false;
                    for (usize index = 0; index < declarations.size(); ++index) {
                        const auto equivalent = same_template_constraint(*declarations[index], function);
                        if (!equivalent) {
                            equivalence_unsupported = true;
                            break;
                        }
                        if (*equivalent) {
                            redeclaration_index = index;
                            break;
                        }
                    }
                    if (equivalence_unsupported) {
                        diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, function.name_span,
                                                        "Could not normalize function-template constraints within the analysis budget");
                        continue;
                    }
                    if (redeclaration_index) {
                        const FunctionDecl& previous = *declarations[*redeclaration_index];
                        bool defaults_match = previous.template_parameters.size() == function.template_parameters.size();
                        if (defaults_match) {
                            for (usize index = 0; index < function.template_parameters.size(); ++index) {
                                const auto& previous_default = previous.template_parameters[index].default_type;
                                const auto& current_default = function.template_parameters[index].default_type;
                                defaults_match = defaults_match && previous_default.has_value() == current_default.has_value();
                                if (defaults_match && previous_default) {
                                    defaults_match = same_type(canonicalize_template_parameters(previous, *previous_default),
                                                               canonicalize_template_parameters(function, *current_default));
                                }
                            }
                        }
                        const bool compatible_without_defaults = same_type(canonicalize_template_parameters(previous, previous.return_type),
                                                                           canonicalize_template_parameters(function, function.return_type)) &&
                                                                 previous.return_discardability == function.return_discardability &&
                                                                 previous.parameters.size() == function.parameters.size() &&
                                                                 previous.is_implicit == function.is_implicit;
                        if (!compatible_without_defaults || !defaults_match) {
                            const std::string message = compatible_without_defaults ? "Conflicting default type arguments for function template: "
                                                                                    : "Conflicting declarations for function template: ";
                            add_semantic_error(diagnostics, function.name_span, message + std::string(interner.find(function.name)));
                        } else if (function.is_definition() && previous.is_definition()) {
                            add_semantic_error(diagnostics, function.name_span,
                                               "Duplicate function template definition: " + std::string(interner.find(function.name)));
                        } else if (function.is_definition()) {
                            declarations[*redeclaration_index] = &function;
                        }
                        if (compatible_without_defaults && defaults_match) {
                            register_entity_declaration(&previous, &function);
                        }
                        function.constraint_link_suffix = previous.constraint_link_suffix;
                        if (function.is_definition()) {
                            auto& overloads = functions_by_name[function.name];
                            const auto previous_entry = std::find(overloads.begin(), overloads.end(), &previous);
                            if (previous_entry != overloads.end()) {
                                *previous_entry = &function;
                            }
                        }
                    } else {
                        declarations.push_back(&function);
                        functions_by_name[function.name].push_back(&function);
                        function_entity_declarations[&function] = {&function};
                    }
                    continue;
                }

                auto& declarations = function_signatures[signature];
                std::optional<usize> redeclaration_index;
                bool equivalence_unsupported = false;
                for (usize index = 0; index < declarations.size(); ++index) {
                    const auto equivalent = same_template_constraint(*declarations[index], function);
                    if (!equivalent) {
                        equivalence_unsupported = true;
                        break;
                    }
                    if (*equivalent) {
                        redeclaration_index = index;
                        break;
                    }
                }
                if (equivalence_unsupported) {
                    diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, function.name_span,
                                                    "Could not normalize function constraints within the analysis budget");
                    continue;
                }
                const FunctionDecl* previous_declaration = redeclaration_index ? declarations[*redeclaration_index] : nullptr;
                if (previous_declaration != nullptr) {
                    const FunctionDecl& previous = *previous_declaration;
                    bool compatible = same_type(previous.return_type, function.return_type) &&
                                      previous.return_discardability == function.return_discardability &&
                                      previous.parameters.size() == function.parameters.size() && previous.is_variadic == function.is_variadic &&
                                      previous.c_linkage == function.c_linkage && previous.is_implicit == function.is_implicit;
                    if (compatible) {
                        for (usize index = 0; index < function.parameters.size(); ++index) {
                            compatible = compatible && same_type(previous.parameters[index].type, function.parameters[index].type) &&
                                         previous.parameters[index].type.qualifiers.has_mutable_access() ==
                                             function.parameters[index].type.qualifiers.has_mutable_access();
                        }
                    }
                    if (!compatible) {
                        add_semantic_error(diagnostics, function.name_span,
                                           "Conflicting declarations for function: " + std::string(interner.find(function.name)));
                    } else if (function.is_definition() && previous.is_definition()) {
                        add_semantic_error(diagnostics, function.name_span,
                                           "Duplicate function definition: " + std::string(interner.find(function.name)));
                    } else if (function.is_definition()) {
                        declarations[*redeclaration_index] = &function;
                    }
                    if (compatible) {
                        register_entity_declaration(previous_declaration, &function);
                    }
                    function.constraint_link_suffix = previous.constraint_link_suffix;
                    if (function.is_definition() && !function.owner_class && !function.is_token_operator() && !function.is_constructor() &&
                        !function.is_destructor()) {
                        auto& overloads = functions_by_name[function.name];
                        const auto previous_entry = std::find(overloads.begin(), overloads.end(), previous_declaration);
                        if (previous_entry != overloads.end()) {
                            *previous_entry = &function;
                        }
                    }
                } else {
                    if (function.c_linkage && function.is_definition() && !declarations.empty()) {
                        add_semantic_error(diagnostics, function.name_span, "Distinct constrained C-linkage overloads cannot share a definition");
                        continue;
                    }
                    declarations.push_back(&function);
                    function_entity_declarations[&function] = {&function};
                    if (!function.owner_class && !function.is_token_operator() && !function.is_constructor() && !function.is_destructor()) {
                        functions_by_name[function.name].push_back(&function);
                    }
                }

                if (!supported_type(ast, function.return_type, true, classes, declaration_visibility, function.name_span)) {
                    add_semantic_error(diagnostics, function.name_span, "Unsupported return type: " + describe_type(function.return_type));
                }
                if (function.type_associated_owner) {
                    const TypeSyntax& owner = *function.type_associated_owner;
                    bool valid_owner = owner.pointer_depth == 0 && owner.reference_kind == ReferenceKind::none &&
                                       owner.array_extents.empty() && !owner.qualifiers.is_slice() && !owner.intrinsic_type;
                    if (owner.template_parameter) {
                        valid_owner = valid_owner &&
                                      std::any_of(function.template_parameters.begin(), function.template_parameters.end(),
                                                  [&](const TemplateParameterDecl& parameter) { return parameter.id == *owner.template_parameter; });
                    } else if (owner.builtin != BuiltinType::none) {
                        valid_owner = valid_owner && owner.builtin != BuiltinType::void_type;
                    } else {
                        const ir::Type* owner_type = program.find_type(type_identity.intern(owner));
                        valid_owner = valid_owner && owner_type != nullptr && owner_type->kind == ir::TypeKind::class_type;
                    }
                    if (!valid_owner) {
                        add_semantic_error(diagnostics, function.name_span,
                                           "A type-associated function owner must be a built-in or class object type");
                    }
                    if (function.owner_class) {
                        add_semantic_error(diagnostics, function.name_span,
                                           "A function cannot have both a class receiver owner and a type-associated owner");
                    }
                }
                if (function.c_linkage && function.return_type.pointer_depth == 0 && classes.contains(function.return_type.symbol)) {
                    add_semantic_error(diagnostics, function.name_span, "C linkage functions cannot return class values by value");
                }
                for (const FunctionParameter& parameter : function.parameters) {
                    if (!supported_type(ast, parameter.type, false, classes, declaration_visibility, parameter.span)) {
                        add_semantic_error(diagnostics, parameter.span, "Unsupported parameter type: " + describe_type(parameter.type));
                    }
                    if (function.c_linkage && parameter.type.pointer_depth == 0 && classes.contains(parameter.type.symbol)) {
                        add_semantic_error(diagnostics, parameter.span, "C linkage functions cannot accept class values by value");
                    }
                }
                if (function.is_token_operator()) {
                    if (function.parameters.size() != 1 && function.parameters.size() != 2) {
                        add_semantic_error(diagnostics, function.name_span, "An operator overload requires one or two parameters");
                    } else {
                        const auto is_primitive = [](const TypeSyntax& type) {
                            return type.pointer_depth == 0 &&
                                   (type.builtin == BuiltinType::void_type || type.builtin == BuiltinType::bool_type ||
                                    type.builtin == BuiltinType::char_type || type.builtin == BuiltinType::f32 || type.builtin == BuiltinType::f64 ||
                                    type.builtin == BuiltinType::wchar_type || type.builtin == BuiltinType::wwchar_type ||
                                    core::find_integer_type(type.builtin).has_value());
                        };
                        if (std::all_of(function.parameters.begin(), function.parameters.end(),
                                        [&](const FunctionParameter& parameter) { return is_primitive(parameter.type); })) {
                            add_semantic_error(diagnostics, function.name_span, "At least one operator operand must have a non-primitive type");
                        }
                    }
                }
            }

            for (const auto& [name_symbol, overloads] : functions_by_name) {
                if (overloads.size() <= 1) {
                    continue;
                }
                const std::string name(interner.find(name_symbol));
                const bool contains_c_linkage =
                    std::any_of(overloads.begin(), overloads.end(), [](const FunctionDecl* function) { return function->c_linkage; });
                const bool contains_variadic =
                    std::any_of(overloads.begin(), overloads.end(), [](const FunctionDecl* function) { return function->is_variadic; });
                if (name == "main") {
                    add_semantic_error(diagnostics, overloads.back()->name_span, "The entry-point function 'main' cannot be overloaded");
                } else if (contains_c_linkage) {
                    add_semantic_error(diagnostics, overloads.back()->name_span,
                                       "C-linkage functions cannot share an overload set with Cinnabar functions");
                } else if (contains_variadic) {
                    add_semantic_error(diagnostics, overloads.back()->name_span, "Overload sets containing variadic functions are not supported");
                }
            }

            for (FunctionDecl& source_function : ast.pool<FunctionDecl>()) {
                const FunctionDecl::ID analyzed_function = function_id(source_function);
                const bool is_active_instance = active_instance != nullptr && active_instance->source_declaration == analyzed_function;
                const bool dependent_class_member = source_function.owner_class && classes.contains(*source_function.owner_class) &&
                                                    !classes.at(*source_function.owner_class)->template_parameters.empty();
                if (!source_function.is_definition() ||
                    (source_function.body_validation == FunctionBodyValidation::deferred && !is_active_instance) ||
                    (!source_function.template_parameters.empty() && !is_active_instance) ||
                    (source_function.constraint && !is_active_instance) || (dependent_class_member && !is_active_instance)) {
                    continue;
                }
                FunctionBodySemanticView function(source_function, is_active_instance ? active_instance->substitution : nullptr,
                                                  is_active_instance ? active_instance->concrete_arguments : nullptr);
                const auto resolve_instance_body_type = [&](const TypeSyntax& source_type) -> std::optional<TypeSyntax> {
                    TypeSyntax resolved = source_type;
                    if (is_active_instance && active_instance->substitution != nullptr &&
                        !template_detail::substitute_type(resolved, *active_instance->substitution)) {
                        return std::nullopt;
                    }
                    return resolved;
                };
                if (!function.valid) {
                    add_semantic_error(diagnostics, source_function.name_span,
                                       "Could not substitute the function signature in this instance context");
                    continue;
                }
                const usize errors_before_function = diagnostics.errors.size();
                const FunctionDecl::ID source_declaration =
                    is_active_instance             ? analyzed_function
                    : function.class_method_origin ? FunctionDecl::ID{static_cast<u32>(function.class_method_origin->source_function.index() + 1)}
                                                   : analyzed_function;
                ir::SemanticFactContext semantic_fact_context;
                semantic_fact_context.owner_declaration = source_declaration;
                const FunctionEntityResolution function_entity = resolve_function_entity(ast, analyzed_function);
                if (function.class_method_origin) {
                    semantic_fact_context.function_entity = function.class_method_origin->primary_entity;
                } else if (function_entity.state == FunctionEntityResolutionState::available && function_entity.entity) {
                    semantic_fact_context.function_entity = *function_entity.entity;
                }
                const FunctionDecl& lexical_declaration = ast.pool<FunctionDecl>().at(source_declaration.index());
                semantic_fact_context.definition_lookup = LookupPoint{lexical_declaration.name_span.file, lexical_declaration.name_span.offset};
                if (function.owner_class) {
                    const auto owner = class_ids.find(*function.owner_class);
                    const ir::Class* class_record = owner == class_ids.end() ? nullptr : program.find_class(owner->second);
                    const ir::Class* primary_class = class_record && class_record->primary_template
                                                         ? program.find_class(*class_record->primary_template)
                                                         : class_record;
                    if (primary_class != nullptr && primary_class->semantic_entity) {
                        semantic_fact_context.primary_class = *primary_class->semantic_entity;
                    }
                    if (class_record != nullptr) {
                        semantic_fact_context.class_arguments = class_record->template_arguments;
                    }
                }
                semantic_fact_context.function_arguments.reserve(function.template_arguments.size());
                for (const TypeSyntax& argument : function.template_arguments) {
                    semantic_fact_context.function_arguments.push_back(type_identity.intern(argument));
                }

                // Give ordinary functions and already-materialized specializations
                // the same stable owner for their semantic facts. Template argument
                // types are interned by Program, so equivalent substitutions share
                // an instance identity within this compilation.
                if (is_active_instance) {
                    semantic_fact_context.instance = active_instance->instance;
                } else if (semantic_fact_context.function_entity) {
                    ir::FunctionInstanceKey instance_key;
                    instance_key.entity = semantic_fact_context.function_entity;
                    if (semantic_fact_context.primary_class) {
                        instance_key.primary_class = semantic_fact_context.primary_class;
                    }
                    for (const ir::Type::ID argument : semantic_fact_context.class_arguments) {
                        const auto canonical_argument = type_identity.canonical_key(argument);
                        if (!canonical_argument) {
                            add_semantic_error(diagnostics, function.name_span, "Could not canonicalize a class-template argument");
                            continue;
                        }
                        instance_key.class_arguments.push_back(*canonical_argument);
                    }
                    if (function.type_associated_owner) {
                        const auto owner = type_identity.canonical_key(type_identity.intern(*function.type_associated_owner));
                        if (!owner) {
                            add_semantic_error(diagnostics, function.name_span, "Could not canonicalize a type-associated function owner");
                        } else {
                            instance_key.type_associated_owner = *owner;
                        }
                    }
                    for (const ir::Type::ID argument : semantic_fact_context.function_arguments) {
                        const auto canonical_argument = type_identity.canonical_key(argument);
                        if (!canonical_argument) {
                            add_semantic_error(diagnostics, function.name_span, "Could not canonicalize a function-template argument");
                            continue;
                        }
                        instance_key.template_arguments.push_back(*canonical_argument);
                    }
                    instance_key.definition_lookup = semantic_fact_context.definition_lookup;
                    if (!instance_key.entity || !instance_key.definition_lookup.file || !source_declaration) {
                        diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, function.name_span,
                                                        "Could not reserve canonical function identity (missing entity, definition location, or source declaration)");
                        continue;
                    }
                    const auto instance = program.get_or_create_function_instance(std::move(instance_key), source_declaration);
                    if (!instance) {
                        diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, function.name_span,
                                                        "Could not reserve the canonical function instance for semantic analysis");
                        continue;
                    }
                    semantic_fact_context.instance = *instance;
                }
                std::function<std::optional<ir::FunctionInstance::Signature>(FunctionDecl::ID,
                                                                             const template_detail::TypeSubstitution&)>
                    resolve_selected_signature;
                const auto record_selected_function = [&](Expr::ID expression, FunctionDecl::ID selected,
                                                          std::vector<usize> receiver_base_path = {},
                                                          std::optional<ir::CanonicalFunctionInstanceKey> target_key = std::nullopt,
                                                          std::optional<ir::FunctionInstance::Signature> resolved_signature = std::nullopt,
                                                          std::optional<ir::Type::ID> associated_owner = std::nullopt) {
                    if (semantic_fact_context.instance && selected) {
                        if (!target_key && selected.index() < ast.pool<FunctionDecl>().size()) {
                            const FunctionDecl& selected_declaration = ast.pool<FunctionDecl>()[selected.index()];
                            if (selected_declaration.template_parameters.empty()) {
                                const detail::FunctionEntityResolution resolution = detail::resolve_function_entity(ast, selected);
                                const auto entity = resolution.state == detail::FunctionEntityResolutionState::available
                                                        ? resolution.entity
                                                        : std::nullopt;
                                FunctionDecl::ID canonical_declaration = selected;
                                if (entity) {
                                    for (usize declaration_index = 0; declaration_index < ast.pool<FunctionDecl>().size(); ++declaration_index) {
                                        const FunctionDecl& candidate = ast.pool<FunctionDecl>()[declaration_index];
                                        if (candidate.declaration_entity == entity && candidate.is_definition()) {
                                            canonical_declaration = FunctionDecl::ID{static_cast<u32>(declaration_index + 1)};
                                            break;
                                        }
                                    }
                                }
                                if (entity && canonical_declaration) {
                                    const FunctionDecl& canonical = ast.pool<FunctionDecl>()[canonical_declaration.index()];
                                    ir::CanonicalFunctionInstanceKey key;
                                    key.entity = *entity;
                                    key.definition_lookup = LookupPoint{canonical.name_span.file, canonical.name_span.offset};
                                    bool valid_key = static_cast<bool>(key.definition_lookup.file);
                                    if (associated_owner) {
                                        const auto owner = ir::canonical_type_key(program, *associated_owner);
                                        if (!owner) {
                                            valid_key = false;
                                        } else {
                                            key.type_associated_owner = *owner;
                                        }
                                    }
                                    if (selected_declaration.owner_class) {
                                        const auto owner_id = class_ids.find(*selected_declaration.owner_class);
                                        const ir::Class* owner = owner_id == class_ids.end() ? nullptr : program.find_class(owner_id->second);
                                        if (owner == nullptr || !owner->semantic_entity) {
                                            valid_key = false;
                                        } else {
                                            const ir::Class* primary = owner->primary_template ? program.find_class(*owner->primary_template) : owner;
                                            if (primary == nullptr || !primary->semantic_entity) {
                                                valid_key = false;
                                            } else {
                                                key.primary_class = *primary->semantic_entity;
                                                for (const ir::Type::ID argument : owner->template_arguments) {
                                                    const auto canonical_argument = type_identity.canonical_key(argument);
                                                    if (!canonical_argument) {
                                                        valid_key = false;
                                                        break;
                                                    }
                                                    key.class_arguments.push_back(*canonical_argument);
                                                }
                                            }
                                        }
                                    }
                                    for (const TypeSyntax& argument : selected_declaration.template_arguments) {
                                        const auto canonical_argument = type_identity.canonical_key(type_identity.intern(argument));
                                        if (!canonical_argument) {
                                            valid_key = false;
                                            break;
                                        }
                                        key.template_arguments.push_back(*canonical_argument);
                                    }
                                    if (valid_key) {
                                        target_key = std::move(key);
                                    } else {
                                        add_semantic_error(diagnostics, selected_declaration.name_span,
                                                           "Could not establish the canonical identity of the selected callable");
                                    }
                                }
                            }
                        }
                        if (!resolved_signature && resolve_selected_signature) {
                            resolved_signature = resolve_selected_signature(selected, {});
                        }
                        program.set_selected_function(expression, semantic_fact_context.instance, selected, std::move(receiver_base_path),
                                                       std::move(target_key), std::move(resolved_signature));
                    }
                };
                const auto selected_function_for = [&](Expr::ID expression) {
                    return semantic_fact_context.instance ? program.find_selected_function(expression, semantic_fact_context.instance)
                                                          : std::nullopt;
                };
                const auto record_local_construction_plan = [&](Expr::ID statement_id, VariableDecl& declaration) {
                    if (declaration.type.pointer_depth != 0 || declaration.type.reference_kind != ReferenceKind::none ||
                        !declaration.type.array_extents.empty()) {
                        return;
                    }
                    const ir::Type::ID object_type_id = type_identity.intern(declaration.type);
                    const ir::Type* object_type = program.find_type(object_type_id);
                    const ir::Class* object_class = object_type != nullptr && object_type->class_type
                                                        ? program.find_class(*object_type->class_type)
                                                        : nullptr;
                    if (object_class == nullptr) return;

                    ir::ConstructionPlan plan;
                    plan.syntax_site = statement_id;
                    plan.instance = semantic_fact_context.instance;
                    plan.object_type = object_type_id;
                    plan.requires_destruction = object_class->destruction_plan.requires_destruction;
                    if (declaration.selected_constructor_id) {
                        plan.kind = ir::ConstructionPlan::Kind::selected_constructor;
                        record_selected_function(statement_id, *declaration.selected_constructor_id);
                        if (const ir::SelectedFunctionFact* selected =
                                program.find_selected_function_fact(statement_id, semantic_fact_context.instance)) {
                            plan.constructor_key = selected->target_key;
                            if (selected->resolved_signature) {
                                const ir::FunctionInstance::Signature& signature = *selected->resolved_signature;
                                const usize first_argument = !signature.parameters.empty() && signature.parameters.front().is_object_parameter ? 1 : 0;
                                for (usize index = first_argument; index < signature.parameters.size(); ++index) {
                                    plan.parameter_types.push_back(signature.parameters[index].type);
                                }
                                if (const auto* contract = std::get_if<ir::ConstructorContract>(&signature.contract)) {
                                    plan.effective_failures = contract->direct_failures;
                                    plan.effective_failures_complete = contract->effective_failures_complete;
                                }
                            }
                        }
                    }
                    if (!declaration.selected_constructor_id && object_class->is_complete && object_class->bases.empty() &&
                        !plan.requires_destruction && object_class->syntax_declaration &&
                        ast.is<ClassDecl>(object_class->syntax_declaration)) {
                        const ClassDecl& class_syntax = ast.get<ClassDecl>(object_class->syntax_declaration);
                        bool supported = class_syntax.base_classes.empty();
                        for (const MemberFunctionDecl& method : class_syntax.member_functions) {
                            const FunctionDecl& candidate = ast.get<FunctionDecl>(method.function);
                            const usize first_parameter = candidate.has_object_parameter ? 1 : 0;
                            if (candidate.is_constructor() && candidate.parameters.size() == first_parameter && !candidate.is_implicit) {
                                supported = false;
                            }
                        }
                        for (usize field_index = 0; supported && field_index < object_class->fields.size(); ++field_index) {
                            const ir::ClassField& field = object_class->fields[field_index];
                            if (field.is_static) continue;
                            const auto syntax_field = std::find_if(class_syntax.data_members.begin(), class_syntax.data_members.end(),
                                                                  [&](const DataMemberDecl& candidate) {
                                                                      return interner.find(candidate.name) == field.name;
                                                                  });
                            const ir::Type* field_type = program.find_type(field.type);
                            if (syntax_field == class_syntax.data_members.end() || syntax_field->initializer || field_type == nullptr ||
                                !field_type->array_extents.empty() || field_type->reference_kind != ReferenceKind::none ||
                                field_type->qualifiers.is_slice()) {
                                supported = false;
                                break;
                            }
                            ir::DefaultInitializationZeroKind zero_kind;
                            if (field_type->pointer_depth != 0) {
                                zero_kind = ir::DefaultInitializationZeroKind::null_pointer;
                            } else if (field_type->kind == ir::TypeKind::builtin &&
                                       field_type->builtin == BuiltinType::bool_type) {
                                zero_kind = ir::DefaultInitializationZeroKind::boolean_false;
                            } else if (field_type->kind == ir::TypeKind::builtin &&
                                       (core::find_integer_type(field_type->builtin).has_value())) {
                                zero_kind = ir::DefaultInitializationZeroKind::integer_zero;
                            } else if (field_type->kind == ir::TypeKind::builtin &&
                                       (field_type->builtin == BuiltinType::f32 || field_type->builtin == BuiltinType::f64)) {
                                zero_kind = ir::DefaultInitializationZeroKind::floating_positive_zero;
                            } else {
                                supported = false;
                                break;
                            }
                            plan.default_initialization_actions.push_back(
                                ir::DefaultInitializationAction{{field_index}, field.type, zero_kind});
                        }
                        if (supported) {
                            plan.trivial_memberwise_default_init = true;
                            if (ir::Class* mutable_class = program.find_class(object_class->id)) {
                                mutable_class->trivial_memberwise_default_init = true;
                                mutable_class->default_initialization_actions = plan.default_initialization_actions;
                            }
                        }
                    }
                    if (const ArgumentList* direct = direct_initializer_arguments(declaration)) {
                        for (const Argument& argument : *direct) plan.arguments.push_back(argument.expression);
                    } else if (declaration.initializer) {
                        plan.arguments.push_back(*declaration.initializer);
                    }
                    program.set_construction_plan(std::move(plan));
                };

                const std::string function_name(interner.find(function.name));
                const auto matches_function_result = [&](const TypeSyntax& result) {
                    if (function.return_alternatives.empty()) {
                        return same_type(result, function.return_type) || implicitly_convertible(result, function.return_type, type_identity);
                    }
                    if (same_type(result, function.return_type)) {
                        return true;
                    }
                    return std::any_of(function.return_alternatives.begin(), function.return_alternatives.end(),
                                       [&](const TypeSyntax& alternative) { return same_type(result, alternative); });
                };
                std::unordered_map<std::string, TypeSyntax> locals;
                std::unordered_set<std::string> abandoned_locals;
                std::unordered_set<std::string> diagnosed_abandoned_uses;
                std::unordered_set<std::string> relocatable_locals;
                std::unordered_set<std::string> relocated_locals;
                std::unordered_set<std::string> diagnosed_relocated_uses;
                const auto report_relocated_use = [&](const std::string& name, core::SourceSpan span) {
                    if (diagnosed_relocated_uses.insert(name).second) {
                        add_semantic_error(diagnostics, span, "Use of relocated object '" + name + "'");
                    }
                };
                const auto is_relocated_member_designator = [&](Expr::ID expression) {
                    if (!ast.is<MemberExpr>(expression)) {
                        return false;
                    }
                    const Expr::ID object = ast.get<MemberExpr>(expression).object;
                    return ast.is<NameExpr>(object) && relocated_locals.contains(std::string(interner.find(ast.get<NameExpr>(object).name)));
                };
                struct ArrayElementOrigin {
                    std::string array_name;
                    usize index;
                };
                struct AbandonedArrayState {
                    usize element_count;
                    std::unordered_set<usize> destroyed_elements;
                };
                std::unordered_map<std::string, ArrayElementOrigin> element_pointer_origins;
                std::unordered_set<std::string> diagnosed_element_pointer_escapes;
                std::unordered_map<std::string, AbandonedArrayState> abandoned_array_states;
                std::unordered_set<std::string> escaped_array_names;
                std::unordered_set<std::string> diagnosed_unmanaged_arrays;
                const auto require_array_elements_destroyed = [&](const std::string& name, const AbandonedArrayState& state) {
                    if (state.destroyed_elements.size() == state.element_count || !diagnosed_unmanaged_arrays.insert(name).second) {
                        return;
                    }
                    const usize remaining = state.element_count - state.destroyed_elements.size();
                    add_semantic_error(diagnostics, function.name_span,
                                       "Abandoned array '" + name + "' leaves " + std::to_string(remaining) +
                                           " class element(s) without destruction");
                };
                const auto require_live_abandoned_arrays_destroyed = [&]() {
                    for (const auto& [name, state] : abandoned_array_states) {
                        if (locals.contains(name)) {
                            require_array_elements_destroyed(name, state);
                        }
                    }
                };
                const auto directly_addressed_array = [&](Expr::ID expression) -> std::optional<std::string> {
                    if (!ast.is<UnaryExpr>(expression)) {
                        return std::nullopt;
                    }
                    const UnaryExpr& address = ast.get<UnaryExpr>(expression);
                    if (address.operation != frontend::Token::Kind::punc_ampersand || !ast.is<SubscriptExpr>(address.operand)) {
                        return std::nullopt;
                    }
                    const SubscriptExpr& subscript = ast.get<SubscriptExpr>(address.operand);
                    if (!ast.is<NameExpr>(subscript.object)) {
                        return std::nullopt;
                    }
                    return std::string(interner.find(ast.get<NameExpr>(subscript.object).name));
                };
                for (usize index = 0; index < function.parameters.size(); ++index) {
                    const FunctionParameter& parameter = function.parameters[index];
                    const std::string name(interner.find(parameter.name));
                    TypeSyntax local_type = parameter.type;
                    if (function.is_destructor() && index == 0) {
                        local_type.qualifiers.object_constness = ObjectConstness::mutable_object;
                    }
                    if (!locals.emplace(name, std::move(local_type)).second) {
                        add_semantic_error(diagnostics, parameter.span, "Duplicate parameter name: " + name);
                    }
                }

                const auto discardability_for_function = [&](const std::optional<FunctionDecl::ID>& selected_function) {
                    if (!selected_function) {
                        return ExpressionDiscardability::requires_explicit_discard;
                    }
                    const FunctionDecl& selected = ast.pool<FunctionDecl>().at(selected_function->index());
                    return selected.return_type.is_void() ? ExpressionDiscardability::requires_explicit_discard : selected.return_discardability;
                };
                const auto expression_discardability = [&](Expr::ID expression) {
                    if (ast.is<NewExpr>(expression)) {
                        return ExpressionDiscardability::may_be_discarded;
                    }
                    if (ast.is<AssignmentExpr>(expression)) {
                        return ExpressionDiscardability::may_be_discarded;
                    }
                    if (ast.is<CallExpr>(expression)) {
                        return discardability_for_function(selected_function_for(expression));
                    }
                    if (ast.is<MemberCallExpr>(expression)) {
                        return discardability_for_function(selected_function_for(expression));
                    }
                    if (ast.is<OperatorCallExpr>(expression)) {
                        return discardability_for_function(selected_function_for(expression));
                    }
                    if (ast.is<BinaryExpr>(expression)) {
                        if (selected_function_for(expression)) {
                            return discardability_for_function(selected_function_for(expression));
                        }
                    }
                    if (ast.is<UnaryExpr>(expression)) {
                        const UnaryExpr& unary = ast.get<UnaryExpr>(expression);
                        // The statement-context increment exception also applies to overloaded ++ and -- expressions.
                        if (unary.operation == frontend::Token::Kind::punc_plusplus || unary.operation == frontend::Token::Kind::punc_minusminus) {
                            return ExpressionDiscardability::may_be_discarded;
                        }
                        if (selected_function_for(expression)) {
                            return discardability_for_function(selected_function_for(expression));
                        }
                    }
                    return ExpressionDiscardability::requires_explicit_discard;
                };

                std::function<std::optional<TypeSyntax>(Expr::ID)> expression_type;
                std::function<std::optional<TypeSyntax>(Expr::ID)> compute_expression_type;
                std::function<std::optional<TypeSyntax>(Expr::ID)> analyze_result_dispatch;
                std::function<void(Expr::ID)> analyze_nested;
                expression_type = [&](Expr::ID expression) -> std::optional<TypeSyntax> {
                    const auto type = compute_expression_type(expression);
                    if (type) {
                        program.set_expression_type(expression, semantic_fact_context, type_identity.intern(*type),
                                                    expression_discardability(expression));
                    }
                    return type;
                };
                const auto resolved_expression_discardability = [&](Expr::ID expression) {
                    const ir::TypedExpression* typed = program.find_typed_expression(expression, semantic_fact_context);
                    return typed ? typed->discardability : expression_discardability(expression);
                };
                resolve_selected_signature = [&](FunctionDecl::ID selected,
                                                            const template_detail::TypeSubstitution& syntax_substitution)
                    -> std::optional<ir::FunctionInstance::Signature> {
                    if (!selected || selected.index() >= ast.pool<FunctionDecl>().size()) {
                        return std::nullopt;
                    }
                    const FunctionDecl& declaration = ast.pool<FunctionDecl>().at(selected.index());
                    ir::Function signature_declaration;
                    signature_declaration.is_variadic = declaration.is_variadic;
                    signature_declaration.parameters.reserve(declaration.parameters.size());
                    signature_declaration.parameter_patterns.reserve(declaration.parameters.size());
                    for (usize index = 0; index < declaration.parameters.size(); ++index) {
                        const FunctionParameter& source = declaration.parameters[index];
                        const ir::Type::ID type = type_identity.intern(source.type);
                        const auto pattern = program.make_type_pattern(type);
                        if (!pattern) {
                            return std::nullopt;
                        }
                        const bool object_parameter = declaration.has_object_parameter && index == 0;
                        signature_declaration.parameters.push_back(
                            ir::Parameter{type, std::string(interner.find(source.name)),
                                          object_parameter ? declaration.object_is_mutable : detail::requires_mutable_access(source.type),
                                          object_parameter});
                        signature_declaration.parameter_patterns.push_back(*pattern);
                    }
                    if (declaration.is_constructor()) {
                        ir::ConstructorContract contract;
                        contract.direct_failure_patterns.reserve(declaration.constructor_failures.size());
                        for (const TypeSyntax& failure : declaration.constructor_failures) {
                            const ir::Type::ID type = type_identity.intern(failure);
                            const auto pattern = program.make_type_pattern(type);
                            if (!pattern) {
                                return std::nullopt;
                            }
                            contract.direct_failures.push_back(type);
                            contract.direct_failure_patterns.push_back(*pattern);
                        }
                        signature_declaration.contract = std::move(contract);
                    } else {
                        ir::Type::ID result_id = type_identity.intern(declaration.return_type);
                        if (!declaration.return_alternatives.empty()) {
                            ir::Type tagged;
                            tagged.kind = ir::TypeKind::tagged_result;
                            tagged.result_alternatives.push_back(result_id);
                            for (const TypeSyntax& alternative : declaration.return_alternatives) {
                                tagged.result_alternatives.push_back(type_identity.intern(alternative));
                            }
                            result_id = program.intern_type(std::move(tagged));
                        }
                        ir::OrdinaryResultContract contract;
                        contract.type = result_id;
                        const auto pattern = program.make_type_pattern(result_id);
                        if (!pattern) {
                            return std::nullopt;
                        }
                        contract.pattern = *pattern;
                        signature_declaration.contract = std::move(contract);
                    }
                    ir::TypeSubstitution bindings;
                    for (const auto& [parameter, argument] : syntax_substitution) {
                        bindings.insert_or_assign(parameter, type_identity.intern(argument));
                    }
                    return program.resolve_function_signature(signature_declaration, bindings);
                };
                const auto type_contains_template_parameter = [](auto&& self, const TypeSyntax& type) -> bool {
                    if (type.template_parameter) {
                        return true;
                    }
                    return std::any_of(type.type_arguments.begin(), type.type_arguments.end(),
                                       [&](const TypeSyntax& argument) { return self(self, argument); });
                };
                struct CandidateTypes {
                    FunctionDecl::ID declaration;
                    std::vector<TypeSyntax> parameters;
                    TypeSyntax return_type;
                    template_detail::TypeSubstitution substitution;
                    template_detail::TypeSubstitution source_substitution;
                    std::vector<TypeSyntax> arguments;
                    std::vector<ir::Type::ID> canonical_arguments;
                };
                struct CandidateTypesResult {
                    enum class Status { deduced, definite_nonmatch, undeduced, unsupported };

                    Status status = Status::definite_nonmatch;
                    std::optional<CandidateTypes> types;
                    std::string reason;
                };
                const auto contains_pack_expansion = [](auto&& self, const TypeSyntax& type) -> bool {
                    return type.template_pack_expansion ||
                           std::any_of(type.type_arguments.begin(), type.type_arguments.end(),
                                       [&](const TypeSyntax& argument) { return self(self, argument); }) ||
                           std::any_of(type.alias_arguments.begin(), type.alias_arguments.end(),
                                       [&](const TypeSyntax& argument) { return self(self, argument); });
                };
                const auto candidate_types = [&](FunctionDecl::ID declaration_id, std::span<const FunctionParameter> parameters,
                                                 std::span<const Argument> arguments,
                                                 const ir::TypeSubstitution* initial_deduction) -> CandidateTypesResult {
                    if (!declaration_id || declaration_id.index() >= ast.pool<FunctionDecl>().size()) {
                        return {CandidateTypesResult::Status::unsupported, std::nullopt, "The candidate declaration identity is unavailable"};
                    }
                    const FunctionDecl& candidate = ast.pool<FunctionDecl>().at(declaration_id.index());
                    CandidateTypes resolved;
                    resolved.declaration = declaration_id;
                    resolved.return_type = candidate.return_type;
                    resolved.parameters.reserve(parameters.size());
                    if (candidate.template_parameters.empty()) {
                        for (const FunctionParameter& parameter : parameters) {
                            resolved.parameters.push_back(parameter.type);
                        }
                        return {CandidateTypesResult::Status::deduced, std::move(resolved), {}};
                    }
                    if (std::any_of(candidate.template_parameters.begin(), candidate.template_parameters.end(),
                                    [](const TemplateParameterDecl& parameter) { return parameter.is_pack; })) {
                        return {CandidateTypesResult::Status::unsupported, std::nullopt,
                                "Function-template parameter packs are not supported by overload deduction"};
                    }
                    if (contains_pack_expansion(contains_pack_expansion, candidate.return_type) ||
                        std::any_of(parameters.begin(), parameters.end(), [&](const FunctionParameter& parameter) {
                            return contains_pack_expansion(contains_pack_expansion, parameter.type);
                        })) {
                        return {CandidateTypesResult::Status::unsupported, std::nullopt,
                                "Template pack expansion in a function signature is not supported by overload deduction"};
                    }

                    ir::TypeSubstitution deduction = initial_deduction == nullptr ? ir::TypeSubstitution{} : *initial_deduction;
                    for (const auto& [parameter, argument] : deduction) {
                        const auto syntax = type_identity.syntax(argument);
                        if (!syntax) {
                            return {CandidateTypesResult::Status::unsupported, std::nullopt,
                                    "The associated owner deduction has no source type representation"};
                        }
                        resolved.substitution.emplace(parameter, *syntax);
                        resolved.source_substitution.emplace(parameter, *syntax);
                    }
                    const auto normalize_alias_for_identity = [&](auto&& self, TypeSyntax& type, core::SourceSpan use,
                                                                  std::unordered_set<usize>& active, usize depth) -> bool {
                        if (depth > 64) {
                            return false;
                        }
                        for (TypeSyntax& argument : type.type_arguments) {
                            if (!self(self, argument, use, active, depth + 1)) {
                                return false;
                            }
                        }

                        const TypeAliasDecl* alias_declaration = nullptr;
                        usize alias_index = 0;
                        if (declaration_visibility != nullptr) {
                            if (!use.file) {
                                return false;
                            }
                            const auto visible_aliases = declaration_visibility->visible_candidates(
                                DeclarationKey::named(type.symbol), DeclarationKind::type_alias, LookupPoint{use.file, use.offset});
                            if (!visible_aliases.empty()) {
                                alias_index = visible_aliases.front()->syntax.index.index();
                                alias_declaration = &ast.get<TypeAliasDecl>(visible_aliases.front()->syntax);
                            } else {
                                for (const SourceDecl::ID id : declaration_visibility->declarations().named(DeclarationKey::named(type.symbol))) {
                                    const SourceDecl* occurrence = declaration_visibility->declarations().find(id);
                                    if (occurrence != nullptr && occurrence->kind == DeclarationKind::type_alias) {
                                        return false;
                                    }
                                }
                            }
                        } else if (const auto found = aliases.find(type.symbol); found != aliases.end()) {
                            alias_declaration = found->second;
                            const auto& alias_declarations = ast.pool<TypeAliasDecl>();
                            alias_index = static_cast<usize>(alias_declaration - alias_declarations.data());
                        }
                        if (alias_declaration == nullptr) {
                            return true;
                        }
                        if (!active.insert(alias_index).second) {
                            return false;
                        }
                        const TypeSyntax usage = type;
                        const TypeAliasDecl& declaration = *alias_declaration;
                        template_detail::TypeSubstitution alias_substitution;
                        if (usage.type_arguments.size() > declaration.template_parameters.size()) {
                            active.erase(alias_index);
                            return false;
                        }
                        for (usize index = 0; index < declaration.template_parameters.size(); ++index) {
                            if (declaration.template_parameters[index].is_pack) {
                                active.erase(alias_index);
                                return false;
                            }
                            TypeSyntax argument;
                            if (index < usage.type_arguments.size()) {
                                argument = usage.type_arguments[index];
                            } else if (declaration.template_parameters[index].default_type) {
                                argument = *declaration.template_parameters[index].default_type;
                                if (!template_detail::substitute_type(argument, alias_substitution) ||
                                    !self(self, argument, declaration.name_span, active, depth + 1)) {
                                    active.erase(alias_index);
                                    return false;
                                }
                            } else {
                                active.erase(alias_index);
                                return false;
                            }
                            alias_substitution.emplace(declaration.template_parameters[index].id, std::move(argument));
                        }
                        TypeSyntax expanded = declaration.target;
                        const bool substituted = template_detail::substitute_type(expanded, alias_substitution) &&
                                                 self(self, expanded, declaration.name_span, active, depth + 1);
                        active.erase(alias_index);
                        if (!substituted) {
                            return false;
                        }
                        expanded.pointer_depth += usage.pointer_depth;
                        expanded.array_extents.insert(expanded.array_extents.end(), usage.array_extents.begin(), usage.array_extents.end());
                        if (usage.qualifiers.object_is_const()) {
                            expanded.qualifiers.object_constness = ObjectConstness::const_object;
                        }
                        if (usage.qualifiers.has_mutable_access()) {
                            expanded.qualifiers.access = AccessQualification::mutable_access;
                        }
                        if (usage.qualifiers.is_slice()) {
                            expanded.qualifiers.shape = TypeShape::slice;
                        }
                        if (usage.binding_constness == BindingConstness::const_binding) {
                            expanded.binding_constness = BindingConstness::const_binding;
                        }
                        type = std::move(expanded);
                        return true;
                    };
                    const auto collect_source_deductions = [&](auto&& self, const ir::TypePattern& pattern, const TypeSyntax& source) -> void {
                        if (const auto* parameter = std::get_if<TemplateParameterId>(&pattern.base)) {
                            TypeSyntax deduced_source = source;
                            if (deduced_source.pointer_depth < pattern.pointer_depth ||
                                deduced_source.array_extents.size() < pattern.array_extents.size()) {
                                return;
                            }
                            deduced_source.pointer_depth -= pattern.pointer_depth;
                            deduced_source.array_extents.erase(deduced_source.array_extents.end() -
                                                                   static_cast<std::ptrdiff_t>(pattern.array_extents.size()),
                                                               deduced_source.array_extents.end());
                            if (pattern.qualifiers && deduced_source.pointer_depth == 0) {
                                deduced_source.qualifiers = {};
                            }
                            if (!deduced_source.alias_spelling.empty()) {
                                const auto clear_alias = [&] {
                                    deduced_source.alias_spelling.clear();
                                    deduced_source.alias_arguments.clear();
                                    if (!deduced_source.alias_provenance.empty()) {
                                        deduced_source.alias_provenance.pop_back();
                                    }
                                };
                                const auto& alias_declarations = ast.pool<TypeAliasDecl>();
                                if (deduced_source.alias_provenance.empty() ||
                                    deduced_source.alias_provenance.back().index() >= alias_declarations.size()) {
                                    clear_alias();
                                } else {
                                    const TypeAliasDecl& alias = alias_declarations[deduced_source.alias_provenance.back().index()];
                                    template_detail::TypeSubstitution alias_substitution;
                                    bool can_resolve_alias = alias.template_parameters.size() == deduced_source.alias_arguments.size();
                                    for (usize index = 0; can_resolve_alias && index < alias.template_parameters.size(); ++index) {
                                        can_resolve_alias = !alias.template_parameters[index].is_pack;
                                        if (can_resolve_alias) {
                                            alias_substitution.emplace(alias.template_parameters[index].id, deduced_source.alias_arguments[index]);
                                        }
                                    }
                                    TypeSyntax alias_target = alias.target;
                                    can_resolve_alias = can_resolve_alias && template_detail::substitute_type(alias_target, alias_substitution);
                                    std::unordered_set<usize> active_aliases;
                                    can_resolve_alias = can_resolve_alias && normalize_alias_for_identity(normalize_alias_for_identity, alias_target,
                                                                                                          alias.name_span, active_aliases, 0);
                                    const bool compatible_pointer_suffix =
                                        can_resolve_alias && source.pointer_depth >= alias_target.pointer_depth + pattern.pointer_depth;
                                    const bool compatible_array_suffix =
                                        can_resolve_alias &&
                                        source.array_extents.size() >= alias_target.array_extents.size() + pattern.array_extents.size() &&
                                        std::equal(alias_target.array_extents.begin(), alias_target.array_extents.end(),
                                                   source.array_extents.begin()) &&
                                        std::equal(pattern.array_extents.rbegin(), pattern.array_extents.rend(), source.array_extents.rbegin());
                                    if (!compatible_pointer_suffix || !compatible_array_suffix) {
                                        can_resolve_alias = false;
                                    } else {
                                        alias_target.pointer_depth += source.pointer_depth - alias_target.pointer_depth - pattern.pointer_depth;
                                        const usize alias_array_count = alias_target.array_extents.size();
                                        alias_target.array_extents.insert(
                                            alias_target.array_extents.end(),
                                            source.array_extents.begin() + static_cast<std::ptrdiff_t>(alias_array_count),
                                            source.array_extents.end() - static_cast<std::ptrdiff_t>(pattern.array_extents.size()));
                                        if (!pattern.qualifiers || deduced_source.pointer_depth > 0) {
                                            alias_target.qualifiers = source.qualifiers;
                                        }
                                    }
                                    if (!can_resolve_alias || type_identity.intern(deduced_source) != type_identity.intern(alias_target)) {
                                        clear_alias();
                                    }
                                }
                            }
                            resolved.source_substitution.try_emplace(*parameter, std::move(deduced_source));
                            return;
                        }
                        if (source.type_arguments.size() != pattern.type_arguments.size()) {
                            return;
                        }
                        for (usize index = 0; index < pattern.type_arguments.size(); ++index) {
                            self(self, pattern.type_arguments[index], source.type_arguments[index]);
                        }
                    };
                    bool saw_non_deduced_argument = false;
                    for (usize index = 0; index < parameters.size(); ++index) {
                        const TypeSyntax& parameter_type = parameters[index].type;
                        if (index >= arguments.size() || !type_contains_template_parameter(type_contains_template_parameter, parameter_type)) {
                            continue;
                        }
                        const auto source_type = expression_type(arguments[index].expression);
                        if (!source_type) {
                            // Context-dependent expressions, including integer literals, do not
                            // determine a template argument. Another typed argument or an
                            // explicit/default template argument may still determine the type.
                            saw_non_deduced_argument = true;
                            continue;
                        }
                        TypeSyntax deduction_pattern = parameter_type;
                        if (requires_mutable_access(parameter_type)) {
                            deduction_pattern.qualifiers.access = AccessQualification::read_only;
                        }
                        const auto pattern = program.make_type_pattern(type_identity.intern(deduction_pattern));
                        if (!pattern) {
                            return {CandidateTypesResult::Status::unsupported, std::nullopt,
                                    "The compiler cannot construct a deduction pattern for this function template"};
                        }
                        if (!program.deduce_type(*pattern, type_identity.intern(*source_type), deduction)) {
                            return {CandidateTypesResult::Status::definite_nonmatch, std::nullopt, {}};
                        }
                        collect_source_deductions(collect_source_deductions, *pattern, *source_type);
                    }

                    resolved.arguments.reserve(candidate.template_parameters.size());
                    resolved.canonical_arguments.reserve(candidate.template_parameters.size());
                    for (const TemplateParameterDecl& parameter : candidate.template_parameters) {
                        auto binding = deduction.find(parameter.id);
                        if (binding == deduction.end()) {
                            if (!parameter.default_type) {
                                return {CandidateTypesResult::Status::undeduced, std::nullopt,
                                        "Cannot deduce template parameter '" + std::string(interner.find(parameter.name)) + "'" +
                                            (saw_non_deduced_argument
                                                 ? " from an argument with no independent type; provide an explicit template argument or a typed argument"
                                                 : "; provide an explicit template argument or deduce it from a function parameter")};
                            }
                            TypeSyntax default_type = *parameter.default_type;
                            if (!template_detail::substitute_type(default_type, resolved.substitution) ||
                                contains_template_parameter(contains_template_parameter, default_type) ||
                                type_syntax_has_unresolved_type(type_syntax_has_unresolved_type, default_type)) {
                                return {CandidateTypesResult::Status::unsupported, std::nullopt,
                                        "The compiler cannot resolve a default function-template argument"};
                            }
                            const ir::Type::ID default_type_id = type_identity.intern(default_type);
                            deduction.emplace(parameter.id, default_type_id);
                            TypeSyntax source_default = *parameter.default_type;
                            if (!template_detail::substitute_type(source_default, resolved.source_substitution)) {
                                source_default = default_type;
                            }
                            resolved.source_substitution.try_emplace(parameter.id, std::move(source_default));
                            binding = deduction.find(parameter.id);
                        }
                        const auto argument_type = type_identity.syntax(binding->second);
                        if (!argument_type) {
                            return {CandidateTypesResult::Status::unsupported, std::nullopt,
                                    "The compiler cannot recover a deduced function-template argument type"};
                        }
                        resolved.canonical_arguments.push_back(binding->second);
                        resolved.arguments.push_back(*argument_type);
                        resolved.substitution.emplace(parameter.id, *argument_type);
                        resolved.source_substitution.try_emplace(parameter.id, *argument_type);
                    }

                    for (const FunctionParameter& parameter : parameters) {
                        TypeSyntax type = parameter.type;
                        if (!template_detail::substitute_type(type, resolved.substitution)) {
                            return {CandidateTypesResult::Status::unsupported, std::nullopt,
                                    "The compiler cannot substitute a deduced function-template parameter type"};
                        }
                        resolved.parameters.push_back(std::move(type));
                    }
                    if (!template_detail::substitute_type(resolved.return_type, resolved.substitution)) {
                        return {CandidateTypesResult::Status::unsupported, std::nullopt,
                                "The compiler cannot substitute the deduced function-template return type"};
                    }
                    return {CandidateTypesResult::Status::deduced, std::move(resolved), {}};
                };
                struct ConstraintEvaluation {
                    enum class Status { satisfied, unsatisfied, unsupported };

                    struct Cause {
                        std::string detail;
                        core::SourceSpan predicate_span{};
                        core::SourceSpan requirement_span{};
                    };

                    Status status = Status::satisfied;
                    std::vector<Cause> causes;
                };
                const auto evaluate_constraint = [&](FunctionDecl::ID declaration_id, const FunctionDecl& declaration,
                                                     const CandidateTypes& candidate_types) -> ConstraintEvaluation {
                    const auto constraint = program.resolved_function_constraints.find(declaration_id);
                    if (constraint == program.resolved_function_constraints.end()) {
                        if (declaration.constraint) {
                            return {ConstraintEvaluation::Status::unsupported,
                                    {{"the declared function constraint has no resolved formula", declaration.name_span, {}}}};
                        }
                        return {};
                    }
                    const ir::ConstraintFormula& formula = constraint->second;
                    ir::TypeSubstitution substitution;
                    for (usize index = 0; index < declaration.template_parameters.size(); ++index) {
                        if (index >= candidate_types.canonical_arguments.size()) {
                            ConstraintEvaluation unsupported;
                            unsupported.status = ConstraintEvaluation::Status::unsupported;
                            unsupported.causes.push_back({"could not resolve all function template arguments", formula.span, {}});
                            return unsupported;
                        }
                        substitution.emplace(declaration.template_parameters[index].id, candidate_types.canonical_arguments[index]);
                    }
                    const auto evaluate_predicate = [&](const ir::ConceptPredicate& predicate) -> ConstraintEvaluation {
                        const ir::Concept* concept_record = program.find_concept(predicate.concept_id);
                        if (concept_record == nullptr) {
                            return {ConstraintEvaluation::Status::unsupported, {{"the concept declaration is unavailable", predicate.span, {}}}};
                        }
                        if (concept_record->requirements.empty()) {
                            return {};
                        }
                        const core::SourceSpan requirement_span = concept_record->requirements.front().span;
                        if (predicate.type_arguments.size() != concept_record->template_parameters.size()) {
                            ConstraintEvaluation unsupported;
                            unsupported.status = ConstraintEvaluation::Status::unsupported;
                            unsupported.causes.push_back({"the concept argument list could not be resolved", predicate.span, requirement_span});
                            return unsupported;
                        }
                        ir::TypeSubstitution concept_substitution;
                        std::vector<std::string> displayed_arguments;
                        displayed_arguments.reserve(concept_record->template_parameters.size());
                        for (usize index = 0; index < concept_record->template_parameters.size(); ++index) {
                            const auto argument = program.substitute_type(predicate.type_arguments[index], substitution);
                            if (!argument) {
                                ConstraintEvaluation unsupported;
                                unsupported.status = ConstraintEvaluation::Status::unsupported;
                                unsupported.causes.push_back({"a concept argument could not be substituted", predicate.span, requirement_span});
                                return unsupported;
                            }
                            concept_substitution.emplace(concept_record->template_parameters[index], *argument);
                            const auto syntax = type_identity.syntax(*argument);
                            TypeSyntax source_argument =
                                index < predicate.source_type_arguments.size() ? predicate.source_type_arguments[index] : TypeSyntax{};
                            if (index < predicate.source_type_arguments.size() &&
                                template_detail::substitute_type(source_argument, candidate_types.source_substitution) &&
                                !type_contains_template_parameter(type_contains_template_parameter, source_argument) &&
                                !type_syntax_has_unresolved_type(type_syntax_has_unresolved_type, source_argument)) {
                                displayed_arguments.push_back(describe_type(source_argument));
                            } else {
                                displayed_arguments.push_back(syntax ? describe_type(*syntax) : "<unknown type>");
                            }
                        }
                        const ConceptDecl& concept_declaration = ast.get<ConceptDecl>(concept_record->syntax_declaration);
                        std::string concept_name =
                            concept_declaration.is_inline ? "inline concept" : std::string(interner.find(concept_record->name));
                        if (!displayed_arguments.empty()) {
                            concept_name += "<";
                            for (usize index = 0; index < displayed_arguments.size(); ++index) {
                                if (index != 0) {
                                    concept_name += ", ";
                                }
                                concept_name += displayed_arguments[index];
                            }
                            concept_name += ">";
                        }
                        const auto add_cause = [&](ConstraintEvaluation& evaluation, const ir::OperationRequirement& requirement,
                                                   ConstraintEvaluation::Status status, std::string detail) {
                            evaluation.status = status;
                            evaluation.causes.push_back({std::format("Concept {}: {}", concept_name, detail), predicate.span, requirement.span});
                        };
                        const auto evaluate_requirement = [&](const ir::OperationRequirement& requirement) -> ConstraintEvaluation {
                            if (requirement.kind == ir::OperationRequirement::Kind::operator_overload) {
                                if (!is_supported_binary_operator_requirement(requirement)) {
                                    ConstraintEvaluation unsupported;
                                    add_cause(unsupported, requirement, ConstraintEvaluation::Status::unsupported,
                                              "this operator requirement form is not implemented");
                                    return unsupported;
                                }

                                std::array<ir::Type::ID, 2> required_parameters;
                                for (usize index = 0; index < required_parameters.size(); ++index) {
                                    const auto type = program.substitute_type(requirement.parameter_types[index], concept_substitution);
                                    if (!type) {
                                        ConstraintEvaluation unsupported;
                                        add_cause(unsupported, requirement, ConstraintEvaluation::Status::unsupported,
                                                  "an operator operand type could not be substituted");
                                        return unsupported;
                                    }
                                    required_parameters[index] = *type;
                                }
                                const auto required_return = program.substitute_type(*requirement.return_type, concept_substitution);
                                if (!required_return) {
                                    ConstraintEvaluation unsupported;
                                    add_cause(unsupported, requirement, ConstraintEvaluation::Status::unsupported,
                                              "the operator result type could not be substituted");
                                    return unsupported;
                                }

                                bool found_match = false;
                                bool found_unsupported_candidate = false;
                                std::unordered_set<FunctionSignature, FunctionSignatureHash> exact_signatures;
                                for (const FunctionDecl& candidate : ast.pool<FunctionDecl>()) {
                                    const auto candidate_operator = candidate.operator_token();
                                    if (!candidate_operator || *candidate_operator != *requirement.operator_kind ||
                                        candidate.name_span.offset >= declaration.name_span.offset || candidate.owner_class ||
                                        candidate.has_object_parameter || candidate.parameters.size() != 2 || candidate.is_variadic) {
                                        continue;
                                    }
                                    if (!candidate.template_parameters.empty() || candidate.constraint) {
                                        ir::TypeSubstitution deduction;
                                        bool potentially_matches = true;
                                        for (usize index = 0; index < required_parameters.size(); ++index) {
                                            const auto pattern = program.make_type_pattern(type_identity.intern(candidate.parameters[index].type));
                                            potentially_matches = potentially_matches && pattern &&
                                                                  program.deduce_type(*pattern, required_parameters[index], deduction);
                                        }
                                        template_detail::TypeSubstitution substitution;
                                        for (const TemplateParameterDecl& parameter : candidate.template_parameters) {
                                            TypeSyntax argument;
                                            if (const auto binding = deduction.find(parameter.id); binding != deduction.end()) {
                                                const auto syntax = type_identity.syntax(binding->second);
                                                if (!syntax) {
                                                    potentially_matches = false;
                                                    break;
                                                }
                                                argument = *syntax;
                                            } else if (parameter.default_type) {
                                                argument = *parameter.default_type;
                                                potentially_matches = potentially_matches &&
                                                                      template_detail::substitute_type(argument, substitution) &&
                                                                      !contains_template_parameter(contains_template_parameter, argument) &&
                                                                      !type_syntax_has_unresolved_type(type_syntax_has_unresolved_type, argument);
                                            } else {
                                                potentially_matches = false;
                                                break;
                                            }
                                            substitution.emplace(parameter.id, std::move(argument));
                                        }
                                        for (usize index = 0; index < required_parameters.size(); ++index) {
                                            TypeSyntax parameter_type = candidate.parameters[index].type;
                                            potentially_matches = potentially_matches &&
                                                                  template_detail::substitute_type(parameter_type, substitution) &&
                                                                  type_identity.intern(parameter_type) == required_parameters[index];
                                        }
                                        TypeSyntax return_type = candidate.return_type;
                                        potentially_matches = potentially_matches && template_detail::substitute_type(return_type, substitution) &&
                                                              type_identity.intern(return_type) == *required_return;
                                        found_unsupported_candidate = found_unsupported_candidate || potentially_matches;
                                        continue;
                                    }
                                    if (type_identity.intern(candidate.parameters[0].type) != required_parameters[0] ||
                                        type_identity.intern(candidate.parameters[1].type) != required_parameters[1] ||
                                        type_identity.intern(candidate.return_type) != *required_return) {
                                        continue;
                                    }
                                    if (exact_signatures.insert(signature_of(candidate)).second) {
                                        found_match = true;
                                    }
                                }

                                const ir::Type* left_type = program.find_type(required_parameters[0]);
                                const ir::Type* right_type = program.find_type(required_parameters[1]);
                                const ir::Type* result_type = program.find_type(*required_return);
                                const bool builtin_integer_operands =
                                    left_type && right_type && left_type->kind == ir::TypeKind::builtin &&
                                    right_type->kind == ir::TypeKind::builtin && left_type->pointer_depth == 0 && right_type->pointer_depth == 0 &&
                                    left_type->array_extents.empty() && right_type->array_extents.empty() && !left_type->qualifiers.is_slice() &&
                                    !right_type->qualifiers.is_slice() && core::find_integer_type(left_type->builtin) &&
                                    core::find_integer_type(right_type->builtin);
                                const bool builtin_integer_addition = *requirement.operator_kind == frontend::Token::Kind::punc_plus &&
                                                                      builtin_integer_operands && ir::TypeEqual{}(*left_type, *right_type) &&
                                                                      result_type && ir::TypeEqual{}(*left_type, *result_type);
                                const bool is_integer_comparison = *requirement.operator_kind == frontend::Token::Kind::punc_equalequal ||
                                                                   *requirement.operator_kind == frontend::Token::Kind::punc_exclamationequal ||
                                                                   *requirement.operator_kind == frontend::Token::Kind::punc_lchevron ||
                                                                   *requirement.operator_kind == frontend::Token::Kind::punc_rchevron ||
                                                                   *requirement.operator_kind == frontend::Token::Kind::punc_lchevron_equal ||
                                                                   *requirement.operator_kind == frontend::Token::Kind::punc_rchevron_equal;
                                const ir::Type::ID builtin_bool = type_identity.intern(TypeSyntax(BuiltinType::bool_type));
                                const bool builtin_integer_comparison = is_integer_comparison && builtin_integer_operands &&
                                                                        ir::TypeEqual{}(*left_type, *right_type) && *required_return == builtin_bool;
                                if (builtin_integer_addition || builtin_integer_comparison) {
                                    found_match = true;
                                }

                                if (found_unsupported_candidate) {
                                    ConstraintEvaluation unsupported;
                                    add_cause(unsupported, requirement, ConstraintEvaluation::Status::unsupported,
                                              "a matching generic or constrained operator candidate is not implemented");
                                    return unsupported;
                                }
                                if (exact_signatures.size() > 1) {
                                    ConstraintEvaluation unsatisfied;
                                    add_cause(unsatisfied, requirement, ConstraintEvaluation::Status::unsatisfied,
                                              "the required operator is ambiguous");
                                    return unsatisfied;
                                }
                                if (found_match) {
                                    return {};
                                }
                                ConstraintEvaluation failure;
                                add_cause(failure, requirement, ConstraintEvaluation::Status::unsatisfied,
                                          "requires an exact visible binary '+' operation with the declared result type");
                                return failure;
                            }
                            if (requirement.kind != ir::OperationRequirement::Kind::function || !requirement.return_type) {
                                ConstraintEvaluation unsupported;
                                add_cause(unsupported, requirement, ConstraintEvaluation::Status::unsupported,
                                          "the function requirement has no return type");
                                return unsupported;
                            }

                            if (!requirement.member_owner) {
                                std::vector<ir::Type::ID> required_parameters;
                                required_parameters.reserve(requirement.parameter_types.size());
                                for (const ir::TypePattern& parameter : requirement.parameter_types) {
                                    const auto resolved = program.substitute_type(parameter, concept_substitution);
                                    if (!resolved) {
                                        ConstraintEvaluation unsupported;
                                        add_cause(unsupported, requirement, ConstraintEvaluation::Status::unsupported,
                                                  "a required free-function parameter type could not be substituted");
                                        return unsupported;
                                    }
                                    required_parameters.push_back(*resolved);
                                }
                                const auto required_return = program.substitute_type(*requirement.return_type, concept_substitution);
                                if (!required_return) {
                                    ConstraintEvaluation unsupported;
                                    add_cause(unsupported, requirement, ConstraintEvaluation::Status::unsupported,
                                              "the required free-function result type could not be substituted");
                                    return unsupported;
                                }
                                bool found_match = false;
                                bool found_ambiguous_match = false;
                                const auto overload_set = functions_by_name.find(requirement.name);
                                if (overload_set != functions_by_name.end()) {
                                    std::unordered_set<FunctionSignature, FunctionSignatureHash> exact_signatures;
                                    for (const FunctionDecl* candidate : overload_set->second) {
                                        if (candidate->owner_class || candidate->has_object_parameter || candidate->is_variadic ||
                                            !candidate->template_parameters.empty() || candidate->constraint ||
                                            candidate->parameters.size() != required_parameters.size() ||
                                            type_identity.intern(candidate->return_type) != *required_return) {
                                            continue;
                                        }
                                        if (candidate->name_span.file == declaration.name_span.file &&
                                            candidate->name_span.offset >= declaration.name_span.offset) {
                                            continue;
                                        }
                                        if (!function_entity_is_visible(*candidate, requirement.span)) {
                                            continue;
                                        }
                                        bool matches = true;
                                        for (usize index = 0; index < required_parameters.size(); ++index) {
                                            matches =
                                                matches && type_identity.intern(candidate->parameters[index].type) == required_parameters[index];
                                        }
                                        if (matches && exact_signatures.insert(signature_of(*candidate)).second) {
                                            found_match = true;
                                        }
                                    }
                                    found_ambiguous_match = exact_signatures.size() > 1;
                                }
                                if (found_ambiguous_match) {
                                    ConstraintEvaluation failure;
                                    add_cause(failure, requirement, ConstraintEvaluation::Status::unsatisfied,
                                              "the required free function is ambiguous");
                                    return failure;
                                }
                                if (found_match) {
                                    return {};
                                }
                                ConstraintEvaluation failure;
                                add_cause(failure, requirement, ConstraintEvaluation::Status::unsatisfied,
                                          std::format("requires free function '{}' with the declared signature", interner.find(requirement.name)));
                                return failure;
                            }

                            const auto owner_type = program.substitute_type(*requirement.member_owner, concept_substitution);
                            if (!owner_type) {
                                ConstraintEvaluation unsupported;
                                add_cause(unsupported, requirement, ConstraintEvaluation::Status::unsupported,
                                          "the required member owner could not be substituted");
                                return unsupported;
                            }
                            std::vector<ir::Type::ID> required_parameters;
                            required_parameters.reserve(requirement.parameter_types.size());
                            for (const ir::TypePattern& pattern : requirement.parameter_types) {
                                const auto type = program.substitute_type(pattern, concept_substitution);
                                if (!type) {
                                    ConstraintEvaluation unsupported;
                                    add_cause(unsupported, requirement, ConstraintEvaluation::Status::unsupported,
                                              "a required parameter type could not be substituted");
                                    return unsupported;
                                }
                                required_parameters.push_back(*type);
                            }
                            const auto required_return = program.substitute_type(*requirement.return_type, concept_substitution);
                            if (!required_return) {
                                ConstraintEvaluation unsupported;
                                add_cause(unsupported, requirement, ConstraintEvaluation::Status::unsupported,
                                          "the required return type could not be substituted");
                                return unsupported;
                            }
                            const ir::Type* owner = program.find_type(*owner_type);
                            if (owner == nullptr || owner->pointer_depth != 0 || owner->reference_kind != ReferenceKind::none ||
                                !owner->array_extents.empty() || owner->qualifiers.is_slice()) {
                                ConstraintEvaluation unsatisfied;
                                add_cause(unsatisfied, requirement, ConstraintEvaluation::Status::unsatisfied,
                                          "the required associated-function owner is not an object type");
                                return unsatisfied;
                            }
                            bool associated_match = false;
                            bool associated_ambiguous = false;
                            std::unordered_set<FunctionSignature, FunctionSignatureHash> associated_signatures;
                            if (const auto overload_set = functions_by_name.find(requirement.name); overload_set != functions_by_name.end()) {
                                for (const FunctionDecl* candidate : overload_set->second) {
                                    if (!candidate->type_associated_owner || candidate->owner_class || candidate->has_object_parameter ||
                                        candidate->is_variadic || !candidate->template_parameters.empty() || candidate->constraint ||
                                        candidate->parameters.size() != required_parameters.size() ||
                                        type_identity.intern(*candidate->type_associated_owner) != *owner_type ||
                                        type_identity.intern(candidate->return_type) != *required_return ||
                                        !function_entity_is_visible(*candidate, requirement.span)) {
                                        continue;
                                    }
                                    bool parameters_match = true;
                                    for (usize index = 0; index < required_parameters.size(); ++index) {
                                        parameters_match = parameters_match &&
                                                           type_identity.intern(candidate->parameters[index].type) == required_parameters[index];
                                    }
                                    if (parameters_match && associated_signatures.insert(signature_of(*candidate)).second) {
                                        associated_ambiguous = associated_match;
                                        associated_match = true;
                                    }
                                }
                            }
                            if (associated_ambiguous) {
                                ConstraintEvaluation failure;
                                add_cause(failure, requirement, ConstraintEvaluation::Status::unsatisfied,
                                          "the required type-associated function is ambiguous");
                                return failure;
                            }
                            if (associated_match) {
                                return {};
                            }
                            if (owner->kind != ir::TypeKind::class_type) {
                                ConstraintEvaluation failure;
                                add_cause(failure, requirement, ConstraintEvaluation::Status::unsatisfied,
                                          std::format("requires type-associated function '{}' with the declared signature",
                                                      interner.find(requirement.name)));
                                return failure;
                            }
                            const ir::Class* class_record = owner->class_type ? program.find_class(*owner->class_type) : nullptr;
                            if (class_record == nullptr) {
                                ConstraintEvaluation unsatisfied;
                                add_cause(unsatisfied, requirement, ConstraintEvaluation::Status::unsatisfied,
                                          "the required class type is unavailable");
                                return unsatisfied;
                            }
                            if (!class_record->syntax_declaration || !ast.is<ClassDecl>(class_record->syntax_declaration)) {
                                ConstraintEvaluation unsupported;
                                add_cause(unsupported, requirement, ConstraintEvaluation::Status::unsupported,
                                          "the required class declaration is unavailable");
                                return unsupported;
                            }
                            const ClassDecl& class_declaration = get<ClassDecl>(ast, class_record->syntax_declaration);

                            bool found_match = false;
                            bool found_unsupported_candidate = false;
                            bool found_ambiguous_match = false;
                            std::unordered_set<FunctionSignature, FunctionSignatureHash> exact_signatures;
                            const auto candidate_matches_requirement = [&](const FunctionDecl& candidate) {
                                ir::TypeSubstitution deduction;
                                for (usize index = 0; index < required_parameters.size(); ++index) {
                                    const auto pattern = program.make_type_pattern(type_identity.intern(candidate.parameters[index + 1].type));
                                    if (!pattern || !program.deduce_type(*pattern, required_parameters[index], deduction)) {
                                        return false;
                                    }
                                }

                                template_detail::TypeSubstitution substitution;
                                for (const TemplateParameterDecl& parameter : candidate.template_parameters) {
                                    TypeSyntax argument;
                                    if (const auto binding = deduction.find(parameter.id); binding != deduction.end()) {
                                        const auto syntax = type_identity.syntax(binding->second);
                                        if (!syntax) {
                                            return false;
                                        }
                                        argument = *syntax;
                                    } else if (parameter.default_type) {
                                        argument = *parameter.default_type;
                                        if (!template_detail::substitute_type(argument, substitution) ||
                                            contains_template_parameter(contains_template_parameter, argument) ||
                                            type_syntax_has_unresolved_type(type_syntax_has_unresolved_type, argument)) {
                                            return false;
                                        }
                                        deduction.emplace(parameter.id, type_identity.intern(argument));
                                    } else {
                                        return false;
                                    }
                                    substitution.emplace(parameter.id, std::move(argument));
                                }

                                for (usize index = 0; index < required_parameters.size(); ++index) {
                                    TypeSyntax parameter_type = candidate.parameters[index + 1].type;
                                    if (!template_detail::substitute_type(parameter_type, substitution) ||
                                        type_identity.intern(parameter_type) != required_parameters[index]) {
                                        return false;
                                    }
                                }
                                TypeSyntax return_type = candidate.return_type;
                                return template_detail::substitute_type(return_type, substitution) &&
                                       type_identity.intern(return_type) == *required_return;
                            };
                            for (const MemberFunctionDecl& method : class_declaration.member_functions) {
                                if (method.access != MemberAccess::public_access) {
                                    continue;
                                }
                                const FunctionDecl& candidate = ast.get<FunctionDecl>(method.function);
                                if (candidate.name != requirement.name || !candidate.has_object_parameter || candidate.object_is_mutable ||
                                    candidate.is_variadic || candidate.parameters.size() != required_parameters.size() + 1) {
                                    continue;
                                }
                                if (!candidate.template_parameters.empty() || candidate.constraint) {
                                    found_unsupported_candidate = found_unsupported_candidate || candidate_matches_requirement(candidate);
                                    continue;
                                }
                                bool parameters_match = true;
                                for (usize index = 0; index < required_parameters.size(); ++index) {
                                    parameters_match =
                                        parameters_match && type_identity.intern(candidate.parameters[index + 1].type) == required_parameters[index];
                                }
                                if (parameters_match && type_identity.intern(candidate.return_type) == *required_return) {
                                    if (!exact_signatures.insert(signature_of(candidate)).second) {
                                        continue;
                                    }
                                    if (found_match) {
                                        found_ambiguous_match = true;
                                    }
                                    found_match = true;
                                }
                            }
                            if (found_unsupported_candidate) {
                                ConstraintEvaluation unsupported;
                                add_cause(unsupported, requirement, ConstraintEvaluation::Status::unsupported,
                                          "a matching generic or constrained member candidate is not implemented");
                                return unsupported;
                            }
                            if (found_ambiguous_match) {
                                ConstraintEvaluation unsatisfied;
                                add_cause(unsatisfied, requirement, ConstraintEvaluation::Status::unsatisfied,
                                          "the required member operation is ambiguous");
                                return unsatisfied;
                            }
                            if (found_match) {
                                return {};
                            }
                            ConstraintEvaluation failure;
                            add_cause(
                                failure, requirement, ConstraintEvaluation::Status::unsatisfied,
                                std::format("requires public member function '{}' with the declared signature", interner.find(requirement.name)));
                            return failure;
                        };

                        ConstraintEvaluation unsatisfied;
                        unsatisfied.status = ConstraintEvaluation::Status::unsatisfied;
                        ConstraintEvaluation unsupported;
                        unsupported.status = ConstraintEvaluation::Status::unsupported;
                        for (const ir::OperationRequirement& requirement : concept_record->requirements) {
                            ConstraintEvaluation result = evaluate_requirement(requirement);
                            if (result.status == ConstraintEvaluation::Status::unsatisfied) {
                                unsatisfied.causes.insert(unsatisfied.causes.end(), result.causes.begin(), result.causes.end());
                            } else if (result.status == ConstraintEvaluation::Status::unsupported) {
                                unsupported.causes.insert(unsupported.causes.end(), result.causes.begin(), result.causes.end());
                            }
                        }
                        if (!unsatisfied.causes.empty()) {
                            return unsatisfied;
                        }
                        if (!unsupported.causes.empty()) {
                            return unsupported;
                        }
                        return {};
                    };
                    const auto evaluate_formula = [&](auto&& self, const ir::ConstraintFormula& current) -> ConstraintEvaluation {
                        if (current.kind == ir::ConstraintFormula::Kind::predicate) {
                            return current.predicate ? evaluate_predicate(*current.predicate)
                                                     : ConstraintEvaluation{ConstraintEvaluation::Status::unsupported,
                                                                            {{"malformed concept predicate", current.span, {}}}};
                        }
                        if (!current.left || !current.right) {
                            return {ConstraintEvaluation::Status::unsupported, {{"malformed composed constraint", current.span, {}}}};
                        }
                        const ConstraintEvaluation left = self(self, *current.left);
                        const ConstraintEvaluation right = self(self, *current.right);
                        ConstraintEvaluation combined;
                        if (current.kind == ir::ConstraintFormula::Kind::conjunction) {
                            if (left.status == ConstraintEvaluation::Status::unsatisfied ||
                                right.status == ConstraintEvaluation::Status::unsatisfied) {
                                combined.status = ConstraintEvaluation::Status::unsatisfied;
                                if (left.status == ConstraintEvaluation::Status::unsatisfied) {
                                    combined.causes.insert(combined.causes.end(), left.causes.begin(), left.causes.end());
                                }
                                if (right.status == ConstraintEvaluation::Status::unsatisfied) {
                                    combined.causes.insert(combined.causes.end(), right.causes.begin(), right.causes.end());
                                }
                            } else if (left.status == ConstraintEvaluation::Status::unsupported ||
                                       right.status == ConstraintEvaluation::Status::unsupported) {
                                combined.status = ConstraintEvaluation::Status::unsupported;
                                if (left.status == ConstraintEvaluation::Status::unsupported) {
                                    combined.causes.insert(combined.causes.end(), left.causes.begin(), left.causes.end());
                                }
                                if (right.status == ConstraintEvaluation::Status::unsupported) {
                                    combined.causes.insert(combined.causes.end(), right.causes.begin(), right.causes.end());
                                }
                            }
                        } else {
                            if (left.status == ConstraintEvaluation::Status::satisfied || right.status == ConstraintEvaluation::Status::satisfied) {
                                return {};
                            }
                            if (left.status == ConstraintEvaluation::Status::unsupported ||
                                right.status == ConstraintEvaluation::Status::unsupported) {
                                combined.status = ConstraintEvaluation::Status::unsupported;
                                if (left.status == ConstraintEvaluation::Status::unsupported) {
                                    combined.causes.insert(combined.causes.end(), left.causes.begin(), left.causes.end());
                                }
                                if (right.status == ConstraintEvaluation::Status::unsupported) {
                                    combined.causes.insert(combined.causes.end(), right.causes.begin(), right.causes.end());
                                }
                            } else {
                                combined.status = ConstraintEvaluation::Status::unsatisfied;
                                combined.causes.insert(combined.causes.end(), left.causes.begin(), left.causes.end());
                                combined.causes.insert(combined.causes.end(), right.causes.begin(), right.causes.end());
                            }
                        }
                        return combined;
                    };
                    return evaluate_formula(evaluate_formula, formula);
                };
                auto is_mutable_designator = [&](Expr::ID operand) {
                    return ast.is<NameExpr>(operand) || ast.is<MemberExpr>(operand) || ast.is<SubscriptExpr>(operand) ||
                           (ast.is<UnaryExpr>(operand) && ast.get<UnaryExpr>(operand).operation == frontend::Token::Kind::punc_star);
                };
                std::unordered_set<u64> diagnosed_pointer_differences;
                std::unordered_set<u64> diagnosed_member_calls;
                std::unordered_set<u64> diagnosed_function_calls;
                std::unordered_set<u64> diagnosed_operator_calls;
                std::unordered_set<u64> diagnosed_operator_access;
                std::unordered_set<u64> diagnosed_unknown_names;
                const auto expression_key = [](Expr::ID expression) {
                    return (static_cast<u64>(expression.kind.index()) << 32) | static_cast<u64>(expression.index.index());
                };
                const auto expression_source_span = [&](Expr::ID expression) {
                    if (ast.is<NameExpr>(expression)) {
                        return ast.get<NameExpr>(expression).span;
                    }
                    if (ast.is<MemberExpr>(expression)) {
                        return ast.get<MemberExpr>(expression).span;
                    }
                    if (ast.is<MemberCallExpr>(expression)) {
                        return ast.get<MemberCallExpr>(expression).span;
                    }
                    if (ast.is<CallExpr>(expression)) {
                        return ast.get<CallExpr>(expression).callee_span;
                    }
                    return expression.span;
                };
                const auto implicit_conversion_rank_at = [&](const TypeSyntax& source, const TypeSyntax& target, core::SourceSpan use) {
                    const bool class_pointer_conversion = source.pointer_depth == 1 && target.pointer_depth == 1 &&
                                                          source.builtin == BuiltinType::none && target.builtin == BuiltinType::none &&
                                                          source.array_extents.empty() && target.array_extents.empty();
                    if (class_pointer_conversion && !type_identity.same_base_type(source, target)) {
                        if (ast_public_base_conversion(source, target, use)) {
                            return std::optional<int>(2);
                        }
                        return std::optional<int>();
                    }
                    if (const auto rank = detail::implicit_conversion_rank(source, target, type_identity)) {
                        return rank;
                    }
                    if (ast_public_base_conversion(source, target, use)) {
                        return std::optional<int>(2);
                    }
                    return std::optional<int>();
                };
                const auto implicit_conversion_rank = [&](const TypeSyntax& source, const TypeSyntax& target) {
                    return implicit_conversion_rank_at(source, target, function.name_span);
                };
                const auto implicitly_convertible = [&](const TypeSyntax& source, const TypeSyntax& target) {
                    return implicit_conversion_rank(source, target).has_value();
                };
                const auto is_derived_from = [&](auto&& self, frontend::Token::Symbol derived, frontend::Token::Symbol base, core::SourceSpan use,
                                                 std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash>& active) -> bool {
                    if (derived == base) {
                        return true;
                    }
                    if (!active.insert(derived).second) {
                        return false;
                    }
                    const ClassDecl* declaration = class_definition_at(derived, use);
                    if (declaration == nullptr) {
                        active.erase(derived);
                        return false;
                    }
                    for (const BaseClassDecl& direct : declaration->base_classes) {
                        if (direct.type.symbol == base) {
                            if (class_definition_at(base, use) != nullptr) {
                                active.erase(derived);
                                return true;
                            }
                            continue;
                        }
                        if (self(self, direct.type.symbol, base, use, active)) {
                            active.erase(derived);
                            return true;
                        }
                    }
                    active.erase(derived);
                    return false;
                };
                const auto operator_is_accessible = [&](const FunctionDecl& candidate, Expr::ID expression) {
                    if (!candidate.owner_class) {
                        return true;
                    }
                    const ClassDecl* class_entry = class_definition_at(*candidate.owner_class, expression_source_span(expression));
                    if (class_entry == nullptr) {
                        return false;
                    }
                    for (const MemberFunctionDecl& method : class_entry->member_functions) {
                        if (&ast.get<FunctionDecl>(method.function) != &candidate) {
                            continue;
                        }
                        const bool accessible =
                            method.access == MemberAccess::public_access || (function.owner_class && *function.owner_class == *candidate.owner_class);
                        if (!accessible) {
                            const u64 key = expression_key(expression);
                            if (diagnosed_operator_access.insert(key).second) {
                                add_semantic_error(diagnostics, function.name_span, "The selected operator is not accessible here");
                            }
                        }
                        return accessible;
                    }
                    return true;
                };
                std::function<void(VariableDecl&, const ArgumentList&, bool, bool)> select_constructor;
                const auto resolve_call_type = [&](const CallExpr& call) -> std::optional<TypeSyntax> {
                    const std::string_view qualified_spelling = interner.find(call.callee);
                    const usize separator = qualified_spelling.rfind("::");
                    const std::string_view spelling = !call.explicitly_qualified && separator != std::string_view::npos
                                                          ? qualified_spelling.substr(separator + 2)
                                                          : qualified_spelling;
                    const auto resolve_alias_type = [&](auto&& self, TypeSyntax type, usize depth) -> std::optional<TypeSyntax> {
                        if (depth > 64) {
                            return std::nullopt;
                        }
                        const TypeAliasDecl* alias = nullptr;
                        if (declaration_visibility != nullptr) {
                            const auto visible = declaration_visibility->visible_candidates(
                                DeclarationKey::named(type.symbol), DeclarationKind::type_alias,
                                LookupPoint{call.callee_span.file, call.callee_span.offset});
                            if (!visible.empty()) {
                                alias = &ast.get<TypeAliasDecl>(visible.front()->syntax);
                            }
                        } else if (const auto found = aliases.find(type.symbol); found != aliases.end()) {
                            alias = found->second;
                        }
                        if (alias == nullptr) {
                            return type;
                        }
                        if (!alias->template_parameters.empty() || type.has_template_argument_list || !type.type_arguments.empty()) {
                            return std::nullopt;
                        }
                        return self(self, alias->target, depth + 1);
                    };
                    TypeSyntax candidate;
                    const ClassDecl* owner_template = nullptr;
                    if (function.class_method_origin) {
                        owner_template = class_definition_at(function.class_method_origin->primary_class, call.callee_span);
                    }
                    if (owner_template == nullptr && function.owner_class) {
                        owner_template = class_definition_at(*function.owner_class, call.callee_span);
                    }
                    const BuiltinType builtin = core::find_builtin_type(spelling);
                    if (builtin != BuiltinType::none) {
                        candidate = TypeSyntax(builtin);
                    } else {
                        const auto template_parameter_type = [&](const std::vector<TemplateParameterDecl>& parameters)
                            -> std::optional<TypeSyntax> {
                            const auto parameter = std::find_if(parameters.begin(), parameters.end(), [&](const TemplateParameterDecl& item) {
                                return interner.find(item.name) == spelling;
                            });
                            if (parameter == parameters.end()) {
                                return std::nullopt;
                            }
                            TypeSyntax type(spelling, call.callee);
                            type.template_parameter = parameter->id;
                            return type;
                        };
                        if (const auto parameter = template_parameter_type(function.template_parameters)) {
                            candidate = *parameter;
                        } else {
                            if (owner_template != nullptr) {
                                if (const auto parameter = template_parameter_type(owner_template->template_parameters)) {
                                    candidate = *parameter;
                                } else {
                                    candidate = TypeSyntax(spelling, call.callee);
                                }
                            } else {
                                candidate = TypeSyntax(spelling, call.callee);
                            }
                            if (!candidate.template_parameter) {
                                const auto resolved_alias = resolve_alias_type(resolve_alias_type, std::move(candidate), 0);
                                if (!resolved_alias) {
                                    return std::nullopt;
                                }
                                candidate = *resolved_alias;
                            }
                        }
                    }
                    std::optional<TypeSyntax> resolved = resolve_instance_body_type(candidate);
                    if (!resolved) {
                        return std::nullopt;
                    }
                    if (resolved->template_parameter && owner_template != nullptr) {
                        const auto parameter = std::find_if(owner_template->template_parameters.begin(), owner_template->template_parameters.end(),
                                                            [&](const TemplateParameterDecl& item) {
                                                                return item.id == *resolved->template_parameter;
                                                            });
                        if (parameter != owner_template->template_parameters.end()) {
                            const usize parameter_index = static_cast<usize>(parameter - owner_template->template_parameters.begin());
                            if (parameter_index < semantic_fact_context.class_arguments.size()) {
                                resolved = type_identity.syntax(semantic_fact_context.class_arguments[parameter_index]);
                            }
                        }
                    }
                    if (!resolved) {
                        return std::nullopt;
                    }
                    const ir::Type* semantic_type = program.find_type(type_identity.intern(*resolved));
                    if (semantic_type == nullptr || semantic_type->kind == ir::TypeKind::unresolved ||
                        semantic_type->kind == ir::TypeKind::template_parameter) {
                        return std::nullopt;
                    }
                    return resolved;
                };
                compute_expression_type = [&](Expr::ID expression) -> std::optional<TypeSyntax> {
                    if (ast.is<ResultDispatchExpr>(expression)) {
                        return analyze_result_dispatch ? analyze_result_dispatch(expression) : std::nullopt;
                    }
                    if (ast.is<NullptrExpr>(expression)) {
                        TypeSyntax type;
                        type.name = "nullptr";
                        type.is_null_pointer = true;
                        return type;
                    }
                    if (ast.is<NewExpr>(expression)) {
                        const NewExpr& creation = ast.get<NewExpr>(expression);
                        auto resolved_type = resolve_instance_body_type(creation.type);
                        if (!resolved_type) {
                            return std::nullopt;
                        }
                        TypeSyntax object_type = std::move(*resolved_type);
                        bool can_default_initialize = object_type.pointer_depth != 0 || object_type.is_null_pointer;
                        if (!can_default_initialize && object_type.builtin != BuiltinType::none) {
                            can_default_initialize = core::is_zero_constructible_scalar(object_type.builtin);
                        }
                        const auto storage_type = expression_type(creation.storage);
                        TypeSyntax required_storage = object_type;
                        required_storage.reference_kind = ReferenceKind::none;
                        required_storage.array_extents.clear();
                        required_storage.qualifiers = {};
                        required_storage.binding_constness = BindingConstness::mutable_binding;
                        ++required_storage.pointer_depth;
                        const bool valid_storage = storage_type && implicitly_convertible(*storage_type, required_storage) &&
                                                   (storage_type->reference_kind == ReferenceKind::none ||
                                                    storage_type->reference_kind == ReferenceKind::ordinary) &&
                                                   storage_type->array_extents.empty() && !storage_type->qualifiers.is_slice();
                        if ((!can_default_initialize && creation.arguments.empty()) || !valid_storage || creation.arguments.size() > 1 ||
                            (!creation.arguments.empty() && creation.arguments.front().access != AccessRequest::ordinary)) {
                            add_semantic_error(diagnostics, expression.span,
                                               "This construction requires writable storage convertible to a pointer to its object type and at most one ordinary initializer");
                            return std::nullopt;
                        }
                        if (!creation.arguments.empty()) {
                            const Expr::ID initializer = creation.arguments.front().expression;
                            bool convertible = false;
                            if (ast.is<IntegerExpr>(initializer)) {
                                const auto integer = core::find_integer_type(object_type.builtin);
                                convertible = object_type.pointer_depth == 0 && integer &&
                                              integer->can_represent(ast.get<IntegerExpr>(initializer).value);
                            } else if (const auto source_type = expression_type(initializer)) {
                                convertible = implicitly_convertible(*source_type, object_type);
                            }
                            if (!convertible) {
                                add_semantic_error(diagnostics, initializer.span, "New-expression initializer cannot be converted to its object type");
                                return std::nullopt;
                            }
                        }
                        ir::ConstructionPlan plan;
                        plan.syntax_site = expression;
                        plan.instance = semantic_fact_context.instance;
                        plan.object_type = type_identity.intern(object_type);
                        plan.storage_expression = creation.storage;
                        plan.storage_pointer_type = type_identity.intern(*storage_type);
                        plan.kind = creation.arguments.empty() ? ir::ConstructionPlan::Kind::implicit_default
                                                               : ir::ConstructionPlan::Kind::direct_scalar_initialization;
                        if (!creation.arguments.empty()) {
                            plan.arguments.push_back(creation.arguments.front().expression);
                        }
                        program.set_construction_plan(std::move(plan));
                        object_type.reference_kind = ReferenceKind::ordinary;
                        return object_type;
                    }
                    if (ast.is<CastExpr>(expression)) {
                        const CastExpr& cast = ast.get<CastExpr>(expression);
                        const auto target_type = resolve_instance_body_type(cast.target_type);
                        const auto source_type = expression_type(cast.operand);
                        if (!source_type || !target_type) {
                            return std::nullopt;
                        }
                        if (same_type(*source_type, *target_type)) {
                            return *target_type;
                        }
                        if (supported_explicit_cast(*source_type, *target_type)) {
                            return *target_type;
                        }
                        return std::nullopt;
                    }
                    if (ast.is<BooleanExpr>(expression)) {
                        return TypeSyntax{BuiltinType::bool_type};
                    }
                    if (ast.is<IntegerMetaValueExpr>(expression)) {
                        return TypeSyntax{ast.get<IntegerMetaValueExpr>(expression).type};
                    }
                    if (ast.is<TypeTraitExpr>(expression)) {
                        return TypeSyntax{BuiltinType::usize};
                    }
                    if (ast.is<NameExpr>(expression)) {
                        const std::string name(interner.find(ast.get<NameExpr>(expression).name));
                        if (const auto origin = element_pointer_origins.find(name); origin != element_pointer_origins.end()) {
                            escaped_array_names.insert(origin->second.array_name);
                            if (abandoned_locals.contains(origin->second.array_name)) {
                                if (diagnosed_element_pointer_escapes.insert(name).second) {
                                    add_semantic_error(diagnostics, ast.get<NameExpr>(expression).span,
                                                       "A tracked pointer cannot be used after its array is abandoned");
                                }
                                return std::nullopt;
                            }
                            const auto pointer = locals.find(name);
                            return pointer == locals.end() ? std::nullopt : std::optional<TypeSyntax>(pointer->second);
                        }
                        if (abandoned_locals.contains(name)) {
                            if (diagnosed_abandoned_uses.insert(name).second) {
                                add_semantic_error(diagnostics, ast.get<NameExpr>(expression).span, "Use of abandoned object '" + name + "'");
                            }
                            return std::nullopt;
                        }
                        if (relocated_locals.contains(name)) {
                            report_relocated_use(name, ast.get<NameExpr>(expression).span);
                            return std::nullopt;
                        }
                        const auto found = locals.find(name);
                        if (found != locals.end()) {
                            return found->second;
                        }
                        if (diagnosed_unknown_names.insert(expression_key(expression)).second) {
                            add_semantic_error(diagnostics, ast.get<NameExpr>(expression).span, std::format("Unknown local variable: {}", name));
                        }
                        return std::nullopt;
                    }
                    if (ast.is<CallExpr>(expression)) {
                        CallExpr& call = ast.get<CallExpr>(expression);
                        const std::string_view qualified_name = interner.find(call.callee);
                        const usize separator = qualified_name.rfind("::");
                        const std::string name(!call.explicitly_qualified && separator != std::string_view::npos
                                                   ? qualified_name.substr(separator + 2)
                                                   : qualified_name);
                        const u64 expression_key = (static_cast<u64>(expression.kind.index()) << 32) | static_cast<u64>(expression.index.index());
                        const auto report_call_error = [&](const std::string& message) {
                            if (diagnosed_function_calls.insert(expression_key).second) {
                                add_semantic_error(diagnostics, call.callee_span, message);
                            }
                        };
                        if (selected_function_for(expression)) {
                            const ir::TypedExpression* resolved = program.find_typed_expression(expression, semantic_fact_context);
                            if (resolved != nullptr) {
                                return type_identity.syntax(resolved->type);
                            }
                            // A context-selected call must already have a result
                            // type fact. Falling back to AST annotations here can
                            // reuse another specialization's substituted result.
                            return std::nullopt;
                        }

                        if (const auto construction_type = resolve_call_type(call)) {
                            const ir::Type::ID construction_type_id = type_identity.intern(*construction_type);
                            const ir::Type* semantic_construction_type = program.find_type(construction_type_id);
                            if (semantic_construction_type == nullptr) {
                                return std::nullopt;
                            }
                            const bool scalar_pointer = semantic_construction_type->pointer_depth != 0 &&
                                                        semantic_construction_type->reference_kind == ReferenceKind::none &&
                                                        semantic_construction_type->array_extents.empty() &&
                                                        !semantic_construction_type->qualifiers.is_slice();
                            const bool scalar_value = semantic_construction_type->kind == ir::TypeKind::builtin &&
                                                      semantic_construction_type->pointer_depth == 0 &&
                                                      semantic_construction_type->reference_kind == ReferenceKind::none &&
                                                      semantic_construction_type->array_extents.empty() &&
                                                      !semantic_construction_type->qualifiers.is_slice() &&
                                                      core::is_zero_constructible_scalar(semantic_construction_type->builtin);
                            if (scalar_pointer || scalar_value) {
                                if (!call.arguments.empty()) {
                                    report_call_error("Scalar default construction requires no arguments");
                                    return std::nullopt;
                                }
                                ir::ConstructionPlan plan;
                                plan.syntax_site = expression;
                                plan.instance = semantic_fact_context.instance;
                                plan.object_type = construction_type_id;
                                plan.kind = ir::ConstructionPlan::Kind::implicit_default;
                                program.set_construction_plan(std::move(plan));
                                return construction_type;
                            }

                            if (semantic_construction_type->kind == ir::TypeKind::class_type &&
                                semantic_construction_type->pointer_depth == 0 &&
                                semantic_construction_type->reference_kind == ReferenceKind::none &&
                                semantic_construction_type->array_extents.empty() &&
                                !semantic_construction_type->qualifiers.is_slice()) {
                                const ClassDecl* class_declaration = class_definition_at(construction_type->symbol, call.callee_span);
                                if (class_declaration == nullptr) {
                                    report_call_error("Construction requires a visible complete class definition");
                                    return std::nullopt;
                                }
                                VariableDecl construction;
                                construction.type = *construction_type;
                                construction.name_span = call.callee_span;
                                const usize errors_before_construction = diagnostics.errors.size();
                                select_constructor(construction, call.arguments, false, false);
                                if (diagnostics.errors.size() != errors_before_construction) {
                                    return std::nullopt;
                                }
                                ir::ConstructionPlan plan;
                                plan.syntax_site = expression;
                                plan.instance = semantic_fact_context.instance;
                                plan.object_type = construction_type_id;
                                plan.requires_destruction = semantic_construction_type->class_type &&
                                    program.find_class(*semantic_construction_type->class_type) != nullptr &&
                                    program.find_class(*semantic_construction_type->class_type)->destruction_plan.requires_destruction;
                                plan.kind = ir::ConstructionPlan::Kind::implicit_default;
                                if (construction.selected_constructor_id) {
                                    plan.kind = ir::ConstructionPlan::Kind::selected_constructor;
                                    record_selected_function(expression, *construction.selected_constructor_id);
                                    if (const ir::SelectedFunctionFact* selected =
                                            program.find_selected_function_fact(expression, semantic_fact_context.instance)) {
                                        plan.constructor_key = selected->target_key;
                                        if (selected->resolved_signature) {
                                            const ir::FunctionInstance::Signature& signature = *selected->resolved_signature;
                                            const usize first_argument = !signature.parameters.empty() &&
                                                        signature.parameters.front().is_object_parameter
                                                    ? 1
                                                    : 0;
                                            for (usize index = first_argument; index < signature.parameters.size(); ++index) {
                                                plan.parameter_types.push_back(signature.parameters[index].type);
                                            }
                                            if (const auto* contract = std::get_if<ir::ConstructorContract>(&signature.contract)) {
                                                plan.effective_failures = contract->direct_failures;
                                                plan.effective_failures_complete = contract->effective_failures_complete;
                                            }
                                        }
                                    }
                                }
                                for (const Argument& argument : call.arguments) {
                                    plan.arguments.push_back(argument.expression);
                                }
                                program.set_construction_plan(std::move(plan));
                                return construction_type;
                            }
                            if (semantic_construction_type->kind == ir::TypeKind::builtin &&
                                semantic_construction_type->builtin == BuiltinType::void_type &&
                                semantic_construction_type->pointer_depth == 0) {
                                report_call_error("void cannot be default constructed");
                                return std::nullopt;
                            }
                        }

                        auto overload_set = functions_by_name.find(call.callee);
                        std::vector<const FunctionDecl*> type_associated_overloads;
                        std::unordered_map<const FunctionDecl*, ir::TypeSubstitution> associated_owner_deductions;
                        std::optional<ir::Type::ID> resolved_associated_owner;
                        if (call.explicitly_qualified && overload_set == functions_by_name.end() && call.qualified_owner_candidate) {
                            const std::string_view qualified_name = interner.find(call.callee);
                            const usize separator = qualified_name.rfind("::");
                            if (separator != std::string_view::npos) {
                                const std::string_view member_name = qualified_name.substr(separator + 2);
                                const auto resolved_owner_syntax = resolve_instance_body_type(*call.qualified_owner_candidate);
                                if (resolved_owner_syntax) {
                                    resolved_associated_owner = type_identity.intern(*resolved_owner_syntax);
                                }
                                for (const auto& [candidate_name, candidates] : functions_by_name) {
                                    const std::string_view indexed_name = interner.find(candidate_name);
                                    const usize candidate_separator = indexed_name.rfind("::");
                                    const std::string_view indexed_member = candidate_separator == std::string_view::npos
                                                                               ? indexed_name
                                                                               : indexed_name.substr(candidate_separator + 2);
                                    if (indexed_member != member_name) {
                                        continue;
                                    }
                                    for (const FunctionDecl* candidate : candidates) {
                                        if (!candidate->type_associated_owner) {
                                            continue;
                                        }
                                        if (!resolved_associated_owner) {
                                            continue;
                                        }
                                        ir::TypeSubstitution owner_deduction;
                                        const auto owner_pattern = program.make_type_pattern(type_identity.intern(*candidate->type_associated_owner));
                                        if (owner_pattern && program.deduce_type(*owner_pattern, *resolved_associated_owner, owner_deduction)) {
                                            associated_owner_deductions.emplace(candidate, std::move(owner_deduction));
                                            type_associated_overloads.push_back(candidate);
                                        }
                                    }
                                }
                            }
                        }
                        if (overload_set == functions_by_name.end() && !call.explicitly_qualified) {
                            std::string lookup_name(interner.find(call.callee));
                            const std::string function_name =
                                lookup_name.substr(lookup_name.rfind("::") == std::string::npos ? 0 : lookup_name.rfind("::") + 2);
                            while (true) {
                                const usize last_separator = lookup_name.rfind("::");
                                if (last_separator == std::string::npos) {
                                    break;
                                }
                                const std::string namespace_name = lookup_name.substr(0, last_separator);
                                const usize parent_separator = namespace_name.rfind("::");
                                lookup_name =
                                    (parent_separator == std::string::npos ? std::string{} : namespace_name.substr(0, parent_separator + 2)) +
                                    function_name;
                                for (auto candidate = functions_by_name.begin(); candidate != functions_by_name.end(); ++candidate) {
                                    if (interner.find(candidate->first) == lookup_name) {
                                        overload_set = candidate;
                                        break;
                                    }
                                }
                                if (overload_set != functions_by_name.end()) {
                                    break;
                                }
                            }
                        }
                        if ((overload_set == functions_by_name.end() || overload_set->second.empty()) && type_associated_overloads.empty()) {
                            const ClassDecl* class_declaration = class_definition_at(call.callee, call.callee_span);
                            if (class_declaration != nullptr) {
                                VariableDecl construction;
                                construction.type = TypeSyntax(std::string(interner.find(call.callee)), call.callee);
                                construction.name_span = call.callee_span;
                                select_constructor(construction, call.arguments, false, false);
                                if (construction.selected_constructor_id) {
                                    record_selected_function(expression, *construction.selected_constructor_id);
                                    return construction.type;
                                }
                                return std::nullopt;
                            }
                            const ClassLookup class_name = declaration_visibility == nullptr
                                                               ? ClassLookup{}
                                                               : declaration_visibility->class_lookup(
                                                                     ast, call.callee, LookupPoint{call.callee_span.file, call.callee_span.offset});
                            if (class_name.has_visible_declaration() || class_name.has_opaque_identity()) {
                                report_call_error("Construction requires a visible complete class definition");
                                return std::nullopt;
                            }
                            report_call_error("Unknown function: " + name);
                            return std::nullopt;
                        }
                        std::vector<const FunctionDecl*> visible_overloads;
                        const std::vector<const FunctionDecl*>& candidate_set =
                            type_associated_overloads.empty() ? overload_set->second : type_associated_overloads;
                        for (const FunctionDecl* candidate : candidate_set) {
                            if (!function_entity_is_visible(*candidate, call.callee_span)) {
                                continue;
                            }
                            visible_overloads.push_back(candidate);
                        }
                        if (visible_overloads.empty()) {
                            report_call_error("Unknown function: " + name);
                            return std::nullopt;
                        }
                        const std::vector<const FunctionDecl*>& overloads = visible_overloads;
                        for (const Argument& argument : call.arguments) {
                            if (const auto array_name = directly_addressed_array(argument.expression)) {
                                escaped_array_names.insert(*array_name);
                            }
                        }
                        const bool has_string_argument = std::any_of(call.arguments.begin(), call.arguments.end(), [&](const Argument& argument) {
                            return ast.is<StringExpr>(argument.expression);
                        });
                        if (overloads.size() > 1 && has_string_argument) {
                            report_call_error("Overload resolution for string literals is unavailable because their type is unspecified");
                            return std::nullopt;
                        }

                        if (overloads.size() == 1 && (overloads.front()->c_linkage || overloads.front()->is_variadic)) {
                            const FunctionDecl& target = *overloads.front();
                            if (call.arguments.size() < target.parameters.size() ||
                                (!target.is_variadic && call.arguments.size() != target.parameters.size())) {
                                report_call_error("Function '" + name + "' expects " + std::to_string(target.parameters.size()) +
                                                  (target.is_variadic ? " or more arguments, but got " : " arguments, but got ") +
                                                  std::to_string(call.arguments.size()));
                                return std::nullopt;
                            }
                            for (usize index = 0; index < call.arguments.size(); ++index) {
                                const Expr::ID argument = call.arguments[index].expression;
                                const bool marked_mutable = call.arguments[index].access == AccessRequest::mutable_access;
                                if (index >= target.parameters.size()) {
                                    if (marked_mutable) {
                                        report_call_error("A variadic argument cannot request mutable access");
                                        return std::nullopt;
                                    }
                                    continue;
                                }
                                const TypeSyntax& parameter_type = target.parameters[index].type;
                                const bool requires_mutable = requires_mutable_access(parameter_type);
                                if (requires_mutable != marked_mutable) {
                                    report_call_error(requires_mutable ? "A mutable argument must be marked with '@'"
                                                                       : "'@' may only mark an argument requiring mutable access");
                                    return std::nullopt;
                                }
                                const auto source_type = expression_type(argument);
                                if (requires_mutable) {
                                    TypeSyntax designated_type = parameter_type;
                                    designated_type.qualifiers.access = AccessQualification::read_only;
                                    if (!source_type || !same_type(*source_type, designated_type) || is_const_object(*source_type) ||
                                        !is_mutable_designator(argument)) {
                                        report_call_error("A mutable argument must designate a mutable object of the parameter type");
                                        return std::nullopt;
                                    }
                                } else if (ast.is<StringExpr>(argument)) {
                                    if (parameter_type.pointer_depth != 1 ||
                                        (parameter_type.builtin != BuiltinType::char_type && parameter_type.builtin != BuiltinType::void_type)) {
                                        report_call_error("A string literal requires a character or void pointer parameter");
                                        return std::nullopt;
                                    }
                                } else if (ast.is<IntegerExpr>(argument)) {
                                    const auto integer_type = core::find_integer_type(parameter_type.builtin);
                                    if (parameter_type.pointer_depth != 0 || !integer_type ||
                                        !integer_type->can_represent(ast.get<IntegerExpr>(argument).value)) {
                                        report_call_error("Integer literal does not fit the parameter type");
                                        return std::nullopt;
                                    }
                                } else if (!source_type || !implicitly_convertible(*source_type, parameter_type)) {
                                    report_call_error("Argument " + std::to_string(index + 1) + " to '" + name + "' does not match parameter type " +
                                                      describe_type(parameter_type));
                                    return std::nullopt;
                                }
                            }
                            record_selected_function(expression, function_id(target), {}, std::nullopt, std::nullopt,
                                                     resolved_associated_owner);
                            return target.return_type;
                        }

                        struct Candidate {
                            const FunctionDecl* function;
                            std::vector<int> ranks;
                            CandidateTypes types;
                        };
                        struct UnsupportedCandidate {
                            std::vector<int> ranks;
                            std::string reason;
                            std::vector<ConstraintEvaluation::Cause> causes;
                        };
                        std::vector<Candidate> candidates;
                        std::vector<ConstraintEvaluation> rejected_constraints;
                        std::vector<UnsupportedCandidate> unsupported_candidates;
                        std::vector<std::string> undeduced_template_candidates;
                        for (const FunctionDecl* function : overloads) {
                            if (function->c_linkage || function->is_variadic || function->parameters.size() != call.arguments.size()) {
                                continue;
                            }
                            const auto owner_deduction = associated_owner_deductions.find(function);
                            CandidateTypesResult resolved_result = candidate_types(
                                function_id(*function), function->parameters, call.arguments,
                                owner_deduction == associated_owner_deductions.end() ? nullptr : &owner_deduction->second);
                            if (resolved_result.status == CandidateTypesResult::Status::undeduced) {
                                undeduced_template_candidates.push_back(std::move(resolved_result.reason));
                                continue;
                            }
                            if (resolved_result.status == CandidateTypesResult::Status::unsupported) {
                                unsupported_candidates.push_back(
                                    UnsupportedCandidate{{}, resolved_result.reason, {{resolved_result.reason, function->name_span, {}}}});
                                continue;
                            }
                            if (resolved_result.status == CandidateTypesResult::Status::definite_nonmatch || !resolved_result.types) {
                                continue;
                            }
                            CandidateTypes& resolved_types = *resolved_result.types;
                            bool viable = true;
                            std::vector<int> ranks;
                            ranks.reserve(call.arguments.size());
                            for (usize index = 0; index < call.arguments.size(); ++index) {
                                const Expr::ID argument = call.arguments[index].expression;
                                const TypeSyntax& parameter_type = resolved_types.parameters[index];
                                const bool requires_mutable = requires_mutable_access(parameter_type);
                                const bool marked_mutable = call.arguments[index].access == AccessRequest::mutable_access;
                                if (requires_mutable != marked_mutable) {
                                    viable = false;
                                    break;
                                }
                                if (requires_mutable) {
                                    const auto source_type = expression_type(argument);
                                    TypeSyntax designated_type = parameter_type;
                                    designated_type.qualifiers.access = AccessQualification::read_only;
                                    if (!source_type || !same_type(*source_type, designated_type) || is_const_object(*source_type) ||
                                        !is_mutable_designator(argument)) {
                                        viable = false;
                                        break;
                                    }
                                    ranks.push_back(0);
                                } else if (ast.is<IntegerExpr>(argument)) {
                                    const auto integer_type = core::find_integer_type(parameter_type.builtin);
                                    if (parameter_type.pointer_depth != 0 || parameter_type.qualifiers.is_slice() ||
                                        !parameter_type.array_extents.empty() || !integer_type ||
                                        !integer_type->can_represent(ast.get<IntegerExpr>(argument).value)) {
                                        viable = false;
                                        break;
                                    }
                                    ranks.push_back(2);
                                } else if (ast.is<StringExpr>(argument)) {
                                    if (parameter_type.pointer_depth != 1 ||
                                        (parameter_type.builtin != BuiltinType::char_type && parameter_type.builtin != BuiltinType::void_type)) {
                                        viable = false;
                                        break;
                                    }
                                    ranks.push_back(2);
                                } else {
                                    const auto source_type = expression_type(argument);
                                    const auto rank =
                                        source_type ? implicit_conversion_rank_at(*source_type, parameter_type, expression_source_span(expression))
                                                    : std::nullopt;
                                    if (!rank) {
                                        viable = false;
                                        break;
                                    }
                                    ranks.push_back(*rank);
                                }
                            }
                            if (viable) {
                                ConstraintEvaluation constraint_result = evaluate_constraint(resolved_types.declaration, *function, resolved_types);
                                if (constraint_result.status == ConstraintEvaluation::Status::satisfied) {
                                    candidates.push_back(Candidate{function, std::move(ranks), std::move(resolved_types)});
                                } else if (constraint_result.status == ConstraintEvaluation::Status::unsupported) {
                                    unsupported_candidates.push_back(
                                        UnsupportedCandidate{std::move(ranks),
                                                             "The compiler cannot determine whether a viable overload satisfies its "
                                                             "concept constraint",
                                                             std::move(constraint_result.causes)});
                                } else {
                                    rejected_constraints.push_back(std::move(constraint_result));
                                }
                            }
                        }

                        const auto better_by_conversion = [](const Candidate& left, const Candidate& right) {
                            if (left.ranks.size() != right.ranks.size()) {
                                return false;
                            }
                            bool strictly_better = false;
                            for (usize index = 0; index < left.ranks.size(); ++index) {
                                if (left.ranks[index] > right.ranks[index]) {
                                    return false;
                                }
                                strictly_better = strictly_better || left.ranks[index] < right.ranks[index];
                            }
                            return strictly_better;
                        };
                        const auto same_conversion_rank = [](const Candidate& left, const Candidate& right) { return left.ranks == right.ranks; };
                        const auto ranks_strictly_better = [](const std::vector<int>& left, const std::vector<int>& right) {
                            if (left.size() != right.size()) {
                                return false;
                            }
                            bool strictly_better = false;
                            for (usize index = 0; index < left.size(); ++index) {
                                if (left[index] > right[index]) {
                                    return false;
                                }
                                strictly_better = strictly_better || left[index] < right[index];
                            }
                            return strictly_better;
                        };
                        const auto constraint_implications = [&](const Candidate& left,
                                                                 const Candidate& right) -> std::optional<std::pair<bool, bool>> {
                            const auto left_id = declaration_identity.function_id(*left.function);
                            const auto right_id = declaration_identity.function_id(*right.function);
                            if (!left_id || !right_id) {
                                return std::nullopt;
                            }
                            const ir::ConstraintFormula* left_formula = program.resolved_function_constraints.contains(*left_id)
                                                                            ? &program.resolved_function_constraints.at(*left_id)
                                                                            : nullptr;
                            const ir::ConstraintFormula* right_formula = program.resolved_function_constraints.contains(*right_id)
                                                                             ? &program.resolved_function_constraints.at(*right_id)
                                                                             : nullptr;
                            const auto left_implies_right =
                                constraint_implies(left_formula, left.types.declaration, right_formula, right.types.declaration);
                            const auto right_implies_left =
                                constraint_implies(right_formula, right.types.declaration, left_formula, left.types.declaration);
                            if (!left_implies_right || !right_implies_left) {
                                return std::nullopt;
                            }
                            return std::pair{*left_implies_right, *right_implies_left};
                        };
                        const auto candidate_is_better = [&](const Candidate& left, const Candidate& right) -> std::optional<bool> {
                            if (better_by_conversion(left, right)) {
                                return true;
                            }
                            if (better_by_conversion(right, left)) {
                                return false;
                            }
                            if (!same_conversion_rank(left, right)) {
                                return false;
                            }
                            const auto implications = constraint_implications(left, right);
                            if (!implications) {
                                return std::nullopt;
                            }
                            if (implications->first != implications->second) {
                                return implications->first;
                            }
                            if (implications->first) {
                                return left.function->template_parameters.empty() && !right.function->template_parameters.empty();
                            }
                            return false;
                        };
                        const Candidate* selected = nullptr;
                        bool constraint_comparison_unsupported = false;
                        for (const Candidate& candidate : candidates) {
                            bool best = true;
                            for (const Candidate& other : candidates) {
                                if (candidate.function == other.function) {
                                    continue;
                                }
                                const auto candidate_better = candidate_is_better(candidate, other);
                                if (!candidate_better) {
                                    constraint_comparison_unsupported = true;
                                    best = false;
                                    break;
                                }
                                if (!*candidate_better) {
                                    best = false;
                                    break;
                                }
                            }
                            if (best) {
                                if (selected) {
                                    selected = nullptr;
                                    break;
                                }
                                selected = &candidate;
                            }
                        }
                        const bool unsupported_candidate_can_affect_selection =
                            std::any_of(unsupported_candidates.begin(), unsupported_candidates.end(), [&](const UnsupportedCandidate& unsupported) {
                                return std::none_of(candidates.begin(), candidates.end(),
                                                    [&](const Candidate& viable) { return ranks_strictly_better(viable.ranks, unsupported.ranks); });
                            });
                        if (unsupported_candidate_can_affect_selection) {
                            const auto first_unsupported = std::find_if(
                                unsupported_candidates.begin(), unsupported_candidates.end(), [&](const UnsupportedCandidate& candidate) {
                                    return std::none_of(candidates.begin(), candidates.end(), [&](const Candidate& viable) {
                                        return ranks_strictly_better(viable.ranks, candidate.ranks);
                                    });
                                });
                            core::Error error(core::ErrorCode::UnsupportedFeature, call.callee_span,
                                              first_unsupported != unsupported_candidates.end()
                                                  ? first_unsupported->reason
                                                  : "A visible overload with an unsupported constraint or template "
                                                    "form could affect call selection");
                            for (const UnsupportedCandidate& unsupported : unsupported_candidates) {
                                const bool could_affect = std::none_of(candidates.begin(), candidates.end(), [&](const Candidate& viable) {
                                    return ranks_strictly_better(viable.ranks, unsupported.ranks);
                                });
                                if (!could_affect) {
                                    continue;
                                }
                                for (const ConstraintEvaluation::Cause& cause : unsupported.causes) {
                                    if (!cause.detail.empty()) {
                                        error.add_note(cause.detail);
                                    }
                                    if (cause.requirement_span.length > 0) {
                                        error.add_label(cause.requirement_span, "required operation");
                                    }
                                    if (cause.predicate_span.length > 0) {
                                        error.add_label(cause.predicate_span, "constraint applied here");
                                    }
                                }
                            }
                            diagnostics.errors.push_back(std::move(error));
                            diagnosed_function_calls.insert(expression_key);
                            return std::nullopt;
                        }
                        if (!selected) {
                            if (constraint_comparison_unsupported) {
                                core::Error error(core::ErrorCode::UnsupportedFeature, call.callee_span,
                                                  "Constraint implication exceeded the compiler's analysis budget");
                                diagnostics.errors.push_back(std::move(error));
                                diagnosed_function_calls.insert(expression_key);
                            } else if (candidates.empty() && !undeduced_template_candidates.empty()) {
                                report_call_error(undeduced_template_candidates.front());
                            } else if (candidates.empty() && !rejected_constraints.empty()) {
                                const bool has_unsupported =
                                    std::any_of(rejected_constraints.begin(), rejected_constraints.end(), [](const ConstraintEvaluation& rejection) {
                                        return rejection.status == ConstraintEvaluation::Status::unsupported;
                                    });
                                core::Error error(has_unsupported ? core::ErrorCode::UnsupportedFeature : core::ErrorCode::SemanticError,
                                                  call.callee_span,
                                                  has_unsupported ? "The compiler cannot evaluate a required concept constraint"
                                                                  : "No overload of '" + name + "' satisfies its concept constraint");
                                for (const ConstraintEvaluation& rejection : rejected_constraints) {
                                    for (const ConstraintEvaluation::Cause& cause : rejection.causes) {
                                        if (!cause.detail.empty()) {
                                            error.add_note(cause.detail);
                                        }
                                        if (cause.requirement_span.length > 0) {
                                            error.add_label(cause.requirement_span, "required operation");
                                        }
                                        if (cause.predicate_span.length > 0) {
                                            error.add_label(cause.predicate_span, "constraint applied here");
                                        }
                                    }
                                }
                                diagnostics.errors.push_back(std::move(error));
                                diagnosed_function_calls.insert(expression_key);
                            } else {
                                report_call_error(candidates.empty() ? "No overload of '" + name + "' accepts these arguments"
                                                                     : "Call to overloaded function '" + name + "' is ambiguous");
                            }
                            return std::nullopt;
                        }
                        FunctionDecl::ID selected_id = function_id(*selected->function);
                        std::optional<ir::CanonicalFunctionInstanceKey> selected_target_key;
                        if (!selected->function->template_parameters.empty()) {
                                if (!selected->function->is_definition()) {
                                    report_call_error("A function template must have a visible definition to instantiate");
                                    return std::nullopt;
                                }
                                const FunctionEntityResolution entity_resolution = resolve_function_entity(ast, selected_id);
                                if (entity_resolution.state != FunctionEntityResolutionState::available || !entity_resolution.entity) {
                                    const bool invalid_provenance = entity_resolution.state == FunctionEntityResolutionState::invalid;
                                    core::Error error(invalid_provenance ? core::ErrorCode::SemanticError : core::ErrorCode::UnsupportedFeature,
                                                      call.callee_span,
                                                      invalid_provenance ? "The function template has invalid declaration-identity provenance"
                                                                         : "Could not establish the declaration entity for this function template");
                                    diagnostics.errors.push_back(std::move(error));
                                    return std::nullopt;
                                }
                                const FunctionEntity::ID selected_entity = *entity_resolution.entity;
                                std::vector<CanonicalTypeKey> canonical_arguments;
                                canonical_arguments.reserve(selected->types.canonical_arguments.size());
                                for (const ir::Type::ID argument : selected->types.canonical_arguments) {
                                    const auto canonical_argument = type_identity.canonical_key(argument);
                                    if (!canonical_argument) {
                                        core::Error error(core::ErrorCode::UnsupportedFeature, call.callee_span,
                                                          "Could not establish canonical function-template argument identities");
                                        diagnostics.errors.push_back(std::move(error));
                                        return std::nullopt;
                                    }
                                    canonical_arguments.push_back(*canonical_argument);
                                }
                                ir::CanonicalFunctionInstanceKey canonical_instance_key;
                                canonical_instance_key.entity = selected_entity;
                                canonical_instance_key.template_arguments = canonical_arguments;
                                if (resolved_associated_owner) {
                                    canonical_instance_key.type_associated_owner =
                                        ir::canonical_type_key(program, *resolved_associated_owner);
                                    if (!canonical_instance_key.type_associated_owner) {
                                        report_call_error("Could not establish the canonical type-associated owner");
                                        return std::nullopt;
                                    }
                                }
                                canonical_instance_key.definition_lookup =
                                    LookupPoint{selected->function->name_span.file, selected->function->name_span.offset};
                                selected_target_key = canonical_instance_key;
                                const auto existing_request =
                                    std::find_if(instantiations.begin(), instantiations.end(), [&](const TemplateInstantiationRequest& item) {
                                        return item.entity == selected_entity && item.canonical_arguments == canonical_arguments &&
                                               item.type_associated_owner == canonical_instance_key.type_associated_owner;
                                    });
                                if (existing_request == instantiations.end()) {
                                    const Expr::ID source_declaration{CinnabarAST::kind<FunctionDecl>(),
                                                                      Expr::Index{static_cast<u32>(selected_id.index() + 1)},
                                                                      selected->function->name_span};
                                    std::string link_name = selected->function->link_name(interner);
                                    link_name += selected->function->constraint_link_suffix;
                                    link_name += std::format("_inst_arity_{}", selected->types.canonical_arguments.size());
                                    for (const ir::Type::ID argument : selected->types.canonical_arguments) {
                                        const std::string encoding = type_identity.linkage_encoding(argument);
                                        link_name += std::format("_n{}_{}", encoding.size(), encoding);
                                    }
                                    if (resolved_associated_owner) {
                                        const std::string encoding = type_identity.linkage_encoding(*resolved_associated_owner);
                                        link_name += std::format("_owner_n{}_{}", encoding.size(), encoding);
                                    }
                                    TemplateInstantiationRequest request;
                                    request.origin = selected_id;
                                    request.source_declaration = source_declaration;
                                    request.canonical_arguments = std::move(canonical_arguments);
                                    request.type_associated_owner = canonical_instance_key.type_associated_owner;
                                    request.type_arguments = selected->types.canonical_arguments;
                                    request.substitution = selected->types.substitution;
                                    request.arguments = selected->types.arguments;
                                    request.link_name = std::move(link_name);
                                    request.entity = selected_entity;
                                    request.definition_lookup = LookupPoint{selected->function->name_span.file, selected->function->name_span.offset};
                                    request.use_span = call.callee_span;
                                    instantiations.push_back(std::move(request));
                                }
                        }
                        const auto resolved_signature = resolve_selected_signature(selected_id, selected->types.substitution);
                        record_selected_function(expression, selected_id, {}, std::move(selected_target_key), resolved_signature,
                                                 resolved_associated_owner);
                        return selected->types.return_type;
                    }
                    if (ast.is<OperatorCallExpr>(expression)) {
                        OperatorCallExpr& call = ast.get<OperatorCallExpr>(expression);
                        const auto report_operator_error = [&](const std::string& message) {
                            if (diagnosed_operator_calls.insert(expression_key(expression)).second) {
                                add_semantic_error(diagnostics, function.name_span, message);
                            }
                        };
                        for (const Argument& argument : call.arguments) {
                            if (const auto array_name = directly_addressed_array(argument.expression)) {
                                escaped_array_names.insert(*array_name);
                            }
                        }
                        ArgumentList operands;
                        if (call.receiver) {
                            const auto receiver_type = expression_type(*call.receiver);
                            if (!receiver_type || receiver_type->pointer_depth != (call.receiver_through_pointer ? 1u : 0u)) {
                                return std::nullopt;
                            }
                            operands.push_back(Argument{*call.receiver, call.receiver_access, call.receiver_access_marker});
                        }
                        operands.insert(operands.end(), call.arguments.begin(), call.arguments.end());
                        std::optional<TypeSyntax> receiver_object_type;
                        if (call.receiver) {
                            const auto receiver_type = expression_type(*call.receiver);
                            if (!receiver_type || receiver_type->pointer_depth != (call.receiver_through_pointer ? 1u : 0u)) {
                                report_operator_error("Operator receiver does not match the selected access form");
                                return std::nullopt;
                            }
                            receiver_object_type = *receiver_type;
                            if (call.receiver_through_pointer) {
                                --receiver_object_type->pointer_depth;
                                receiver_object_type->binding_constness = BindingConstness::mutable_binding;
                            }
                        }
                        struct ExplicitOperatorCandidate {
                            const FunctionDecl* function;
                            std::vector<int> ranks;
                        };
                        std::vector<ExplicitOperatorCandidate> candidates;
                        for (const FunctionDecl& candidate : ast.pool<FunctionDecl>()) {
                            if (candidate.operator_token() != call.operation || candidate.parameters.size() != operands.size() ||
                                !function_entity_is_visible(candidate, expression_source_span(expression))) {
                                continue;
                            }
                            if (candidate.owner_class) {
                                if (!call.receiver || !candidate.has_object_parameter || !receiver_object_type ||
                                    receiver_object_type->symbol != *candidate.owner_class) {
                                    continue;
                                }
                            } else if (call.receiver || candidate.has_object_parameter) {
                                continue;
                            }
                            bool viable = true;
                            std::vector<int> ranks;
                            ranks.reserve(operands.size());
                            for (usize index = 0; index < operands.size(); ++index) {
                                const TypeSyntax& target = candidate.parameters[index].type;
                                const bool object_parameter = index == 0 && candidate.has_object_parameter;
                                const bool requires_mutable = object_parameter ? candidate.object_is_mutable : requires_mutable_access(target);
                                if (requires_mutable != (operands[index].access == AccessRequest::mutable_access)) {
                                    viable = false;
                                    break;
                                }
                                const Expr::ID operand = operands[index].expression;
                                if (object_parameter) {
                                    if (!receiver_object_type || !same_type(*receiver_object_type, target)) {
                                        viable = false;
                                        break;
                                    }
                                    if (requires_mutable && ((!call.receiver_through_pointer && !is_mutable_designator(operand)) ||
                                                             is_const_object(*receiver_object_type))) {
                                        viable = false;
                                        break;
                                    }
                                    ranks.push_back(
                                        implicit_conversion_rank_at(*receiver_object_type, target, expression_source_span(expression)).value_or(0));
                                    continue;
                                }
                                if (requires_mutable) {
                                    const auto source = expression_type(operand);
                                    const bool is_designator = is_mutable_designator(operand);
                                    if (!source || !same_type(*source, target) || is_const_object(*source) || !is_designator) {
                                        viable = false;
                                        break;
                                    }
                                    ranks.push_back(0);
                                } else if (ast.is<IntegerExpr>(operand)) {
                                    const auto integer_type = core::find_integer_type(target.builtin);
                                    viable = target.pointer_depth == 0 && !target.qualifiers.is_slice() && target.array_extents.empty() &&
                                             integer_type && integer_type->can_represent(ast.get<IntegerExpr>(operand).value);
                                    if (viable) {
                                        ranks.push_back(2);
                                    }
                                } else if (ast.is<BooleanExpr>(operand)) {
                                    const auto rank =
                                        implicit_conversion_rank_at(TypeSyntax(BuiltinType::bool_type), target, expression_source_span(expression));
                                    viable = rank.has_value();
                                    if (rank) {
                                        ranks.push_back(*rank);
                                    }
                                } else if (ast.is<StringExpr>(operand)) {
                                    viable = target.pointer_depth == 1 &&
                                             (target.builtin == BuiltinType::char_type || target.builtin == BuiltinType::void_type);
                                    if (viable) {
                                        ranks.push_back(2);
                                    }
                                } else if (const auto source = expression_type(operand)) {
                                    const auto rank = implicit_conversion_rank_at(*source, target, expression_source_span(expression));
                                    // Array-to-slice lowering is deferred until the slice ABI is settled.
                                    viable = rank.has_value() && !(target.qualifiers.is_slice() && !source->qualifiers.is_slice());
                                    if (rank) {
                                        ranks.push_back(*rank);
                                    }
                                } else {
                                    viable = false;
                                }
                                if (!viable) {
                                    break;
                                }
                            }
                            if (viable) {
                                candidates.push_back(ExplicitOperatorCandidate{&candidate, std::move(ranks)});
                            }
                        }
                        const auto better = [](const ExplicitOperatorCandidate& left, const ExplicitOperatorCandidate& right) {
                            if (left.ranks.size() != right.ranks.size()) {
                                return false;
                            }
                            bool strictly_better = false;
                            for (usize index = 0; index < left.ranks.size(); ++index) {
                                if (left.ranks[index] > right.ranks[index]) {
                                    return false;
                                }
                                strictly_better = strictly_better || left.ranks[index] < right.ranks[index];
                            }
                            return strictly_better;
                        };
                        const ExplicitOperatorCandidate* selected = nullptr;
                        for (const ExplicitOperatorCandidate& candidate : candidates) {
                            bool best = true;
                            for (const ExplicitOperatorCandidate& other : candidates) {
                                if (candidate.function != other.function && !better(candidate, other)) {
                                    best = false;
                                    break;
                                }
                            }
                            if (best) {
                                if (selected) {
                                    selected = nullptr;
                                    break;
                                }
                                selected = &candidate;
                            }
                        }
                        if (!selected) {
                            report_operator_error(candidates.empty() ? "No operator overload accepts these arguments"
                                                                     : "The explicit operator call is ambiguous");
                            return std::nullopt;
                        }
                        if (selected->function->owner_class && !operator_is_accessible(*selected->function, expression)) {
                            return std::nullopt;
                        }
                        record_selected_function(expression, function_id(*selected->function));
                        return selected->function->return_type;
                    }
                    if (ast.is<MemberCallExpr>(expression)) {
                        MemberCallExpr& call = ast.get<MemberCallExpr>(expression);
                        for (const Argument& argument : call.arguments) {
                            if (const auto array_name = directly_addressed_array(argument.expression)) {
                                escaped_array_names.insert(*array_name);
                            }
                        }
                        const u64 expression_key = (static_cast<u64>(expression.kind.index()) << 32) | static_cast<u64>(expression.index.index());
                        const auto report_call_error = [&](const std::string& message) {
                            if (diagnosed_member_calls.insert(expression_key).second) {
                                add_semantic_error(diagnostics, call.span, message);
                            }
                        };
                        const auto receiver_type = expression_type(call.object);
                        if (!receiver_type) {
                            report_call_error("Could not resolve the member call receiver");
                            return std::nullopt;
                        }
                        TypeSyntax object_type = *receiver_type;
                        if (call.through_pointer) {
                            if (object_type.pointer_depth == 0) {
                                report_call_error("The '->' operator requires a pointer object");
                                return std::nullopt;
                            }
                            --object_type.pointer_depth;
                            object_type.binding_constness = BindingConstness::mutable_binding;
                        } else if (object_type.pointer_depth != 0) {
                            report_call_error("A pointer object requires the '->' operator");
                            return std::nullopt;
                        } else if (!is_mutable_designator(call.object)) {
                            report_call_error("A member call on a temporary receiver is not supported");
                            return std::nullopt;
                        }
                        if (object_type.pointer_depth != 0 || !object_type.array_extents.empty() || object_type.qualifiers.is_slice()) {
                            report_call_error("A member call receiver must designate a class object");
                            return std::nullopt;
                        }
                        const ClassDecl* class_decl = class_definition_at(object_type.symbol, call.span);
                        if (class_decl == nullptr) {
                            report_call_error("A member call requires a visible complete class definition");
                            return std::nullopt;
                        }
                        std::vector<MemberAccess> data_lookup_spaces;
                        std::optional<MemberAccess> root_method_access;
                        if (call.access) {
                            data_lookup_spaces.push_back(*call.access);
                        } else if (function.owner_class) {
                            data_lookup_spaces = {MemberAccess::private_access, MemberAccess::protected_access, MemberAccess::public_access};
                        } else {
                            data_lookup_spaces = {MemberAccess::public_access};
                        }
                        for (MemberAccess access_space : data_lookup_spaces) {
                            const bool data_member_here =
                                std::any_of(class_decl->data_members.begin(), class_decl->data_members.end(), [&](const DataMemberDecl& data) {
                                    return !data.is_static && data.access == access_space && interner.find(data.name) == interner.find(call.member);
                                });
                            if (data_member_here) {
                                report_call_error("The selected member name denotes a data member, not a function");
                                return std::nullopt;
                            }
                            const bool function_here = std::any_of(
                                class_decl->member_functions.begin(), class_decl->member_functions.end(), [&](const MemberFunctionDecl& method) {
                                    const FunctionDecl& candidate = ast.get<FunctionDecl>(method.function);
                                    return !candidate.is_constructor() && !candidate.is_destructor() && method.access == access_space &&
                                           interner.find(candidate.name) == interner.find(call.member);
                                });
                            const bool using_here =
                                std::any_of(class_decl->base_usings.begin(), class_decl->base_usings.end(), [&](const BaseUsingDecl& using_decl) {
                                    return using_decl.access == access_space && interner.find(using_decl.member) == interner.find(call.member);
                                });
                            if (function_here || using_here) {
                                root_method_access = access_space;
                                break;
                            }
                        }
                        struct Candidate {
                            const FunctionDecl* function;
                            FunctionDecl::ID declaration;
                            const MemberFunctionDecl* method;
                            MemberAccess effective_access;
                            bool accessible;
                            std::vector<usize> receiver_base_path;
                            std::optional<int> receiver_rank;
                            std::vector<int> ranks;
                            CandidateTypes types;
                        };
                        struct UnsupportedCandidate {
                            std::vector<int> ranks;
                            std::optional<int> receiver_rank;
                            bool rank_known;
                            std::string reason;
                            std::vector<ConstraintEvaluation::Cause> causes;
                        };
                        struct NamedMethod {
                            const MemberFunctionDecl* method;
                            std::vector<usize> path;
                            MemberAccess effective_access;
                            bool through_using;
                        };
                        std::vector<NamedMethod> named_methods;
                        auto collect_named_methods = [&](auto&& self, const ClassDecl& current, std::vector<usize>& path,
                                                         std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash>& active,
                                                         std::optional<MemberAccess> access_override = std::nullopt,
                                                         bool through_using = false) -> void {
                            if (!active.insert(current.symbol).second) {
                                return;
                            }
                            bool found_here = false;
                            for (const MemberFunctionDecl& method : current.member_functions) {
                                const FunctionDecl& candidate = ast.get<FunctionDecl>(method.function);
                                if (candidate.is_constructor() || candidate.is_destructor() ||
                                    interner.find(candidate.name) != interner.find(call.member)) {
                                    continue;
                                }
                                named_methods.push_back(NamedMethod{&method, path, access_override.value_or(method.access), through_using});
                                found_here = true;
                            }
                            bool has_using = false;
                            for (const BaseUsingDecl& using_decl : current.base_usings) {
                                if (interner.find(using_decl.member) != interner.find(call.member)) {
                                    continue;
                                }
                                std::vector<usize> selected_base_path;
                                std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash> path_active;
                                auto find_path = [&](auto&& find_path, const ClassDecl& node, std::vector<usize>& candidate_path) -> bool {
                                    if (!path_active.insert(node.symbol).second) {
                                        return false;
                                    }
                                    for (usize index = 0; index < node.base_classes.size(); ++index) {
                                        const BaseClassDecl& direct = node.base_classes[index];
                                        candidate_path.push_back(index);
                                        const ClassDecl* base_definition = class_definition_at(direct.type.symbol, call.span);
                                        if (direct.type.symbol == using_decl.base ||
                                            (base_definition != nullptr && find_path(find_path, *base_definition, candidate_path))) {
                                            path_active.erase(node.symbol);
                                            return true;
                                        }
                                        candidate_path.pop_back();
                                    }
                                    path_active.erase(node.symbol);
                                    return false;
                                };
                                if (!find_path(find_path, current, selected_base_path)) {
                                    continue;
                                }
                                const ClassDecl* base = class_definition_at(using_decl.base, call.span);
                                if (base == nullptr) {
                                    continue;
                                }
                                path.insert(path.end(), selected_base_path.begin(), selected_base_path.end());
                                self(self, *base, path, active, access_override.value_or(using_decl.access), true);
                                path.resize(path.size() - selected_base_path.size());
                                has_using = true;
                            }
                            if (!found_here && !has_using) {
                                for (usize index = 0; index < current.base_classes.size(); ++index) {
                                    const ClassDecl* base = class_definition_at(current.base_classes[index].type.symbol, call.span);
                                    if (base == nullptr) {
                                        continue;
                                    }
                                    path.push_back(index);
                                    self(self, *base, path, active, access_override, through_using);
                                    path.pop_back();
                                }
                            }
                            active.erase(current.symbol);
                        };
                        std::vector<usize> initial_path;
                        std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash> active_lookup;
                        collect_named_methods(collect_named_methods, *class_decl, initial_path, active_lookup);
                        if (root_method_access) {
                            std::erase_if(named_methods, [&](const NamedMethod& named) { return named.effective_access != *root_method_access; });
                        }
                        if (named_methods.empty()) {
                            report_call_error("Unknown class method: " + std::string(interner.find(call.member)));
                            return std::nullopt;
                        }

                        const bool receiver_is_mutable = is_mutable_designator(call.object) && !is_const_object(object_type);
                        bool missing_mutable_permission = false;
                        const FunctionDecl* mutating_overload = nullptr;
                        std::vector<Candidate> candidates;
                        std::vector<ConstraintEvaluation> rejected_constraints;
                        std::vector<UnsupportedCandidate> unsupported_candidates;
                        std::vector<std::string> undeduced_template_candidates;
                        for (const NamedMethod& named : named_methods) {
                            const MemberFunctionDecl* method = named.method;
                            const FunctionDecl& candidate = ast.get<FunctionDecl>(method->function);
                            bool public_path = true;
                            MemberAccess effective_access = named.effective_access;
                            std::optional<frontend::Token::Symbol> private_access_owner;
                            const ClassDecl* path_class = class_decl;
                            for (usize base_index : named.path) {
                                if (!path_class || base_index >= path_class->base_classes.size()) {
                                    public_path = false;
                                    break;
                                }
                                const BaseClassDecl& base = path_class->base_classes[base_index];
                                public_path = public_path && base.access == MemberAccess::public_access;
                                if (!named.through_using) {
                                    if (base.access == MemberAccess::private_access) {
                                        if (effective_access != MemberAccess::private_access) {
                                            effective_access = MemberAccess::private_access;
                                            private_access_owner = path_class->symbol;
                                        }
                                    } else if (base.access == MemberAccess::protected_access && effective_access != MemberAccess::private_access) {
                                        effective_access = MemberAccess::protected_access;
                                    }
                                }
                                path_class = class_definition_at(base.type.symbol, call.span);
                            }
                            if (call.access && effective_access != *call.access) {
                                continue;
                            }
                            if (!call.access && !function.owner_class && effective_access != MemberAccess::public_access && !named.through_using) {
                                continue;
                            }
                            if (!call.access && !function.owner_class && !public_path && !named.through_using) {
                                continue;
                            }
                            bool derived_context = false;
                            if (function.owner_class && candidate.owner_class) {
                                std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash> relation_path;
                                std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash> receiver_path;
                                derived_context =
                                    is_derived_from(is_derived_from, *function.owner_class, *candidate.owner_class, call.span, relation_path) &&
                                    is_derived_from(is_derived_from, object_type.symbol, *function.owner_class, call.span, receiver_path);
                            }
                            const bool direct_private_access =
                                effective_access == MemberAccess::private_access &&
                                ((named.path.empty() && candidate.owner_class && *candidate.owner_class == object_type.symbol) ||
                                 named.through_using || (private_access_owner && *private_access_owner == object_type.symbol));
                            const bool accessible =
                                (effective_access == MemberAccess::public_access && (public_path || derived_context || named.through_using)) ||
                                (effective_access == MemberAccess::protected_access && derived_context) || direct_private_access ||
                                (effective_access == MemberAccess::private_access && function.owner_class &&
                                 ((candidate.owner_class && *function.owner_class == *candidate.owner_class) ||
                                  (private_access_owner && *function.owner_class == *private_access_owner)));
                            const bool requests_mutable = call.receiver_access == AccessRequest::mutable_access;
                            const bool missing_permission = candidate.has_object_parameter && candidate.object_is_mutable && !requests_mutable &&
                                                            receiver_is_mutable && accessible;
                            if (candidate.has_object_parameter && candidate.object_is_mutable != requests_mutable) {
                                if (!missing_permission) {
                                    continue;
                                }
                            }
                            if (!candidate.has_object_parameter && requests_mutable) {
                                continue;
                            }
                            if (candidate.object_is_mutable && !receiver_is_mutable) {
                                continue;
                            }
                            const std::optional<int> receiver_rank =
                                candidate.has_object_parameter ? std::optional<int>(named.path.empty() ? 0 : 2) : std::nullopt;

                            const usize first_argument = candidate.has_object_parameter ? 1 : 0;
                            if (candidate.parameters.size() < first_argument) {
                                continue;
                            }
                            const std::span<const FunctionParameter> ordinary_parameters =
                                std::span<const FunctionParameter>(candidate.parameters).subspan(first_argument);
                            const bool omitted_arguments = call.arguments.size() < ordinary_parameters.size();
                            const bool excess_arguments = call.arguments.size() > ordinary_parameters.size();
                            if ((omitted_arguments &&
                                 !std::all_of(ordinary_parameters.begin() + static_cast<std::ptrdiff_t>(call.arguments.size()),
                                              ordinary_parameters.end(),
                                              [](const FunctionParameter& parameter) { return parameter.default_value.has_value(); })) ||
                                (excess_arguments && !candidate.is_variadic)) {
                                continue;
                            }

                            const FunctionDecl::ID candidate_id = function_id(candidate);
                            CandidateTypesResult resolved_result = candidate_types(candidate_id, ordinary_parameters, call.arguments, nullptr);
                            if (resolved_result.status == CandidateTypesResult::Status::undeduced) {
                                undeduced_template_candidates.push_back(std::move(resolved_result.reason));
                                continue;
                            }
                            if (resolved_result.status == CandidateTypesResult::Status::definite_nonmatch) {
                                continue;
                            }
                            if (resolved_result.status == CandidateTypesResult::Status::unsupported || !resolved_result.types) {
                                const std::string reason = resolved_result.reason.empty()
                                                               ? "The compiler cannot determine whether this member template is viable"
                                                               : resolved_result.reason;
                                unsupported_candidates.push_back(
                                    UnsupportedCandidate{{}, receiver_rank, false, reason, {{reason, candidate.name_span, {}}}});
                                continue;
                            }
                            CandidateTypes& resolved_types = *resolved_result.types;

                            if (candidate.is_variadic) {
                                unsupported_candidates.push_back(UnsupportedCandidate{{},
                                                                                      receiver_rank,
                                                                                      false,
                                                                                      "Variadic member-function candidate ranking is not implemented",
                                                                                      {{"variadic member function", candidate.name_span, {}}}});
                                continue;
                            }

                            std::vector<int> ranks;
                            ranks.reserve(call.arguments.size());
                            bool viable = true;
                            for (usize index = 0; index < call.arguments.size(); ++index) {
                                const Expr::ID argument = call.arguments[index].expression;
                                const TypeSyntax& target = resolved_types.parameters[index];
                                const bool requires_mutable = requires_mutable_access(target);
                                const bool marked_mutable = call.arguments[index].access == AccessRequest::mutable_access;
                                if (requires_mutable != marked_mutable) {
                                    viable = false;
                                    break;
                                }

                                if (requires_mutable) {
                                    const auto source = expression_type(argument);
                                    if (!source || !same_type(*source, target) || is_const_object(*source) || !is_mutable_designator(argument)) {
                                        viable = false;
                                        break;
                                    }
                                    ranks.push_back(0);
                                } else if (ast.is<IntegerExpr>(argument)) {
                                    const auto integer_type = core::find_integer_type(target.builtin);
                                    if (target.pointer_depth != 0 || target.qualifiers.is_slice() || !target.array_extents.empty() || !integer_type ||
                                        !integer_type->can_represent(ast.get<IntegerExpr>(argument).value)) {
                                        viable = false;
                                        break;
                                    }
                                    ranks.push_back(2);
                                } else if (ast.is<BooleanExpr>(argument)) {
                                    if (target.pointer_depth == 0 && target.builtin == BuiltinType::bool_type) {
                                        ranks.push_back(0);
                                    } else if (target.pointer_depth == 0 && core::find_integer_type(target.builtin)) {
                                        ranks.push_back(1);
                                    } else {
                                        viable = false;
                                        break;
                                    }
                                } else if (ast.is<StringExpr>(argument)) {
                                    if (target.pointer_depth != 1 ||
                                        (target.builtin != BuiltinType::char_type && target.builtin != BuiltinType::void_type)) {
                                        viable = false;
                                        break;
                                    }
                                    ranks.push_back(2);
                                } else if (const auto source = expression_type(argument)) {
                                    const auto rank = implicit_conversion_rank_at(*source, target, call.span);
                                    if (!rank) {
                                        viable = false;
                                        break;
                                    }
                                    ranks.push_back(*rank);
                                } else {
                                    viable = false;
                                    break;
                                }
                            }
                            if (!viable) {
                                continue;
                            }

                            ConstraintEvaluation constraint_result = evaluate_constraint(candidate_id, candidate, resolved_types);
                            if (constraint_result.status == ConstraintEvaluation::Status::unsatisfied) {
                                rejected_constraints.push_back(std::move(constraint_result));
                                continue;
                            }
                            if (constraint_result.status == ConstraintEvaluation::Status::unsupported) {
                                unsupported_candidates.push_back(UnsupportedCandidate{ranks, receiver_rank, true,
                                                                                      "The compiler cannot determine whether this member "
                                                                                      "candidate satisfies its constraint",
                                                                                      std::move(constraint_result.causes)});
                                continue;
                            }

                            if (missing_permission) {
                                missing_mutable_permission = true;
                                mutating_overload = &candidate;
                                continue;
                            }

                            if (omitted_arguments) {
                                const std::string reason = "Ordinary function-parameter defaults are not specified by Cinnabar and cannot be used "
                                                           "for member overload selection";
                                unsupported_candidates.push_back(
                                    UnsupportedCandidate{ranks, receiver_rank, true, reason, {{reason, candidate.name_span, {}}}});
                                continue;
                            }

                            candidates.push_back(Candidate{&candidate, candidate_id, method, effective_access, accessible, named.path, receiver_rank,
                                                           std::move(ranks), std::move(resolved_types)});
                        }

                        const auto better_by_conversion = [](const Candidate& left, const Candidate& right) {
                            if (left.ranks.size() != right.ranks.size()) {
                                return false;
                            }
                            bool strictly_better = false;
                            for (usize index = 0; index < left.ranks.size(); ++index) {
                                if (left.ranks[index] > right.ranks[index]) {
                                    return false;
                                }
                                strictly_better = strictly_better || left.ranks[index] < right.ranks[index];
                            }
                            if (left.receiver_rank.has_value() != right.receiver_rank.has_value()) {
                                return false;
                            }
                            if (left.receiver_rank && right.receiver_rank) {
                                if (*left.receiver_rank > *right.receiver_rank) {
                                    return false;
                                }
                                strictly_better = strictly_better || *left.receiver_rank < *right.receiver_rank;
                            }
                            return strictly_better;
                        };
                        const auto same_conversion_rank = [](const Candidate& left, const Candidate& right) {
                            return left.ranks == right.ranks && left.receiver_rank == right.receiver_rank;
                        };
                        const auto candidate_is_better = [&](const Candidate& left, const Candidate& right) -> std::optional<bool> {
                            if (better_by_conversion(left, right)) {
                                return true;
                            }
                            if (better_by_conversion(right, left)) {
                                return false;
                            }
                            if (!same_conversion_rank(left, right)) {
                                return false;
                            }
                            const ir::ConstraintFormula* left_formula = program.resolved_function_constraints.contains(left.declaration)
                                                                            ? &program.resolved_function_constraints.at(left.declaration)
                                                                            : nullptr;
                            const ir::ConstraintFormula* right_formula = program.resolved_function_constraints.contains(right.declaration)
                                                                             ? &program.resolved_function_constraints.at(right.declaration)
                                                                             : nullptr;
                            const auto left_implies_right = constraint_implies(left_formula, left.declaration, right_formula, right.declaration);
                            const auto right_implies_left = constraint_implies(right_formula, right.declaration, left_formula, left.declaration);
                            if (!left_implies_right || !right_implies_left) {
                                return std::nullopt;
                            }
                            if (*left_implies_right != *right_implies_left) {
                                return *left_implies_right;
                            }
                            if (*left_implies_right) {
                                return left.function->template_parameters.empty() && !right.function->template_parameters.empty();
                            }
                            return false;
                        };
                        const auto conversion_strictly_better = [](const std::vector<int>& left, std::optional<int> left_receiver,
                                                                   const std::vector<int>& right, std::optional<int> right_receiver) {
                            if (left.size() != right.size()) {
                                return false;
                            }
                            bool strictly_better = false;
                            for (usize index = 0; index < left.size(); ++index) {
                                if (left[index] > right[index]) {
                                    return false;
                                }
                                strictly_better = strictly_better || left[index] < right[index];
                            }
                            if (left_receiver.has_value() != right_receiver.has_value()) {
                                return false;
                            }
                            if (left_receiver && right_receiver) {
                                if (*left_receiver > *right_receiver) {
                                    return false;
                                }
                                strictly_better = strictly_better || *left_receiver < *right_receiver;
                            }
                            return strictly_better;
                        };
                        const Candidate* selected = nullptr;
                        bool constraint_comparison_unsupported = false;
                        for (const Candidate& candidate : candidates) {
                            bool best = true;
                            for (const Candidate& other : candidates) {
                                if (candidate.declaration == other.declaration) {
                                    continue;
                                }
                                const std::optional<bool> better = candidate_is_better(candidate, other);
                                if (!better) {
                                    constraint_comparison_unsupported = true;
                                    best = false;
                                    break;
                                }
                                if (!*better) {
                                    best = false;
                                    break;
                                }
                            }
                            if (best) {
                                if (selected) {
                                    selected = nullptr;
                                    break;
                                }
                                selected = &candidate;
                            }
                        }

                        const auto unsupported_candidate_can_affect_selection = [&](const UnsupportedCandidate& unsupported) {
                            if (!unsupported.rank_known) {
                                return true;
                            }
                            return std::none_of(candidates.begin(), candidates.end(), [&](const Candidate& viable) {
                                return conversion_strictly_better(viable.ranks, viable.receiver_rank, unsupported.ranks, unsupported.receiver_rank);
                            });
                        };
                        const bool unsupported_can_affect_selection =
                            std::any_of(unsupported_candidates.begin(), unsupported_candidates.end(), unsupported_candidate_can_affect_selection);
                        if (unsupported_can_affect_selection || constraint_comparison_unsupported) {
                            const auto first_unsupported = std::find_if(unsupported_candidates.begin(), unsupported_candidates.end(),
                                                                        unsupported_candidate_can_affect_selection);
                            core::Error error(core::ErrorCode::UnsupportedFeature, call.span,
                                              first_unsupported != unsupported_candidates.end()
                                                  ? first_unsupported->reason
                                                  : "The compiler cannot compare constraints for viable member overloads");
                            if (first_unsupported != unsupported_candidates.end()) {
                                for (const ConstraintEvaluation::Cause& cause : first_unsupported->causes) {
                                    if (!cause.detail.empty()) {
                                        error.add_note(cause.detail);
                                    }
                                    if (cause.requirement_span.length > 0) {
                                        error.add_label(cause.requirement_span, "required operation");
                                    }
                                    if (cause.predicate_span.length > 0) {
                                        error.add_label(cause.predicate_span, "constraint applied here");
                                    }
                                }
                            }
                            diagnostics.errors.push_back(std::move(error));
                            return std::nullopt;
                        }

                        if (!selected) {
                            if (candidates.empty() && missing_mutable_permission && diagnosed_member_calls.insert(expression_key).second) {
                                const core::SourceSpan receiver_span = expression_source_span(call.object);
                                core::Error error(core::ErrorCode::SemanticError, call.span, "Mutation requires explicit permission");
                                error.add_label(receiver_span, "mutable receiver required")
                                    .add_suggestion("Explicitly permit mutation with '@'.", receiver_span, "@");
                                if (mutating_overload) {
                                    error.add_label(mutating_overload->name_span, "method requires 'mut this'", core::SourceLabelStyle::explanation);
                                }
                                diagnostics.errors.push_back(std::move(error));
                            } else if (candidates.empty() && !undeduced_template_candidates.empty()) {
                                report_call_error(undeduced_template_candidates.front());
                            } else if (candidates.empty() && !rejected_constraints.empty()) {
                                core::Error error(core::ErrorCode::SemanticError, call.span, "No member overload satisfies its concept constraint");
                                for (const ConstraintEvaluation& rejection : rejected_constraints) {
                                    for (const ConstraintEvaluation::Cause& cause : rejection.causes) {
                                        if (!cause.detail.empty()) {
                                            error.add_note(cause.detail);
                                        }
                                        if (cause.requirement_span.length > 0) {
                                            error.add_label(cause.requirement_span, "required operation");
                                        }
                                        if (cause.predicate_span.length > 0) {
                                            error.add_label(cause.predicate_span, "constraint applied here");
                                        }
                                    }
                                }
                                diagnostics.errors.push_back(std::move(error));
                            } else {
                                report_call_error(candidates.empty() ? "No member overload accepts these arguments"
                                                                     : "Member overload resolution is ambiguous");
                            }
                            return std::nullopt;
                        }

                        if (!selected->accessible) {
                            report_call_error("The selected class method is not accessible here");
                        }
                        if (selected->function->is_deleted()) {
                            report_call_error("The selected class method is deleted");
                            return std::nullopt;
                        }

                        FunctionDecl::ID selected_id = selected->declaration;
                        TypeSyntax return_type = selected->types.return_type;
                        std::optional<ir::CanonicalFunctionInstanceKey> selected_target_key;
                        if (!selected->function->template_parameters.empty()) {
                                const FunctionDecl& method = *selected->function;
                                if (!method.is_definition()) {
                                    report_call_error("A member function template must have a visible definition to instantiate");
                                    return std::nullopt;
                                }
                                const FunctionEntityResolution entity_resolution = resolve_function_entity(ast, selected->declaration);
                                if (entity_resolution.state != FunctionEntityResolutionState::available || !entity_resolution.entity ||
                                    !method.owner_class) {
                                    report_call_error(entity_resolution.state == FunctionEntityResolutionState::invalid
                                                          ? "The member function template has invalid declaration-identity provenance"
                                                          : "Could not establish the declaration identity for this member function template");
                                    return std::nullopt;
                                }
                                const FunctionEntity::ID selected_entity = *entity_resolution.entity;
                                const auto owner_id = class_ids.find(*method.owner_class);
                                const ir::Class* owner = owner_id == class_ids.end() ? nullptr : program.find_class(owner_id->second);
                                const ir::Class* primary_class = owner == nullptr          ? nullptr
                                                                 : owner->primary_template ? program.find_class(*owner->primary_template)
                                                                                           : owner;
                                if (owner == nullptr || primary_class == nullptr || !primary_class->semantic_entity) {
                                    report_call_error("Could not establish the owning class identity for this member function template");
                                    return std::nullopt;
                                }

                                std::vector<CanonicalTypeKey> canonical_arguments;
                                canonical_arguments.reserve(selected->types.canonical_arguments.size());
                                for (const ir::Type::ID argument : selected->types.canonical_arguments) {
                                    const auto canonical_argument = type_identity.canonical_key(argument);
                                    if (!canonical_argument) {
                                        report_call_error("Could not establish canonical member-template argument identities");
                                        return std::nullopt;
                                    }
                                    canonical_arguments.push_back(*canonical_argument);
                                }
                                std::vector<CanonicalTypeKey> canonical_class_arguments;
                                canonical_class_arguments.reserve(owner->template_arguments.size());
                                for (const ir::Type::ID argument : owner->template_arguments) {
                                    const auto canonical_argument = type_identity.canonical_key(argument);
                                    if (!canonical_argument) {
                                        report_call_error("Could not establish canonical class-template argument identities");
                                        return std::nullopt;
                                    }
                                    canonical_class_arguments.push_back(*canonical_argument);
                                }

                                const FunctionDecl& definition =
                                    method.class_method_origin ? ast.pool<FunctionDecl>().at(method.class_method_origin->source_function.index())
                                                               : method;
                                const LookupPoint definition_lookup{definition.name_span.file, definition.name_span.offset};
                                ir::CanonicalFunctionInstanceKey canonical_instance_key;
                                canonical_instance_key.entity = selected_entity;
                                canonical_instance_key.primary_class = *primary_class->semantic_entity;
                                canonical_instance_key.class_arguments = canonical_class_arguments;
                                canonical_instance_key.template_arguments = canonical_arguments;
                                canonical_instance_key.definition_lookup = definition_lookup;
                                selected_target_key = std::move(canonical_instance_key);
                                const bool already_requested =
                                    std::any_of(instantiations.begin(), instantiations.end(), [&](const TemplateInstantiationRequest& item) {
                                        return item.class_member_template && item.entity == selected_entity &&
                                               item.primary_class == *primary_class->semantic_entity &&
                                               item.class_arguments == canonical_class_arguments && item.canonical_arguments == canonical_arguments &&
                                               item.definition_lookup == definition_lookup;
                                    });
                                if (!already_requested) {
                                    std::string link_name = method.link_name(interner);
                                    link_name += method.constraint_link_suffix;
                                    link_name += std::format("_inst_arity_{}", selected->types.canonical_arguments.size());
                                    for (const ir::Type::ID argument : selected->types.canonical_arguments) {
                                        const std::string encoding = type_identity.linkage_encoding(argument);
                                        link_name += std::format("_n{}_{}", encoding.size(), encoding);
                                    }
                                    TemplateInstantiationRequest request;
                                    request.origin = selected_id;
                                    request.source_declaration = Expr::ID{CinnabarAST::kind<FunctionDecl>(),
                                                                          Expr::Index{static_cast<u32>(selected_id.index() + 1)}, method.name_span};
                                    request.canonical_arguments = std::move(canonical_arguments);
                                    request.type_arguments = selected->types.canonical_arguments;
                                    request.primary_class = *primary_class->semantic_entity;
                                    request.class_arguments = std::move(canonical_class_arguments);
                                    request.class_type_arguments = owner->template_arguments;
                                    request.class_member_template = true;
                                    request.substitution = selected->types.substitution;
                                    request.arguments = selected->types.arguments;
                                    request.link_name = std::move(link_name);
                                    request.entity = selected_entity;
                                    request.definition_lookup = definition_lookup;
                                    request.use_span = call.span;
                                    instantiations.push_back(std::move(request));
                                }
                        }
                        const auto resolved_signature = resolve_selected_signature(selected_id, selected->types.substitution);
                        record_selected_function(expression, selected_id, selected->receiver_base_path, std::move(selected_target_key),
                                                 resolved_signature);
                        return return_type;
                    }
                    if (ast.is<SubscriptExpr>(expression)) {
                        const SubscriptExpr& subscript = ast.get<SubscriptExpr>(expression);
                        const auto object_type = expression_type(subscript.object);
                        if (!object_type) {
                            return std::nullopt;
                        }
                        if (ast.is<IntegerExpr>(subscript.index)) {
                            // Integer literals have no independent type before conversion.
                        } else if (const auto index_type = expression_type(subscript.index);
                                   !index_type || index_type->pointer_depth != 0 ||
                                   (!core::find_integer_type(index_type->builtin) && index_type->builtin != BuiltinType::bool_type &&
                                    index_type->builtin != BuiltinType::char_type)) {
                            return std::nullopt;
                        }
                        TypeSyntax result = *object_type;
                        if (result.intrinsic_type) {
                            const IntrinsicTypeDescriptor* intrinsic = find_intrinsic_type(*result.intrinsic_type);
                            if (!intrinsic || intrinsic->lowering != IntrinsicTypeLowering::sequence_descriptor ||
                                result.type_arguments.size() != 1) {
                                return std::nullopt;
                            }
                            result = result.type_arguments.front();
                            result.qualifiers.object_constness =
                                intrinsic->sequence_elements_are_const ? ObjectConstness::const_object : ObjectConstness::mutable_object;
                            return result;
                        }
                        if (result.qualifiers.is_slice()) {
                            result.qualifiers.shape = TypeShape::scalar_or_array;
                            return result;
                        }
                        if (!result.array_extents.empty()) {
                            result.array_extents.erase(result.array_extents.begin());
                            return result;
                        }
                        if (result.pointer_depth > 0) {
                            --result.pointer_depth;
                            result.binding_constness = BindingConstness::mutable_binding;
                            return result;
                        }
                        return std::nullopt;
                    }
                    if (ast.is<ConditionalExpr>(expression)) {
                        const ConditionalExpr& conditional = ast.get<ConditionalExpr>(expression);
                        const auto true_type = expression_type(conditional.when_true);
                        const auto false_type = expression_type(conditional.when_false);
                        if (true_type && false_type && same_type(*true_type, *false_type)) {
                            return true_type;
                        }
                        return std::nullopt;
                    }
                    if (ast.is<BinaryExpr>(expression)) {
                        BinaryExpr& binary = ast.get<BinaryExpr>(expression);
                        const auto operation = binary.operation;
                        const auto operand_rank = [&](Expr::ID operand, const TypeSyntax& parameter_type,
                                                      bool requires_mutable) -> std::optional<int> {
                            if (ast.is<IntegerExpr>(operand)) {
                                const auto integer_type = core::find_integer_type(parameter_type.builtin);
                                if (!requires_mutable && parameter_type.pointer_depth == 0 && integer_type &&
                                    integer_type->can_represent(ast.get<IntegerExpr>(operand).value)) {
                                    return 2;
                                }
                                return std::nullopt;
                            }
                            if (ast.is<BooleanExpr>(operand)) {
                                if (requires_mutable) {
                                    return std::nullopt;
                                }
                                return implicit_conversion_rank_at(TypeSyntax(BuiltinType::bool_type), parameter_type,
                                                                   expression_source_span(expression));
                            }
                            const auto operand_type = expression_type(operand);
                            if (!operand_type || (requires_mutable && (!is_mutable_designator(operand) || is_const_object(*operand_type)))) {
                                return std::nullopt;
                            }
                            return implicit_conversion_rank_at(*operand_type, parameter_type, expression_source_span(expression));
                        };
                        struct OperatorCandidate {
                            const FunctionDecl* function;
                            std::array<int, 2> ranks;
                        };
                        std::vector<OperatorCandidate> operator_candidates;
                        for (const FunctionDecl& candidate : ast.pool<FunctionDecl>()) {
                            if (candidate.operator_token() != operation || candidate.parameters.size() != 2 ||
                                !function_entity_is_visible(candidate, expression_source_span(expression))) {
                                continue;
                            }
                            const auto left_type = expression_type(binary.left);
                            if (candidate.owner_class &&
                                (!left_type || left_type->pointer_depth != 0 || left_type->symbol != *candidate.owner_class)) {
                                continue;
                            }
                            const bool left_mutable =
                                candidate.has_object_parameter ? candidate.object_is_mutable : requires_mutable_access(candidate.parameters[0].type);
                            const auto left_rank = operand_rank(binary.left, candidate.parameters[0].type, left_mutable);
                            const auto right_rank =
                                operand_rank(binary.right, candidate.parameters[1].type, requires_mutable_access(candidate.parameters[1].type));
                            if (left_rank && right_rank) {
                                operator_candidates.push_back(OperatorCandidate{&candidate, {*left_rank, *right_rank}});
                            }
                        }
                        const auto better = [](const OperatorCandidate& left, const OperatorCandidate& right) {
                            bool strictly_better = false;
                            for (usize index = 0; index < left.ranks.size(); ++index) {
                                if (left.ranks[index] > right.ranks[index]) {
                                    return false;
                                }
                                strictly_better = strictly_better || left.ranks[index] < right.ranks[index];
                            }
                            return strictly_better;
                        };
                        const OperatorCandidate* selected_operator = nullptr;
                        for (const OperatorCandidate& candidate : operator_candidates) {
                            bool best = true;
                            for (const OperatorCandidate& other : operator_candidates) {
                                if (candidate.function != other.function && !better(candidate, other)) {
                                    best = false;
                                    break;
                                }
                            }
                            if (best) {
                                if (selected_operator) {
                                    selected_operator = nullptr;
                                    break;
                                }
                                selected_operator = &candidate;
                            }
                        }
                        const bool ambiguous_operator = !operator_candidates.empty() && !selected_operator;
                        if (selected_operator) {
                            if (!operator_is_accessible(*selected_operator->function, expression)) {
                                return std::nullopt;
                            }
                            record_selected_function(expression, function_id(*selected_operator->function));
                            return selected_operator->function->return_type;
                        }
                        if (ambiguous_operator) {
                            add_semantic_error(diagnostics, function.name_span, "The binary operator overload is ambiguous");
                            return std::nullopt;
                        }
                        if (operation == frontend::Token::Kind::punc_comma && !ambiguous_operator) {
                            return expression_type(binary.right);
                        }
                        const auto left_type = expression_type(binary.left);
                        const auto right_type = expression_type(binary.right);
                        if (!left_type) {
                            return std::nullopt;
                        }
                        using Kind = frontend::Token::Kind;
                        const bool equality = operation == Kind::punc_equalequal || operation == Kind::punc_exclamationequal;
                        if (operation == Kind::punc_plus && left_type && right_type && left_type->pointer_depth != 0 &&
                            left_type->reference_kind == ReferenceKind::none && left_type->array_extents.empty() &&
                            !left_type->qualifiers.is_slice() && !left_type->is_null_pointer &&
                            right_type->pointer_depth == 0 && right_type->reference_kind == ReferenceKind::none &&
                            right_type->array_extents.empty() && !right_type->qualifiers.is_slice() &&
                            core::find_integer_type(right_type->builtin)) {
                            TypeSyntax pointee = *left_type;
                            --pointee.pointer_depth;
                            const bool supported_builtin_pointee = pointee.pointer_depth != 0 ||
                                (pointee.builtin != BuiltinType::none && pointee.builtin != BuiltinType::void_type);
                            const bool supported_class_pointee = pointee.pointer_depth == 0 && classes.contains(pointee.symbol);
                            const bool complete_class_pointee = !supported_class_pointee || classes.at(pointee.symbol)->is_definition;
                            if ((supported_builtin_pointee || supported_class_pointee) && complete_class_pointee) {
                                return *left_type;
                            }
                            add_semantic_error(diagnostics, expression.span,
                                               "Pointer addition requires a pointer to a complete object type");
                            return std::nullopt;
                        }
                        const auto is_pointer_operand = [](const TypeSyntax& type) {
                            return !type.is_null_pointer && type.pointer_depth != 0 && type.reference_kind == ReferenceKind::none &&
                                   type.array_extents.empty() && !type.qualifiers.is_slice();
                        };
                        const bool same_pointer_base = right_type && is_pointer_operand(*left_type) && is_pointer_operand(*right_type) &&
                            left_type->same_base_type(*right_type) && left_type->pointer_depth == right_type->pointer_depth &&
                            left_type->reference_kind == right_type->reference_kind && left_type->array_extents == right_type->array_extents &&
                            left_type->qualifiers.is_slice() == right_type->qualifiers.is_slice() &&
                            left_type->qualifiers.object_is_const() != right_type->qualifiers.object_is_const();
                        const bool null_pointer_comparison = equality && right_type &&
                            ((left_type->is_null_pointer && right_type->is_null_pointer) ||
                             (left_type->is_null_pointer && is_pointer_operand(*right_type)) ||
                             (right_type->is_null_pointer && is_pointer_operand(*left_type)));
                        const bool qualified_pointer_comparison = equality && same_pointer_base;
                        if (right_type && !same_type(*left_type, *right_type) && !null_pointer_comparison && !qualified_pointer_comparison) {
                            return std::nullopt;
                        }
                        if (!right_type) {
                            if (!ast.is<IntegerExpr>(binary.right)) {
                                return std::nullopt;
                            }
                            const auto integer_type = core::find_integer_type(left_type->builtin);
                            if (left_type->pointer_depth != 0 || !integer_type ||
                                !integer_type->can_represent(ast.get<IntegerExpr>(binary.right).value)) {
                                return std::nullopt;
                            }
                        }
                        if (operation == frontend::Token::Kind::punc_minus &&
                            ((left_type && left_type->pointer_depth > 0) || (right_type && right_type->pointer_depth > 0))) {
                            if (left_type && right_type && left_type->pointer_depth > 0 && right_type->pointer_depth > 0 &&
                                same_type(*left_type, *right_type) && left_type->builtin != BuiltinType::void_type) {
                                return TypeSyntax{BuiltinType::ptrdiff};
                            }
                            const u64 expression_key = (static_cast<u64>(expression.kind.index()) << 32) | static_cast<u64>(expression.index.index());
                            if (diagnosed_pointer_differences.insert(expression_key).second) {
                                add_semantic_error(diagnostics, function.name_span,
                                                   "Pointer subtraction requires matching pointers to an object type");
                            }
                            return std::nullopt;
                        }
                        const auto is_class = [&](const std::optional<TypeSyntax>& type) {
                            return type && type->pointer_depth == 0 && classes.contains(type->symbol);
                        };
                        if (ambiguous_operator || is_class(left_type) || is_class(right_type)) {
                            return std::nullopt;
                        }
                        if (operation == Kind::punc_equalequal || operation == Kind::punc_exclamationequal || operation == Kind::punc_lchevron ||
                            operation == Kind::punc_rchevron || operation == Kind::punc_lchevron_equal || operation == Kind::punc_rchevron_equal ||
                            operation == Kind::punc_ampersandampersand || operation == Kind::punc_pipepipe) {
                            return TypeSyntax{BuiltinType::bool_type};
                        }
                        return left_type;
                    }
                    if (ast.is<UnaryExpr>(expression)) {
                        UnaryExpr& unary = ast.get<UnaryExpr>(expression);
                        if (unary.operation == frontend::Token::Kind::punc_dollar) {
                            const auto operand_type = expression_type(unary.operand);
                            if (ast.is<MemberExpr>(unary.operand)) {
                                std::vector<Expr::ID> member_path;
                                Expr::ID root_identity = unary.operand;
                                bool supported_path = true;
                                while (ast.is<MemberExpr>(root_identity)) {
                                    const MemberExpr& access = ast.get<MemberExpr>(root_identity);
                                    member_path.push_back(root_identity);
                                    if (access.through_pointer) {
                                        supported_path = false;
                                        break;
                                    }
                                    root_identity = access.object;
                                }
                                if (!supported_path || !ast.is<NameExpr>(root_identity)) {
                                    add_semantic_error(diagnostics, expression.span,
                                                       "Member relocation requires by-value field accesses rooted in a local identity");
                                    return std::nullopt;
                                }
                                std::reverse(member_path.begin(), member_path.end());
                                const NameExpr& root = ast.get<NameExpr>(root_identity);
                                const std::string root_name(interner.find(root.name));
                                const auto local = locals.find(root_name);
                                const auto root_type = expression_type(root_identity);
                                const ClassDecl* root_class = root_type ? class_definition_at(root_type->symbol, root.span) : nullptr;
                                if (local == locals.end() || !root_type || root_type->pointer_depth != 0 || !root_type->array_extents.empty() ||
                                    root_type->qualifiers.is_slice() || root_class == nullptr || is_const_object(*root_type) ||
                                    abandoned_locals.contains(root_name) || relocated_locals.contains(root_name)) {
                                    add_semantic_error(diagnostics, root.span, "Member relocation requires a live, mutable local class object");
                                    return std::nullopt;
                                }
                                for (usize index = 0; index + 1 < member_path.size(); ++index) {
                                    const auto intermediate_type = expression_type(member_path[index]);
                                    const auto intermediate_class =
                                        intermediate_type
                                            ? class_definition_at(intermediate_type->symbol, ast.get<MemberExpr>(member_path[index]).span)
                                            : nullptr;
                                    if (!intermediate_type || intermediate_type->pointer_depth != 0 || !intermediate_type->array_extents.empty() ||
                                        intermediate_type->qualifiers.is_slice() || intermediate_class == nullptr ||
                                        is_const_object(*intermediate_type)) {
                                        add_semantic_error(diagnostics, ast.get<MemberExpr>(member_path[index]).span,
                                                           "Every intermediate member in a relocation path must be a live, mutable "
                                                           "class object");
                                        return std::nullopt;
                                    }
                                }
                                if (!operand_type || operand_type->is_void() ||
                                    operand_type->pointer_depth == 0 &&
                                        (operand_type->builtin == BuiltinType::none || operand_type->builtin == BuiltinType::void_type) ||
                                    !operand_type->array_extents.empty() || operand_type->qualifiers.is_slice() || operand_type->intrinsic_type ||
                                    is_const_object(*operand_type)) {
                                    add_semantic_error(diagnostics, expression.span,
                                                       "Member relocation currently supports mutable scalar and pointer fields");
                                    return std::nullopt;
                                }
                                return operand_type;
                            }
                            if (operand_type && !operand_type->array_extents.empty()) {
                                return operand_type;
                            }
                            return std::nullopt;
                        }
                        if (unary.operation == frontend::Token::Kind::punc_ampersand) {
                            if (const auto array_name = directly_addressed_array(expression)) {
                                escaped_array_names.insert(*array_name);
                            }
                        }
                        struct UnaryOperatorCandidate {
                            const FunctionDecl* function;
                            int rank;
                        };
                        std::vector<UnaryOperatorCandidate> operator_candidates;
                        for (const FunctionDecl& candidate : ast.pool<FunctionDecl>()) {
                            if (candidate.operator_token() != unary.operation || candidate.parameters.size() != 1 ||
                                !function_entity_is_visible(candidate, expression_source_span(expression))) {
                                continue;
                            }
                            const TypeSyntax& parameter_type = candidate.parameters.front().type;
                            const bool requires_mutable =
                                candidate.has_object_parameter ? candidate.object_is_mutable : requires_mutable_access(parameter_type);
                            std::optional<int> rank;
                            if (ast.is<IntegerExpr>(unary.operand)) {
                                const auto integer_type = core::find_integer_type(parameter_type.builtin);
                                if (!requires_mutable && parameter_type.pointer_depth == 0 && integer_type &&
                                    integer_type->can_represent(ast.get<IntegerExpr>(unary.operand).value)) {
                                    rank = 2;
                                }
                            } else if (ast.is<BooleanExpr>(unary.operand)) {
                                if (!requires_mutable) {
                                    rank = implicit_conversion_rank_at(TypeSyntax(BuiltinType::bool_type), parameter_type,
                                                                       expression_source_span(expression));
                                }
                            } else if (const auto operand_type = expression_type(unary.operand)) {
                                if (!requires_mutable || (is_mutable_designator(unary.operand) && !is_const_object(*operand_type))) {
                                    rank = implicit_conversion_rank_at(*operand_type, parameter_type, expression_source_span(expression));
                                }
                            }
                            const auto operand_type = expression_type(unary.operand);
                            if (candidate.owner_class &&
                                (!operand_type || operand_type->pointer_depth != 0 || operand_type->symbol != *candidate.owner_class)) {
                                continue;
                            }
                            if (rank) {
                                operator_candidates.push_back(UnaryOperatorCandidate{&candidate, *rank});
                            }
                        }
                        const UnaryOperatorCandidate* selected_operator = nullptr;
                        for (const UnaryOperatorCandidate& candidate : operator_candidates) {
                            bool best = true;
                            for (const UnaryOperatorCandidate& other : operator_candidates) {
                                if (candidate.function != other.function && candidate.rank > other.rank) {
                                    best = false;
                                    break;
                                }
                            }
                            if (best) {
                                if (selected_operator) {
                                    selected_operator = nullptr;
                                    break;
                                }
                                selected_operator = &candidate;
                            }
                        }
                        const bool ambiguous_operator = !operator_candidates.empty() && !selected_operator;
                        if (selected_operator) {
                            if (!operator_is_accessible(*selected_operator->function, expression)) {
                                return std::nullopt;
                            }
                            record_selected_function(expression, function_id(*selected_operator->function));
                            return selected_operator->function->return_type;
                        }
                        if (ambiguous_operator) {
                            add_semantic_error(diagnostics, function.name_span, "The unary operator overload is ambiguous");
                            return std::nullopt;
                        }
                        auto operand_type = expression_type(unary.operand);
                        if (ambiguous_operator || (unary.operation != frontend::Token::Kind::punc_ampersand && operand_type &&
                                                   operand_type->pointer_depth == 0 && classes.contains(operand_type->symbol))) {
                            return std::nullopt;
                        }
                        if (unary.operation == frontend::Token::Kind::punc_exclamation) {
                            return TypeSyntax{BuiltinType::bool_type};
                        }
                        if (!operand_type) {
                            return std::nullopt;
                        }
                        if (unary.operation == frontend::Token::Kind::punc_star) {
                            if (operand_type->pointer_depth == 0) {
                                return std::nullopt;
                            }
                            --operand_type->pointer_depth;
                            operand_type->binding_constness = BindingConstness::mutable_binding;
                        } else if (unary.operation == frontend::Token::Kind::punc_ampersand) {
                            operand_type->qualifiers.object_constness = ObjectConstness::const_object;
                            operand_type->binding_constness = BindingConstness::mutable_binding;
                            ++operand_type->pointer_depth;
                        }
                        return operand_type;
                    }
                    if (ast.is<AssignmentExpr>(expression)) {
                        AssignmentExpr& assignment = ast.get<AssignmentExpr>(expression);
                        const auto target_type = expression_type(assignment.target);
                        if (!target_type || target_type->pointer_depth != 0 || !classes.contains(target_type->symbol)) {
                            return target_type;
                        }
                        struct AssignmentCandidate {
                            const FunctionDecl* function;
                            int rank;
                        };
                        std::vector<AssignmentCandidate> candidates;
                        for (const FunctionDecl& candidate : ast.pool<FunctionDecl>()) {
                            if (candidate.operator_token() != assignment.operation ||
                                !function_entity_is_visible(candidate, expression_source_span(expression)) ||
                                candidate.owner_class != target_type->symbol || !candidate.has_object_parameter || !candidate.object_is_mutable ||
                                candidate.parameters.size() != 2 || !candidate.parameters.front().type.same_base_type(*target_type)) {
                                continue;
                            }
                            const TypeSyntax& right_parameter = candidate.parameters[1].type;
                            std::optional<int> rank;
                            if (ast.is<IntegerExpr>(assignment.value)) {
                                const auto integer = core::find_integer_type(right_parameter.builtin);
                                if (integer && right_parameter.pointer_depth == 0 &&
                                    integer->can_represent(ast.get<IntegerExpr>(assignment.value).value)) {
                                    rank = 2;
                                }
                            } else if (const auto right_type = expression_type(assignment.value)) {
                                rank = implicit_conversion_rank_at(*right_type, right_parameter, expression_source_span(expression));
                            }
                            if (rank) {
                                candidates.push_back(AssignmentCandidate{&candidate, *rank});
                            }
                        }
                        bool ambiguous = false;
                        if (!candidates.empty()) {
                            const int best_rank = std::min_element(candidates.begin(), candidates.end(),
                                                                   [](const AssignmentCandidate& left, const AssignmentCandidate& right) {
                                                                       return left.rank < right.rank;
                                                                   })
                                                      ->rank;
                            std::vector<const FunctionDecl*> best;
                            for (const AssignmentCandidate& candidate : candidates) {
                                if (candidate.rank == best_rank) {
                                    best.push_back(candidate.function);
                                }
                            }
                            if (best.size() == 1 && operator_is_accessible(*best.front(), expression)) {
                                record_selected_function(expression, function_id(*best.front()));
                                return best.front()->return_type;
                            }
                            ambiguous = best.size() > 1;
                        }
                        if (ambiguous) {
                            add_semantic_error(diagnostics, function.name_span, "The assignment operator overload is ambiguous");
                            return std::nullopt;
                        }
                        return target_type;
                    }
                    if (!ast.is<MemberExpr>(expression)) {
                        return std::nullopt;
                    }

                    const MemberExpr& access = ast.get<MemberExpr>(expression);
                    auto object_type = expression_type(access.object);
                    if (!object_type) {
                        return std::nullopt;
                    }
                    if (access.through_pointer) {
                        if (object_type->pointer_depth == 0) {
                            return std::nullopt;
                        }
                        --object_type->pointer_depth;
                    } else if (object_type->pointer_depth != 0) {
                        return std::nullopt;
                    }
                    const ClassDecl* class_decl = class_definition_at(object_type->symbol, access.span);
                    if (class_decl == nullptr) {
                        if (is_nameable_without_definition(*object_type, access.span)) {
                            add_semantic_error(diagnostics, access.span, "Member lookup requires a visible complete class definition");
                        }
                        return std::nullopt;
                    }

                    struct FoundMember {
                        const DataMemberDecl* declaration;
                        frontend::Token::Symbol owner;
                        std::vector<usize> path;
                        MemberAccess effective_access;
                        bool through_using;
                        std::optional<frontend::Token::Symbol> private_owner;
                    };
                    auto find_member = [&](auto&& self, const ClassDecl& current, std::vector<usize>& path,
                                           std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash>& active,
                                           std::optional<MemberAccess> access_override = std::nullopt, bool through_using = false,
                                           bool is_root = true) -> std::vector<FoundMember> {
                        if (!active.insert(current.symbol).second) {
                            return {};
                        }
                        const std::vector<MemberAccess> spaces =
                            is_root && access.access ? std::vector<MemberAccess>{*access.access}
                            : (is_root && function.owner_class) || !is_root
                                ? std::vector<MemberAccess>{MemberAccess::private_access, MemberAccess::protected_access, MemberAccess::public_access}
                                : std::vector<MemberAccess>{MemberAccess::public_access};
                        for (MemberAccess space : spaces) {
                            for (const DataMemberDecl& member : current.data_members) {
                                const MemberAccess effective_access = access_override.value_or(member.access);
                                if (member.is_static || interner.find(member.name) != interner.find(access.member) || effective_access != space) {
                                    continue;
                                }
                                active.erase(current.symbol);
                                return {{&member, current.symbol, path, effective_access, through_using,
                                         effective_access == MemberAccess::private_access ? std::optional(current.symbol) : std::nullopt}};
                            }
                        }
                        std::vector<FoundMember> found;
                        bool has_using = false;
                        for (const BaseUsingDecl& using_decl : current.base_usings) {
                            if (using_decl.member != access.member) {
                                continue;
                            }
                            std::vector<usize> selected_base_path;
                            std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash> path_active;
                            auto find_path = [&](auto&& find_path, const ClassDecl& node, std::vector<usize>& candidate_path) -> bool {
                                if (!path_active.insert(node.symbol).second) {
                                    return false;
                                }
                                for (usize index = 0; index < node.base_classes.size(); ++index) {
                                    const BaseClassDecl& direct = node.base_classes[index];
                                    candidate_path.push_back(index);
                                    const ClassDecl* base_definition = class_definition_at(direct.type.symbol, access.span);
                                    if (direct.type.symbol == using_decl.base ||
                                        (base_definition != nullptr && find_path(find_path, *base_definition, candidate_path))) {
                                        path_active.erase(node.symbol);
                                        return true;
                                    }
                                    candidate_path.pop_back();
                                }
                                path_active.erase(node.symbol);
                                return false;
                            };
                            if (!find_path(find_path, current, selected_base_path)) {
                                continue;
                            }
                            const ClassDecl* base = class_definition_at(using_decl.base, access.span);
                            if (base == nullptr) {
                                continue;
                            }
                            path.insert(path.end(), selected_base_path.begin(), selected_base_path.end());
                            auto nested = self(self, *base, path, active, access_override.value_or(using_decl.access), true, false);
                            found.insert(found.end(), nested.begin(), nested.end());
                            path.resize(path.size() - selected_base_path.size());
                            has_using = true;
                        }
                        if (!has_using) {
                            for (usize index = 0; index < current.base_classes.size(); ++index) {
                                const ClassDecl* base = class_definition_at(current.base_classes[index].type.symbol, access.span);
                                if (base == nullptr) {
                                    continue;
                                }
                                path.push_back(index);
                                auto nested = self(self, *base, path, active, access_override, through_using, false);
                                if (!through_using) {
                                    for (FoundMember& candidate : nested) {
                                        if (current.base_classes[index].access == MemberAccess::private_access) {
                                            if (candidate.effective_access != MemberAccess::private_access) {
                                                candidate.effective_access = MemberAccess::private_access;
                                                candidate.private_owner = current.symbol;
                                            }
                                        } else if (current.base_classes[index].access == MemberAccess::protected_access &&
                                                   candidate.effective_access != MemberAccess::private_access) {
                                            candidate.effective_access = MemberAccess::protected_access;
                                        }
                                    }
                                }
                                found.insert(found.end(), nested.begin(), nested.end());
                                path.pop_back();
                            }
                        }
                        active.erase(current.symbol);
                        if (is_root && !found.empty()) {
                            if (access.access) {
                                std::erase_if(found, [&](const FoundMember& candidate) { return candidate.effective_access != *access.access; });
                            } else {
                                const std::vector<MemberAccess> visible_spaces =
                                    function.owner_class ? std::vector<MemberAccess>{MemberAccess::private_access, MemberAccess::protected_access,
                                                                                     MemberAccess::public_access}
                                                         : std::vector<MemberAccess>{MemberAccess::public_access};
                                for (MemberAccess space : visible_spaces) {
                                    const bool any = std::any_of(found.begin(), found.end(),
                                                                 [&](const FoundMember& candidate) { return candidate.effective_access == space; });
                                    if (any) {
                                        std::erase_if(found, [&](const FoundMember& candidate) { return candidate.effective_access != space; });
                                        break;
                                    }
                                }
                            }
                        }

                        return found;
                    };
                    std::vector<usize> path;
                    std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash> active;
                    auto found = find_member(find_member, *class_decl, path, active);
                    if (found.size() != 1) {
                        if (found.size() > 1) {
                            add_semantic_error(diagnostics, access.span, "Class member lookup is ambiguous across base subobjects");
                        }
                        return std::nullopt;
                    }
                    const DataMemberDecl& member = *found.front().declaration;
                    bool public_path = true;
                    MemberAccess effective_access = found.front().effective_access;
                    std::optional<frontend::Token::Symbol> private_access_owner = found.front().private_owner;
                    const ClassDecl* path_class = class_decl;
                    for (usize base_index : found.front().path) {
                        if (!path_class || base_index >= path_class->base_classes.size()) {
                            public_path = false;
                            break;
                        }
                        const BaseClassDecl& base = path_class->base_classes[base_index];
                        public_path = public_path && base.access == MemberAccess::public_access;
                        path_class = class_definition_at(base.type.symbol, access.span);
                    }
                    bool derived_context = false;
                    if (function.owner_class) {
                        std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash> relation_path;
                        std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash> receiver_path;
                        derived_context = is_derived_from(is_derived_from, *function.owner_class, found.front().owner, access.span, relation_path) &&
                                          is_derived_from(is_derived_from, object_type->symbol, *function.owner_class, access.span, receiver_path);
                    }
                    const bool accessible =
                        (effective_access == MemberAccess::public_access && (public_path || derived_context || found.front().through_using)) ||
                        (effective_access == MemberAccess::private_access && function.owner_class &&
                         (*function.owner_class == found.front().owner ||
                          (private_access_owner && *function.owner_class == *private_access_owner))) ||
                        (access.access == MemberAccess::private_access &&
                         ((found.front().path.empty() && found.front().owner == object_type->symbol) || found.front().through_using ||
                          (private_access_owner && *private_access_owner == object_type->symbol))) ||
                        (effective_access == MemberAccess::protected_access && derived_context);
                    if (!accessible) {
                        return std::nullopt;
                    }
                    TypeSyntax result = member.type;
                    result.qualifiers.object_constness = result.qualifiers.object_is_const() || object_type->qualifiers.object_is_const()
                                                             ? ObjectConstness::const_object
                                                             : ObjectConstness::mutable_object;
                    return result;
                };
                analyze_result_dispatch = [&](Expr::ID expression) -> std::optional<TypeSyntax> {
                    const ResultDispatchExpr& dispatch = ast.get<ResultDispatchExpr>(expression);
                    expression_type(dispatch.operand);
                    const auto selected = program.find_selected_function(dispatch.operand, semantic_fact_context.instance);
                    const ir::SelectedFunctionFact* selected_fact =
                        program.find_selected_function_fact(dispatch.operand, semantic_fact_context.instance);
                    if (!selected || selected_fact == nullptr || !selected_fact->resolved_signature) {
                        add_semantic_error(diagnostics, expression.span,
                                           "Compound result dispatch requires a fully resolved callable signature");
                        return std::nullopt;
                    }
                    std::vector<TypeSyntax> alternatives;
                    const auto* ordinary = std::get_if<ir::OrdinaryResultContract>(&selected_fact->resolved_signature->contract);
                    const ir::Type* result_record = ordinary == nullptr ? nullptr : program.find_type(ordinary->type);
                    if (result_record != nullptr && result_record->kind == ir::TypeKind::tagged_result) {
                        alternatives.reserve(result_record->result_alternatives.size());
                        for (const ir::Type::ID alternative_id : result_record->result_alternatives) {
                            const auto syntax = type_identity.syntax(alternative_id);
                            if (!syntax) {
                                add_semantic_error(diagnostics, expression.span,
                                                   "A result alternative has no type in this function-instance context");
                                return std::nullopt;
                            }
                            alternatives.push_back(*syntax);
                        }
                    } else {
                        add_semantic_error(diagnostics, expression.span,
                                           "Compound result dispatch requires a tagged function-result declaration");
                        return std::nullopt;
                    }
                    if (dispatch.branches.empty()) {
                        if (!dispatch.abbreviated_type) {
                            add_semantic_error(diagnostics, expression.span, "A result dispatch requires a selector or compound branches");
                            return std::nullopt;
                        }
                        const auto selected_type = resolve_instance_body_type(*dispatch.abbreviated_type);
                        if (!selected_type) {
                            add_semantic_error(diagnostics, expression.span, "The abbreviated result-dispatch type is unavailable here");
                            return std::nullopt;
                        }
                        const ir::Type::ID selected_type_id = type_identity.intern(*selected_type);
                        const auto selected_alternative = std::find_if(alternatives.begin(), alternatives.end(), [&](const TypeSyntax& type) {
                            return type_identity.intern(type) == selected_type_id;
                        });
                        if (selected_alternative == alternatives.end()) {
                            std::string message = "Abbreviated result-dispatch type " + describe_type(*selected_type) +
                                                  " does not name an operand alternative of";
                            for (const TypeSyntax& alternative : alternatives) {
                                message += " " + describe_type(alternative);
                            }
                            add_semantic_error(diagnostics, expression.span, std::move(message));
                            return std::nullopt;
                        }

                        if (function.return_alternatives.empty()) {
                            add_semantic_error(diagnostics, expression.span,
                                               "Abbreviated result dispatch requires a tagged enclosing function result");
                            return std::nullopt;
                        }
                        ir::Type enclosing_result_type;
                        enclosing_result_type.kind = ir::TypeKind::tagged_result;
                        enclosing_result_type.result_alternatives.reserve(function.return_alternatives.size() + 1);
                        enclosing_result_type.result_alternatives.push_back(type_identity.intern(function.return_type));
                        for (const TypeSyntax& alternative : function.return_alternatives) {
                            enclosing_result_type.result_alternatives.push_back(type_identity.intern(alternative));
                        }
                        const ir::Type::ID enclosing_result_id = program.intern_type(std::move(enclosing_result_type));
                        const ir::Type* enclosing_tagged = program.find_type(enclosing_result_id);
                        if (enclosing_tagged == nullptr) return std::nullopt;

                        ir::ResultDispatchFact fact;
                        fact.syntax_expression = expression;
                        fact.instance = semantic_fact_context.instance;
                        fact.form = ir::ResultDispatchFact::Form::abbreviated;
                        fact.source_result_type = ordinary->type;
                        fact.expression_result_type = type_identity.intern(*selected_type);
                        fact.selected_alternative = static_cast<usize>(selected_alternative - alternatives.begin());
                        fact.alternatives.reserve(alternatives.size());
                        for (usize index = 0; index < alternatives.size(); ++index) {
                            const ir::Type::ID payload_type = type_identity.intern(alternatives[index]);
                            if (index == fact.selected_alternative) {
                                fact.alternatives.push_back({payload_type, ir::ResultDispatchFact::Outcome::select, std::nullopt, std::nullopt});
                                continue;
                            }
                            const auto target = std::find(enclosing_tagged->result_alternatives.begin(), enclosing_tagged->result_alternatives.end(), payload_type);
                            if (target == enclosing_tagged->result_alternatives.end()) {
                                add_semantic_error(diagnostics, expression.span,
                                                   "An unselected result alternative has no exact alternative in the enclosing function result");
                                return std::nullopt;
                            }
                            fact.alternatives.push_back({payload_type, ir::ResultDispatchFact::Outcome::propagate,
                                                         static_cast<usize>(target - enclosing_tagged->result_alternatives.begin()), std::nullopt});
                        }
                        program.set_result_dispatch_fact(std::move(fact));
                        return selected_type;
                    }
                    std::optional<TypeSyntax> result_type;
                    if (dispatch.explicit_result_type) {
                        result_type = resolve_instance_body_type(*dispatch.explicit_result_type);
                        if (!result_type) {
                            add_semantic_error(diagnostics, expression.span, "The explicit result-dispatch type is unavailable here");
                            return std::nullopt;
                        }
                    }
                    std::vector<bool> covered(alternatives.size(), false);
                    std::vector<usize> branch_alternatives;
                    branch_alternatives.reserve(dispatch.branches.size());
                    for (const ResultDispatchExpr::Branch& branch : dispatch.branches) {
                        if (!branch.alternative) {
                            add_semantic_error(diagnostics, expression.span,
                                               "Default result-dispatch branches are not yet supported; list each alternative explicitly");
                            return std::nullopt;
                        }
                        const auto branch_type = resolve_instance_body_type(*branch.alternative);
                        const auto found = branch_type == std::nullopt
                                               ? alternatives.end()
                                               : std::find_if(alternatives.begin(), alternatives.end(), [&](const TypeSyntax& candidate) {
                                                     return type_identity.same_type(candidate, *branch_type);
                                                 });
                        if (found == alternatives.end()) {
                            add_semantic_error(diagnostics, expression.span, "A result-dispatch case does not name an operand alternative");
                            return std::nullopt;
                        }
                        const usize alternative_index = static_cast<usize>(found - alternatives.begin());
                        if (covered[alternative_index]) {
                            add_semantic_error(diagnostics, expression.span, "A result-dispatch alternative is handled more than once");
                            return std::nullopt;
                        }
                        covered[alternative_index] = true;
                        branch_alternatives.push_back(alternative_index);
                    }
                    if (std::find(covered.begin(), covered.end(), false) != covered.end()) {
                        add_semantic_error(diagnostics, expression.span, "Compound result dispatch must handle every result alternative");
                        return std::nullopt;
                    }

                    for (usize branch_index = 0; branch_index < dispatch.branches.size(); ++branch_index) {
                        const ResultDispatchExpr::Branch& branch = dispatch.branches[branch_index];
                        const TypeSyntax& payload_type = alternatives[branch_alternatives[branch_index]];
                        const bool void_payload = payload_type.builtin == BuiltinType::void_type && payload_type.pointer_depth == 0 &&
                                                  payload_type.reference_kind == ReferenceKind::none && payload_type.array_extents.empty();
                        const std::string binding_name = branch.binding ? std::string(interner.find(*branch.binding)) : std::string{};
                        std::optional<TypeSyntax> previous_binding;
                        if (branch.binding) {
                            if (const auto previous = locals.find(binding_name); previous != locals.end()) {
                                previous_binding = previous->second;
                            }
                            locals.insert_or_assign(binding_name, payload_type);
                        }
                        if (!ast.is<YieldStmt>(branch.statement)) {
                            const auto transfers = [&](auto&& self, Expr::ID statement) -> bool {
                                if (ast.is<ReturnStmt>(statement)) return true;
                                if (ast.is<BlockStmt>(statement)) {
                                    const auto& statements = ast.get<BlockStmt>(statement).statements;
                                    return !statements.empty() && self(self, statements.back());
                                }
                                if (ast.is<IfStmt>(statement)) {
                                    const IfStmt& conditional = ast.get<IfStmt>(statement);
                                    return conditional.else_branch && self(self, conditional.then_branch) && self(self, *conditional.else_branch);
                                }
                                return false;
                            };
                            if (!transfers(transfers, branch.statement)) {
                                add_semantic_error(diagnostics, branch.statement.span,
                                                   "A result-dispatch branch must yield a result or transfer control out of the function");
                            } else if (analyze_nested) {
                                analyze_nested(branch.statement);
                            }
                            if (branch.binding) {
                                if (previous_binding) locals.insert_or_assign(binding_name, *previous_binding);
                                else locals.erase(binding_name);
                            }
                            continue;
                        }
                        const YieldStmt& yield = ast.get<YieldStmt>(branch.statement);
                        if (void_payload) {
                            if (yield.value) {
                                add_semantic_error(diagnostics, yield.value->span, "A void result alternative cannot bind a payload");
                            } else if (!result_type) {
                                result_type = TypeSyntax(BuiltinType::void_type);
                            }
                            if (branch.binding) {
                                if (previous_binding) locals.insert_or_assign(binding_name, *previous_binding);
                                else locals.erase(binding_name);
                            }
                            continue;
                        }
                        if (!yield.value) {
                            add_semantic_error(diagnostics, branch.statement.span,
                                               "A non-void result-dispatch branch must yield a value");
                            if (branch.binding) {
                                if (previous_binding) locals.insert_or_assign(binding_name, *previous_binding);
                                else locals.erase(binding_name);
                            }
                            return std::nullopt;
                        }
                        const Expr::ID yield_expression = *yield.value;
                        if (!result_type) {
                            const auto yielded_type = expression_type(yield_expression);
                            if (!yielded_type) {
                                add_semantic_error(diagnostics, yield_expression.span,
                                                   "A context-dependent yield requires an explicit result-dispatch type");
                                if (branch.binding) {
                                    if (previous_binding) locals.insert_or_assign(binding_name, *previous_binding);
                                    else locals.erase(binding_name);
                                }
                                return std::nullopt;
                            }
                            result_type = *yielded_type;
                        } else {
                            bool convertible = false;
                            if (ast.is<IntegerExpr>(yield_expression)) {
                                const auto integer = core::find_integer_type(result_type->builtin);
                                convertible = result_type->pointer_depth == 0 && integer &&
                                              integer->can_represent(ast.get<IntegerExpr>(yield_expression).value);
                            } else if (ast.is<BooleanExpr>(yield_expression)) {
                                convertible = implicitly_convertible(TypeSyntax(BuiltinType::bool_type), *result_type);
                            } else if (const auto yielded_type = expression_type(yield_expression)) {
                                convertible = implicitly_convertible(*yielded_type, *result_type);
                            }
                            if (!convertible) {
                                add_semantic_error(diagnostics, yield_expression.span,
                                                   "A result-dispatch yield cannot initialize the dispatch result type");
                                if (branch.binding) {
                                    if (previous_binding) locals.insert_or_assign(binding_name, *previous_binding);
                                    else locals.erase(binding_name);
                                }
                                return std::nullopt;
                            }
                        }
                        expression_type(yield_expression);
                        if (branch.binding) {
                            if (previous_binding) locals.insert_or_assign(binding_name, *previous_binding);
                            else locals.erase(binding_name);
                        }
                    }
                    return result_type;
                };
                auto is_condition = [&](Expr::ID expression) {
                    if (ast.is<IntegerExpr>(expression) || ast.is<BooleanExpr>(expression) || ast.is<StringExpr>(expression)) {
                        return true;
                    }
                    const auto type = expression_type(expression);
                    return type && (type->pointer_depth != 0 || type->builtin == BuiltinType::bool_type ||
                                    core::find_integer_type(type->builtin).has_value());
                };
                const auto is_boolean_condition = [&](Expr::ID expression) {
                    if (ast.is<BooleanExpr>(expression)) {
                        return true;
                    }
                    const auto type = expression_type(expression);
                    return type && same_type(*type, TypeSyntax(BuiltinType::bool_type));
                };
                const auto member_call_has_diagnostic = [&](Expr::ID expression) {
                    if (!ast.is<MemberCallExpr>(expression)) {
                        return false;
                    }
                    return diagnosed_member_calls.contains(expression_key(expression));
                };
                const auto operator_call_has_diagnostic = [&](Expr::ID expression) {
                    if (!ast.is<OperatorCallExpr>(expression)) {
                        return false;
                    }
                    const u64 key = expression_key(expression);
                    return diagnosed_operator_calls.contains(key) || diagnosed_operator_access.contains(key);
                };
                const auto can_initialize_from = [&](Expr::ID expression, const TypeSyntax& target) -> bool {
                    if (ast.is<IntegerExpr>(expression)) {
                        const auto integer_type = core::find_integer_type(target.builtin);
                        return target.pointer_depth == 0 && target.array_extents.empty() && !target.qualifiers.is_slice() && integer_type &&
                               integer_type->can_represent(ast.get<IntegerExpr>(expression).value);
                    }
                    if (ast.is<BooleanExpr>(expression)) {
                        return implicitly_convertible(TypeSyntax(BuiltinType::bool_type), target);
                    }
                    if (ast.is<StringExpr>(expression)) {
                        return target.pointer_depth == 1 && (target.builtin == BuiltinType::char_type || target.builtin == BuiltinType::void_type);
                    }
                    if (ast.is<ConditionalExpr>(expression)) {
                        const ConditionalExpr& conditional = ast.get<ConditionalExpr>(expression);
                        if (!is_condition(conditional.condition)) {
                            return false;
                        }
                        const auto source = expression_type(expression);
                        return source && implicitly_convertible(*source, target);
                    }
                    const auto source = expression_type(expression);
                    return source && implicitly_convertible(*source, target);
                };
                const auto array_element_address = [&](Expr::ID expression) -> std::optional<ArrayElementOrigin> {
                    if (!ast.is<UnaryExpr>(expression)) {
                        return std::nullopt;
                    }
                    const UnaryExpr& address = ast.get<UnaryExpr>(expression);
                    if (address.operation != frontend::Token::Kind::punc_ampersand || !ast.is<SubscriptExpr>(address.operand)) {
                        return std::nullopt;
                    }
                    const SubscriptExpr& subscript = ast.get<SubscriptExpr>(address.operand);
                    if (!ast.is<NameExpr>(subscript.object)) {
                        return std::nullopt;
                    }
                    const auto index_value = evaluate_integer_constant(ast, subscript.index);
                    if (!index_value || *index_value < 0) {
                        return std::nullopt;
                    }
                    return ArrayElementOrigin{std::string(interner.find(ast.get<NameExpr>(subscript.object).name)), static_cast<usize>(*index_value)};
                };
                const auto is_trackable_array_element_pointer = [&](Expr::ID expression, const TypeSyntax& target) {
                    const auto origin = array_element_address(expression);
                    if (!origin || target.pointer_depth != 1 || target.qualifiers.is_slice() || !target.array_extents.empty()) {
                        return false;
                    }
                    const auto array = locals.find(origin->array_name);
                    return array != locals.end() && array->second.pointer_depth == 0 && array->second.array_extents.size() == 1 &&
                           array->second.array_extents.front() > origin->index && type_identity.same_base_type(array->second, target) &&
                           classes.contains(array->second.symbol) && (!is_const_object(array->second) || !requires_mutable_access(target)) &&
                           !abandoned_locals.contains(origin->array_name);
                };
                const auto register_array_element_pointer = [&](const VariableDecl& declaration) {
                    if (!declaration.initializer || declaration.type.pointer_depth != 1 || !declaration.type.array_extents.empty() ||
                        declaration.type.qualifiers.is_slice()) {
                        return;
                    }
                    const auto addressed_array = directly_addressed_array(*declaration.initializer);
                    if (!addressed_array) {
                        return;
                    }
                    const auto origin = array_element_address(*declaration.initializer);
                    if (!origin) {
                        escaped_array_names.insert(*addressed_array);
                        return;
                    }
                    const auto array = locals.find(*addressed_array);
                    if (array == locals.end() || array->second.pointer_depth != 0 || array->second.array_extents.size() != 1 ||
                        array->second.array_extents.front() <= origin->index || !type_identity.same_base_type(array->second, declaration.type) ||
                        array->second.pointer_depth != 0 || !classes.contains(array->second.symbol) ||
                        (is_const_object(array->second) && requires_mutable_access(declaration.type)) ||
                        abandoned_locals.contains(*addressed_array)) {
                        escaped_array_names.insert(*addressed_array);
                        return;
                    }
                    element_pointer_origins.insert_or_assign(std::string(interner.find(declaration.name)), *origin);
                };
                select_constructor = [&](VariableDecl& declaration, const ArgumentList& arguments, bool implicit_only, bool for_array_elements) {
                    const ClassDecl* class_entry = class_definition_at(declaration.type.symbol, declaration.name_span);
                    if (class_entry == nullptr) {
                        return;
                    }
                    const auto conversion_ranks = [&](Expr::ID argument, const TypeSyntax& target,
                                                      bool& requires_unsupported_element_lowering) -> std::optional<std::vector<int>> {
                        if (ast.is<InitializerListExpr>(argument)) {
                            const IntrinsicTypeDescriptor* intrinsic = target.intrinsic_type ? find_intrinsic_type(*target.intrinsic_type) : nullptr;
                            if (!intrinsic || !intrinsic->accepts_braced_argument || target.type_arguments.size() != 1) {
                                return std::nullopt;
                            }
                            const TypeSyntax& element_type = target.type_arguments.front();
                            std::vector<int> element_ranks;
                            for (const Expr::ID element : ast.get<InitializerListExpr>(argument).elements) {
                                if (ast.is<InitializerListExpr>(element)) {
                                    requires_unsupported_element_lowering = true;
                                    return std::nullopt;
                                }
                                if (ast.is<IntegerExpr>(element)) {
                                    const auto integer_type = core::find_integer_type(element_type.builtin);
                                    if (element_type.pointer_depth != 0 || !integer_type ||
                                        !integer_type->can_represent(ast.get<IntegerExpr>(element).value)) {
                                        return std::nullopt;
                                    }
                                    element_ranks.push_back(2);
                                } else if (ast.is<BooleanExpr>(element)) {
                                    if (element_type.pointer_depth == 0 && element_type.builtin == BuiltinType::bool_type) {
                                        element_ranks.push_back(0);
                                    } else if (element_type.pointer_depth == 0 && core::find_integer_type(element_type.builtin)) {
                                        element_ranks.push_back(1);
                                    } else {
                                        return std::nullopt;
                                    }
                                } else if (ast.is<StringExpr>(element)) {
                                    if (element_type.pointer_depth != 1 ||
                                        (element_type.builtin != BuiltinType::char_type && element_type.builtin != BuiltinType::void_type)) {
                                        return std::nullopt;
                                    }
                                    element_ranks.push_back(2);
                                } else if (const auto source = expression_type(element)) {
                                    const auto rank = implicit_conversion_rank_at(*source, element_type, declaration.name_span);
                                    if (!rank) {
                                        return std::nullopt;
                                    }
                                    if (source->pointer_depth == 0 && (source->qualifiers.is_slice() || !source->array_extents.empty() ||
                                                                       source->intrinsic_type || classes.contains(source->symbol))) {
                                        requires_unsupported_element_lowering = true;
                                    }
                                    element_ranks.push_back(*rank);
                                } else {
                                    return std::nullopt;
                                }
                            }
                            return element_ranks;
                        }
                        if (target.intrinsic_type) {
                            return std::nullopt;
                        }
                        if (ast.is<IntegerExpr>(argument)) {
                            const auto integer_type = core::find_integer_type(target.builtin);
                            if (target.pointer_depth != 0 || !integer_type || !integer_type->can_represent(ast.get<IntegerExpr>(argument).value)) {
                                return std::nullopt;
                            }
                            return std::vector<int>{2};
                        }
                        if (ast.is<BooleanExpr>(argument)) {
                            if (target.pointer_depth == 0 && target.builtin == BuiltinType::bool_type) {
                                return std::vector<int>{0};
                            }
                            if (target.pointer_depth == 0 && core::find_integer_type(target.builtin)) {
                                return std::vector<int>{1};
                            }
                            return std::nullopt;
                        }
                        if (ast.is<StringExpr>(argument)) {
                            if (target.pointer_depth == 1 && (target.builtin == BuiltinType::char_type || target.builtin == BuiltinType::void_type)) {
                                return std::vector<int>{2};
                            }
                            return std::nullopt;
                        }
                        if (const auto source = expression_type(argument)) {
                            if (const auto rank = implicit_conversion_rank_at(*source, target, declaration.name_span)) {
                                return std::vector<int>{*rank};
                            }
                        }
                        return std::nullopt;
                    };
                    struct ConstructorCandidate {
                        const FunctionDecl* function;
                        std::vector<std::vector<int>> ranks;
                        bool requires_unsupported_element_lowering;
                    };
                    std::vector<ConstructorCandidate> candidates;
                    std::unordered_set<FunctionDecl::ID, FunctionDecl::ID::Hash> seen_candidates;
                    for (const MemberFunctionDecl& method : class_entry->member_functions) {
                        const FunctionDecl& candidate = ast.get<FunctionDecl>(method.function);
                        if (!candidate.is_constructor() || (implicit_only && !candidate.is_implicit)) {
                            continue;
                        }
                        const usize first = candidate.has_object_parameter ? 1 : 0;
                        if (candidate.parameters.size() - first != arguments.size()) {
                            continue;
                        }
                        if (!seen_candidates.insert(function_id(candidate)).second) {
                            continue;
                        }
                        bool viable = true;
                        bool candidate_requires_unsupported_element_lowering = false;
                        std::vector<std::vector<int>> ranks;
                        ranks.reserve(arguments.size());
                        for (usize index = 0; index < arguments.size(); ++index) {
                            const TypeSyntax& target = candidate.parameters[index + first].type;
                            const bool requires_mutable = requires_mutable_access(target);
                            const bool requests_mutable = arguments[index].access == AccessRequest::mutable_access;
                            if (requires_mutable != requests_mutable) {
                                viable = false;
                                break;
                            }
                            if (requires_mutable) {
                                const Expr::ID expression = arguments[index].expression;
                                const auto source = expression_type(expression);
                                if (!source || !same_type(*source, target) || is_const_object(*source) || !is_mutable_designator(expression)) {
                                    viable = false;
                                    break;
                                }
                                ranks.push_back(std::vector<int>{0});
                                continue;
                            }
                            auto argument_ranks =
                                conversion_ranks(arguments[index].expression, target, candidate_requires_unsupported_element_lowering);
                            if (!argument_ranks) {
                                viable = false;
                                break;
                            }
                            ranks.push_back(std::move(*argument_ranks));
                        }
                        if (viable) {
                            ConstructorCandidate selected_candidate = ConstructorCandidate();
                            selected_candidate.function = &candidate;
                            selected_candidate.ranks = std::move(ranks);
                            selected_candidate.requires_unsupported_element_lowering = candidate_requires_unsupported_element_lowering;
                            candidates.push_back(std::move(selected_candidate));
                        }
                    }
                    if (candidates.empty()) {
                        if (arguments.empty()) {
                            const bool declares_zero_argument_constructor = std::any_of(
                                class_entry->member_functions.begin(), class_entry->member_functions.end(), [&](const MemberFunctionDecl& method) {
                                    const FunctionDecl& candidate = ast.get<FunctionDecl>(method.function);
                                    const usize first = candidate.has_object_parameter ? 1 : 0;
                                    return candidate.is_constructor() && candidate.parameters.size() == first;
                                });
                            if (!declares_zero_argument_constructor) {
                                declaration.selected_constructor_id.reset();
                                return;
                            }
                        }
                        add_semantic_error(diagnostics, declaration.name_span,
                                           implicit_only ? "No implicit constructor accepts these copy-initialization arguments"
                                                         : "No constructor accepts these initialization arguments");
                        return;
                    }
                    const auto better = [](const ConstructorCandidate& left, const ConstructorCandidate& right) {
                        if (left.ranks.size() != right.ranks.size()) {
                            return false;
                        }
                        bool strictly_better = false;
                        for (usize index = 0; index < left.ranks.size(); ++index) {
                            if (left.ranks[index].size() != right.ranks[index].size()) {
                                return false;
                            }
                            for (usize element = 0; element < left.ranks[index].size(); ++element) {
                                if (left.ranks[index][element] > right.ranks[index][element]) {
                                    return false;
                                }
                                strictly_better = strictly_better || left.ranks[index][element] < right.ranks[index][element];
                            }
                        }
                        return strictly_better;
                    };
                    const ConstructorCandidate* selected_candidate = nullptr;
                    for (const ConstructorCandidate& candidate : candidates) {
                        bool best = true;
                        for (const ConstructorCandidate& other : candidates) {
                            if (candidate.function != other.function && !better(candidate, other)) {
                                best = false;
                                break;
                            }
                        }
                        if (best) {
                            if (selected_candidate) {
                                selected_candidate = nullptr;
                                break;
                            }
                            selected_candidate = &candidate;
                        }
                    }
                    if (!selected_candidate) {
                        add_semantic_error(diagnostics, declaration.name_span, "Constructor overload resolution is ambiguous");
                        return;
                    }
                    if (selected_candidate->requires_unsupported_element_lowering) {
                        add_semantic_error(diagnostics, declaration.name_span,
                                           "initializer_list elements that require aggregate or class construction are not supported yet");
                        return;
                    }
                    const FunctionDecl* selected = selected_candidate->function;
                    const MemberAccess access = [&]() {
                        for (const MemberFunctionDecl& method : class_entry->member_functions) {
                            if (&ast.get<FunctionDecl>(method.function) == selected) {
                                return method.access;
                            }
                        }
                        return MemberAccess::none;
                    }();
                    bool protected_constructor_access = false;
                    if (access == MemberAccess::protected_access && function.owner_class) {
                        std::unordered_set<frontend::Token::Symbol, frontend::Token::Symbol::Hash> visited;
                        auto derives_from = [&](auto&& self, frontend::Token::Symbol derived) -> bool {
                            if (derived == declaration.type.symbol) {
                                return true;
                            }
                            if (!visited.insert(derived).second) {
                                return false;
                            }
                            const ClassDecl* derived_entry = class_definition_at(derived, declaration.name_span);
                            if (derived_entry == nullptr) {
                                return false;
                            }
                            for (const BaseClassDecl& base : derived_entry->base_classes) {
                                if (self(self, base.type.symbol)) {
                                    return true;
                                }
                            }
                            return false;
                        };
                        protected_constructor_access = derives_from(derives_from, *function.owner_class);
                    }
                    if (access != MemberAccess::public_access &&
                        (!function.owner_class || (*function.owner_class != declaration.type.symbol && !protected_constructor_access))) {
                        add_semantic_error(diagnostics, declaration.name_span, "The selected constructor is not accessible here");
                    }
                    if (for_array_elements) {
                        declaration.selected_array_element_constructor_id = function_id(*selected);
                    } else {
                        declaration.selected_constructor_id = function_id(*selected);
                    }
                };
                auto select_array_element_constructor = [&](VariableDecl& declaration, const TypeSyntax& element_type, ArgumentList arguments,
                                                            bool implicit_only) {
                    VariableDecl element = VariableDecl();
                    element.type = element_type;
                    element.type.array_extents.clear();
                    element.name_span = declaration.name_span;
                    select_constructor(element, arguments, implicit_only, true);
                    if (!element.selected_array_element_constructor_id) {
                        return;
                    }

                    const ClassDecl* class_entry = class_definition_at(element.type.symbol, declaration.name_span);
                    if (class_entry == nullptr) {
                        return;
                    }
                    for (const MemberFunctionDecl& method : class_entry->member_functions) {
                        const FunctionDecl& candidate = ast.get<FunctionDecl>(method.function);
                        if (function_id(candidate) != *element.selected_array_element_constructor_id) {
                            continue;
                        }
                        const usize first = candidate.has_object_parameter ? 1 : 0;
                        for (usize index = 0; index < arguments.size(); ++index) {
                            const auto source_type = expression_type(arguments[index].expression);
                            if (source_type && source_type->pointer_depth == 0 && classes.contains(source_type->symbol)) {
                                add_semantic_error(diagnostics, declaration.name_span,
                                                   "Class-valued constructor arguments for class array elements are not supported yet");
                                return;
                            }
                        }
                        declaration.array_element_initialization_plan.push_back(
                            ArrayElementInitializationPlan{*element.selected_array_element_constructor_id, std::move(arguments)});
                        return;
                    }
                };
                auto select_default_array_element_constructor = [&](VariableDecl& declaration) {
                    declaration.selected_array_element_constructor_id.reset();
                    if (declaration.initializer || declaration.type.pointer_depth != 0 || declaration.type.qualifiers.is_slice() ||
                        declaration.type.array_extents.empty()) {
                        return;
                    }

                    TypeSyntax element_type = declaration.type;
                    element_type.array_extents.clear();
                    if (element_type.pointer_depth == 0 && !element_type.qualifiers.is_slice() && classes.contains(element_type.symbol)) {
                        select_constructor(declaration, {}, false, true);
                    }
                };
                auto validate_array_initializer = [&](VariableDecl& declaration) {
                    std::function<void(const TypeSyntax&, Expr::ID)> validate_list;
                    std::function<void(const TypeSyntax&, Expr::ID)> validate_value;
                    validate_value = [&](const TypeSyntax& target_type, Expr::ID element) {
                        if (!target_type.array_extents.empty()) {
                            const auto source_type = expression_type(element);
                            if (!source_type || !implicitly_convertible(*source_type, target_type)) {
                                add_semantic_error(diagnostics, declaration.name_span,
                                                   "Initializer element does not match " + describe_type(target_type));
                            }
                            return;
                        }
                        bool compatible = false;
                        if (ast.is<BooleanExpr>(element)) {
                            if (target_type.builtin == BuiltinType::bool_type && target_type.pointer_depth == 0) {
                                compatible = true;
                            } else if (const auto integer_type = core::find_integer_type(target_type.builtin)) {
                                const bool value = ast.get<BooleanExpr>(element).value;
                                compatible = target_type.pointer_depth == 0 && integer_type->can_represent(value ? 1 : 0);
                            }
                        } else if (const auto value = evaluate_integer_constant(ast, element)) {
                            if (target_type.pointer_depth == 0) {
                                const auto integer_type = core::find_integer_type(target_type.builtin);
                                if (!integer_type) {
                                    add_semantic_error(diagnostics, declaration.name_span,
                                                       "Initializer element does not match " + describe_type(target_type));
                                    return;
                                }
                                if (integer_type->is_signed) {
                                    const unsigned width = integer_type->bit_width;
                                    const i64 maximum = width >= 64 ? std::numeric_limits<i64>::max() : (static_cast<i64>(1) << (width - 1)) - 1;
                                    const i64 minimum = width >= 64 ? std::numeric_limits<i64>::min() : -maximum - 1;
                                    compatible = *value >= minimum && *value <= maximum;
                                } else {
                                    compatible = *value >= 0 && integer_type->can_represent(static_cast<u64>(*value));
                                }
                            }
                        } else if (ast.is<NameExpr>(element)) {
                            const std::string source_name(interner.find(ast.get<NameExpr>(element).name));
                            const auto source = locals.find(source_name);
                            compatible = source != locals.end() && implicitly_convertible(source->second, target_type);
                        } else if (const auto source = expression_type(element)) {
                            compatible = implicitly_convertible(*source, target_type);
                        }
                        if (!compatible) {
                            add_semantic_error(diagnostics, declaration.name_span,
                                               "Initializer element does not match " + describe_type(target_type));
                        }
                    };
                    validate_list = [&](const TypeSyntax& target_type, Expr::ID initializer_id) {
                        if (!ast.is<InitializerListExpr>(initializer_id)) {
                            validate_value(target_type, initializer_id);
                            return;
                        }
                        const InitializerListExpr& initializer = ast.get<InitializerListExpr>(initializer_id);
                        if (!target_type.array_extents.empty()) {
                            if (initializer.elements.size() > target_type.array_extents.front()) {
                                add_semantic_error(diagnostics, declaration.name_span, "Too many elements in fixed-array initializer");
                                return;
                            }
                            TypeSyntax element_type = target_type;
                            element_type.array_extents.erase(element_type.array_extents.begin());
                            for (const Expr::ID element : initializer.elements) {
                                if (ast.is<InitializerListExpr>(element)) {
                                    validate_list(element_type, element);
                                } else {
                                    validate_value(element_type, element);
                                }
                            }
                            return;
                        }
                        if (classes.contains(target_type.symbol) && target_type.pointer_depth == 0) {
                            select_constructor(declaration, ordinary_arguments(std::array{initializer_id}), true, false);
                            return;
                        }
                        if (initializer.elements.empty()) {
                            return;
                        }
                        if (initializer.elements.size() != 1) {
                            add_semantic_error(diagnostics, declaration.name_span, "A scalar initializer list accepts at most one element");
                            return;
                        }
                        validate_value(target_type, initializer.elements.front());
                    };

                    if (declaration.type.pointer_depth == 0 && !declaration.type.array_extents.empty() && classes.contains(declaration.type.symbol)) {
                        usize element_count = 1;
                        for (const usize extent : declaration.type.array_extents) {
                            if (extent > std::numeric_limits<usize>::max() / element_count) {
                                add_semantic_error(diagnostics, declaration.name_span, "Class-array element count exceeds the implementation limit");
                                return;
                            }
                            element_count *= extent;
                        }
                        declaration.array_element_initialization_plan.clear();
                        if (element_count > declaration.array_element_initialization_plan.max_size()) {
                            add_semantic_error(diagnostics, declaration.name_span, "Class-array element count exceeds the implementation limit");
                            return;
                        }
                        declaration.array_element_initialization_plan.reserve(element_count);

                        std::function<void(const TypeSyntax&, std::optional<Expr::ID>)> plan_array;
                        plan_array = [&](const TypeSyntax& array_type, std::optional<Expr::ID> initializer) {
                            if (!array_type.array_extents.empty()) {
                                const InitializerListExpr* list = nullptr;
                                if (initializer) {
                                    if (!ast.is<InitializerListExpr>(*initializer)) {
                                        add_semantic_error(diagnostics, declaration.name_span,
                                                           "A nested array element requires a braced initializer");
                                        return;
                                    }
                                    list = &ast.get<InitializerListExpr>(*initializer);
                                }
                                const usize extent = array_type.array_extents.front();
                                if (list && list->elements.size() > extent) {
                                    add_semantic_error(diagnostics, declaration.name_span, "Too many elements in fixed-array initializer");
                                    return;
                                }
                                TypeSyntax element_type = array_type;
                                element_type.array_extents.erase(element_type.array_extents.begin());
                                for (usize index = 0; index < extent; ++index) {
                                    std::optional<Expr::ID> element_initializer;
                                    if (list && index < list->elements.size()) {
                                        element_initializer = list->elements[index];
                                    }
                                    plan_array(element_type, element_initializer);
                                }
                                return;
                            }

                            if (initializer) {
                                ArgumentList arguments;
                                if (ast.is<InitializerListExpr>(*initializer)) {
                                    arguments = ordinary_arguments(ast.get<InitializerListExpr>(*initializer).elements);
                                } else {
                                    arguments.push_back(Argument{*initializer});
                                }
                                select_array_element_constructor(declaration, array_type, std::move(arguments), true);
                            } else {
                                select_array_element_constructor(declaration, array_type, {}, false);
                            }
                        };
                        const usize errors_before_planning = diagnostics.errors.size();
                        plan_array(declaration.type, declaration.initializer);
                        if (declaration.array_element_initialization_plan.size() != element_count &&
                            diagnostics.errors.size() == errors_before_planning) {
                            add_semantic_error(diagnostics, declaration.name_span,
                                               "Class-array initialization did not produce a complete element plan");
                        }
                        return;
                    }

                    validate_list(declaration.type, *declaration.initializer);
                };
                auto validate_direct_initializer = [&](VariableDecl& declaration) {
                    const ArgumentList* arguments = direct_initializer_arguments(declaration);
                    if (arguments == nullptr) {
                        return;
                    }
                    const bool class_object = declaration.type.pointer_depth == 0 && classes.contains(declaration.type.symbol);
                    if (arguments->empty()) {
                        if (class_object) {
                            select_constructor(declaration, *arguments, false, false);
                        }
                        return;
                    }
                    if (arguments->size() > 1 || !declaration.type.array_extents.empty()) {
                        if (class_object && declaration.type.array_extents.empty()) {
                            select_constructor(declaration, *arguments, false, false);
                            return;
                        }
                        add_semantic_error(diagnostics, declaration.name_span, "Parenthesized initialization currently supports one scalar argument");
                        return;
                    }
                    if (class_object) {
                        select_constructor(declaration, *arguments, false, false);
                        return;
                    }

                    const Expr::ID argument = arguments->front().expression;
                    bool compatible = false;
                    if (ast.is<IntegerExpr>(argument)) {
                        const auto integer_type = core::find_integer_type(declaration.type.builtin);
                        compatible =
                            declaration.type.pointer_depth == 0 && integer_type && integer_type->can_represent(ast.get<IntegerExpr>(argument).value);
                    } else if (ast.is<BooleanExpr>(argument)) {
                        compatible = implicitly_convertible(TypeSyntax(BuiltinType::bool_type), declaration.type);
                    } else if (ast.is<StringExpr>(argument)) {
                        compatible = declaration.type.builtin == BuiltinType::char_type && declaration.type.pointer_depth == 1;
                    } else {
                        const auto source_type = expression_type(argument);
                        compatible = source_type && implicitly_convertible(*source_type, declaration.type);
                    }
                    if (!compatible) {
                        add_semantic_error(diagnostics, declaration.name_span,
                                           "Direct initializer does not match " + describe_type(declaration.type));
                    }
                };
                auto validate_implicit_class_conversion = [&](VariableDecl& declaration) {
                    if (!declaration.initializer || ast.is<InitializerListExpr>(*declaration.initializer) ||
                        ast.is<DirectInitExpr>(*declaration.initializer) || declaration.type.pointer_depth != 0 ||
                        !classes.contains(declaration.type.symbol)) {
                        return false;
                    }
                    const Expr::ID source_expression = *declaration.initializer;
                    const auto source_type = expression_type(source_expression);
                    if (!declaration.type.array_extents.empty()) {
                        if (source_type && same_type(*source_type, declaration.type)) {
                            add_semantic_error(diagnostics, declaration.name_span,
                                               "Copy initialization of class arrays is unsupported until class copy "
                                               "semantics are specified");
                            return true;
                        }
                        return false;
                    }
                    if (source_type && same_type(*source_type, declaration.type)) {
                        return false;
                    }
                    select_constructor(declaration, ordinary_arguments(std::array{source_expression}), true, false);
                    return true;
                };
                auto validate_constructor_initializers = [&]() {
                    if (!function.is_constructor() || !function.owner_class) {
                        return;
                    }
                    const ClassDecl* class_entry = class_definition_at(*function.owner_class, function.name_span);
                    if (class_entry == nullptr) {
                        return;
                    }
                    const ClassDecl& declaration = *class_entry;
                    function.member_initialization_plan.clear();
                    function.base_initialization_plan.clear();

                    for (const BaseClassDecl& base : declaration.base_classes) {
                        const auto explicit_initializer =
                            std::find_if(function.base_initializers.begin(), function.base_initializers.end(),
                                         [&](const BaseInitializer& candidate) { return candidate.type.symbol == base.type.symbol; });
                        VariableDecl target;
                        target.type = base.type;
                        target.name_span = explicit_initializer == function.base_initializers.end() ? base.span : explicit_initializer->span;
                        BaseInitializationPlan plan;
                        plan.base = base.type.symbol;
                        if (explicit_initializer != function.base_initializers.end()) {
                            select_constructor(target, explicit_initializer->arguments, false, false);
                            plan.constructor_arguments = explicit_initializer->arguments;
                        } else {
                            const ArgumentList no_arguments;
                            select_constructor(target, no_arguments, false, false);
                        }
                        plan.selected_constructor_id = target.selected_constructor_id;
                        if (plan.selected_constructor_id) {
                            function.base_initialization_plan.push_back(std::move(plan));
                        }
                    }

                    for (const DataMemberDecl& member : declaration.data_members) {
                        if (member.is_static) {
                            continue;
                        }

                        const std::string member_name(interner.find(member.name));
                        MemberAccess selected_access = member.access;
                        for (const MemberAccess candidate_access :
                             {MemberAccess::private_access, MemberAccess::protected_access, MemberAccess::public_access}) {
                            if (std::any_of(declaration.data_members.begin(), declaration.data_members.end(), [&](const DataMemberDecl& candidate) {
                                    return !candidate.is_static && candidate.access == candidate_access &&
                                           interner.find(candidate.name) == member_name;
                                })) {
                                selected_access = candidate_access;
                                break;
                            }
                        }
                        const auto initializer = std::find_if(
                            function.member_initializers.begin(), function.member_initializers.end(), [&](const MemberInitializer& candidate) {
                                return interner.find(candidate.member) == member_name &&
                                       (candidate.access ? *candidate.access == member.access : member.access == selected_access);
                            });
                        MemberInitializationPlan plan;
                        plan.member = member.name;
                        plan.access = member.access;
                        TypeSyntax element_type = member.type;
                        element_type.array_extents.clear();
                        const bool class_element =
                            element_type.pointer_depth == 0 && class_definition_at(element_type.symbol, member.span) != nullptr;

                        if (initializer != function.member_initializers.end()) {
                            plan.value = initializer->value;
                            if (!member.type.array_extents.empty()) {
                                add_semantic_error(diagnostics, initializer->span, "Array member initializers are not supported yet");
                                function.member_initialization_plan.push_back(std::move(plan));
                                continue;
                            }
                            if (class_element) {
                                if (!ast.is<CallExpr>(initializer->value)) {
                                    add_semantic_error(diagnostics, initializer->span,
                                                       "A class-valued member initializer must directly call its constructor");
                                    function.member_initialization_plan.push_back(std::move(plan));
                                    continue;
                                }
                                const CallExpr& construction = ast.get<CallExpr>(initializer->value);
                                if (construction.callee != element_type.symbol) {
                                    add_semantic_error(diagnostics, initializer->span, "Member construction must name the declared member type");
                                    function.member_initialization_plan.push_back(std::move(plan));
                                    continue;
                                }
                                VariableDecl construction_target;
                                construction_target.type = element_type;
                                construction_target.name_span = initializer->span;
                                select_constructor(construction_target, construction.arguments, false, false);
                                plan.value = initializer->value;
                                plan.selected_constructor_id = construction_target.selected_constructor_id;
                                plan.constructor_arguments = construction.arguments;
                                function.member_initialization_plan.push_back(std::move(plan));
                                continue;
                            }

                            bool compatible = false;
                            if (ast.is<IntegerExpr>(initializer->value)) {
                                const auto integer_type = core::find_integer_type(member.type.builtin);
                                compatible = member.type.pointer_depth == 0 && integer_type &&
                                             integer_type->can_represent(ast.get<IntegerExpr>(initializer->value).value);
                            } else if (ast.is<StringExpr>(initializer->value)) {
                                compatible = member.type.pointer_depth == 1 &&
                                             (member.type.builtin == BuiltinType::char_type || member.type.builtin == BuiltinType::void_type);
                            } else if (const auto source_type = expression_type(initializer->value)) {
                                compatible = implicitly_convertible(*source_type, member.type);
                            } else if (ast.is<BooleanExpr>(initializer->value)) {
                                TypeSyntax source_type(BuiltinType::bool_type);
                                compatible = implicitly_convertible(source_type, member.type);
                            }
                            if (!compatible) {
                                add_semantic_error(diagnostics, initializer->span,
                                                   "Constructor initializer does not match member type " + describe_type(member.type));
                            }
                            function.member_initialization_plan.push_back(std::move(plan));
                            continue;
                        }

                        if (class_element) {
                            const ClassDecl* member_class = class_definition_at(element_type.symbol, member.span);
                            if (member_class != nullptr) {
                                const FunctionDecl* selected_constructor = nullptr;
                                const MemberFunctionDecl* selected_method = nullptr;
                                bool ambiguous = false;
                                for (const MemberFunctionDecl& candidate_method : member_class->member_functions) {
                                    const FunctionDecl& candidate = ast.get<FunctionDecl>(candidate_method.function);
                                    if (!candidate.is_constructor() || candidate.parameters.size() != 1) {
                                        continue;
                                    }
                                    if (!selected_constructor) {
                                        selected_constructor = &candidate;
                                        selected_method = &candidate_method;
                                    } else if (function_id(candidate) != function_id(*selected_constructor)) {
                                        ambiguous = true;
                                    }
                                }

                                if (!selected_constructor || ambiguous) {
                                    add_semantic_error(diagnostics, member.span,
                                                       !selected_constructor ? "Class-valued member has no default constructor"
                                                                             : "Class-valued member has ambiguous default construction");
                                } else {
                                    plan.selected_constructor_id = function_id(*selected_constructor);
                                    if (selected_method->access != MemberAccess::public_access && function.owner_class != element_type.symbol) {
                                        add_semantic_error(diagnostics, member.span,
                                                           "The selected member default constructor is not accessible here");
                                    }
                                }
                            }
                        }

                        function.member_initialization_plan.push_back(std::move(plan));
                    }
                };
                validate_constructor_initializers();
                std::function<bool(Expr::ID)> always_returns;
                always_returns = [&](Expr::ID statement_id) {
                    if (ast.is<ReturnStmt>(statement_id)) {
                        return true;
                    }
                    if (ast.is<BlockStmt>(statement_id)) {
                        for (const Expr::ID nested : ast.get<BlockStmt>(statement_id).statements) {
                            if (always_returns(nested)) {
                                return true;
                            }
                        }
                        return false;
                    }
                    if (ast.is<IfStmt>(statement_id)) {
                        const IfStmt& conditional = ast.get<IfStmt>(statement_id);
                        return conditional.else_branch.has_value() && always_returns(conditional.then_branch) &&
                               always_returns(*conditional.else_branch);
                    }
                    if (ast.is<SwitchStmt>(statement_id)) {
                        const SwitchStmt& switch_statement = ast.get<SwitchStmt>(statement_id);
                        bool has_default = false;
                        for (const SwitchStmt::Clause& clause : switch_statement.clauses) {
                            has_default = has_default || !clause.value.has_value();
                            if (clause.statements.empty() || !ast.is<ReturnStmt>(clause.statements.back())) {
                                return false;
                            }
                        }
                        return has_default;
                    }
                    return false;
                };
                usize loop_depth = 0;
                usize switch_depth = 0;
                usize control_flow_depth = 0;
                const auto is_class_array = [&](const TypeSyntax& type) {
                    return type.pointer_depth == 0 && !type.array_extents.empty() && classes.contains(type.symbol);
                };
                const auto analyze_array_return = [&](Expr::ID value) {
                    if (!is_class_array(function.return_type)) {
                        return;
                    }

                    if (ast.is<NameExpr>(value)) {
                        add_semantic_error(diagnostics, ast.get<NameExpr>(value).span,
                                           "Copy-returning class arrays are not supported yet; relocate the array with '$'");
                        return;
                    }
                    if (!ast.is<UnaryExpr>(value)) {
                        return;
                    }

                    const UnaryExpr& relocation = ast.get<UnaryExpr>(value);
                    if (relocation.operation != frontend::Token::Kind::punc_dollar || !ast.is<NameExpr>(relocation.operand)) {
                        return;
                    }

                    const NameExpr& name_expression = ast.get<NameExpr>(relocation.operand);
                    const std::string name(interner.find(name_expression.name));
                    const auto local = locals.find(name);
                    if (local == locals.end() || local->second.pointer_depth != 0 || local->second.array_extents.empty() ||
                        !same_type(local->second, function.return_type)) {
                        add_semantic_error(diagnostics, name_expression.span,
                                           "Class-array relocation return requires a local array of the declared return type");
                        return;
                    }
                    if (abandoned_locals.contains(name) || relocated_locals.contains(name)) {
                        add_semantic_error(diagnostics, name_expression.span, "Cannot return an abandoned or relocated array");
                        return;
                    }
                };
                analyze_nested = [&](Expr::ID statement_id) {
                    if (ast.is<VariableDeclGroup>(statement_id)) {
                        for (const Expr::ID declaration : ast.get<VariableDeclGroup>(statement_id).declarations) {
                            analyze_nested(declaration);
                        }
                        return;
                    }
                    if (ast.is<BlockStmt>(statement_id)) {
                        const auto saved_locals = locals;
                        bool terminated = false;
                        for (const Expr::ID nested : ast.get<BlockStmt>(statement_id).statements) {
                            if (terminated) {
                                add_semantic_error(diagnostics, function.name_span, "A statement cannot follow return");
                                break;
                            }
                            analyze_nested(nested);
                            terminated = always_returns(nested);
                        }
                        for (const auto& [array_name, state] : abandoned_array_states) {
                            if (locals.contains(array_name) && !saved_locals.contains(array_name)) {
                                require_array_elements_destroyed(array_name, state);
                            }
                        }
                        locals = saved_locals;
                        for (auto iterator = abandoned_array_states.begin(); iterator != abandoned_array_states.end();) {
                            if (!locals.contains(iterator->first)) {
                                abandoned_locals.erase(iterator->first);
                                iterator = abandoned_array_states.erase(iterator);
                            } else {
                                ++iterator;
                            }
                        }
                        for (auto iterator = abandoned_locals.begin(); iterator != abandoned_locals.end();) {
                            if (!locals.contains(*iterator)) {
                                iterator = abandoned_locals.erase(iterator);
                            } else {
                                ++iterator;
                            }
                        }
                        for (auto iterator = relocatable_locals.begin(); iterator != relocatable_locals.end();) {
                            if (!locals.contains(*iterator)) {
                                iterator = relocatable_locals.erase(iterator);
                            } else {
                                ++iterator;
                            }
                        }
                        for (auto iterator = relocated_locals.begin(); iterator != relocated_locals.end();) {
                            if (!locals.contains(*iterator)) {
                                iterator = relocated_locals.erase(iterator);
                            } else {
                                ++iterator;
                            }
                        }
                        for (auto iterator = diagnosed_relocated_uses.begin(); iterator != diagnosed_relocated_uses.end();) {
                            if (!locals.contains(*iterator)) {
                                iterator = diagnosed_relocated_uses.erase(iterator);
                            } else {
                                ++iterator;
                            }
                        }
                        for (auto iterator = element_pointer_origins.begin(); iterator != element_pointer_origins.end();) {
                            if (!locals.contains(iterator->first) || !locals.contains(iterator->second.array_name)) {
                                iterator = element_pointer_origins.erase(iterator);
                            } else {
                                ++iterator;
                            }
                        }
                        for (auto iterator = escaped_array_names.begin(); iterator != escaped_array_names.end();) {
                            if (!locals.contains(*iterator)) {
                                iterator = escaped_array_names.erase(iterator);
                            } else {
                                ++iterator;
                            }
                        }
                        for (auto iterator = diagnosed_unmanaged_arrays.begin(); iterator != diagnosed_unmanaged_arrays.end();) {
                            if (!locals.contains(*iterator)) {
                                iterator = diagnosed_unmanaged_arrays.erase(iterator);
                            } else {
                                ++iterator;
                            }
                        }
                        for (auto iterator = diagnosed_abandoned_uses.begin(); iterator != diagnosed_abandoned_uses.end();) {
                            if (!locals.contains(*iterator)) {
                                iterator = diagnosed_abandoned_uses.erase(iterator);
                            } else {
                                ++iterator;
                            }
                        }
                        for (auto iterator = diagnosed_element_pointer_escapes.begin(); iterator != diagnosed_element_pointer_escapes.end();) {
                            if (!locals.contains(*iterator)) {
                                iterator = diagnosed_element_pointer_escapes.erase(iterator);
                            } else {
                                ++iterator;
                            }
                        }
                        return;
                    }
                    if (ast.is<IfStmt>(statement_id)) {
                        const IfStmt& conditional = ast.get<IfStmt>(statement_id);
                        if (!is_boolean_condition(conditional.condition)) {
                            add_semantic_error(diagnostics, conditional.condition.span, "An if condition must be implicitly convertible to bool");
                        }
                        const auto saved_locals = locals;
                        ++control_flow_depth;
                        analyze_nested(conditional.then_branch);
                        locals = saved_locals;
                        if (conditional.else_branch) {
                            analyze_nested(*conditional.else_branch);
                            locals = saved_locals;
                        }
                        --control_flow_depth;
                        return;
                    }
                    if (ast.is<WhileStmt>(statement_id)) {
                        const WhileStmt& loop = ast.get<WhileStmt>(statement_id);
                        if (!is_boolean_condition(loop.condition)) {
                            add_semantic_error(diagnostics, loop.condition.span, "A while condition must be implicitly convertible to bool");
                        }
                        const auto saved_locals = locals;
                        ++control_flow_depth;
                        ++loop_depth;
                        analyze_nested(loop.body);
                        --loop_depth;
                        --control_flow_depth;
                        locals = saved_locals;
                        return;
                    }
                    if (ast.is<DoWhileStmt>(statement_id)) {
                        const DoWhileStmt& loop = ast.get<DoWhileStmt>(statement_id);
                        if (!is_boolean_condition(loop.condition)) {
                            add_semantic_error(diagnostics, loop.condition.span, "A do-while condition must be implicitly convertible to bool");
                        }
                        const auto saved_locals = locals;
                        ++control_flow_depth;
                        ++loop_depth;
                        analyze_nested(loop.body);
                        --loop_depth;
                        --control_flow_depth;
                        locals = saved_locals;
                        return;
                    }
                    if (ast.is<ForStmt>(statement_id)) {
                        const ForStmt& loop = ast.get<ForStmt>(statement_id);
                        const auto saved_locals = locals;
                        ++control_flow_depth;
                        if (loop.initializer) {
                            analyze_nested(*loop.initializer);
                        }
                        if (loop.condition && !is_boolean_condition(*loop.condition)) {
                            add_semantic_error(diagnostics, loop.condition->span, "A for condition must be implicitly convertible to bool");
                        }
                        ++loop_depth;
                        analyze_nested(loop.body);
                        --loop_depth;
                        if (loop.iteration) {
                            analyze_nested(*loop.iteration);
                        }
                        --control_flow_depth;
                        locals = saved_locals;
                        return;
                    }
                    if (ast.is<JumpStmt>(statement_id)) {
                        const JumpStmt& jump = ast.get<JumpStmt>(statement_id);
                        if ((jump.is_continue && loop_depth == 0) || (!jump.is_continue && loop_depth == 0 && switch_depth == 0)) {
                            add_semantic_error(diagnostics, function.name_span,
                                               jump.is_continue ? "continue is only valid inside a loop"
                                                                : "break is only valid inside a loop or switch");
                        }
                        return;
                    }
                    if (ast.is<SwitchStmt>(statement_id)) {
                        const SwitchStmt& selection = ast.get<SwitchStmt>(statement_id);
                        const auto condition_type = expression_type(selection.condition);
                        if (!ast.is<IntegerExpr>(selection.condition) && (!condition_type || (condition_type->builtin != BuiltinType::bool_type &&
                                                                                              !core::find_integer_type(condition_type->builtin)))) {
                            add_semantic_error(diagnostics, function.name_span, "A switch condition must have an integer or enumeration type");
                        }
                        std::unordered_set<u64> case_values;
                        bool has_default = false;
                        const auto saved_locals = locals;
                        ++control_flow_depth;
                        ++switch_depth;
                        for (const SwitchStmt::Clause& clause : selection.clauses) {
                            if (!clause.value) {
                                if (has_default) {
                                    add_semantic_error(diagnostics, function.name_span, "A switch may contain at most one default label");
                                }
                                has_default = true;
                            } else {
                                const auto value = evaluate_integer_constant(ast, *clause.value);
                                const auto converted = value && condition_type
                                                           ? convert_case_constant(*value, *condition_type)
                                                           : (value ? std::optional<u64>(static_cast<u64>(*value)) : std::nullopt);
                                if (!converted) {
                                    add_semantic_error(diagnostics, function.name_span,
                                                       "A case label must be an integer constant expression representable "
                                                       "in the switch type");
                                } else if (!case_values.insert(*converted).second) {
                                    add_semantic_error(diagnostics, function.name_span, "Duplicate case value in switch");
                                }
                            }
                            for (const Expr::ID nested : clause.statements) {
                                analyze_nested(nested);
                            }
                        }
                        --switch_depth;
                        --control_flow_depth;
                        locals = saved_locals;
                        return;
                    }
                    if (ast.is<DiscardStmt>(statement_id)) {
                        DiscardStmt& discard = ast.get<DiscardStmt>(statement_id);
                        const Expr::ID value = discard.value;
                        const bool is_relocation =
                            ast.is<UnaryExpr>(value) && ast.get<UnaryExpr>(value).operation == frontend::Token::Kind::punc_dollar;
                        const bool is_member_relocation = is_relocation && ast.is<MemberExpr>(ast.get<UnaryExpr>(value).operand);
                        if (!is_relocation || is_member_relocation) {
                            expression_type(value);
                        }
                        if (is_relocation) {
                            const UnaryExpr& relocation = ast.get<UnaryExpr>(value);
                            if (is_member_relocation) {
                                return;
                            }
                            const auto relocated_type = expression_type(relocation.operand);
                            const bool trivially_destructible_scalar = relocated_type.has_value() &&
                                relocated_type->builtin != BuiltinType::none && relocated_type->pointer_depth == 0 &&
                                relocated_type->reference_kind == ReferenceKind::none && relocated_type->array_extents.empty() &&
                                !relocated_type->qualifiers.is_slice() && !relocated_type->intrinsic_type &&
                                core::is_zero_constructible_scalar(relocated_type->builtin);
                            if (trivially_destructible_scalar) {
                                Expr::ID direct_object = relocation.operand;
                                while (ast.is<UnaryExpr>(direct_object) &&
                                       ast.get<UnaryExpr>(direct_object).operation == frontend::Token::Kind::punc_dollar) {
                                    direct_object = ast.get<UnaryExpr>(direct_object).operand;
                                }
                                if (ast.is<NameExpr>(direct_object)) {
                                    const NameExpr& name_expression = ast.get<NameExpr>(direct_object);
                                    const std::string name(interner.find(name_expression.name));
                                    if (locals.contains(name)) {
                                        if (control_flow_depth != 0) {
                                            add_semantic_error(diagnostics, name_expression.span,
                                                               "Relocation of a local object inside conditional or repeated control "
                                                               "flow is not supported yet");
                                            return;
                                        }
                                        if (abandoned_locals.contains(name) || relocated_locals.contains(name)) {
                                            add_semantic_error(diagnostics, name_expression.span,
                                                               "Object '" + name + "' no longer has live cleanup responsibility");
                                            return;
                                        }
                                        relocated_locals.insert(name);
                                    }
                                }
                                return;
                            }
                            Expr::ID base = relocation.operand;
                            while (ast.is<UnaryExpr>(base) && ast.get<UnaryExpr>(base).operation == frontend::Token::Kind::punc_dollar) {
                                base = ast.get<UnaryExpr>(base).operand;
                            }
                            if (ast.is<NameExpr>(base)) {
                                const NameExpr& name_expression = ast.get<NameExpr>(base);
                                const std::string name(interner.find(name_expression.name));
                                const auto local = locals.find(name);
                                if (control_flow_depth != 0) {
                                    add_semantic_error(diagnostics, name_expression.span,
                                                       "Relocation of a local object inside conditional or repeated control "
                                                       "flow is not supported yet");
                                    return;
                                }
                                if (local == locals.end() || !relocatable_locals.contains(name) || local->second.pointer_depth != 0 ||
                                    !local->second.array_extents.empty() || !classes.contains(local->second.symbol)) {
                                    add_semantic_error(diagnostics, name_expression.span, "Discard relocation requires a live local class object");
                                    return;
                                }
                                if (abandoned_locals.contains(name) || relocated_locals.contains(name)) {
                                    add_semantic_error(diagnostics, name_expression.span,
                                                       "Object '" + name + "' no longer has live cleanup responsibility");
                                    return;
                                }
                                relocated_locals.insert(name);
                                return;
                            }
                            const bool is_pointer_dereference =
                                ast.is<UnaryExpr>(relocation.operand) &&
                                ast.get<UnaryExpr>(relocation.operand).operation == frontend::Token::Kind::punc_star &&
                                ast.is<NameExpr>(ast.get<UnaryExpr>(relocation.operand).operand);
                            if (!is_pointer_dereference) {
                                add_semantic_error(diagnostics, function.name_span,
                                                   "This compiler slice only supports discarding a relocated array element "
                                                   "through a tracked pointer");
                                return;
                            }
                            if (control_flow_depth != 0) {
                                add_semantic_error(diagnostics, function.name_span,
                                                   "Element destruction through relocation inside conditional or repeated "
                                                   "control flow is not supported yet");
                                return;
                            }
                            const NameExpr& pointer_name = ast.get<NameExpr>(ast.get<UnaryExpr>(relocation.operand).operand);
                            const std::string pointer(interner.find(pointer_name.name));
                            const auto origin = element_pointer_origins.find(pointer);
                            if (origin == element_pointer_origins.end()) {
                                add_semantic_error(diagnostics, pointer_name.span, "This pointer is not a tracked address of a class-array element");
                                return;
                            }
                            const auto array_state = abandoned_array_states.find(origin->second.array_name);
                            if (array_state == abandoned_array_states.end()) {
                                add_semantic_error(diagnostics, pointer_name.span,
                                                   "The containing array must be abandoned before destroying one of its elements");
                                return;
                            }
                            if (!array_state->second.destroyed_elements.insert(origin->second.index).second) {
                                add_semantic_error(diagnostics, pointer_name.span, "This array element has already been destroyed");
                                return;
                            }
                        } else if (ast.is<CallExpr>(value)) {
                            expression_type(value);
                        } else if (ast.is<OperatorCallExpr>(value)) {
                            if (!expression_type(value)) {
                                add_semantic_error(diagnostics, function.name_span, "No unique operator overload matches this explicit call");
                            }
                        } else if (ast.is<MemberCallExpr>(value)) {
                            expression_type(value);
                        } else if (ast.is<NameExpr>(value)) {
                            const std::string name(interner.find(ast.get<NameExpr>(value).name));
                            if (const auto origin = element_pointer_origins.find(name); origin != element_pointer_origins.end()) {
                                escaped_array_names.insert(origin->second.array_name);
                            }
                            if (abandoned_locals.contains(name)) {
                                if (diagnosed_abandoned_uses.insert(name).second) {
                                    add_semantic_error(diagnostics, ast.get<NameExpr>(value).span, "Use of abandoned object '" + name + "'");
                                }
                            } else if (relocated_locals.contains(name)) {
                                report_relocated_use(name, ast.get<NameExpr>(value).span);
                            } else if (!locals.contains(name) && diagnosed_unknown_names.insert(expression_key(value)).second) {
                                add_semantic_error(diagnostics, ast.get<NameExpr>(value).span, std::format("Unknown local variable: {}", name));
                            }
                        }
                        return;
                    }
                    if (ast.is<AbandonStmt>(statement_id)) {
                        const AbandonStmt& abandon = ast.get<AbandonStmt>(statement_id);
                        if (control_flow_depth != 0) {
                            add_semantic_error(diagnostics, function.name_span,
                                               "Abandonment inside conditional or repeated control flow is not supported yet");
                            return;
                        }
                        if (!ast.is<UnaryExpr>(abandon.value) || ast.get<UnaryExpr>(abandon.value).operation != frontend::Token::Kind::punc_dollar ||
                            !ast.is<NameExpr>(ast.get<UnaryExpr>(abandon.value).operand)) {
                            add_semantic_error(diagnostics, function.name_span,
                                               "Abandonment currently requires '$' applied directly to a local object name");
                            return;
                        }
                        const NameExpr& name_expression = ast.get<NameExpr>(ast.get<UnaryExpr>(abandon.value).operand);
                        const std::string name(interner.find(name_expression.name));
                        const auto local = locals.find(name);
                        if (local == locals.end() || local->second.pointer_depth != 0) {
                            add_semantic_error(diagnostics, name_expression.span, "Abandonment requires a live local object, not a pointer");
                            return;
                        }
                        if (abandoned_locals.contains(name)) {
                            add_semantic_error(diagnostics, name_expression.span, "Object '" + name + "' has already been abandoned");
                            return;
                        }
                        const ClassDecl* object_class = class_definition_at(local->second.symbol, name_expression.span);
                        if (object_class != nullptr && local->second.array_extents.empty()) {
                            const bool has_class_subobject =
                                std::any_of(object_class->data_members.begin(), object_class->data_members.end(), [&](const DataMemberDecl& member) {
                                    return member.type.pointer_depth == 0 && class_definition_at(member.type.symbol, name_expression.span) != nullptr;
                                });
                            if (has_class_subobject) {
                                add_semantic_error(diagnostics, name_expression.span,
                                                   "Abandoning a class object with class-valued subobjects is not supported yet");
                                return;
                            }
                        }
                        if (!local->second.array_extents.empty() && object_class != nullptr) {
                            if (local->second.array_extents.size() != 1) {
                                add_semantic_error(diagnostics, name_expression.span, "Abandoning class arrays currently requires one dimension");
                                return;
                            }
                            if (escaped_array_names.contains(name)) {
                                add_semantic_error(diagnostics, name_expression.span,
                                                   "Cannot abandon an array whose element pointer has escaped tracking");
                                return;
                            }
                            abandoned_array_states.emplace(name, AbandonedArrayState{local->second.array_extents.front(), {}});
                        }
                        abandoned_locals.insert(name);
                        return;
                    }
                    if (ast.is<VariableDecl>(statement_id)) {
                        std::optional<VariableDecl> instance_declaration_view;
                        VariableDecl* declaration_pointer = &ast.get<VariableDecl>(statement_id);
                        if (is_active_instance) {
                            instance_declaration_view = *declaration_pointer;
                            declaration_pointer = &*instance_declaration_view;
                            if (!declaration_pointer->is_inferred) {
                                const auto resolved_type = resolve_instance_body_type(declaration_pointer->type);
                                if (!resolved_type) {
                                    add_semantic_error(diagnostics, declaration_pointer->name_span,
                                                       "Could not substitute a local variable type in this function instance");
                                    return;
                                }
                                declaration_pointer->type = *resolved_type;
                            }
                        }
                        VariableDecl& declaration = *declaration_pointer;
                        if (declaration.initializer && ast.is<BinaryExpr>(*declaration.initializer)) {
                            expression_type(*declaration.initializer);
                        }
                        const std::string name(interner.find(declaration.name));
                        bool has_resolved_type = !declaration.is_inferred;
                        if (declaration.is_inferred && declaration.initializer) {
                            const bool inferred_const = declaration.type.qualifiers.object_is_const();
                            const Expr::ID initializer = *declaration.initializer;
                            if (ast.is<IntegerExpr>(initializer)) {
                                add_semantic_error(diagnostics, declaration.name_span,
                                                   "A numeric literal cannot determine the type of an inferred variable");
                            } else if (ast.is<StringExpr>(initializer)) {
                                add_semantic_error(diagnostics, declaration.name_span,
                                                   "A string literal cannot determine the type of an inferred variable");
                            } else if (const auto inferred_type = expression_type(initializer)) {
                                declaration.type = *inferred_type;
                                if (inferred_const) {
                                    if (declaration.type.pointer_depth > 0) {
                                        declaration.type.binding_constness = BindingConstness::const_binding;
                                    } else {
                                        declaration.type.qualifiers.object_constness = ObjectConstness::const_object;
                                    }
                                }
                                has_resolved_type = true;
                            } else {
                                add_semantic_error(diagnostics, declaration.name_span, "Cannot infer a type from this initializer expression");
                            }
                        }
                        if (locals.contains(name)) {
                            add_semantic_error(diagnostics, declaration.name_span, "Duplicate local variable: " + name);
                        }
                        if (!has_resolved_type) {
                            return;
                        }
                        program.set_expression_type(statement_id, semantic_fact_context, type_identity.intern(declaration.type),
                                                    ExpressionDiscardability::requires_explicit_discard);
                        if (!supported_type(ast, declaration.type, false, classes, declaration_visibility, declaration.name_span)) {
                            add_semantic_error(diagnostics, declaration.name_span, "Unsupported local type: " + describe_type(declaration.type));
                        }
                        validate_direct_initializer(declaration);
                        if (!declaration.initializer && declaration.type.pointer_depth == 0 && declaration.type.array_extents.empty()) {
                            const ClassDecl* class_entry = class_definition_at(declaration.type.symbol, declaration.name_span);
                            if (class_entry != nullptr) {
                                select_constructor(declaration, {}, false, false);
                            }
                        }
                        const bool implicit_class_conversion = validate_implicit_class_conversion(declaration);
                        if (implicit_class_conversion) {
                            // Constructor selection validated this initializer.
                        } else if (declaration.initializer && ast.is<InitializerListExpr>(*declaration.initializer)) {
                            validate_array_initializer(declaration);
                        } else if (declaration.initializer && ast.is<IntegerExpr>(*declaration.initializer)) {
                            const auto integer_type = core::find_integer_type(declaration.type.builtin);
                            const u64 literal = ast.get<IntegerExpr>(*declaration.initializer).value;
                            if (!integer_type || !integer_type->can_represent(literal)) {
                                add_semantic_error(diagnostics, declaration.name_span,
                                                   "Integer literal does not fit in " + describe_type(declaration.type));
                            }
                        } else if (declaration.initializer && ast.is<BooleanExpr>(*declaration.initializer)) {
                            if (!implicitly_convertible(TypeSyntax(BuiltinType::bool_type), declaration.type)) {
                                add_semantic_error(diagnostics, declaration.name_span,
                                                   "A boolean value cannot initialize " + describe_type(declaration.type));
                            }
                        } else if (declaration.initializer && ast.is<StringExpr>(*declaration.initializer) &&
                                   declaration.type.builtin != BuiltinType::char_type && declaration.type.pointer_depth != 1) {
                            add_semantic_error(diagnostics, declaration.name_span, "A string literal requires a character pointer destination");
                        } else if (declaration.initializer && ast.is<NameExpr>(*declaration.initializer)) {
                            const NameExpr& initializer = ast.get<NameExpr>(*declaration.initializer);
                            const std::string source_name(interner.find(initializer.name));
                            if (const auto origin = element_pointer_origins.find(source_name); origin != element_pointer_origins.end()) {
                                escaped_array_names.insert(origin->second.array_name);
                            }
                            const auto source = locals.find(source_name);
                            if (abandoned_locals.contains(source_name)) {
                                add_semantic_error(diagnostics, initializer.span, "Use of abandoned object '" + source_name + "'");
                            } else if (relocated_locals.contains(source_name)) {
                                report_relocated_use(source_name, initializer.span);
                            } else if (source == locals.end()) {
                                add_semantic_error(diagnostics, initializer.span, "Unknown local variable: " + source_name);
                            } else if (!implicitly_convertible(source->second, declaration.type)) {
                                add_semantic_error(diagnostics, initializer.span,
                                                   "Cannot initialize " + describe_type(declaration.type) + " from " + describe_type(source->second));
                            }
                        } else if (declaration.initializer && ast.is<AssignmentExpr>(*declaration.initializer)) {
                            const auto result_type = expression_type(*declaration.initializer);
                            if (!result_type || !implicitly_convertible(*result_type, declaration.type)) {
                                add_semantic_error(diagnostics, declaration.name_span, "Assignment operator result does not match the variable type");
                            }
                        } else if (declaration.initializer && ast.is<CallExpr>(*declaration.initializer)) {
                            const auto result_type = expression_type(*declaration.initializer);
                            if (result_type && !implicitly_convertible(*result_type, declaration.type)) {
                                add_semantic_error(diagnostics, ast.get<CallExpr>(*declaration.initializer).callee_span,
                                                   "Call result type does not match the variable type");
                            }
                        } else if (declaration.initializer && ast.is<MemberCallExpr>(*declaration.initializer)) {
                            const auto source_type = expression_type(*declaration.initializer);
                            if ((!source_type && !member_call_has_diagnostic(*declaration.initializer)) ||
                                (source_type && !implicitly_convertible(*source_type, declaration.type))) {
                                add_semantic_error(diagnostics, declaration.name_span, "Member call result does not match the variable type");
                            }
                        } else if (declaration.initializer && ast.is<OperatorCallExpr>(*declaration.initializer)) {
                            const auto source_type = expression_type(*declaration.initializer);
                            if ((!source_type && !operator_call_has_diagnostic(*declaration.initializer)) ||
                                (source_type && !implicitly_convertible(*source_type, declaration.type))) {
                                add_semantic_error(diagnostics, declaration.name_span, "Operator call result does not match the variable type");
                            }
                        } else if (declaration.initializer && ast.is<MemberExpr>(*declaration.initializer)) {
                            const auto source_type = expression_type(*declaration.initializer);
                            if (!source_type || !implicitly_convertible(*source_type, declaration.type)) {
                                add_semantic_error(diagnostics, ast.get<MemberExpr>(*declaration.initializer).span,
                                                   "Member type does not match the variable type or is inaccessible");
                            }
                        } else if (declaration.initializer && ast.is<CastExpr>(*declaration.initializer)) {
                            const auto source_type = expression_type(*declaration.initializer);
                            if (!source_type || !implicitly_convertible(*source_type, declaration.type)) {
                                add_semantic_error(diagnostics, declaration.name_span, "The cast result does not match the variable type");
                            }
                        } else if (declaration.initializer && ast.is<UnaryExpr>(*declaration.initializer)) {
                            const bool is_trackable_pointer = is_trackable_array_element_pointer(*declaration.initializer, declaration.type);
                            const auto source_type = is_trackable_pointer ? std::optional<TypeSyntax>() : expression_type(*declaration.initializer);
                            if (!is_trackable_pointer && (!source_type || !implicitly_convertible(*source_type, declaration.type))) {
                                add_semantic_error(diagnostics, declaration.name_span, "The unary expression does not match the variable type");
                            }
                        } else if (declaration.initializer && ast.is<BinaryExpr>(*declaration.initializer)) {
                            const auto source_type = expression_type(*declaration.initializer);
                            if (!source_type || !implicitly_convertible(*source_type, declaration.type)) {
                                add_semantic_error(diagnostics, declaration.name_span, "The binary expression does not match the variable type");
                            }
                        } else if (declaration.initializer && ast.is<ConditionalExpr>(*declaration.initializer)) {
                            const auto source_type = expression_type(*declaration.initializer);
                            if (!source_type || !implicitly_convertible(*source_type, declaration.type)) {
                                add_semantic_error(diagnostics, declaration.name_span, "The conditional expression does not match the variable type");
                            }
                        }
                        record_local_construction_plan(statement_id, declaration);
                        select_default_array_element_constructor(declaration);
                        locals.emplace(name, declaration.type);
                        if (declaration.type.pointer_depth == 0 && declaration.type.array_extents.empty() &&
                            classes.contains(declaration.type.symbol)) {
                            relocatable_locals.insert(name);
                        }
                        register_array_element_pointer(declaration);
                        return;
                    }
                    if (ast.is_expression(statement_id)) {
                        validate_statement_expression_result(ast, statement_id, expression_type, resolved_expression_discardability, diagnostics);
                    }
                    if (ast.is<CallExpr>(statement_id) || ast.is<MemberCallExpr>(statement_id) || ast.is<OperatorCallExpr>(statement_id) ||
                        ast.is<BinaryExpr>(statement_id) || ast.is<UnaryExpr>(statement_id) || ast.is<ConditionalExpr>(statement_id) ||
                        ast.is<ResultDispatchExpr>(statement_id)) {
                        if (ast.is<OperatorCallExpr>(statement_id) && !selected_function_for(statement_id)) {
                            add_semantic_error(diagnostics, function.name_span, "No unique operator overload matches this explicit call");
                        }
                        if (ast.is<BinaryExpr>(statement_id)) {
                            const auto type = expression_type(statement_id);
                            if (!type) {
                                const BinaryExpr& binary = ast.get<BinaryExpr>(statement_id);
                                const auto left = expression_type(binary.left);
                                const auto right = expression_type(binary.right);
                                if ((left && classes.contains(left->symbol)) || (right && classes.contains(right->symbol))) {
                                    add_semantic_error(diagnostics, function.name_span, "No matching operator for this binary expression");
                                }
                            }
                        }
                        return;
                    }
                    if (ast.is<AssignmentExpr>(statement_id)) {
                        AssignmentExpr& assignment = ast.get<AssignmentExpr>(statement_id);
                        expression_type(statement_id);
                        if (const auto array_name = directly_addressed_array(assignment.value)) {
                            escaped_array_names.insert(*array_name);
                        }
                        std::optional<TypeSyntax> target_type;
                        if (ast.is<NameExpr>(assignment.target)) {
                            const NameExpr& target = ast.get<NameExpr>(assignment.target);
                            const std::string target_name(interner.find(target.name));
                            if (abandoned_locals.contains(target_name)) {
                                add_semantic_error(diagnostics, target.span, "Use of abandoned object '" + target_name + "'");
                                return;
                            }
                            if (relocated_locals.contains(target_name)) {
                                report_relocated_use(target_name, target.span);
                                return;
                            }
                            if (const auto origin = element_pointer_origins.find(target_name); origin != element_pointer_origins.end()) {
                                escaped_array_names.insert(origin->second.array_name);
                                element_pointer_origins.erase(origin);
                            }
                            const auto found = locals.find(target_name);
                            if (found != locals.end()) {
                                target_type = found->second;
                            }
                        } else {
                            target_type = expression_type(assignment.target);
                        }
                        if (!target_type) {
                            if (!is_relocated_member_designator(assignment.target)) {
                                add_semantic_error(diagnostics, function.name_span, "Unknown or inaccessible assignment target");
                            }
                        } else if (is_const_object(*target_type)) {
                            add_semantic_error(diagnostics, function.name_span, "Cannot assign to a const value");
                        } else if (assignment.operation == frontend::Token::Kind::punc_equal && !selected_function_for(statement_id) &&
                                   !can_initialize_from(assignment.value, *target_type)) {
                            add_semantic_error(diagnostics, assignment.value.span,
                                               "Assignment value cannot be converted to " + describe_type(*target_type));
                        } else if (assignment.operation != frontend::Token::Kind::punc_equal && !selected_function_for(statement_id) &&
                                   ((ast.is<IntegerExpr>(assignment.value) && !can_initialize_from(assignment.value, *target_type)) ||
                                    (!ast.is<IntegerExpr>(assignment.value) &&
                                     (!expression_type(assignment.value) || !same_type(*expression_type(assignment.value), *target_type))))) {
                            add_semantic_error(diagnostics, function.name_span, "Compound assignment requires an operand of the target type");
                        }
                        return;
                    }
                    if (ast.is<ReturnStmt>(statement_id)) {
                        const ReturnStmt& statement = ast.get<ReturnStmt>(statement_id);
                        require_live_abandoned_arrays_destroyed();
                        if (statement.value) {
                            analyze_array_return(*statement.value);
                        }
                        if (statement.value) {
                            if (const auto array_name = directly_addressed_array(*statement.value)) {
                                escaped_array_names.insert(*array_name);
                            }
                        }
                        if (!statement.value) {
                            if (!function.return_type.is_void()) {
                                add_semantic_error(diagnostics, function.name_span, "A non-void function must return a value");
                            }
                        } else if (ast.is<IntegerExpr>(*statement.value)) {
                            const auto integer_type = core::find_integer_type(function.return_type.builtin);
                            const u64 literal = ast.get<IntegerExpr>(*statement.value).value;
                            if (!integer_type || !integer_type->can_represent(literal)) {
                                add_semantic_error(diagnostics, function.name_span,
                                                   "Return value does not match " + describe_type(function.return_type));
                            }
                        } else if (const auto result_type = expression_type(*statement.value)) {
                            if (!matches_function_result(*result_type)) {
                                add_semantic_error(diagnostics, function.name_span,
                                                   "Return expression type does not match " + describe_type(function.return_type));
                            }
                        }
                    }
                };

                bool saw_return = false;
                for (const Expr::ID statement_id : function.body) {
                    if (saw_return) {
                        add_semantic_error(diagnostics, function.name_span, "A statement cannot follow return");
                        break;
                    }

                    if (ast.is<IfStmt>(statement_id)) {
                        analyze_nested(statement_id);
                        if (always_returns(statement_id)) {
                            saw_return = true;
                        }
                        continue;
                    }
                    if (ast.is<WhileStmt>(statement_id)) {
                        analyze_nested(statement_id);
                        continue;
                    }
                    if (ast.is<DoWhileStmt>(statement_id) || ast.is<ForStmt>(statement_id) || ast.is<SwitchStmt>(statement_id) ||
                        ast.is<BlockStmt>(statement_id) || ast.is<JumpStmt>(statement_id) || ast.is<DiscardStmt>(statement_id) ||
                        ast.is<AbandonStmt>(statement_id)) {
                        analyze_nested(statement_id);
                        if (always_returns(statement_id)) {
                            saw_return = true;
                        }
                        continue;
                    }

                    if (ast.is<VariableDeclGroup>(statement_id)) {
                        for (const Expr::ID declaration : ast.get<VariableDeclGroup>(statement_id).declarations) {
                            analyze_nested(declaration);
                        }
                        continue;
                    }

                    if (ast.is<VariableDecl>(statement_id)) {
                        std::optional<VariableDecl> instance_declaration_view;
                        VariableDecl* declaration_pointer = &ast.get<VariableDecl>(statement_id);
                        if (is_active_instance) {
                            instance_declaration_view = *declaration_pointer;
                            declaration_pointer = &*instance_declaration_view;
                            if (!declaration_pointer->is_inferred) {
                                const auto resolved_type = resolve_instance_body_type(declaration_pointer->type);
                                if (!resolved_type) {
                                    add_semantic_error(diagnostics, declaration_pointer->name_span,
                                                       "Could not substitute a local variable type in this function instance");
                                    continue;
                                }
                                declaration_pointer->type = *resolved_type;
                            }
                        }
                        VariableDecl& declaration = *declaration_pointer;
                        if (declaration.initializer && ast.is<BinaryExpr>(*declaration.initializer)) {
                            expression_type(*declaration.initializer);
                        }
                        const std::string name(interner.find(declaration.name));
                        bool has_resolved_type = !declaration.is_inferred;
                        if (declaration.is_inferred && declaration.initializer) {
                            const bool inferred_const = declaration.type.qualifiers.object_is_const();
                            const Expr::ID initializer = *declaration.initializer;
                            if (ast.is<IntegerExpr>(initializer)) {
                                add_semantic_error(diagnostics, declaration.name_span,
                                                   "A numeric literal cannot determine the type of an inferred variable");
                            } else if (ast.is<StringExpr>(initializer)) {
                                add_semantic_error(diagnostics, declaration.name_span,
                                                   "A string literal cannot determine the type of an inferred variable");
                            } else if (const auto inferred_type = expression_type(initializer)) {
                                declaration.type = *inferred_type;
                                if (inferred_const) {
                                    if (declaration.type.pointer_depth > 0) {
                                        declaration.type.binding_constness = BindingConstness::const_binding;
                                    } else {
                                        declaration.type.qualifiers.object_constness = ObjectConstness::const_object;
                                    }
                                }
                                has_resolved_type = true;
                            } else {
                                add_semantic_error(diagnostics, declaration.name_span, "Cannot infer a type from this initializer expression");
                            }
                        }
                        if (locals.contains(name)) {
                            add_semantic_error(diagnostics, declaration.name_span, "Duplicate local variable: " + name);
                        }
                        if (!has_resolved_type) {
                            continue;
                        }
                        program.set_expression_type(statement_id, semantic_fact_context, type_identity.intern(declaration.type),
                                                    ExpressionDiscardability::requires_explicit_discard);
                        if (!supported_type(ast, declaration.type, false, classes, declaration_visibility, declaration.name_span)) {
                            add_semantic_error(diagnostics, declaration.name_span, "Unsupported local type: " + describe_type(declaration.type));
                        }
                        validate_direct_initializer(declaration);
                        if (!declaration.initializer && declaration.type.pointer_depth == 0 && declaration.type.array_extents.empty()) {
                            const ClassDecl* class_entry = class_definition_at(declaration.type.symbol, declaration.name_span);
                            if (class_entry != nullptr) {
                                select_constructor(declaration, {}, false, false);
                            }
                        }
                        const bool implicit_class_conversion = validate_implicit_class_conversion(declaration);
                        if (implicit_class_conversion) {
                            // Constructor selection validated this initializer.
                        } else if (declaration.initializer && ast.is<InitializerListExpr>(*declaration.initializer)) {
                            validate_array_initializer(declaration);
                        } else if (declaration.initializer && ast.is<IntegerExpr>(*declaration.initializer) && declaration.type.pointer_depth == 0) {
                            const auto integer_type = core::find_integer_type(declaration.type.builtin);
                            const auto& literal = ast.get<IntegerExpr>(*declaration.initializer);
                            if (integer_type && !integer_type->can_represent(literal.value)) {
                                add_semantic_error(diagnostics, declaration.name_span,
                                                   "Integer literal does not fit in " + describe_type(declaration.type));
                            }
                        } else if (declaration.initializer && ast.is<BooleanExpr>(*declaration.initializer)) {
                            if (!declaration.is_inferred && !implicitly_convertible(TypeSyntax(BuiltinType::bool_type), declaration.type)) {
                                add_semantic_error(diagnostics, declaration.name_span,
                                                   "A boolean value cannot initialize " + describe_type(declaration.type));
                            }
                        } else if (declaration.initializer && ast.is<StringExpr>(*declaration.initializer) && declaration.type.pointer_depth == 0) {
                            add_semantic_error(diagnostics, declaration.name_span, "A string literal requires a pointer destination");
                        } else if (declaration.initializer && ast.is<NameExpr>(*declaration.initializer)) {
                            const NameExpr& initializer = ast.get<NameExpr>(*declaration.initializer);
                            const std::string initializer_name(interner.find(initializer.name));
                            if (const auto origin = element_pointer_origins.find(initializer_name); origin != element_pointer_origins.end()) {
                                escaped_array_names.insert(origin->second.array_name);
                            }
                            const auto source = locals.find(initializer_name);
                            if (abandoned_locals.contains(initializer_name)) {
                                add_semantic_error(diagnostics, initializer.span, "Use of abandoned object '" + initializer_name + "'");
                            } else if (relocated_locals.contains(initializer_name)) {
                                report_relocated_use(initializer_name, initializer.span);
                            } else if (source == locals.end()) {
                                add_semantic_error(diagnostics, initializer.span, "Unknown local variable: " + initializer_name);
                            } else if (!implicitly_convertible(source->second, declaration.type)) {
                                add_semantic_error(diagnostics, initializer.span,
                                                   "Cannot initialize " + describe_type(declaration.type) + " from " + describe_type(source->second));
                            }
                        } else if (declaration.initializer && ast.is<AssignmentExpr>(*declaration.initializer)) {
                            const auto result_type = expression_type(*declaration.initializer);
                            if (!result_type || !implicitly_convertible(*result_type, declaration.type)) {
                                add_semantic_error(diagnostics, declaration.name_span, "Assignment operator result does not match the variable type");
                            }
                        } else if (declaration.initializer && ast.is<CallExpr>(*declaration.initializer)) {
                            const auto result_type = expression_type(*declaration.initializer);
                            if (result_type && !declaration.is_inferred && !implicitly_convertible(*result_type, declaration.type)) {
                                add_semantic_error(diagnostics, ast.get<CallExpr>(*declaration.initializer).callee_span,
                                                   "Call result type does not match the variable type");
                            }
                        } else if (declaration.initializer && ast.is<MemberCallExpr>(*declaration.initializer)) {
                            const auto source_type = expression_type(*declaration.initializer);
                            if ((!source_type && !member_call_has_diagnostic(*declaration.initializer)) ||
                                (source_type && !declaration.is_inferred && !implicitly_convertible(*source_type, declaration.type))) {
                                add_semantic_error(diagnostics, declaration.name_span, "Member call result does not match the variable type");
                            }
                        } else if (declaration.initializer && ast.is<OperatorCallExpr>(*declaration.initializer)) {
                            const auto source_type = expression_type(*declaration.initializer);
                            if ((!source_type && !operator_call_has_diagnostic(*declaration.initializer)) ||
                                (source_type && !declaration.is_inferred && !implicitly_convertible(*source_type, declaration.type))) {
                                add_semantic_error(diagnostics, declaration.name_span, "Operator call result does not match the variable type");
                            }
                        } else if (declaration.initializer && ast.is<CastExpr>(*declaration.initializer)) {
                            const auto source_type = expression_type(*declaration.initializer);
                            if (!source_type || (!declaration.is_inferred && !implicitly_convertible(*source_type, declaration.type))) {
                                add_semantic_error(diagnostics, declaration.name_span, "The cast result does not match the variable type");
                            }
                        } else if (declaration.initializer &&
                                   (ast.is<MemberExpr>(*declaration.initializer) || ast.is<SubscriptExpr>(*declaration.initializer))) {
                            const auto source_type = expression_type(*declaration.initializer);
                            if (!source_type) {
                                add_semantic_error(diagnostics, declaration.name_span, "Invalid member or subscript expression in initializer");
                            } else if (!declaration.is_inferred && !implicitly_convertible(*source_type, declaration.type)) {
                                add_semantic_error(diagnostics, declaration.name_span,
                                                   "Initializer expression type does not match the variable type");
                            }
                        } else if (declaration.initializer && ast.is<UnaryExpr>(*declaration.initializer)) {
                            const bool is_trackable_pointer = is_trackable_array_element_pointer(*declaration.initializer, declaration.type);
                            const auto source_type = is_trackable_pointer ? std::optional<TypeSyntax>() : expression_type(*declaration.initializer);
                            if (!is_trackable_pointer &&
                                (!source_type || (!declaration.is_inferred && !implicitly_convertible(*source_type, declaration.type)))) {
                                add_semantic_error(diagnostics, declaration.name_span,
                                                   "Unary initializer type " +
                                                       (source_type ? describe_type(*source_type) : std::string("<unknown>")) +
                                                       " does not match the variable type " + describe_type(declaration.type));
                            }
                        } else if (declaration.initializer && ast.is<BinaryExpr>(*declaration.initializer)) {
                            const auto result_type = expression_type(*declaration.initializer);
                            if (!result_type || (!declaration.is_inferred && !implicitly_convertible(*result_type, declaration.type))) {
                                add_semantic_error(diagnostics, declaration.name_span,
                                                   "The binary expression has no matching result for " + describe_type(declaration.type));
                            }
                        } else if (declaration.initializer && ast.is<ConditionalExpr>(*declaration.initializer)) {
                            const auto result_type = expression_type(*declaration.initializer);
                            if (!result_type || (!declaration.is_inferred && !implicitly_convertible(*result_type, declaration.type))) {
                                add_semantic_error(diagnostics, declaration.name_span,
                                                   "The conditional expression has no matching result for " + describe_type(declaration.type));
                            }
                        } else if (declaration.initializer && ast.is<UnaryExpr>(*declaration.initializer) && declaration.type.pointer_depth == 0 &&
                                   classes.contains(declaration.type.symbol)) {
                            const auto result_type = expression_type(*declaration.initializer);
                            if (!result_type || !same_type(*result_type, declaration.type)) {
                                add_semantic_error(diagnostics, declaration.name_span,
                                                   "The unary expression has no matching result for " + describe_type(declaration.type));
                            }
                        }
                        record_local_construction_plan(statement_id, declaration);
                        select_default_array_element_constructor(declaration);
                        locals.emplace(name, declaration.type);
                        if (declaration.type.pointer_depth == 0 && declaration.type.array_extents.empty() &&
                            classes.contains(declaration.type.symbol)) {
                            relocatable_locals.insert(name);
                        }
                        register_array_element_pointer(declaration);
                        continue;
                    }

                    if (ast.is_expression(statement_id)) {
                        validate_statement_expression_result(ast, statement_id, expression_type, resolved_expression_discardability, diagnostics);
                    }
                    if (ast.is<CallExpr>(statement_id) || ast.is<MemberCallExpr>(statement_id) || ast.is<OperatorCallExpr>(statement_id) ||
                        ast.is<ConditionalExpr>(statement_id)) {
                        if (ast.is<OperatorCallExpr>(statement_id) && !selected_function_for(statement_id)) {
                            add_semantic_error(diagnostics, function.name_span, "No unique operator overload matches this explicit call");
                        }
                        continue;
                    }
                    if (ast.is<BinaryExpr>(statement_id)) {
                        const BinaryExpr& binary = ast.get<BinaryExpr>(statement_id);
                        expression_type(statement_id);
                        const auto left_type = expression_type(binary.left);
                        const auto right_type = expression_type(binary.right);
                        const bool has_class_operand = (left_type && left_type->pointer_depth == 0 && classes.contains(left_type->symbol)) ||
                                                       (right_type && right_type->pointer_depth == 0 && classes.contains(right_type->symbol));
                        if (has_class_operand && !expression_type(statement_id)) {
                            add_semantic_error(diagnostics, function.name_span, "No matching operator for this binary expression");
                        }
                        continue;
                    }
                    if (ast.is<UnaryExpr>(statement_id)) {
                        const UnaryExpr& unary = ast.get<UnaryExpr>(statement_id);
                        const auto operand_type = expression_type(unary.operand);
                        if ((unary.operation == frontend::Token::Kind::punc_plusplus || unary.operation == frontend::Token::Kind::punc_minusminus) &&
                            operand_type && is_const_object(*operand_type)) {
                            add_semantic_error(diagnostics, function.name_span, "Cannot modify an object designated as const");
                        }
                        if (unary.operation != frontend::Token::Kind::punc_dollar && operand_type && operand_type->pointer_depth == 0 &&
                            classes.contains(operand_type->symbol) && !expression_type(statement_id)) {
                            add_semantic_error(diagnostics, function.name_span, "No matching overload for this unary operator");
                        }
                        continue;
                    }
                    if (ast.is<ConditionalExpr>(statement_id)) {
                        continue;
                    }
                    if (ast.is_expression(statement_id) && !ast.is<AssignmentExpr>(statement_id)) {
                        continue;
                    }
                    if (ast.is<AssignmentExpr>(statement_id)) {
                        AssignmentExpr& assignment = ast.get<AssignmentExpr>(statement_id);
                        expression_type(statement_id);
                        if (const auto array_name = directly_addressed_array(assignment.value)) {
                            escaped_array_names.insert(*array_name);
                        }
                        std::optional<TypeSyntax> target_type;
                        core::SourceSpan target_span = function.name_span;
                        if (ast.is<NameExpr>(assignment.target)) {
                            const NameExpr& target_name = ast.get<NameExpr>(assignment.target);
                            const frontend::Token::Symbol symbol = target_name.name;
                            const std::string name(interner.find(symbol));
                            target_span = target_name.span;
                            if (abandoned_locals.contains(name)) {
                                add_semantic_error(diagnostics, target_span, "Use of abandoned object '" + name + "'");
                                continue;
                            }
                            if (relocated_locals.contains(name)) {
                                report_relocated_use(name, target_span);
                                continue;
                            }
                            if (const auto origin = element_pointer_origins.find(name); origin != element_pointer_origins.end()) {
                                escaped_array_names.insert(origin->second.array_name);
                                element_pointer_origins.erase(origin);
                            }
                            const auto target = locals.find(name);
                            if (target != locals.end()) {
                                target_type = target->second;
                            }
                        } else {
                            target_type = expression_type(assignment.target);
                            if (ast.is<MemberExpr>(assignment.target)) {
                                target_span = ast.get<MemberExpr>(assignment.target).span;
                            }
                        }
                        if (!target_type) {
                            if (!is_relocated_member_designator(assignment.target)) {
                                add_semantic_error(diagnostics, target_span, "Unknown or inaccessible assignment target");
                            }
                        } else if (is_const_object(*target_type)) {
                            add_semantic_error(diagnostics, target_span, "Cannot assign to a const value");
                        } else if (assignment.operation == frontend::Token::Kind::punc_equal && !selected_function_for(statement_id) &&
                                   !can_initialize_from(assignment.value, *target_type)) {
                            add_semantic_error(diagnostics, target_span, "Assignment value cannot be converted to " + describe_type(*target_type));
                        } else if (assignment.operation != frontend::Token::Kind::punc_equal && !selected_function_for(statement_id) &&
                                   ((ast.is<IntegerExpr>(assignment.value) && !can_initialize_from(assignment.value, *target_type)) ||
                                    (!ast.is<IntegerExpr>(assignment.value) &&
                                     (!expression_type(assignment.value) || !same_type(*expression_type(assignment.value), *target_type))))) {
                            add_semantic_error(diagnostics, target_span, "Compound assignment requires an operand of the target type");
                        }
                        continue;
                    }
                    if (ast.is<BlockStmt>(statement_id)) {
                        continue;
                    }
                    if (!ast.is<ReturnStmt>(statement_id)) {
                        add_semantic_error(diagnostics, function.name_span, "Unsupported statement in function: " + function_name);
                        continue;
                    }

                    const ReturnStmt& statement = ast.get<ReturnStmt>(statement_id);
                    require_live_abandoned_arrays_destroyed();
                    if (!statement.value) {
                        if (!function.return_type.is_void()) {
                            add_semantic_error(diagnostics, function.name_span, "A non-void function must return a value");
                        }
                        saw_return = true;
                        continue;
                    }
                    const Expr::ID return_value = *statement.value;
                    analyze_array_return(return_value);
                    if (const auto array_name = directly_addressed_array(return_value)) {
                        escaped_array_names.insert(*array_name);
                    }
                    if (ast.is<NullptrExpr>(return_value)) {
                        const auto value_type = expression_type(return_value);
                        if (!value_type || !matches_function_result(*value_type)) {
                            add_semantic_error(diagnostics, ast.get<ReturnStmt>(statement_id).value->span,
                                               "Null-pointer value does not match the function return type");
                        }
                    } else if (ast.is<BooleanExpr>(return_value)) {
                        if (!matches_function_result(TypeSyntax(BuiltinType::bool_type))) {
                            add_semantic_error(diagnostics, function.name_span,
                                               "A boolean literal cannot be returned as " + describe_type(function.return_type));
                        }
                    } else if (ast.is<IntegerExpr>(return_value)) {
                        const auto integer_type = core::find_integer_type(function.return_type.builtin);
                        const auto& literal = ast.get<IntegerExpr>(return_value);
                        if (function.return_type.pointer_depth != 0 || !integer_type || !integer_type->can_represent(literal.value)) {
                            add_semantic_error(diagnostics, function.name_span, "Return value does not match " + describe_type(function.return_type));
                        }
                    } else if (ast.is<NameExpr>(return_value)) {
                        const auto& value = ast.get<NameExpr>(return_value);
                        const std::string name(interner.find(value.name));
                        if (element_pointer_origins.contains(name)) {
                            const std::string array_name = element_pointer_origins.at(name).array_name;
                            escaped_array_names.insert(array_name);
                            if (abandoned_locals.contains(array_name)) {
                                add_semantic_error(diagnostics, value.span, "A tracked pointer cannot be returned after its array is abandoned");
                            }
                        }
                        const auto local = locals.find(name);
                        if (abandoned_locals.contains(name)) {
                            add_semantic_error(diagnostics, value.span, "Use of abandoned object '" + name + "'");
                        } else if (relocated_locals.contains(name)) {
                            report_relocated_use(name, value.span);
                        } else if (local == locals.end()) {
                            add_semantic_error(diagnostics, value.span, "Unknown local variable: " + name);
                        } else if (!matches_function_result(local->second)) {
                            add_semantic_error(diagnostics, value.span,
                                               "Cannot return " + describe_type(local->second) + " from a function returning " +
                                                   describe_type(function.return_type));
                        }
                    } else if (ast.is<MemberExpr>(return_value)) {
                        const usize errors_before_type_check = diagnostics.errors.size();
                        const auto value_type = expression_type(return_value);
                        if (!value_type) {
                            if (diagnostics.errors.size() == errors_before_type_check) {
                                add_semantic_error(diagnostics, ast.get<MemberExpr>(return_value).span,
                                                   "Unknown or inaccessible class member in return expression");
                            }
                        } else if (!matches_function_result(*value_type)) {
                            add_semantic_error(diagnostics, function.name_span,
                                               "Cannot return " + describe_type(*value_type) + " from a function returning " +
                                                   describe_type(function.return_type));
                        }
                    } else if (ast.is<SubscriptExpr>(return_value)) {
                        const auto value_type = expression_type(return_value);
                        if (!value_type || !matches_function_result(*value_type)) {
                            add_semantic_error(diagnostics, function.name_span, "Subscript result does not match the function return type");
                        }
                    } else if (ast.is<CallExpr>(return_value)) {
                        const auto result_type = expression_type(return_value);
                        if (result_type && !matches_function_result(*result_type)) {
                            add_semantic_error(diagnostics, ast.get<CallExpr>(return_value).callee_span,
                                               "Call result type " + describe_type(*result_type) + " does not match the function return type " +
                                                   describe_type(function.return_type));
                        }
                    } else if (ast.is<MemberCallExpr>(return_value)) {
                        const auto result_type = expression_type(return_value);
                        if ((!result_type && !member_call_has_diagnostic(return_value)) ||
                            (result_type && !matches_function_result(*result_type))) {
                            add_semantic_error(diagnostics, function.name_span, "Member call result does not match the function return type");
                        }
                    } else if (ast.is<OperatorCallExpr>(return_value)) {
                        const auto result_type = expression_type(return_value);
                        if ((!result_type && !operator_call_has_diagnostic(return_value)) ||
                            (result_type && !matches_function_result(*result_type))) {
                            add_semantic_error(diagnostics, function.name_span, "Operator call result does not match the function return type");
                        }
                    } else if (ast.is<CastExpr>(return_value)) {
                        const auto value_type = expression_type(return_value);
                        if (!value_type || !matches_function_result(*value_type)) {
                            add_semantic_error(diagnostics, function.name_span,
                                               "Cast result type " + (value_type ? describe_type(*value_type) : std::string("<unknown>")) +
                                                   " does not match function return type " + describe_type(function.return_type));
                        }
                    } else if (ast.is<BinaryExpr>(return_value)) {
                        const auto result_type = expression_type(return_value);
                        if (result_type) {
                            if (!matches_function_result(*result_type)) {
                                add_semantic_error(diagnostics, function.name_span,
                                                   "Binary expression result does not match " + describe_type(function.return_type));
                            }
                        } else if (function.return_type.pointer_depth != 0 || (!core::find_integer_type(function.return_type.builtin) &&
                                                                               function.return_type.builtin != BuiltinType::bool_type)) {
                            add_semantic_error(diagnostics, function.name_span,
                                               "A numeric expression cannot return " + describe_type(function.return_type));
                        }
                    } else if (ast.is<UnaryExpr>(return_value)) {
                        const UnaryExpr& unary = ast.get<UnaryExpr>(return_value);
                        bool handled_relocation = false;
                        if (unary.operation == frontend::Token::Kind::punc_dollar && ast.is<NameExpr>(unary.operand)) {
                            const NameExpr& name_expression = ast.get<NameExpr>(unary.operand);
                            const std::string name(interner.find(name_expression.name));
                            const auto local = locals.find(name);
                            if (local != locals.end() && local->second.pointer_depth == 0 && local->second.array_extents.empty() &&
                                classes.contains(local->second.symbol)) {
                                handled_relocation = true;
                                if (!same_type(local->second, function.return_type) &&
                                    std::none_of(function.return_alternatives.begin(), function.return_alternatives.end(),
                                                 [&](const TypeSyntax& alternative) { return same_type(local->second, alternative); })) {
                                    add_semantic_error(diagnostics, name_expression.span,
                                                       "Cannot return relocated " + describe_type(local->second) + " from a function returning " +
                                                           describe_type(function.return_type));
                                } else if (is_const_object(local->second) || !relocatable_locals.contains(name) ||
                                           abandoned_locals.contains(name) || relocated_locals.contains(name)) {
                                    add_semantic_error(diagnostics, name_expression.span,
                                                       "Relocation return requires a live, mutable local class object");
                                } else {
                                    std::optional<usize> result_alternative;
                                    if (!function.return_alternatives.empty()) {
                                        if (same_type(local->second, function.return_type)) {
                                            result_alternative = 0;
                                        } else {
                                            const auto alternative = std::find_if(
                                                function.return_alternatives.begin(), function.return_alternatives.end(),
                                                [&](const TypeSyntax& candidate) { return same_type(local->second, candidate); });
                                            if (alternative == function.return_alternatives.end()) {
                                                add_semantic_error(diagnostics, name_expression.span,
                                                                   "Relocated object type is not an alternative of the function result");
                                            } else {
                                                result_alternative =
                                                    static_cast<usize>(alternative - function.return_alternatives.begin()) + 1;
                                            }
                                        }
                                    }
                                    if (function.return_alternatives.empty() || result_alternative) {
                                        const ir::Type::ID object_type = type_identity.intern(local->second);
                                        program.set_return_fact(ir::ReturnFact{statement_id, semantic_fact_context.instance, return_value,
                                                                               unary.operand, object_type, object_type,
                                                                               result_alternative});
                                        relocated_locals.insert(name);
                                    }
                                }
                            }
                        }
                        if (!handled_relocation) {
                            const auto result_type = expression_type(return_value);
                            if (result_type) {
                                if (!matches_function_result(*result_type)) {
                                    add_semantic_error(diagnostics, function.name_span,
                                                       "Unary expression result does not match " + describe_type(function.return_type));
                                }
                            } else if (const auto operand_type = expression_type(unary.operand);
                                       unary.operation != frontend::Token::Kind::punc_dollar && operand_type &&
                                       operand_type->pointer_depth == 0 && classes.contains(operand_type->symbol)) {
                                add_semantic_error(diagnostics, function.name_span, "No matching overload for this unary operator");
                            } else if (function.return_type.pointer_depth != 0 || (!core::find_integer_type(function.return_type.builtin) &&
                                                                                   function.return_type.builtin != BuiltinType::bool_type)) {
                                add_semantic_error(diagnostics, function.name_span,
                                                   "A unary expression cannot return " + describe_type(function.return_type));
                            }
                        }
                    } else if (ast.is<ConditionalExpr>(return_value)) {
                        const ConditionalExpr& conditional = ast.get<ConditionalExpr>(return_value);
                        const bool numeric_return =
                            function.return_type.pointer_depth == 0 && (core::find_integer_type(function.return_type.builtin).has_value() ||
                                                                        function.return_type.builtin == BuiltinType::bool_type);
                        const auto result_type = expression_type(return_value);
                        if (!numeric_return || !is_condition(conditional.condition) || !result_type ||
                            !matches_function_result(*result_type)) {
                            add_semantic_error(diagnostics, function.name_span,
                                               "The conditional expression does not have a specified result type convertible to " +
                                                   describe_type(function.return_type));
                        }
                    } else if (ast.is<AssignmentExpr>(return_value)) {
                        const AssignmentExpr& assignment = ast.get<AssignmentExpr>(return_value);
                        if (ast.is<NameExpr>(assignment.target)) {
                            const auto& target_name = ast.get<NameExpr>(assignment.target);
                            const std::string name(interner.find(target_name.name));
                            const auto local = locals.find(name);
                            if (local == locals.end() || !matches_function_result(local->second)) {
                                add_semantic_error(diagnostics, target_name.span, "Assignment result does not match the function return type");
                            }
                        }
                    } else if (ast.is<ResultDispatchExpr>(return_value)) {
                        const auto dispatch_type = expression_type(return_value);
                        if (!dispatch_type || !matches_function_result(*dispatch_type)) {
                            add_semantic_error(diagnostics, function.name_span,
                                               "Result-dispatch expression does not match the function return type");
                        }
                    } else {
                        add_semantic_error(diagnostics, function.name_span, "Unsupported return expression");
                    }
                    saw_return = true;
                }

                require_live_abandoned_arrays_destroyed();
                if (!saw_return && !function.return_type.is_void()) {
                    add_semantic_error(diagnostics, function.name_span, "Every non-void function must return a value");
                }
                std::vector<std::string> instantiation_notes;
                const ClassDecl* template_owner = nullptr;
                if (function.class_method_origin) {
                    template_owner = class_definition_at(function.class_method_origin->primary_class, function.name_span);
                }
                if (template_owner == nullptr && function.owner_class) {
                    template_owner = class_definition_at(*function.owner_class, function.name_span);
                }
                if (template_owner != nullptr) {
                    const usize binding_count = std::min(template_owner->template_parameters.size(), semantic_fact_context.class_arguments.size());
                    for (usize index = 0; index < binding_count; ++index) {
                        const TemplateParameterDecl& parameter = template_owner->template_parameters[index];
                        const auto argument = type_identity.syntax(semantic_fact_context.class_arguments[index]);
                        if (argument.has_value()) {
                            instantiation_notes.push_back(std::format("In this instantiation, {} is {}.",
                                                                      interner.find(parameter.name), describe_type(*argument)));
                        }
                    }
                }
                const usize function_binding_count = std::min(function.template_parameters.size(), function.template_arguments.size());
                for (usize index = 0; index < function_binding_count; ++index) {
                    const TemplateParameterDecl& parameter = function.template_parameters[index];
                    instantiation_notes.push_back(std::format("In this instantiation, {} is {}.",
                                                              interner.find(parameter.name), describe_type(function.template_arguments[index])));
                }
                for (usize index = errors_before_function; index < diagnostics.errors.size(); ++index) {
                    for (const std::string& note : instantiation_notes) {
                        diagnostics.errors[index].add_note(note);
                    }
                }
                if (diagnostics.errors.size() == errors_before_function) {
                    analyzed_function_bodies.insert(analyzed_function);
                    if (ir::FunctionInstance* instance = program.find_function_instance(semantic_fact_context.instance)) {
                        instance->state = ir::FunctionInstance::State::semantically_validated;
                    }
                }
                if (!is_active_instance) {
                    source_function.member_initialization_plan = std::move(function.member_initialization_plan);
                    source_function.base_initialization_plan = std::move(function.base_initialization_plan);
                }
            }

            return diagnostics;
        }

    } // namespace detail
    void analyze(CinnabarAST& ast, frontend::TokenBuffer& tokens, ir::Program& program, core::Diagnostics& diagnostics,
                 const DeclarationVisibilityIndex* declaration_visibility) {
        const auto& interner = tokens.string_interner();
        DeclarationCatalog fallback_declarations(ast);
        DeclarationScopeIndex fallback_scopes(ast, fallback_declarations);
        const DeclarationCatalog& source_declarations =
            declaration_visibility != nullptr ? declaration_visibility->declarations() : fallback_declarations;
        const DeclarationScopeIndex& declaration_scopes = declaration_visibility != nullptr ? declaration_visibility->scopes() : fallback_scopes;
        detail::ClassIds class_ids;
        detail::ClassEntityIds class_entities;
        const auto& class_declarations = ast.pool<ClassDecl>();
        const auto reset_semantic_annotations = [&] {
            for (VariableDecl& declaration : ast.pool<VariableDecl>()) {
                declaration.selected_constructor_id.reset();
                declaration.selected_array_element_constructor_id.reset();
                declaration.array_element_initialization_plan.clear();
            }
            for (FunctionDecl& declaration : ast.pool<FunctionDecl>()) {
                declaration.member_initialization_plan.clear();
                declaration.base_initialization_plan.clear();
            }
        };

        usize instantiated_functions = 0;
        usize instantiated_class_specializations = 0;
        detail::SemanticWorkRegistry semantic_work;
        const auto reserve_function_instance =
            [&](FunctionEntity::ID entity, ClassEntity::ID primary_class, const std::vector<ir::Type::ID>& class_arguments,
                const std::vector<ir::Type::ID>& template_arguments, LookupPoint definition_lookup, FunctionDecl::ID source_function,
                core::SourceSpan use_span, std::optional<ir::CanonicalTypeKey> associated_owner) -> std::optional<ir::FunctionInstance::ID> {
            if (!entity || !source_function || source_function.index() >= ast.pool<FunctionDecl>().size()) {
                diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, use_span,
                                                "Could not establish a canonical function instance identity");
                return std::nullopt;
            }
            for (const ir::Type::ID argument : class_arguments) {
                if (program.find_type(argument) == nullptr) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, use_span,
                                                    "A class specialization argument has no semantic type identity");
                    return std::nullopt;
                }
            }
            for (const ir::Type::ID argument : template_arguments) {
                if (program.find_type(argument) == nullptr) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, use_span,
                                                    "A function specialization argument has no semantic type identity");
                    return std::nullopt;
                }
            }

            ir::CanonicalFunctionInstanceKey key;
            key.entity = entity;
            if (primary_class) {
                key.primary_class = primary_class;
            }
            key.type_associated_owner = std::move(associated_owner);
            key.definition_lookup = definition_lookup;
            for (const ir::Type::ID argument : class_arguments) {
                const auto canonical_argument = ir::canonical_type_key(program, argument);
                if (!canonical_argument) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, use_span,
                                                    "Could not canonicalize a class specialization argument");
                    return std::nullopt;
                }
                key.class_arguments.push_back(*canonical_argument);
            }
            for (const ir::Type::ID argument : template_arguments) {
                const auto canonical_argument = ir::canonical_type_key(program, argument);
                if (!canonical_argument) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, use_span,
                                                    "Could not canonicalize a function specialization argument");
                    return std::nullopt;
                }
                key.template_arguments.push_back(*canonical_argument);
            }
            return program.get_or_create_function_instance(std::move(key), source_function);
        };
        const auto enqueue_selected_method_bodies = [&]() {
            detail::TypeIdentity work_type_identity(program, class_ids, interner);
            std::unordered_set<FunctionDecl::ID, FunctionDecl::ID::Hash> selected_functions;
            const auto select_id = [&](FunctionDecl::ID function) {
                if (function) {
                    selected_functions.insert(function);
                }
            };
            const auto select = [&](const std::optional<FunctionDecl::ID>& function) {
                if (function) {
                    select_id(*function);
                }
            };
            for (const ir::SelectedFunctionFact& fact : program.selected_function_facts) {
                select(fact.function);
            }
            for (const VariableDecl& declaration : ast.pool<VariableDecl>()) {
                select(declaration.selected_constructor_id);
                select(declaration.selected_array_element_constructor_id);
                for (const ArrayElementInitializationPlan& element : declaration.array_element_initialization_plan) {
                    select_id(element.constructor_id);
                }
            }
            for (const FunctionDecl& declaration : ast.pool<FunctionDecl>()) {
                for (const BaseInitializationPlan& base : declaration.base_initialization_plan) {
                    select(base.selected_constructor_id);
                }
                for (const MemberInitializationPlan& member : declaration.member_initialization_plan) {
                    select(member.selected_constructor_id);
                }
            }

            for (const FunctionDecl::ID selected : selected_functions) {
                if (selected.index() >= ast.pool<FunctionDecl>().size()) {
                    continue;
                }
                const FunctionDecl& function = ast.pool<FunctionDecl>().at(selected.index());
                if (function.body_validation != FunctionBodyValidation::deferred || !function.template_parameters.empty()) {
                    continue;
                }
                const detail::FunctionEntityResolution entity_resolution = detail::resolve_function_entity(ast, selected);
                if (!function.class_method_origin || !function.owner_class ||
                    entity_resolution.state != detail::FunctionEntityResolutionState::available || !entity_resolution.entity ||
                    *entity_resolution.entity != function.class_method_origin->primary_entity) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, function.name_span,
                                                    entity_resolution.state == detail::FunctionEntityResolutionState::invalid
                                                        ? "Selected class-template member body has invalid specialization provenance"
                                                        : "Selected class-template member body has incomplete specialization provenance");
                    return false;
                }
                const auto owner_id = class_ids.find(*function.owner_class);
                const ir::Class* owner = owner_id == class_ids.end() ? nullptr : program.find_class(owner_id->second);
                if (owner == nullptr || !owner->primary_template) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, function.name_span,
                                                    "Selected class-template member body has no complete specialization identity");
                    return false;
                }
                const ir::Class* primary_class = program.find_class(*owner->primary_template);
                if (primary_class == nullptr || !primary_class->semantic_entity) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, function.name_span,
                                                    "Selected class-template member body has no stable primary class identity");
                    return false;
                }
                const FunctionDecl& source = ast.pool<FunctionDecl>().at(function.class_method_origin->source_function.index());
                detail::SemanticWorkKey key;
                key.kind = detail::SemanticWorkKind::class_method_body;
                key.entity = function.class_method_origin->primary_entity;
                key.primary_class = *primary_class->semantic_entity;
                for (const ir::Type::ID argument : owner->template_arguments) {
                    const auto canonical_argument = work_type_identity.canonical_key(argument);
                    if (!canonical_argument) {
                        diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, function.name_span,
                                                        "Could not establish a canonical class-template member identity");
                        return false;
                    }
                    key.class_arguments.push_back(*canonical_argument);
                }
                key.definition_lookup = LookupPoint{source.name_span.file, source.name_span.offset};
                std::vector<ir::Type::ID> function_arguments;
                function_arguments.reserve(function.template_arguments.size());
                for (const TypeSyntax& argument : function.template_arguments) {
                    function_arguments.push_back(work_type_identity.intern(argument));
                }
                const auto function_instance =
                    reserve_function_instance(key.entity, key.primary_class, owner->template_arguments, function_arguments, key.definition_lookup,
                                              function.class_method_origin->source_function, function.name_span, key.type_associated_owner);
                if (!function_instance) {
                    return false;
                }
                semantic_work.request(*function_instance, std::move(key), detail::DeferredMethodBodyRequest{selected}, function.name_span);
            }
            return diagnostics.errors.empty();
        };
        const auto enqueue_required_destructor_bodies = [&](const auto& analyzed_function_bodies) {
            detail::TypeIdentity work_type_identity(program, class_ids, interner);
            std::unordered_set<ir::Class::ID, ir::Class::ID::Hash> visited_classes;
            std::function<bool(ir::Type::ID, core::SourceSpan)> collect_type_dependencies;
            std::function<bool(ir::Class::ID, core::SourceSpan)> collect_class_dependencies;
            const auto enqueue_destructor = [&](ir::Class::ID class_id, FunctionDecl::ID destructor_id, core::SourceSpan use_span) {
                const FunctionDecl& destructor = ast.pool<FunctionDecl>().at(destructor_id.index());
                if (destructor.body_validation != FunctionBodyValidation::deferred) {
                    return true;
                }
                const detail::FunctionEntityResolution entity_resolution = detail::resolve_function_entity(ast, destructor_id);
                if (!destructor.class_method_origin || entity_resolution.state != detail::FunctionEntityResolutionState::available ||
                    !entity_resolution.entity || *entity_resolution.entity != destructor.class_method_origin->primary_entity) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, destructor.name_span,
                                                    entity_resolution.state == detail::FunctionEntityResolutionState::invalid
                                                        ? "Required class-template destructor has invalid specialization provenance"
                                                        : "Required class-template destructor has incomplete specialization provenance");
                    return false;
                }
                const ir::Class* class_record = program.find_class(class_id);
                const ir::Class* primary_class = class_record == nullptr          ? nullptr
                                                 : class_record->primary_template ? program.find_class(*class_record->primary_template)
                                                                                  : class_record;
                if (class_record == nullptr || primary_class == nullptr || !primary_class->semantic_entity) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, destructor.name_span,
                                                    "Required class-template destructor has no stable primary class identity");
                    return false;
                }
                detail::SemanticWorkKey key;
                key.kind = detail::SemanticWorkKind::class_method_body;
                key.entity = destructor.class_method_origin->primary_entity;
                key.primary_class = *primary_class->semantic_entity;
                for (const ir::Type::ID argument : class_record->template_arguments) {
                    const auto canonical_argument = work_type_identity.canonical_key(argument);
                    if (!canonical_argument) {
                        diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, destructor.name_span,
                                                        "Could not establish a canonical destructor specialization identity");
                        return false;
                    }
                    key.class_arguments.push_back(*canonical_argument);
                }
                const FunctionDecl& source = ast.pool<FunctionDecl>().at(destructor.class_method_origin->source_function.index());
                key.definition_lookup = LookupPoint{source.name_span.file, source.name_span.offset};
                const auto function_instance =
                    reserve_function_instance(key.entity, key.primary_class, class_record->template_arguments, {}, key.definition_lookup,
                                              destructor.class_method_origin->source_function, use_span, key.type_associated_owner);
                if (!function_instance) {
                    return false;
                }
                semantic_work.request(*function_instance, std::move(key), detail::DeferredMethodBodyRequest{destructor_id}, use_span);
                return true;
            };
            collect_class_dependencies = [&](ir::Class::ID class_id, core::SourceSpan use_span) {
                if (!visited_classes.insert(class_id).second) {
                    return true;
                }
                const ir::Class* class_record = program.find_class(class_id);
                if (class_record == nullptr || !class_record->is_complete || class_record->template_parameter_count != 0) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, use_span,
                                                    "A required destructor has no complete class specialization");
                    return false;
                }
                for (const ir::DestructionSubobject& subobject : class_record->destruction_plan.subobjects) {
                    if (!collect_type_dependencies(subobject.type, use_span)) {
                        return false;
                    }
                }
                if (class_record->destruction_plan.destructor &&
                    !enqueue_destructor(class_id, *class_record->destruction_plan.destructor, use_span)) {
                    return false;
                }
                return true;
            };
            collect_type_dependencies = [&](ir::Type::ID type_id, core::SourceSpan use_span) {
                const ir::Type* stored_type = program.find_type(type_id);
                if (stored_type == nullptr) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, use_span, "A destruction dependency has no semantic type");
                    return false;
                }
                const ir::Type type = *stored_type;
                if (type.pointer_depth != 0 || type.reference_kind != ReferenceKind::none || type.qualifiers.is_slice() || type.intrinsic_type) {
                    return true;
                }
                if (!type.array_extents.empty()) {
                    ir::Type element_type = type;
                    element_type.id = {};
                    element_type.array_extents.clear();
                    return collect_type_dependencies(program.intern_type(std::move(element_type)), use_span);
                }
                if (type.kind != ir::TypeKind::class_type || !type.class_type) {
                    return true;
                }
                return collect_class_dependencies(*type.class_type, use_span);
            };

            std::function<bool(Expr::ID, core::SourceSpan)> collect_statement_dependencies;
            collect_statement_dependencies = [&](Expr::ID statement, core::SourceSpan use_span) {
                if (ast.is<VariableDeclGroup>(statement)) {
                    for (const Expr::ID declaration : ast.get<VariableDeclGroup>(statement).declarations) {
                        if (!collect_statement_dependencies(declaration, use_span)) {
                            return false;
                        }
                    }
                } else if (ast.is<VariableDecl>(statement)) {
                    const VariableDecl& variable = ast.get<VariableDecl>(statement);
                    if (!collect_type_dependencies(work_type_identity.intern(variable.type), variable.name_span)) {
                        return false;
                    }
                } else if (ast.is<BlockStmt>(statement)) {
                    for (const Expr::ID nested : ast.get<BlockStmt>(statement).statements) {
                        if (!collect_statement_dependencies(nested, use_span)) {
                            return false;
                        }
                    }
                } else if (ast.is<IfStmt>(statement)) {
                    const IfStmt& selection = ast.get<IfStmt>(statement);
                    if (!collect_statement_dependencies(selection.then_branch, use_span) ||
                        (selection.else_branch && !collect_statement_dependencies(*selection.else_branch, use_span))) {
                        return false;
                    }
                } else if (ast.is<WhileStmt>(statement)) {
                    return collect_statement_dependencies(ast.get<WhileStmt>(statement).body, use_span);
                } else if (ast.is<DoWhileStmt>(statement)) {
                    return collect_statement_dependencies(ast.get<DoWhileStmt>(statement).body, use_span);
                } else if (ast.is<ForStmt>(statement)) {
                    const ForStmt& loop = ast.get<ForStmt>(statement);
                    if ((loop.initializer && !collect_statement_dependencies(*loop.initializer, use_span)) ||
                        !collect_statement_dependencies(loop.body, use_span)) {
                        return false;
                    }
                } else if (ast.is<SwitchStmt>(statement)) {
                    for (const SwitchStmt::Clause& clause : ast.get<SwitchStmt>(statement).clauses) {
                        for (const Expr::ID nested : clause.statements) {
                            if (!collect_statement_dependencies(nested, use_span)) {
                                return false;
                            }
                        }
                    }
                }
                return true;
            };

            for (const FunctionDecl::ID function_id : analyzed_function_bodies) {
                if (!function_id || function_id.index() >= ast.pool<FunctionDecl>().size()) {
                    continue;
                }
                const FunctionDecl& function = ast.pool<FunctionDecl>().at(function_id.index());
                for (const Expr::ID statement : function.body) {
                    if (!collect_statement_dependencies(statement, function.name_span)) {
                        return false;
                    }
                }
            }
            return diagnostics.errors.empty();
        };
        while (true) {
            program = ir::Program{};
            class_ids.clear();
            for (usize index = 0; index < class_declarations.size(); ++index) {
                const ClassDecl& declaration = class_declarations[index];
                const std::string name(interner.find(declaration.name));
                std::optional<ClassEntity::ID> semantic_entity;
                if (const auto found = class_entities.find(declaration.symbol); found != class_entities.end()) {
                    semantic_entity = found->second;
                } else if (declaration.specialization_origin) {
                    if (const auto primary = class_entities.find(declaration.specialization_origin); primary != class_entities.end()) {
                        semantic_entity = primary->second;
                        class_entities.emplace(declaration.symbol, *semantic_entity);
                    }
                } else if (class_entities.size() < std::numeric_limits<u32>::max()) {
                    semantic_entity = ClassEntity::ID{static_cast<u32>(class_entities.size() + 1)};
                    class_entities.emplace(declaration.symbol, *semantic_entity);
                }
                auto found = class_ids.find(declaration.symbol);
                if (found == class_ids.end()) {
                    const ir::Class::ID id{static_cast<u32>(program.classes.size() + 1)};
                    program.classes.push_back(ir::Class{id,
                                                        declaration.symbol,
                                                        name,
                                                        Expr::ID{CinnabarAST::kind<ClassDecl>(), Expr::Index{static_cast<u32>(index + 1)}},
                                                        declaration.is_definition,
                                                        {}});
                    program.classes.back().template_parameter_count = declaration.template_parameters.size();
                    program.classes.back().semantic_entity = semantic_entity;
                    class_ids.emplace(declaration.symbol, id);
                } else if (declaration.is_definition) {
                    ir::Class& class_type = program.classes[found->second.index()];
                    if (!class_type.is_complete) {
                        class_type.syntax_declaration = Expr::ID{CinnabarAST::kind<ClassDecl>(), Expr::Index{static_cast<u32>(index + 1)}};
                        class_type.is_complete = true;
                        class_type.template_parameter_count = declaration.template_parameters.size();
                    }
                    if (!class_type.semantic_entity) {
                        class_type.semantic_entity = semantic_entity;
                    }
                }
            }

            diagnostics = detail::specialize_class_template_types(ast, tokens, program, class_ids, instantiated_class_specializations,
                                                                  declaration_visibility, source_declarations, declaration_scopes);
            if (!diagnostics.errors.empty()) {
                break;
            }

            for (ir::Class& class_type : program.classes) {
                if (!class_type.is_complete || class_type.template_parameter_count != 0) {
                    continue;
                }
                class_type.bases.clear();
                const ClassDecl& syntax = ast.get<ClassDecl>(class_type.syntax_declaration);
                for (const BaseClassDecl& base : syntax.base_classes) {
                    const auto base_id = class_ids.find(base.type.symbol);
                    if (base_id != class_ids.end()) {
                        class_type.bases.push_back(ir::ClassBase{base_id->second, base.access == MemberAccess::public_access});
                    }
                }
            }

            if (!detail::prepare_class_layouts_and_destruction(ast, interner, class_ids, program, diagnostics)) {
                break;
            }

            std::vector<detail::TemplateInstantiationRequest> instantiations;
            std::unordered_set<FunctionDecl::ID, FunctionDecl::ID::Hash> analyzed_function_bodies;
            diagnostics = detail::analyze_semantics(ast, tokens, program, class_ids, instantiations, analyzed_function_bodies,
                                                   declaration_visibility);
            if (!diagnostics.errors.empty()) {
                break;
            }

            for (detail::SemanticWorkItem& item : semantic_work.items()) {
                if (item.key.kind != detail::SemanticWorkKind::function_template &&
                    item.key.kind != detail::SemanticWorkKind::member_function_template &&
                    item.state == detail::SemanticWorkState::materialized && item.materialized_function &&
                    analyzed_function_bodies.contains(item.materialized_function)) {
                    item.state = detail::SemanticWorkState::analyzed;
                    if (ir::FunctionInstance* function_instance = program.find_function_instance(item.function_instance)) {
                        function_instance->state = ir::FunctionInstance::State::semantically_validated;
                    }
                }
            }

            for (detail::TemplateInstantiationRequest& instantiation : instantiations) {
                detail::SemanticWorkKey key;
                key.kind = instantiation.class_member_template ? detail::SemanticWorkKind::member_function_template
                                                               : detail::SemanticWorkKind::function_template;
                key.entity = instantiation.entity;
                key.primary_class = instantiation.primary_class;
                key.class_arguments = instantiation.class_arguments;
                key.function_arguments = instantiation.canonical_arguments;
                key.type_associated_owner = instantiation.type_associated_owner;
                key.definition_lookup = instantiation.definition_lookup;
                FunctionDecl::ID source_function = instantiation.origin;
                if (source_function && source_function.index() < ast.pool<FunctionDecl>().size()) {
                    const FunctionDecl& source = ast.pool<FunctionDecl>().at(source_function.index());
                    if (source.class_method_origin) {
                        source_function = source.class_method_origin->source_function;
                    }
                }
                const auto function_instance =
                    reserve_function_instance(instantiation.entity, instantiation.primary_class, instantiation.class_type_arguments,
                                              instantiation.type_arguments, instantiation.definition_lookup, source_function, instantiation.use_span,
                                              instantiation.type_associated_owner);
                if (!function_instance) {
                    break;
                }
                semantic_work.request(*function_instance, std::move(key), instantiation, instantiation.use_span);
            }
            if (!diagnostics.errors.empty()) {
                break;
            }
            if (!enqueue_selected_method_bodies() || !enqueue_required_destructor_bodies(analyzed_function_bodies)) {
                break;
            }

            while (semantic_work.has_pending()) {
                const std::vector<usize> pending_work = semantic_work.pending_items();
                const usize pending_function_templates = static_cast<usize>(std::count_if(
                    pending_work.begin(), pending_work.end(), [&](usize index) {
                        return semantic_work.at(index).key.kind == detail::SemanticWorkKind::function_template ||
                               semantic_work.at(index).key.kind == detail::SemanticWorkKind::member_function_template;
                    }));
                if (instantiated_functions + pending_function_templates > 256) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, core::SourceSpan(), "Template instantiation limit exceeded");
                    break;
                }

                const usize index = pending_work.front();
                detail::SemanticWorkItem& item = semantic_work.at(index);
                item.state = detail::SemanticWorkState::in_progress;
                if (ir::FunctionInstance* function_instance = program.find_function_instance(item.function_instance)) {
                    function_instance->state = ir::FunctionInstance::State::semantic_analysis;
                }
                std::vector<detail::TemplateInstantiationRequest> body_instantiations;
                if (auto* instantiation = std::get_if<detail::TemplateInstantiationRequest>(&item.payload)) {
                    const FunctionDecl::ID source_function{static_cast<u32>(instantiation->source_declaration.index.index() + 1)};
                    item.materialized_function = source_function;
                    const detail::ActiveFunctionInstanceContext active_context{source_function, item.function_instance,
                                                                               &instantiation->substitution, &instantiation->arguments};
                    reset_semantic_annotations();
                    diagnostics = detail::analyze_semantics(ast, tokens, program, class_ids, body_instantiations,
                                                            analyzed_function_bodies, declaration_visibility, &active_context);
                    if (diagnostics.errors.empty() && analyzed_function_bodies.contains(source_function)) {
                        item.state = detail::SemanticWorkState::analyzed;
                        if (ir::FunctionInstance* function_instance = program.find_function_instance(item.function_instance)) {
                            function_instance->state = ir::FunctionInstance::State::semantically_validated;
                        }
                    } else if (diagnostics.errors.empty()) {
                        diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, instantiation->use_span,
                                                        "A function instance body was not analyzed to completion");
                        item.state = detail::SemanticWorkState::failed;
                    }
                    ++instantiated_functions;
                } else if (auto* method_body = std::get_if<detail::DeferredMethodBodyRequest>(&item.payload)) {
                    ast.pool<FunctionDecl>().at(method_body->specialized_function.index()).body_validation = FunctionBodyValidation::eager;
                    item.materialized_function = method_body->specialized_function;
                    reset_semantic_annotations();
                    diagnostics = detail::analyze_semantics(ast, tokens, program, class_ids, body_instantiations,
                                                            analyzed_function_bodies, declaration_visibility);
                    if (diagnostics.errors.empty() && analyzed_function_bodies.contains(item.materialized_function)) {
                        item.state = detail::SemanticWorkState::analyzed;
                        if (ir::FunctionInstance* function_instance = program.find_function_instance(item.function_instance)) {
                            function_instance->state = ir::FunctionInstance::State::semantically_validated;
                        }
                    } else if (diagnostics.errors.empty()) {
                        diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, item.use_span,
                                                        "A deferred method body was not analyzed to completion");
                        item.state = detail::SemanticWorkState::failed;
                    }
                }
                if (!diagnostics.errors.empty()) {
                    break;
                }

                for (detail::TemplateInstantiationRequest& instantiation : body_instantiations) {
                    detail::SemanticWorkKey key;
                    key.kind = instantiation.class_member_template ? detail::SemanticWorkKind::member_function_template
                                                                   : detail::SemanticWorkKind::function_template;
                    key.entity = instantiation.entity;
                    key.primary_class = instantiation.primary_class;
                    key.class_arguments = instantiation.class_arguments;
                    key.function_arguments = instantiation.canonical_arguments;
                    key.type_associated_owner = instantiation.type_associated_owner;
                    key.definition_lookup = instantiation.definition_lookup;
                    FunctionDecl::ID source_function = instantiation.origin;
                    if (source_function && source_function.index() < ast.pool<FunctionDecl>().size()) {
                        const FunctionDecl& source = ast.pool<FunctionDecl>().at(source_function.index());
                        if (source.class_method_origin) {
                            source_function = source.class_method_origin->source_function;
                        }
                    }
                    const auto function_instance =
                        reserve_function_instance(instantiation.entity, instantiation.primary_class, instantiation.class_type_arguments,
                                                  instantiation.type_arguments, instantiation.definition_lookup, source_function,
                                                  instantiation.use_span, instantiation.type_associated_owner);
                    if (!function_instance) {
                        break;
                    }
                    semantic_work.request(*function_instance, std::move(key), instantiation, instantiation.use_span);
                }
                if (!diagnostics.errors.empty() || !enqueue_selected_method_bodies() ||
                    !enqueue_required_destructor_bodies(analyzed_function_bodies)) {
                    break;
                }
            }
            if (!diagnostics.errors.empty()) {
                break;
            }
            const auto unverified_body =
                std::find_if(semantic_work.items().begin(), semantic_work.items().end(),
                             [](const detail::SemanticWorkItem& item) { return item.state == detail::SemanticWorkState::materialized; });
            if (unverified_body != semantic_work.items().end()) {
                const FunctionDecl& function = ast.pool<FunctionDecl>().at(unverified_body->materialized_function.index());
                diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, function.name_span,
                                                "A selected function body was not analyzed to completion");
                break;
            }
            break;
        }

        detail::TypeIdentity type_identity(program, class_ids, interner);
        const auto intern_type = [&](const TypeSyntax& syntax) { return type_identity.intern(syntax); };

        const auto& functions = ast.pool<FunctionDecl>();
        program.functions.reserve(functions.size());
        for (usize index = 0; index < functions.size(); ++index) {
            const FunctionDecl& declaration = functions[index];
            ir::Function function;
            function.id = FunctionDecl::ID{static_cast<u32>(index + 1)};
            function.syntax_declaration = Expr::ID{CinnabarAST::kind<FunctionDecl>(), Expr::Index{static_cast<u32>(index + 1)}};
            const detail::FunctionEntityResolution entity_resolution = detail::resolve_function_entity(ast, function.id);
            if (entity_resolution.state == detail::FunctionEntityResolutionState::available) {
                function.entity = entity_resolution.entity;
            }
            const ir::Class* owner_class_record = nullptr;
            if (declaration.owner_class) {
                const auto owner = class_ids.find(*declaration.owner_class);
                owner_class_record = owner == class_ids.end() ? nullptr : program.find_class(owner->second);
            }
            const bool depends_on_class_parameters = owner_class_record != nullptr && owner_class_record->template_parameter_count != 0 &&
                                                     !declaration.class_method_origin;
            function.is_template = !declaration.template_parameters.empty() || depends_on_class_parameters;
            function.template_parameters.reserve(declaration.template_parameters.size());
            function.default_type_arguments.reserve(declaration.template_parameters.size());
            for (const TemplateParameterDecl& parameter : declaration.template_parameters) {
                function.template_parameters.push_back(parameter.id);
                if (parameter.default_type) {
                    function.default_type_arguments.push_back(program.make_type_pattern(intern_type(*parameter.default_type)));
                } else {
                    function.default_type_arguments.push_back(std::nullopt);
                }
            }
            function.has_constraint = declaration.constraint.has_value();
            if (const auto constraint = program.resolved_function_constraints.find(function.id);
                constraint != program.resolved_function_constraints.end()) {
                function.constraint = constraint->second;
            }
            function.link_name = declaration.link_name(interner);
            function.link_name += declaration.constraint_link_suffix;
            if (declaration.is_constructor()) {
                ir::ConstructorContract contract;
                contract.direct_failures.reserve(declaration.constructor_failures.size());
                contract.direct_failure_patterns.reserve(declaration.constructor_failures.size());
                for (const TypeSyntax& failure : declaration.constructor_failures) {
                    const ir::Type::ID failure_type = intern_type(failure);
                    contract.direct_failures.push_back(failure_type);
                    if (const auto pattern = program.make_type_pattern(failure_type)) {
                        contract.direct_failure_patterns.push_back(*pattern);
                    }
                }
                function.contract = std::move(contract);
            } else {
                ir::OrdinaryResultContract contract;
                if (declaration.return_alternatives.empty()) {
                    contract.type = intern_type(declaration.return_type);
                } else {
                    ir::Type tagged_result;
                    tagged_result.kind = ir::TypeKind::tagged_result;
                    tagged_result.result_alternatives.reserve(declaration.return_alternatives.size() + 1);
                    tagged_result.result_alternatives.push_back(intern_type(declaration.return_type));
                    for (const TypeSyntax& alternative : declaration.return_alternatives) {
                        tagged_result.result_alternatives.push_back(intern_type(alternative));
                    }
                    std::unordered_set<ir::Type::ID, ir::Type::ID::Hash> distinct_alternatives;
                    for (usize alternative_index = 0; alternative_index < tagged_result.result_alternatives.size(); ++alternative_index) {
                        const ir::Type::ID alternative_id = tagged_result.result_alternatives[alternative_index];
                        const ir::Type* alternative = program.find_type(alternative_id);
                        const core::SourceSpan span = declaration.name_span;
                        if (!distinct_alternatives.insert(alternative_id).second) {
                            diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, span,
                                                            "Alternative return types must be distinct semantic types");
                        }
                        if (alternative != nullptr && alternative->reference_kind == ReferenceKind::temporary) {
                            diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, span,
                                                            "A temporary reference cannot be a function return alternative");
                        }
                    }
                    contract.type = program.intern_type(std::move(tagged_result));
                }
                if (const auto pattern = program.make_type_pattern(contract.type)) {
                    contract.pattern = *pattern;
                }
                function.contract = std::move(contract);
            }
            function.return_discardability = declaration.return_discardability;
            function.is_definition = declaration.is_definition() && declaration.body_validation == FunctionBodyValidation::eager;
            function.is_variadic = declaration.is_variadic;
            function.has_object_parameter = declaration.has_object_parameter;
            function.object_is_mutable = declaration.object_is_mutable;
            function.parameters.reserve(declaration.parameters.size());
            for (usize parameter_index = 0; parameter_index < declaration.parameters.size(); ++parameter_index) {
                const FunctionParameter& parameter = declaration.parameters[parameter_index];
                const bool object_parameter = declaration.has_object_parameter && parameter_index == 0;
                function.parameters.push_back(ir::Parameter{
                    intern_type(parameter.type), std::string(interner.find(parameter.name)),
                    object_parameter ? declaration.object_is_mutable : detail::requires_mutable_access(parameter.type), object_parameter});
                if (const auto pattern = program.make_type_pattern(function.parameters.back().type)) {
                    function.parameter_patterns.push_back(*pattern);
                }
            }
            program.functions.push_back(std::move(function));
        }

        // Every concrete definition has an instance identity, including ordinary
        // functions that were not reached through a selected call. Backends and
        // body lowering can therefore operate on one uniform function table.
        for (const ir::Function& function : program.functions) {
            if (!function.is_definition || function.is_template || !function.entity) {
                continue;
            }
            const FunctionDecl& declaration = functions.at(function.id.index());
            FunctionDecl::ID source_declaration = function.id;
            if (declaration.class_method_origin) {
                source_declaration = declaration.class_method_origin->source_function;
            }

            ir::CanonicalFunctionInstanceKey key;
            key.entity = *function.entity;
            key.definition_lookup = LookupPoint{declaration.name_span.file, declaration.name_span.offset};
            if (declaration.type_associated_owner) {
                const auto owner = ir::canonical_type_key(program, intern_type(*declaration.type_associated_owner));
                if (owner) {
                    key.type_associated_owner = *owner;
                }
            }
            if (declaration.owner_class) {
                const auto class_id = class_ids.find(*declaration.owner_class);
                const ir::Class* class_record = class_id == class_ids.end() ? nullptr : program.find_class(class_id->second);
                if (class_record != nullptr) {
                    for (const ir::Type::ID argument : class_record->template_arguments) {
                        const auto canonical_argument = ir::canonical_type_key(program, argument);
                        if (canonical_argument) {
                            key.class_arguments.push_back(*canonical_argument);
                        }
                    }
                    const ir::Class* primary = class_record->primary_template ? program.find_class(*class_record->primary_template) : class_record;
                    if (primary != nullptr && primary->semantic_entity) {
                        key.primary_class = *primary->semantic_entity;
                    }
                }
            }
            for (const TypeSyntax& argument : declaration.template_arguments) {
                const auto canonical_argument = ir::canonical_type_key(program, intern_type(argument));
                if (canonical_argument) {
                    key.template_arguments.push_back(*canonical_argument);
                }
            }

            const auto instance_id = program.get_or_create_function_instance(std::move(key), source_declaration);
            if (!instance_id) {
                diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, declaration.name_span,
                                                "Could not reserve the canonical function instance");
                continue;
            }
            ir::FunctionInstance* instance = program.find_function_instance(*instance_id);
            if (instance != nullptr) {
                instance->link_name = function.link_name;
            }
            if (instance != nullptr && !instance->signature) {
                const ir::TypeSubstitution no_substitution;
                if (!program.resolve_function_instance_signature(*instance_id, function, no_substitution)) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, declaration.name_span,
                                                    "Could not resolve the canonical function instance signature");
                }
            }
            if (instance != nullptr && declaration.is_definition() && declaration.body_validation == FunctionBodyValidation::eager) {
                instance->state = ir::FunctionInstance::State::semantically_validated;
            }
        }

        for (detail::SemanticWorkItem& item : semantic_work.items()) {
            const auto* instantiation = std::get_if<detail::TemplateInstantiationRequest>(&item.payload);
            if (instantiation == nullptr || item.state != detail::SemanticWorkState::analyzed) {
                continue;
            }
            const FunctionDecl::ID source_function{static_cast<u32>(instantiation->source_declaration.index.index() + 1)};
            const ir::Function* source_signature = program.find_function(source_function);
            ir::FunctionInstance* instance = program.find_function_instance(item.function_instance);
            if (source_signature == nullptr || instance == nullptr) {
                diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, instantiation->use_span,
                                                "A canonical function instance has no source signature");
                continue;
            }
            ir::TypeSubstitution bindings;
            for (const auto& [parameter, argument] : instantiation->substitution) {
                bindings.emplace(parameter, intern_type(argument));
            }
            if (!program.resolve_function_instance_signature(item.function_instance, *source_signature, bindings)) {
                diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, instantiation->use_span,
                                                "Could not resolve the canonical function instance signature");
                continue;
            }
            instance->link_name = instantiation->link_name;
        }

        const auto same_logical_signature = [&program](const ir::FunctionInstance::Signature& left,
                                               const ir::FunctionInstance::Signature& right) {
            if (left.is_variadic != right.is_variadic || left.parameters.size() != right.parameters.size() ||
                left.contract.index() != right.contract.index()) {
                return false;
            }
            for (usize index = 0; index < left.parameters.size(); ++index) {
                const ir::Parameter& a = left.parameters[index];
                const ir::Parameter& b = right.parameters[index];
                if (a.type != b.type || a.requires_mutable_access != b.requires_mutable_access || a.is_object_parameter != b.is_object_parameter) {
                    return false;
                }
            }
            if (const auto* a = std::get_if<ir::OrdinaryResultContract>(&left.contract)) {
                const auto& b = std::get<ir::OrdinaryResultContract>(right.contract);
                if (a->type != b.type) {
                    return false;
                }
                const ir::Type* a_type = program.find_type(a->type);
                const ir::Type* b_type = program.find_type(b.type);
                if (a_type == nullptr || b_type == nullptr || a_type->kind != b_type->kind) {
                    return false;
                }
                return a_type->kind != ir::TypeKind::tagged_result ||
                       a_type->result_alternatives == b_type->result_alternatives;
            }
            const auto& a = std::get<ir::ConstructorContract>(left.contract);
            const auto& b = std::get<ir::ConstructorContract>(right.contract);
            return a.direct_failures == b.direct_failures &&
                   a.effective_failures_complete == b.effective_failures_complete;
        };
        for (const ir::SelectedFunctionFact& fact : program.selected_function_facts) {
            if (!fact.target_key || !fact.resolved_signature) {
                continue;
            }
            const ir::FunctionInstance* target = program.find_function_instance(*fact.target_key);
            if (target == nullptr || !target->signature) {
                continue;
            }
            if (!same_logical_signature(*fact.resolved_signature, *target->signature)) {
                diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, fact.syntax_expression.span,
                                                "The selected callable signature disagrees with its canonical function instance");
            }
        }

        // Selected non-template callables without a definition still receive a
        // canonical declaration-only instance. Lowering never has to recover a
        // target from the selected source declaration or its LLVM link name.
        for (const ir::SelectedFunctionFact& fact : program.selected_function_facts) {
            if (!fact.target_key || program.find_function_instance(*fact.target_key) != nullptr ||
                !fact.target_key->template_arguments.empty() || !fact.target_key->class_arguments.empty()) {
                continue;
            }
            const ir::Function* source = nullptr;
            for (const ir::Function& candidate : program.functions) {
                if (!candidate.entity || *candidate.entity != fact.target_key->entity || candidate.is_template) {
                    continue;
                }
                const FunctionDecl& declaration = ast.pool<FunctionDecl>().at(candidate.id.index());
                if (declaration.name_span.file == fact.target_key->definition_lookup.file &&
                    declaration.name_span.offset == fact.target_key->definition_lookup.offset) {
                    source = &candidate;
                    break;
                }
            }
            if (source == nullptr) {
                continue;
            }
            const auto instance_id = program.get_or_create_function_instance(*fact.target_key, source->id);
            ir::FunctionInstance* instance = instance_id ? program.find_function_instance(*instance_id) : nullptr;
            if (instance == nullptr) {
                diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, fact.syntax_expression.span,
                                                "Could not reserve the exact selected callable instance");
                continue;
            }
            instance->link_name = source->link_name;
            if (!instance->signature) {
                const ir::TypeSubstitution no_substitution;
                if (!program.resolve_function_instance_signature(*instance_id, *source, no_substitution)) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, fact.syntax_expression.span,
                                                    "Could not resolve the exact selected callable signature");
                }
            }
        }

        for (ir::FunctionInstance& instance : program.function_instances) {
            if (!diagnostics.errors.empty()) {
                break;
            }
            if (instance.state != ir::FunctionInstance::State::semantically_validated || instance.body() != nullptr) {
                continue;
            }
            const FunctionDecl& source = ast.pool<FunctionDecl>().at(instance.source_declaration.index());
            instance.state = ir::FunctionInstance::State::body_lowering;
            auto body = ir::lower_function_body(ast, interner, program, instance);
            if (!body) {
                diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, source.name_span,
                                                "This function instance has no monomorphic CFG lowering yet");
                instance.state = ir::FunctionInstance::State::failed;
                continue;
            }
            const ir::FunctionBodyVerificationReport verification = ir::verify_function_body_structure(program, *body);
            if (!verification.fully_verified()) {
                for (const ir::VerificationIssue& issue : verification.issues) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, issue.source_span,
                                                    "Lowered function IR is invalid: " + issue.message);
                }
                for (const std::string& unsupported : verification.unsupported_checks) {
                    diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, source.name_span,
                                                    "IR verification is incomplete: " + unsupported);
                }
                instance.state = ir::FunctionInstance::State::failed;
                continue;
            }
            instance.set_body(std::make_shared<ir::FunctionBody>(std::move(*body)));
            instance.state = ir::FunctionInstance::State::complete;
        }
    }

} // namespace intermediate
