#pragma once

#include "frontend/parser/sppf/node.hpp"

#include <vector>

namespace frontend {

struct split_position {
    usize token_index;
    Token::Kind remainder;
};

struct source_position {
    usize token_index;
    usize byte_offset;
};

struct parse_forest {
    std::vector<forest_node> nodes;
    std::vector<packed_node> packed;
    usize token_count{};
    std::vector<split_position> split_positions;

    const forest_node& get(forest_node::ID id) const { return nodes.at(id.index()); }

    // Forest boundaries and packed pivots are opaque position values.
    // Resolve them before ordering them or converting them to source spans.
    source_position position(usize value) const {
        if (value <= token_count) {
            return {value, 0};
        }
        return {split_positions.at(value - token_count - 1).token_index, 1};
    }
};

} // namespace frontend
