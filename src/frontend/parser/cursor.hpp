#pragma once

#include "frontend/token.hpp"

namespace frontend::parser {

struct Cursor {
    const TokenBuffer& tokens;
    usize position;
};

} // namespace frontend::parser
