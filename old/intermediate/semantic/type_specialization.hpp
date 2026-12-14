#pragma once

#include "intermediate/semantic/identity.hpp"

namespace intermediate::detail {

using ir::CanonicalTypeKey;

using ClassDeclarations = std::unordered_map<frontend::Token::Symbol, const ClassDecl*, frontend::Token::Symbol::Hash>;

core::Diagnostics specialize_source_types(CinnabarAST& ast, frontend::TokenBuffer& tokens, ir::Program& program, ClassIds& class_ids,
                                          usize& specialization_count, const DeclarationVisibilityIndex* declaration_visibility,
                                          const DeclarationCatalog& source_declarations, const DeclarationScopeIndex& declaration_scopes);

} // namespace intermediate::detail
