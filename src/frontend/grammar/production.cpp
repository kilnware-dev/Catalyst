#include "frontend/grammar/production.hpp"
#include <limits>
#include <stdexcept>
#include <utility>

namespace frontend::grammar {

Production::ID Grammar::add(Production production) {
    if (!production.result) {
        throw std::invalid_argument("production has no result rule");
    }
    if (productions.size() >= std::numeric_limits<u32>::max()) {
        throw std::overflow_error("too many productions");
    }
    auto id = Production::ID{static_cast<u32>(productions.size() + 1)};
    productions.push_back(std::move(production));
    by_rule[productions.back().result].push_back(id);
    return id;
}
const Production& Grammar::get(Production::ID id) const { return productions.at(id.index()); }
const std::vector<Production::ID>& Grammar::productions_for(Rule::ID rule) const {
    static const std::vector<Production::ID> empty;
    auto it = by_rule.find(rule);
    return it == by_rule.end() ? empty : it->second;
}

usize Grammar::size() const noexcept { return productions.size(); }

} // namespace frontend::grammar
