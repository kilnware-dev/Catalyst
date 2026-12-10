#pragma once

#include "token.hpp"

#include <memory>
#include <string_view>

namespace frontend {
    TokenBuffer lex(std::string_view source);
    TokenBuffer lex(std::string_view source, std::shared_ptr<StringInterner> interner);
} // namespace frontend
