#pragma once

#include "core/diagnostic.hpp"
#include "intermediate/ir/program.hpp"

namespace llvm {
    class Module;
}

namespace backend {

    core::Result<void> lower_to_llvm(const intermediate::ir::Program& program, llvm::Module& module);

} // namespace backend
