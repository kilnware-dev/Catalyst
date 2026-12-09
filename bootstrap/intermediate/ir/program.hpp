#pragma once

#include "core/identifier.hpp"
#include "intermediate/ast.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace intermediate::ir {

    using TypeId = identifier<struct TypeIdTag>;
    using ClassId = identifier<struct ClassIdTag>;
    using FunctionDeclId = identifier<struct FunctionDeclIdTag>;

    enum class TypeKind {
        builtin,
        class_type,
        intrinsic,
        unresolved
    };

    struct Type {
        TypeId id;
        TypeKind kind = TypeKind::unresolved;
        std::string name;
        std::optional<ClassId> class_type;
        std::optional<IntrinsicTypeId> intrinsic_type;
        std::vector<TypeId> type_arguments;
        usize pointer_depth = 0;
        bool is_const = false;
        bool is_mutable_qualified = false;
        std::vector<usize> array_extents;
        bool is_slice = false;
    };

    struct ClassField {
        std::string name;
        TypeId type;
        bool is_static = false;
    };

    struct Class {
        ClassId id;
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

    // This first IR slice carries validated class layouts and function
    // signatures. Bodies remain connected to parser declarations until body
    // lowering moves into the IR in later slices.
    struct Program {
        std::vector<Type> types;
        std::vector<Class> classes;
        std::vector<Function> functions;

        TypeId intern_type(Type type) {
            for (const Type& existing : types) {
                if (same_type(existing, type)) return existing.id;
            }
            type.id = TypeId{static_cast<u32>(types.size() + 1)};
            types.push_back(std::move(type));
            return types.back().id;
        }

        const Type* find_type(TypeId id) const {
            if (!id) return nullptr;
            const usize index = id.index();
            if (index >= types.size()) return nullptr;
            return &types[index];
        }

        const Class* find_class(ClassId id) const {
            if (!id) return nullptr;
            const usize index = id.index();
            if (index >= classes.size()) return nullptr;
            return &classes[index];
        }

        std::optional<TypeSyntax> syntax_type(TypeId id) const {
            const Type* type = find_type(id);
            if (!type) return std::nullopt;

            TypeSyntax syntax;
            if (type->kind == TypeKind::class_type) {
                const Class* class_type = type->class_type ? find_class(*type->class_type) : nullptr;
                if (!class_type) return std::nullopt;
                syntax.name = class_type->name;
            } else if (type->kind == TypeKind::intrinsic) {
                const IntrinsicTypeDescriptor* intrinsic = type->intrinsic_type
                    ? find_intrinsic_type(*type->intrinsic_type) : nullptr;
                if (!intrinsic) return std::nullopt;
                syntax.name = std::string(intrinsic->name);
                syntax.intrinsic_type = intrinsic->id;
                syntax.type_arguments.reserve(type->type_arguments.size());
                for (const TypeId argument : type->type_arguments) {
                    auto argument_syntax = syntax_type(argument);
                    if (!argument_syntax) return std::nullopt;
                    syntax.type_arguments.push_back(std::move(*argument_syntax));
                }
            } else {
                syntax.name = type->name;
            }

            syntax.pointer_depth = type->pointer_depth;
            syntax.is_const = type->is_const;
            syntax.is_mutable_qualified = type->is_mutable_qualified;
            syntax.array_extents = type->array_extents;
            syntax.is_slice = type->is_slice;
            return syntax;
        }

      private:
        static bool same_type(const Type& left, const Type& right) {
            const bool same_class_type = left.class_type.has_value() == right.class_type.has_value() &&
                (!left.class_type || left.class_type->index() == right.class_type->index());
            const bool same_type_arguments = left.type_arguments.size() == right.type_arguments.size() &&
                std::equal(left.type_arguments.begin(), left.type_arguments.end(), right.type_arguments.begin(),
                    [](TypeId left_argument, TypeId right_argument) {
                        return left_argument.index() == right_argument.index();
                    });
            return left.kind == right.kind && left.name == right.name &&
                   same_class_type && left.intrinsic_type == right.intrinsic_type && same_type_arguments &&
                   left.pointer_depth == right.pointer_depth && left.is_const == right.is_const &&
                   left.is_mutable_qualified == right.is_mutable_qualified &&
                   left.array_extents == right.array_extents && left.is_slice == right.is_slice;
        }
    };

} // namespace intermediate::ir
