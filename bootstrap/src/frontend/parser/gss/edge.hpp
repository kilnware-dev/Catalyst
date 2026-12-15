#pragma once

#include "frontend/parser/sppf/node.hpp"

namespace frontend {

struct gss_edge {
    usize parent;
    forest_node::ID prefix;
    grammar::Production::ID return_production;
    usize return_offset{};
};

struct gss_completion {
    usize end;
    forest_node::ID result;
};

} // namespace frontend
