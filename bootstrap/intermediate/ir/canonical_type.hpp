#pragma once

#include "intermediate/ir/program.hpp"

#include <span>

namespace intermediate::ir {

    // Returns no key for unresolved, recursive, or incomplete semantic types.
    std::optional<CanonicalTypeKey> canonical_type_key(const Program& program, Type::ID type);

    std::optional<CanonicalFunctionInstanceKey> canonical_function_instance_key(const Program& program, FunctionEntity::ID entity,
                                                                                ClassEntity::ID primary_class,
                                                                                std::span<const Type::ID> class_arguments,
                                                                                std::span<const Type::ID> template_arguments,
                                                                                LookupPoint definition_lookup,
                                                                                std::optional<Type::ID> type_associated_owner = std::nullopt);

} // namespace intermediate::ir
