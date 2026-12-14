#pragma once

#include "core/diagnostic.hpp"
#include "frontend/ast/context.hpp"
#include "frontend/source.hpp"

namespace frontend::ast {

enum class CandidateEligibility : u08 {
    Eligible,
    ExplicitConstraintFailed
};

enum class BodyObligationResult : u08 {
    Satisfied,
    SelectedInstanceFailed
};

class ast_builder {
public:
    ast_builder(ast_context& context, SourceFileTable& sources, core::Diagnostics& diagnostics);

    CandidateEligibility evaluate_explicit_constraints(Declaration::ID candidate);
    BodyObligationResult validate_selected_instance(decl::FunctionInstance::ID instance);
    void record_resolved_reference(Expression::ID expression, Declaration::ID declaration);
    void record_resolved_call(Expression::ID expression, decl::FunctionInstance::ID instance);

private:
    ast_context& context;
    SourceFileTable& sources;
    core::Diagnostics& diagnostics;
};

} // namespace frontend::ast
