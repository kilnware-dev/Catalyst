#pragma once

#include "frontend/grammar/production.hpp"

#include <vector>

namespace frontend::grammar {

struct TrieEdge {
    SymbolKind kind;
    Token::Kind token;
    Rule::ID rule;
    usize child;
    Token::Kind split_from{Token::Kind::none};
};

struct TrieNode {
    std::vector<TrieEdge> edges;
    std::vector<Production::ID> productions;
};

class ProductionTrie {
public:
    ProductionTrie();
    void insert(const Production& production, Production::ID id);
    const TrieNode& root() const;
    const TrieNode& node(usize index) const;

private:
    std::vector<TrieNode> nodes;
};

} // namespace frontend::grammar
