#pragma once

#include "intermediate/cinnabar_ast.hpp"
#include "intermediate/declaration_visibility.hpp"
#include "intermediate/ir/program.hpp"

namespace intermediate {

    // Semantic analysis belongs to the production Cinnabar AST; generic syntax-graph
    // transforms are kept separate and explicitly instantiated at their source boundary.
    void analyze(CinnabarAST& ast, frontend::TokenBuffer& tokens, ir::Program& program, core::Diagnostics& diagnostics,
                 const DeclarationVisibilityIndex* declaration_visibility = nullptr);

} // namespace intermediate
