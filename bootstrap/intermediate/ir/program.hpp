#pragma once

#include "core/identifier.hpp"
#include "intermediate/ast.hpp"

#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace intermediate::ir {

    using TypeId = identifier<struct TypeIdTag>;
    using ClassId = identifier<struct ClassIdTag>;

    enum class TypeKind { builtin, class_type, intrinsic, unresolved };

    struct Type {
        TypeId id;
        TypeKind kind = TypeKind::unresolved;
        core::BuiltinType builtin = core::BuiltinType::none;
        frontend::Token::Symbol unresolved_name;
        std::optional<ClassId> class_type;
        std::optional<IntrinsicTypeId> intrinsic_type;
        std::vector<TypeId> type_arguments;
        usize pointer_depth = 0;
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
            for (const TypeId argument : type.type_arguments) {
                combine(result, TypeId::Hash{}(argument));
            }
            combine(result, type.pointer_depth);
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
                   left.intrinsic_type == right.intrinsic_type && left.type_arguments == right.type_arguments &&
                   left.pointer_depth == right.pointer_depth &&
                   left.qualifiers.object_constness == right.qualifiers.object_constness &&
                   left.qualifiers.access == right.qualifiers.access && left.array_extents == right.array_extents &&
                   left.qualifiers.shape == right.qualifiers.shape;
        }
    };

    struct ClassField {
        std::string name;
        TypeId type;
        bool is_static = false;
    };

    struct Class {
        ClassId id;
        frontend::Token::Symbol symbol;
        std::string name;
        Expr::ID syntax_declaration;
        bool is_complete = false;
        std::vector<ClassField> fields;
    };

    struct Parameter {
        TypeId type;
        bool requires_mutable_access = false;
        bool is_object_parameter = false;
    };

    struct Function {
        FunctionDeclId id;
        Expr::ID syntax_declaration;
        std::string link_name;
        TypeId return_type;
        ExpressionDiscardability return_discardability = ExpressionDiscardability::requires_explicit_discard;
        std::vector<Parameter> parameters;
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
        std::vector<Function> functions;
        std::vector<TypedExpression> typed_expressions;

        TypeId intern_type(Type type) {
            if (const auto existing = type_ids.find(type); existing != type_ids.end()) {
                return existing->second;
            }
            type.id = TypeId{static_cast<u32>(types.size() + 1)};
            types.push_back(std::move(type));
            type_ids.emplace(types.back(), types.back().id);
            return types.back().id;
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
