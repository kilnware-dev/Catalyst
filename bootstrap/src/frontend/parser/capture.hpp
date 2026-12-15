#pragma once

#include "frontend/grammar/production.hpp"
#include "frontend/parser/sppf/node.hpp"
#include <vector>

namespace frontend {

struct capture {
    grammar::SymbolKind kind;
    usize symbol_index;
    usize token_begin;
    usize token_end;
    forest_node::ID node;
};

// A selected production and its immediate captures, after disambiguation.
struct Match {
    grammar::Production::ID production;
    usize token_begin;
    usize token_end;
    std::vector<capture> captures;
};

} // namespace frontend
