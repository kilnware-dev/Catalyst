#pragma once

#include "intermediate/ir/program.hpp"
#include "intermediate/ir/lifetime_effects.hpp"

#include <string>
#include <vector>

namespace intermediate::ir {

    struct VerificationIssue {
        core::SourceSpan source_span{};
        std::string message;
    };

    struct FunctionBodyVerificationReport {
        FunctionBody::Stage verified_stage = FunctionBody::Stage::source_lowered;
        std::vector<VerificationIssue> issues;
        std::vector<std::string> unsupported_checks;
        std::vector<core::SourceSpan> unsupported_check_spans;

        bool supported_checks_passed() const noexcept { return issues.empty(); }
        bool fully_verified() const noexcept { return issues.empty() && unsupported_checks.empty(); }
    };

    // This verifies structural invariants represented by FunctionBody. A clean
    // report does not imply semantic validity or backend readiness.
    FunctionBodyVerificationReport verify_function_body_structure(const Program& program, const FunctionBody& body,
                                                                   const LifetimeEffectTable* lifetime_effects = nullptr);

} // namespace intermediate::ir
