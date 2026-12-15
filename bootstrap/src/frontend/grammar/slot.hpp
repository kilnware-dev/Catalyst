#pragma once

#include "frontend/grammar/production.hpp"

namespace frontend::grammar {

struct slot {
    Production::ID production;
    usize offset{};
    bool operator==(const slot&) const = default;
};

} // namespace frontend::grammar
