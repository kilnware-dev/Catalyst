#pragma once

#include "core/identifier.hpp"
#include "intermediate/ast.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace intermediate::ir {

    using TypeId = identifier<struct TypeIdTag>;
    using ClassId = identifier<struct ClassIdTag>;
    using ConceptId = identifier<struct ConceptIdTag>;

    enum class TypeKind { builtin, class_type, intrinsic, template_parameter, unresolved };

    struct Type {
        TypeId id;
        TypeKind kind = TypeKind::unresolved;
        core::BuiltinType builtin = core::BuiltinType::none;
        frontend::Token::Symbol unresolved_name;
        std::optional<ClassId> class_type;
        std::optional<IntrinsicTypeId> intrinsic_type;
        std::optional<TemplateParameterId> template_parameter;
        std::vector<TypeId> type_arguments;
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
            combine(result, type.class_type ? ClassId::Hash{}(*type.class_type) : 0);
            combine(result, type.intrinsic_type ? std::hash<IntrinsicTypeId>{}(*type.intrinsic_type) : 0);
            combine(result, type.template_parameter ? TemplateParameterId::Hash{}(*type.template_parameter) : 0);
            for (const TypeId argument : type.type_arguments) {
                combine(result, TypeId::Hash{}(argument));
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
        static void combine(usize& seed, usize value) noexcept {
            seed ^= value + static_cast<usize>(0x9e3779b9) + (seed << 6) + (seed >> 2);
        }
    };

    struct TypeEqual {
        bool operator()(const Type& left, const Type& right) const noexcept {
            return left.kind == right.kind && left.builtin == right.builtin &&
                   left.unresolved_name == right.unresolved_name && left.class_type == right.class_type &&
                   left.intrinsic_type == right.intrinsic_type && left.template_parameter == right.template_parameter &&
                   left.type_arguments == right.type_arguments && left.pointer_depth == right.pointer_depth &&
                   left.reference_kind == right.reference_kind &&
                   left.qualifiers.object_constness == right.qualifiers.object_constness &&
                   left.qualifiers.access == right.qualifiers.access && left.array_extents == right.array_extents &&
                   left.qualifiers.shape == right.qualifiers.shape;
        }
    };

    struct TypePattern {
        std::variant<TypeId, TemplateParameterId> base;
        std::vector<TypePattern> type_arguments;
        usize pointer_depth = 0;
        ReferenceKind reference_kind = ReferenceKind::none;
        std::optional<TypeQualifiers> qualifiers;
        std::vector<usize> array_extents;

        bool operator==(const TypePattern&) const = default;
    };

    struct ConceptPredicate {
        ConceptId concept_id;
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

    struct OperationRequirement {
        enum class Kind { function, operator_overload };

        Kind kind = Kind::function;
        frontend::Token::Symbol name{};
        std::optional<frontend::Token::Kind> operator_kind;
        std::optional<TypePattern> member_owner;
        std::optional<TypeSyntax> source_member_owner;
        std::vector<TypePattern> parameter_types;
        std::vector<TypeSyntax> source_parameter_types;
        std::optional<TypePattern> return_type;
        std::optional<TypeSyntax> source_return_type;
        core::SourceSpan span{};
    };

    struct Concept {
        ConceptId id;
        frontend::Token::Symbol name{};
        Expr::ID syntax_declaration;
        core::SourceSpan declaration_span{};
        std::vector<TemplateParameterId> template_parameters;
        std::vector<std::optional<TypePattern>> default_type_arguments;
        std::vector<OperationRequirement> requirements;
    };

    using TypeSubstitution = std::unordered_map<TemplateParameterId, TypeId, TemplateParameterId::Hash>;

    struct ClassField {
        std::string name;
        TypeId type;
        bool is_static = false;
    };

    struct ClassBase {
        ClassId class_type;
        bool is_public = false;
    };

    struct Class {
        ClassId id;
        frontend::Token::Symbol symbol;
        std::string name;
        Expr::ID syntax_declaration;
        bool is_complete = false;
        std::vector<ClassField> fields;
        usize template_parameter_count = 0;
        std::optional<ClassId> primary_template;
        std::vector<TypeId> template_arguments;
        std::vector<ClassBase> bases;
    };

    struct ClassSpecializationKey {
        ClassId primary_template;
        std::vector<TypeId> arguments;

        bool operator==(const ClassSpecializationKey&) const = default;
    };

    struct ClassSpecializationKeyHash {
        usize operator()(const ClassSpecializationKey& key) const noexcept {
            usize result = ClassId::Hash{}(key.primary_template);
            for (const TypeId argument : key.arguments) {
                result ^= TypeId::Hash{}(argument) + static_cast<usize>(0x9e3779b9) + (result << 6) + (result >> 2);
            }
            return result;
        }
    };

    struct Parameter {
        TypeId type;
        bool requires_mutable_access = false;
        bool is_object_parameter = false;
    };

    struct Function {
        FunctionDeclId id;
        Expr::ID syntax_declaration;
        bool is_template = false;
        std::string link_name;
        TypeId return_type;
        TypePattern return_pattern;
        ExpressionDiscardability return_discardability = ExpressionDiscardability::requires_explicit_discard;
        std::vector<Parameter> parameters;
        std::vector<TypePattern> parameter_patterns;
        std::vector<TemplateParameterId> template_parameters;
        std::vector<std::optional<TypePattern>> default_type_arguments;
        bool has_constraint = false;
        std::optional<ConstraintFormula> constraint;
        bool is_definition = false;
        bool is_variadic = false;
        bool has_object_parameter = false;
        bool object_is_mutable = false;
    };

    struct TypedExpression {
        Expr::ID syntax_expression;
        TypeId type;
        ExpressionDiscardability discardability = ExpressionDiscardability::requires_explicit_discard;
    };

    // This IR slice carries validated layouts and signatures plus resolved
    // expression result types. Bodies remain connected to parser declarations
    // until body lowering moves into the IR in a later slice.
    struct Program {
        // Type and expression IDs index these append-only vectors; do not erase or reorder entries.
        std::vector<Type> types;
        std::vector<Class> classes;
        std::unordered_map<ClassSpecializationKey, ClassId, ClassSpecializationKeyHash> class_specializations;
        std::vector<Concept> concepts;
        std::vector<Function> functions;
        std::vector<TypedExpression> typed_expressions;
        std::unordered_map<FunctionDeclId, ConstraintFormula, FunctionDeclId::Hash> resolved_function_constraints;

        TypeId intern_type(Type type) {
            if (const auto existing = type_ids.find(type); existing != type_ids.end()) {
                return existing->second;
            }
            type.id = TypeId{static_cast<u32>(types.size() + 1)};
            types.push_back(std::move(type));
            type_ids.emplace(types.back(), types.back().id);
            return types.back().id;
        }

        std::optional<TypePattern> make_type_pattern(TypeId id) {
            const Type* source = find_type(id);
            if (source == nullptr) {
                return std::nullopt;
            }

            const Type type = *source;
            TypePattern pattern;
            if (type.kind == TypeKind::template_parameter && type.template_parameter) {
                pattern.base = *type.template_parameter;
            } else {
                Type base = type;
                base.id = {};
                base.type_arguments.clear();
                base.pointer_depth = 0;
                base.reference_kind = ReferenceKind::none;
                base.array_extents.clear();
                base.qualifiers = {};
                pattern.base = intern_type(std::move(base));
            }
            pattern.pointer_depth = type.pointer_depth;
            pattern.reference_kind = type.reference_kind;
            if (type.qualifiers != TypeQualifiers{}) {
                pattern.qualifiers = type.qualifiers;
            }
            pattern.array_extents = type.array_extents;
            pattern.type_arguments.reserve(type.type_arguments.size());
            for (const TypeId argument : type.type_arguments) {
                auto argument_pattern = make_type_pattern(argument);
                if (!argument_pattern) {
                    return std::nullopt;
                }
                pattern.type_arguments.push_back(std::move(*argument_pattern));
            }
            return pattern;
        }

        void set_expression_type(Expr::ID expression, TypeId type, ExpressionDiscardability discardability) {
            const ExpressionKey key{expression.kind, expression.index};
            if (const auto existing = expression_indices.find(key); existing != expression_indices.end()) {
                typed_expressions[existing->second].type = type;
                typed_expressions[existing->second].discardability = discardability;
                return;
            }
            expression_indices.emplace(key, typed_expressions.size());
            typed_expressions.push_back(TypedExpression{expression, type, discardability});
        }

        const TypedExpression* find_typed_expression(Expr::ID expression) const {
            const ExpressionKey key{expression.kind, expression.index};
            const auto found = expression_indices.find(key);
            return found == expression_indices.end() ? nullptr : &typed_expressions[found->second];
        }

        const Type* find_type(TypeId id) const {
            if (!id) {
                return nullptr;
            }
            const usize index = id.index();
            if (index >= types.size()) {
                return nullptr;
            }
            return &types[index];
        }

        const Class* find_class(ClassId id) const {
            if (!id) {
                return nullptr;
            }
            const usize index = id.index();
            if (index >= classes.size()) {
                return nullptr;
            }
            return &classes[index];
        }

        const Concept* find_concept(ConceptId id) const {
            if (!id) {
                return nullptr;
            }
            const usize index = id.index();
            if (index >= concepts.size()) {
                return nullptr;
            }
            return &concepts[index];
        }

        std::optional<TypeId> substitute_type(const TypePattern& pattern, const TypeSubstitution& substitution) {
            TypeId base_type;
            if (const auto* concrete = std::get_if<TypeId>(&pattern.base)) {
                base_type = *concrete;
            } else {
                const auto binding = substitution.find(std::get<TemplateParameterId>(pattern.base));
                if (binding == substitution.end()) {
                    return std::nullopt;
                }
                base_type = binding->second;
            }

            const Type* base = find_type(base_type);
            if (base == nullptr) {
                return std::nullopt;
            }

            Type resolved = *base;
            if (!pattern.type_arguments.empty()) {
                resolved.type_arguments.clear();
                resolved.type_arguments.reserve(pattern.type_arguments.size());
                for (const TypePattern& argument : pattern.type_arguments) {
                    const auto substituted_argument = substitute_type(argument, substitution);
                    if (!substituted_argument) {
                        return std::nullopt;
                    }
                    resolved.type_arguments.push_back(*substituted_argument);
                }
            }
            resolved.pointer_depth += pattern.pointer_depth;
            if (pattern.reference_kind != ReferenceKind::none) {
                resolved.reference_kind = pattern.reference_kind;
            }
            if (pattern.qualifiers) {
                resolved.qualifiers = *pattern.qualifiers;
            }
            resolved.array_extents.insert(resolved.array_extents.end(), pattern.array_extents.begin(),
                                          pattern.array_extents.end());
            return intern_type(std::move(resolved));
        }

        // Deduction only updates the caller's bindings when the full pattern matches.
        bool deduce_type(const TypePattern& pattern, TypeId argument, TypeSubstitution& substitution) {
            TypeSubstitution candidate = substitution;
            if (!deduce_type_into(pattern, argument, candidate)) {
                return false;
            }
            substitution = std::move(candidate);
            return true;
        }

        const Function* find_function(FunctionDeclId id) const {
            if (!id) {
                return nullptr;
            }
            const usize index = id.index();
            if (index >= functions.size()) {
                return nullptr;
            }
            return &functions[index];
        }

      private:
        bool deduce_type_into(const TypePattern& pattern, TypeId argument, TypeSubstitution& substitution) {
            const Type* actual_pointer = find_type(argument);
            if (actual_pointer == nullptr) {
                return false;
            }
            const Type actual = *actual_pointer;

            if (const auto* parameter = std::get_if<TemplateParameterId>(&pattern.base)) {
                if (!pattern.type_arguments.empty()) {
                    return false;
                }
                if (pattern.pointer_depth == 0 && pattern.reference_kind == ReferenceKind::none &&
                    pattern.array_extents.empty() && !pattern.qualifiers) {
                    const auto existing = substitution.find(*parameter);
                    if (existing != substitution.end()) {
                        return existing->second == argument;
                    }
                    substitution.emplace(*parameter, argument);
                    return true;
                }
                if (actual.pointer_depth < pattern.pointer_depth ||
                    (actual.pointer_depth > pattern.pointer_depth && pattern.pointer_depth == 0) ||
                    actual.array_extents != pattern.array_extents ||
                    actual.reference_kind != pattern.reference_kind ||
                    (pattern.qualifiers && actual.qualifiers != *pattern.qualifiers)) {
                    return false;
                }
                Type deduced = actual;
                deduced.id = {};
                deduced.pointer_depth -= pattern.pointer_depth;
                deduced.array_extents.clear();
                if (pattern.qualifiers && deduced.pointer_depth == 0) {
                    deduced.qualifiers = {};
                }
                const TypeId deduced_id = intern_type(std::move(deduced));
                const auto existing = substitution.find(*parameter);
                if (existing != substitution.end()) {
                    return existing->second == deduced_id;
                }
                substitution.emplace(*parameter, deduced_id);
                return true;
            }

            if (actual.pointer_depth != pattern.pointer_depth || actual.array_extents != pattern.array_extents ||
                actual.reference_kind != pattern.reference_kind ||
                (pattern.qualifiers && actual.qualifiers != *pattern.qualifiers)) {
                return false;
            }

            const Type* expected = find_type(std::get<TypeId>(pattern.base));
            if (expected == nullptr || expected->kind != actual.kind || expected->builtin != actual.builtin ||
                expected->unresolved_name != actual.unresolved_name || expected->class_type != actual.class_type ||
                expected->intrinsic_type != actual.intrinsic_type ||
                expected->template_parameter != actual.template_parameter ||
                actual.type_arguments.size() != pattern.type_arguments.size()) {
                return false;
            }

            Type base = actual;
            base.pointer_depth = 0;
            base.reference_kind = ReferenceKind::none;
            base.array_extents.clear();
            base.qualifiers = {};
            base.type_arguments.clear();
            const TypeId base_id = find_canonical_type(base);
            if (base_id != std::get<TypeId>(pattern.base)) {
                return false;
            }

            for (usize index = 0; index < pattern.type_arguments.size(); ++index) {
                if (!deduce_type_into(pattern.type_arguments[index], actual.type_arguments[index], substitution)) {
                    return false;
                }
            }
            return true;
        }

        TypeId find_canonical_type(const Type& type) const {
            const auto found = type_ids.find(type);
            return found == type_ids.end() ? TypeId{} : found->second;
        }

        struct ExpressionKey {
            Expr::Kind kind;
            Expr::Index index;
            bool operator==(const ExpressionKey&) const = default;
        };

        struct ExpressionKeyHash {
            usize operator()(const ExpressionKey& key) const noexcept {
                return (Expr::Kind::Hash{}(key.kind) << 1) ^ Expr::Index::Hash{}(key.index);
            }
        };

        std::unordered_map<Type, TypeId, TypeHash, TypeEqual> type_ids;
        std::unordered_map<ExpressionKey, usize, ExpressionKeyHash> expression_indices;
    };

} // namespace intermediate::ir
