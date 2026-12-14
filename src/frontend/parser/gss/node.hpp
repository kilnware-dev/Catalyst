#pragma once

#include "frontend/parser/gss/edge.hpp"

#include <vector>

namespace frontend::parser {

struct gss_node {
    grammar::Production::ID return_production;
    usize return_offset{};
    usize position{};
    std::vector<gss_edge> edges;
    std::vector<gss_completion> completions;
};

} // namespace frontend::parser
