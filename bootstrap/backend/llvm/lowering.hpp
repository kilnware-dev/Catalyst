#pragma once

#include "core/diagnostic.hpp"
#include "frontend/token.hpp"
#include "intermediate/cinnabar_ast.hpp"
#include "intermediate/ir/program.hpp"

namespace llvm {
    class Module;
}

namespace backend {

    using CinnabarAST = intermediate::CinnabarAST;

    core::Result<void> lower_to_llvm(const CinnabarAST& ast, const intermediate::ir::Program& program,
                                     const frontend::TokenBuffer& tokens, llvm::Module& module);

} // namespace backend
