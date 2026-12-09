#pragma once

#include <string_view>

namespace llvm {
    class Module;
    class Value;
} // namespace llvm

namespace backend {

    llvm::Value* lower_string(std::string_view spelling, llvm::Module& module);

} // namespace backend
