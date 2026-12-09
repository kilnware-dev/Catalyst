#pragma once

#include "core/diagnostic.hpp"
#include "frontend/token.hpp"
#include "intermediate/ir/program.hpp"

#include <filesystem>
#include <string_view>

namespace backend {
    template<typename AST>
    core::Result<void> compile(const AST& ast, const intermediate::ir::Program& program,
                               const frontend::TokenBuffer& tokens,
                               const std::filesystem::path& output);

} // namespace backend
