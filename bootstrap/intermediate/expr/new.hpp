#pragma once

#include "core/identifier.hpp"
#include "frontend/token.hpp"

#include <vector>

namespace intermediate {

    struct expr;

    struct new_expr {
        frontend::Token::Symbol constructed_type{};
        std::vector<identifier<expr, u32>> arguments{};
    };

} // namespace intermediate
