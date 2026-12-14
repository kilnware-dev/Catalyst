#pragma once

#include "core/identifier.hpp"
#include "frontend/token.hpp"

namespace frontend::grammar {

struct Rule {
    using ID = ::identifier<Rule>;
};

enum class SymbolKind : u08 {
    Token,
    Rule
};

struct Symbol {
    SymbolKind kind{};
    Token::Kind token{};
    Rule::ID rule{};
};

} // namespace frontend::grammar
