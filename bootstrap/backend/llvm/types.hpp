#pragma once

#include "intermediate/ast.hpp"

#include <span>
#include <string>
#include <unordered_map>

namespace llvm {
    class LLVMContext;
    class StructType;
    class Type;
} // namespace llvm

namespace intermediate::ir {
    struct Program;
    struct Type;
} // namespace intermediate::ir

namespace backend {

    using ClassTypes = std::unordered_map<frontend::Token::Symbol, llvm::StructType*, frontend::Token::Symbol::Hash>;

    llvm::Type* lower_type(const intermediate::ir::Type& type, const intermediate::ir::Program& program,
                           llvm::LLVMContext& context, std::span<llvm::StructType* const> class_layouts);

    llvm::Type* lower_type(const intermediate::TypeSyntax& type, llvm::LLVMContext& context, const ClassTypes& class_types);

} // namespace backend
