#pragma once

#include "core/identifier.hpp"
#include "intermediate/ast.hpp"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace intermediate::ir {

    using TypeId = identifier<struct TypeIdTag>;
    using ClassId = identifier<struct ClassIdTag>;
    using FunctionDeclId = identifier<struct FunctionDeclIdTag>;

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
        std::vector<Parameter> parameters;
        bool is_definition = false;
        bool is_variadic = false;
        bool has_object_parameter = false;
        bool object_is_mutable = false;
    };

    struct TypedExpression {
        Expr::ID syntax_expression;
        TypeId type;
    };

    // This IR slice carries validated layouts and signatures plus resolved
    // expression result types. Bodies remain connected to parser declarations
    // until body lowering moves into the IR in a later slice.
    struct Program {
        std::vector<Type> types;
        std::vector<Class> classes;
        std::vector<Function> functions;
        std::vector<TypedExpression> typed_expressions;

        TypeId intern_type(Type type) {
            for (const Type& existing : types) {
                if (same_type(existing, type)) {
                    return existing.id;
                }
            }
            type.id = TypeId{static_cast<u32>(types.size() + 1)};
            types.push_back(std::move(type));
            return types.back().id;
        }

        void set_expression_type(Expr::ID expression, TypeId type) {
            for (TypedExpression& existing : typed_expressions) {
                if (existing.syntax_expression.kind == expression.kind &&
                    existing.syntax_expression.index == expression.index) {
                    existing.type = type;
                    return;
                }
            }
            typed_expressions.push_back(TypedExpression{expression, type});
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

      private:
        static bool same_type(const Type& left, const Type& right) {
            return left.kind == right.kind && left.builtin == right.builtin &&
                   left.unresolved_name == right.unresolved_name && left.class_type == right.class_type &&
                   left.intrinsic_type == right.intrinsic_type && left.type_arguments == right.type_arguments &&
                   left.pointer_depth == right.pointer_depth &&
                   left.qualifiers.object_constness == right.qualifiers.object_constness &&
                   left.qualifiers.access == right.qualifiers.access && left.array_extents == right.array_extents &&
                   left.qualifiers.shape == right.qualifiers.shape;
        }
    };

} // namespace intermediate::ir
