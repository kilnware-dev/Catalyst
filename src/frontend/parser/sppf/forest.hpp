#pragma once

#include "frontend/parser/sppf/node.hpp"

#include <vector>

namespace frontend::parser {

struct parse_forest {
    std::vector<forest_node> nodes;
    std::vector<packed_node> packed;

    const forest_node& get(forest_node::ID id) const { return nodes.at(id.index()); }
};

} // namespace frontend::parser
