#pragma once

#include "core/diagnostic.hpp"
#include "frontend/token.hpp"

#include <filesystem>
#include <string_view>

namespace intermediate { template<typename AST> struct ParseResult; }

namespace backend {

    template<typename AST>
    core::Result<void> compile(const intermediate::ParseResult<AST>& parsed,
                               const frontend::TokenBuffer& tokens,
                               const std::filesystem::path& output);

} // namespace backend
