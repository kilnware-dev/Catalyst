#pragma once

#include "core/identifier.hpp"
#include "frontend/grammar/rule.hpp"
#include "frontend/token.hpp"

#include <vector>
#include <unordered_map>

namespace frontend::grammar {

struct Production {
    using ID = ::identifier<Production>;

    Rule::ID result;
    std::vector<Symbol> symbols;
    // Retained for grammar consumers; the GLL engine does not rank alternatives.
    i32 precedence{};
};

class Grammar {
public:
    Production::ID add(Production production);
    const Production& get(Production::ID id) const;
    const std::vector<Production::ID>& productions_for(Rule::ID rule) const;
    usize size() const noexcept;

private:
    std::vector<Production> productions;
    std::unordered_map<Rule::ID, std::vector<Production::ID>, Rule::ID::Hash> by_rule;
};

} // namespace frontend::grammar
