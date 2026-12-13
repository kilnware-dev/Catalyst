#pragma once

#include "intermediate/cinnabar_ast.hpp"
#include "intermediate/ir/program.hpp"
#include "core/string_interner.hpp"

namespace intermediate::ir {

    // Lowers an instance's source body using its resolved signature and
    // instance-scoped semantic facts. Unsupported source forms return no body.
    std::optional<FunctionBody> lower_function_body(const CinnabarAST& ast, const StringInterner& interner, Program& program,
                                                    const FunctionInstance& instance);

} // namespace intermediate::ir
