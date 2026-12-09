#pragma once

#include "intermediate/ast.hpp"

#include <string>
#include <unordered_map>

namespace llvm {
    class LLVMContext;
    class StructType;
    class Type;
}

namespace backend {

    using ClassTypes = std::unordered_map<std::string, llvm::StructType*>;

    llvm::Type* lower_type(const intermediate::TypeSyntax& type, llvm::LLVMContext& context,
                           const ClassTypes& class_types);

} // namespace backend
