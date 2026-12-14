#pragma once

#include "core/diagnostic.hpp"

#include <string>
#include <utility>

namespace intermediate::detail {

inline void add_semantic_error(core::Diagnostics& diagnostics, core::SourceSpan span, std::string message) {
    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, span, std::move(message));
}

} // namespace intermediate::detail
