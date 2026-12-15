#pragma once

#include "frontend/parser/capture.hpp"
#include "frontend/parser/sppf/forest.hpp"

#include <expected>

namespace frontend {

enum class selection_error_kind {
    ambiguous,
    invalid_forest
};

struct selection_error {
    selection_error_kind kind;
    forest_node::ID node;
};

// Selects one production and its immediate captures. It does not recursively
// select child rules; callers resolve those in their own semantic context.
std::expected<Match, selection_error> select_match(const grammar::Grammar& grammar, const parse_forest& forest,
                                                  forest_node::ID node);

} // namespace frontend
