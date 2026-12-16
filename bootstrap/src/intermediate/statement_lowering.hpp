#pragma once

#include "core/identifier_table.hpp"
#include "intermediate/type.hpp"

namespace intermediate {

struct LocalBinding {
    IdentifierTable::Symbol name;
    Value::ID value;
    Value::ID address;
    Type type;
    bool relocated{};
    bool borrowed{};
    bool readonly{};
};

} // namespace intermediate
