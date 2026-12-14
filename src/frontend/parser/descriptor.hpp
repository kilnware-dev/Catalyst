#pragma once

#include "frontend/parser/sppf/node.hpp"

namespace frontend::parser {

struct descriptor {
    grammar::Production::ID production;
    usize offset;
    usize stack;
    usize position;
    forest_node::ID prefix;
};

} // namespace frontend::parser
