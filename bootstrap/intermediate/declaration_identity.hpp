#pragma once

#include "core/diagnostic.hpp"
#include "core/identifier.hpp"

namespace intermediate {

    // Identifies one source declaration occurrence within a single compilation.
    using SourceDeclId = identifier<struct SourceDeclIdTag>;

    struct LookupPoint {
        core::SourceFileId file;
        usize offset = 0;
    };

} // namespace intermediate
