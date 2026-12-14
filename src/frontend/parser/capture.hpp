#pragma once

#include "frontend/grammar/production.hpp"
#include <vector>

namespace frontend::parser {

struct capture {
    grammar::SymbolKind kind;
    usize symbol_index;
    usize token_begin;
    usize token_end;
};

// A selected production and its immediate captures, after disambiguation.
struct Match {
    grammar::Production::ID production;
    usize token_begin;
    usize token_end;
    std::vector<capture> captures;
};

} // namespace frontend::parser
