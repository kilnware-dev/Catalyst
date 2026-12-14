#pragma once

#include "intermediate/cinnabar_ast.hpp"
#include "intermediate/ir/program.hpp"
#include "core/string_interner.hpp"

#include <string>

namespace intermediate::ir {

    struct FunctionBodyLoweringFailure {
        core::SourceSpan source_span{};
        std::string message = "This function instance has no monomorphic CFG lowering yet";
    };

    // Lowers an instance's source body using its resolved signature and
    // instance-scoped semantic facts. Unsupported source forms return no body.
    std::optional<FunctionBody> lower_function_body(const CinnabarAST& ast, const StringInterner& interner, Program& program,
                                                    const FunctionInstance& instance,
                                                    FunctionBodyLoweringFailure* failure = nullptr);

} // namespace intermediate::ir
