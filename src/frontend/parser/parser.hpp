#pragma once

#include "frontend/parser/sppf/forest.hpp"
#include "frontend/token.hpp"
#include <optional>
#include <vector>

namespace frontend {

struct parse_failure {
    usize token_index{};
    std::vector<Token::Kind> expected;
    usize byte_offset{};
};

struct parse_result {
    parse_forest forest;
    std::vector<forest_node::ID> roots;
    std::optional<parse_failure> failure;
};

// The grammar outlives the parser and is immutable during each parse.
// Roots cover all endpoints; callers decide whether EOF must be consumed.
class parser {
public:
    explicit parser(const grammar::Grammar& grammar) : grammar(grammar) {}
    parse_result parse(grammar::Rule::ID start_rule, const TokenBuffer& tokens, usize start = 0) const;
    parse_result parse_complete(grammar::Rule::ID start_rule, const TokenBuffer& tokens, usize start = 0) const;
private:
    const grammar::Grammar& grammar;
};

} // namespace frontend
