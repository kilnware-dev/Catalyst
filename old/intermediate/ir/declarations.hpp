#pragma once

#include "core/identifier.hpp"
#include "intermediate/ast.hpp"
#include "intermediate/declaration_identity.hpp"
#include "intermediate/expr/function_decl.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace intermediate::ir {

    struct Class;
    struct Concept;

    enum class TypeKind { builtin, class_type, intrinsic, template_parameter, tagged_result, unresolved, null_pointer };

    struct Type {
        using ID = identifier<Type>;

        ID id;
        TypeKind kind = TypeKind::unresolved;
        core::BuiltinType builtin = core::BuiltinType::none;
        frontend::Token::Symbol unresolved_name;
        std::optional<identifier<Class>> class_type;
        std::optional<IntrinsicTypeId> intrinsic_type;
        std::optional<TemplateParameterId> template_parameter;
        std::vector<ID> type_arguments;
        std::vector<ID> result_alternatives;
        usize pointer_depth = 0;
        ReferenceKind reference_kind = ReferenceKind::none;
        TypeQualifiers qualifiers;
        std::vector<usize> array_extents;
    };

    struct TypeHash {
        usize operator()(const Type& type) const noexcept {
            usize result = 0;
            combine(result, static_cast<usize>(type.kind));
            combine(result, static_cast<usize>(type.builtin));
            combine(result, frontend::Token::Symbol::Hash{}(type.unresolved_name));
            combine(result, type.class_type ? identifier<Class>::Hash{}(*type.class_type) : 0);
            combine(result, type.intrinsic_type ? std::hash<IntrinsicTypeId>{}(*type.intrinsic_type) : 0);
            combine(result, type.template_parameter ? TemplateParameterId::Hash{}(*type.template_parameter) : 0);
            for (const Type::ID argument : type.type_arguments) {
                combine(result, Type::ID::Hash{}(argument));
            }
            combine(result, type.result_alternatives.size());
            for (const Type::ID alternative : type.result_alternatives) {
                combine(result, Type::ID::Hash{}(alternative));
            }
            combine(result, type.pointer_depth);
            combine(result, static_cast<usize>(type.reference_kind));
            combine(result, static_cast<usize>(type.qualifiers.object_constness));
            combine(result, static_cast<usize>(type.qualifiers.access));
            combine(result, static_cast<usize>(type.qualifiers.shape));
            for (const usize extent : type.array_extents) {
                combine(result, extent);
            }
            return result;
        }

      private:
        static void combine(usize& seed, usize value) noexcept { seed ^= value + static_cast<usize>(0x9e3779b9) + (seed << 6) + (seed >> 2); }
    };

    struct TypeEqual {
        bool operator()(const Type& left, const Type& right) const noexcept {
            return left.kind == right.kind && left.builtin == right.builtin && left.unresolved_name == right.unresolved_name &&
                   left.class_type == right.class_type && left.intrinsic_type == right.intrinsic_type &&
                   left.template_parameter == right.template_parameter && left.type_arguments == right.type_arguments &&
                   left.result_alternatives == right.result_alternatives && left.pointer_depth == right.pointer_depth &&
                   left.reference_kind == right.reference_kind && left.qualifiers.object_constness == right.qualifiers.object_constness &&
                   left.qualifiers.access == right.qualifiers.access && left.array_extents == right.array_extents &&
                   left.qualifiers.shape == right.qualifiers.shape;
        }
    };

    struct TypePattern {
        std::variant<Type::ID, TemplateParameterId> base;
        std::vector<TypePattern> type_arguments;
        std::vector<TypePattern> result_alternatives;
        usize pointer_depth = 0;
        ReferenceKind reference_kind = ReferenceKind::none;
        std::optional<TypeQualifiers> qualifiers;
        std::vector<usize> array_extents;

        bool operator==(const TypePattern&) const = default;
    };

    struct OperationRequirement {
        enum class Kind { function, operator_overload };

        Kind kind = Kind::function;
        frontend::Token::Symbol name{};
        std::optional<frontend::Token::Kind> operator_kind;
        std::optional<TypePattern> member_owner;
        std::optional<TypeSyntax> source_member_owner;
        std::optional<frontend::Token::Symbol> namespace_owner;
        std::vector<TypePattern> parameter_types;
        std::vector<TypeSyntax> source_parameter_types;
        std::optional<TypePattern> return_type;
        std::optional<TypeSyntax> source_return_type;
        std::vector<TypePattern> return_alternatives;
        std::vector<TypeSyntax> source_return_alternatives;
        core::SourceSpan span{};
    };

    struct Concept {
        using ID = identifier<Concept>;

        ID id;
        frontend::Token::Symbol name{};
        Expr::ID syntax_declaration;
        core::SourceSpan declaration_span{};
        std::vector<TemplateParameterId> template_parameters;
        std::vector<std::optional<TypePattern>> default_type_arguments;
        std::vector<OperationRequirement> requirements;
    };

    struct ConceptPredicate {
        Concept::ID concept_id;
        std::vector<TypePattern> type_arguments;
        std::vector<TypeSyntax> source_type_arguments;
        core::SourceSpan span{};
    };

    struct ConstraintFormula {
        enum class Kind { predicate, conjunction, disjunction };

        Kind kind = Kind::predicate;
        std::optional<ConceptPredicate> predicate;
        std::shared_ptr<ConstraintFormula> left;
        std::shared_ptr<ConstraintFormula> right;
        core::SourceSpan span{};
    };

    using TypeSubstitution = std::unordered_map<TemplateParameterId, Type::ID, TemplateParameterId::Hash>;

    struct ClassField {
        std::string name;
        Type::ID type;
        bool is_static = false;
    };

    enum class DefaultInitializationZeroKind : unsigned char { boolean_false, integer_zero, floating_positive_zero, null_pointer };

    struct DefaultInitializationAction {
        std::vector<usize> field_path;
        Type::ID type;
        DefaultInitializationZeroKind zero_kind = DefaultInitializationZeroKind::integer_zero;

        bool operator==(const DefaultInitializationAction&) const = default;
    };

    struct ClassBase {
        identifier<Class> class_type;
        bool is_public = false;
    };

    struct DestructionSubobject {
        Type::ID type;
        usize layout_index = 0;
    };

    struct ClassDestructionPlan {
        std::optional<FunctionDecl::ID> destructor;
        std::optional<identifier<struct FunctionInstance>> destructor_instance;
        // Children are stored in the order they are destroyed after the class destructor.
        std::vector<DestructionSubobject> subobjects;
        bool requires_destruction = false;
    };

    struct Class {
        using ID = identifier<Class>;

        ID id;
        frontend::Token::Symbol symbol;
        std::string name;
        Expr::ID syntax_declaration;
        bool is_complete = false;
        std::vector<ClassField> fields;
        usize template_parameter_count = 0;
        std::optional<ID> primary_template;
        std::vector<Type::ID> template_arguments;
        std::vector<ClassBase> bases;
        ClassDestructionPlan destruction_plan;
        bool trivial_memberwise_default_init = false;
        std::vector<DefaultInitializationAction> default_initialization_actions;
        std::optional<ClassEntity::ID> semantic_entity;
    };

    struct Parameter {
        Type::ID type;
        std::string source_name;
        bool requires_mutable_access = false;
        bool is_object_parameter = false;
    };

    struct OrdinaryResultContract {
        Type::ID type;
        TypePattern pattern;
    };

    struct ConstructorContract {
        std::vector<Type::ID> direct_failures;
        std::vector<TypePattern> direct_failure_patterns;
        std::vector<Type::ID> effective_failures;
        std::vector<TypePattern> effective_failure_patterns;
        bool effective_failures_complete = false;
    };

    using FunctionContract = std::variant<OrdinaryResultContract, ConstructorContract>;

    struct Function {
        FunctionDecl::ID id;
        Expr::ID syntax_declaration;
        std::optional<FunctionEntity::ID> entity;
        bool is_template = false;
        std::string link_name;
        FunctionContract contract = OrdinaryResultContract{};
        ExpressionDiscardability return_discardability = ExpressionDiscardability::requires_explicit_discard;
        std::vector<Parameter> parameters;
        std::vector<TypePattern> parameter_patterns;
        std::vector<TemplateParameterId> template_parameters;
        std::vector<std::optional<TypePattern>> default_type_arguments;
        bool has_constraint = false;
        std::optional<ConstraintFormula> constraint;
        bool is_definition = false;
        bool is_variadic = false;
        bool c_linkage = false;
        bool has_object_parameter = false;
        bool object_is_mutable = false;
    };

    // Structural semantic identities used for specialization lookup. These
    // deliberately do not depend on allocation-order TypeIds.
    struct CanonicalTypeKey {
        TypeKind kind = TypeKind::unresolved;
        core::BuiltinType builtin = core::BuiltinType::none;
        std::optional<ClassEntity::ID> class_entity;
        std::optional<IntrinsicTypeId> intrinsic_type;
        std::optional<TemplateParameterId> template_parameter;
        usize pointer_depth = 0;
        ReferenceKind reference_kind = ReferenceKind::none;
        TypeQualifiers qualifiers;
        std::vector<usize> array_extents;
        std::vector<CanonicalTypeKey> type_arguments;
        std::vector<CanonicalTypeKey> class_arguments;
        std::vector<CanonicalTypeKey> result_alternatives;

        bool operator==(const CanonicalTypeKey&) const = default;

        struct Hash {
            usize operator()(const CanonicalTypeKey& key) const noexcept;
        };
    };

    struct CanonicalFunctionInstanceKey {
        FunctionEntity::ID entity;
        std::optional<ClassEntity::ID> primary_class;
        std::optional<CanonicalTypeKey> type_associated_owner;
        std::vector<CanonicalTypeKey> class_arguments;
        std::vector<CanonicalTypeKey> template_arguments;
        LookupPoint definition_lookup;

        bool operator==(const CanonicalFunctionInstanceKey&) const = default;

        struct Hash {
            usize operator()(const CanonicalFunctionInstanceKey& key) const noexcept;
        };
    };

} // namespace intermediate::ir
