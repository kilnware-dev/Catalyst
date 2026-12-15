#pragma once

#include "frontend/token.hpp"

#include <string_view>

namespace frontend {
    TokenBuffer lex(std::string_view source, IdentifierTable& interner);
} // namespace frontend

