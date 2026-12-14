#pragma once

#include "frontend/parser/sppf/node.hpp"

namespace frontend::parser {

struct gss_edge {
    usize parent;
    forest_node::ID prefix;
};

struct gss_completion {
    usize end;
    forest_node::ID result;
};

} // namespace frontend::parser
