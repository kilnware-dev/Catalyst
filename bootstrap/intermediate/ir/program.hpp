#pragma once

#include "core/identifier.hpp"
#include "intermediate/ast.hpp"

#include <string>
#include <vector>

namespace intermediate::ir {

    using TypeId = identifier<struct TypeIdTag>;
    using FunctionDeclId = identifier<struct FunctionDeclIdTag>;

    struct Type {
        TypeId id;
        TypeSyntax syntax;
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

    // This first IR slice carries validated function signatures. Type records
    // temporarily retain TypeSyntax as their backend lowering payload, and
    // function bodies remain connected to parser declarations until body
    // lowering moves into the IR in later slices.
    struct Program {
        std::vector<Type> types;
        std::vector<Function> functions;

        const TypeSyntax* find_type(TypeId id) const {
            if (!id) return nullptr;
            const usize index = id.index();
            if (index >= types.size()) return nullptr;
            return &types[index].syntax;
        }
    };

} // namespace intermediate::ir
