#pragma once

#include "token.hpp"

#include <string_view>

namespace frontend {
    TokenBuffer lex(std::string_view source, StringInterner& interner);
} // namespace frontend
