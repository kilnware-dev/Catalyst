#pragma once

#include "frontend/parser/gss/node.hpp"
#include "frontend/parser/parser.hpp"
#include "frontend/parser/worklist.hpp"

#include <array>
#include <functional>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <tuple>
#include <vector>

namespace frontend {

    class engine {
      public:
        engine(const grammar::Grammar& grammar, const TokenBuffer& tokens, usize start);
        parse_result run(grammar::Rule::ID start_rule, usize start);

      private:
        using node_id = forest_node::ID;
        using key = std::array<usize, 5>;

        struct array_hash {
            template <usize Size>
            usize operator()(const std::array<usize, Size>& value) const noexcept {
                usize hash = 0;
                for (usize part : value) {
                    hash ^= std::hash<usize>{}(part) + static_cast<usize>(0x9e3779b9) + (hash << 6) + (hash >> 2);
                }
                return hash;
            }
        };

        static usize number(node_id id);

        const grammar::Grammar& grammar;
        const TokenBuffer& tokens;
        parse_result result;
        worklist pending;
        std::unordered_map<key, node_id, array_hash> nodes;
        std::unordered_set<std::array<usize, 6>, array_hash> packed_seen;
        std::vector<gss_node> stack;
        std::unordered_map<std::array<usize, 3>, usize, array_hash> stacks;
        std::map<std::pair<usize, Token::Kind>, usize> split_positions;

        void add(descriptor item);
        node_id intern(usize kind, usize label, usize offset, usize begin, usize end);
        void pack(node_id parent, grammar::Production::ID production, usize offset, usize pivot, node_id left, node_id right);
        node_id combine(grammar::Production::ID production, usize offset, node_id left, node_id right);
        usize split(usize token_index, Token::Kind remainder);
        void fail(usize at, Token::Kind kind);
        void resume(usize child, gss_edge edge, gss_completion completion);
        void call(descriptor item, grammar::Rule::ID rule);
        void finish(descriptor item, const grammar::Production& production);
    };

} // namespace frontend
