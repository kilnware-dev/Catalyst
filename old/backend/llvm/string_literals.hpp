#pragma once

#include <span>
#include <cstdint>

namespace llvm {
    class Module;
    class Value;
} // namespace llvm

namespace backend {

    llvm::Value* lower_string(std::span<const std::uint8_t> bytes, llvm::Module& module);

} // namespace backend
