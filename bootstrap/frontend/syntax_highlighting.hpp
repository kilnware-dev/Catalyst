#pragma once

#include "core/diagnostic.hpp"
#include "frontend/token.hpp"

#include <vector>

namespace frontend {
    std::vector<core::SyntaxHighlight> syntax_highlights(const TokenBuffer& tokens, identifier<SourceFile> source_file);
}
