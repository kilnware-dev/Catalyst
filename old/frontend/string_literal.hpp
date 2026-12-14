#pragma once

#include "core/types.hpp"

#include <optional>
#include <string_view>
#include <vector>

namespace frontend {

    // Decodes one lexically validated Cinnabar string literal into UTF-8
    // code units, including the final zero terminator.
    std::optional<std::vector<u08>> decode_string_literal(std::string_view spelling);

} // namespace frontend
