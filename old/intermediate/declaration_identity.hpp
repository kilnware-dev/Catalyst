#pragma once

#include "core/diagnostic.hpp"
#include "core/identifier.hpp"

namespace intermediate {

    // A semantic function declaration entity may have several source occurrences.
    struct FunctionEntity {
        using ID = identifier<FunctionEntity>;
    };

    struct ClassEntity {
        using ID = identifier<ClassEntity>;
    };

    struct LookupPoint {
        identifier<frontend::SourceFile> file;
        usize offset = 0;
        bool operator==(const LookupPoint&) const = default;
    };

} // namespace intermediate
