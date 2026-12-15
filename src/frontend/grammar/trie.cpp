#include "frontend/grammar/trie.hpp"
#include <stdexcept>

namespace frontend::grammar {
ProductionTrie::ProductionTrie() : nodes(1) {}
void ProductionTrie::insert(const Production& production, Production::ID id) {
    usize current = 0;
    for (const Symbol& symbol : production.symbols) {
        usize next = nodes.size();
        for (const auto& edge : nodes[current].edges) {
            if (edge.kind == symbol.kind && (symbol.kind == SymbolKind::Token
                ? edge.token == symbol.token && edge.split_from == symbol.split_from
                : edge.rule == symbol.rule)) {
                next = edge.child;
                break;
            }
        }
        if (next == nodes.size()) {
            nodes.push_back({});
            nodes[current].edges.push_back({symbol.kind, symbol.token, symbol.rule, next, symbol.split_from});
        }
        current = next;
    }
    nodes[current].productions.push_back(id);
}
const TrieNode& ProductionTrie::root() const { return nodes.front(); }
const TrieNode& ProductionTrie::node(usize index) const { return nodes.at(index); }
} // namespace frontend::grammar
