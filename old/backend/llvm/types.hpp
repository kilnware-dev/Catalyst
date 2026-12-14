#pragma once

#include <span>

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

    llvm::Type* lower_type(const intermediate::ir::Type& type, const intermediate::ir::Program& program, llvm::LLVMContext& context,
                           std::span<llvm::StructType* const> class_layouts);

} // namespace backend
