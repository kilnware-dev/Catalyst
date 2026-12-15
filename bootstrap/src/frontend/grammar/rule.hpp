#pragma once

#include "core/identifier.hpp"
#include "frontend/token.hpp"

namespace frontend::grammar {

struct Rule {
    using ID = identifier<Rule>;
};

enum class SymbolKind : u08 {
    Token,
    Rule
};

struct Symbol {
    SymbolKind kind{};
    Token::Kind token{};
    Rule::ID rule{};
    // A terminal may consume the first half of this two-character token.
    // Both halves have the terminal's kind. Only explicitly marked grammar
    // positions permit this interpretation.
    Token::Kind split_from{Token::Kind::none};
};

} // namespace frontend::grammar
