#pragma once

#include "frontend/ast/decl/function.hpp"
#include "intermediate/instantiation/instantiator.hpp"

#include <vector>

namespace intermediate {

struct CandidateMatch {
    frontend::ast::decl::Function::ID declaration;
    std::vector<instantiation::TemplateArgument> arguments;
    usize rank{};
    std::vector<std::pair<IdentifierTable::Symbol, bool>> mutabilities;
};

} // namespace intermediate
