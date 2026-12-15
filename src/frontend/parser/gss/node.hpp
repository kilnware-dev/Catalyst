#pragma once

#include "frontend/parser/gss/edge.hpp"

#include <vector>
#include <memory_resource>

namespace frontend {

struct gss_node {
    explicit gss_node(usize position, std::pmr::memory_resource* arena)
        : position(position), edges(arena), completions(arena) {}
    gss_node(gss_node&&) noexcept = default;
    gss_node& operator=(gss_node&&) = delete;
    usize position{};
    std::pmr::vector<gss_edge> edges;
    std::pmr::vector<gss_completion> completions;
};

} // namespace frontend
