#pragma once

#include "core/diagnostic.hpp"
#include "frontend/token.hpp"
#include "intermediate/cinnabar_ast.hpp"

namespace llvm {
    class Module;
}

namespace backend {

    using CinnabarAST = intermediate::CinnabarAST;

    core::Result<void> lower_to_llvm(const CinnabarAST& ast, const frontend::TokenBuffer& tokens, llvm::Module& module);

} // namespace backend
