#pragma once

#include "frontend/grammar/slot.hpp"
#include "frontend/token.hpp"

#include <optional>
#include <vector>

namespace frontend::parser {

struct forest_node {
    using ID = identifier<forest_node>;

    usize begin{};
    usize end{};
    // Exactly one label is set, except for epsilon nodes.
    std::optional<Token::Kind> terminal;
    grammar::Rule::ID rule{};
    std::optional<grammar::slot> intermediate;
    std::vector<usize> alternatives;
};

struct packed_node {
    grammar::slot slot;
    usize pivot{};
    forest_node::ID left{};
    forest_node::ID right{};
};

} // namespace frontend::parser
