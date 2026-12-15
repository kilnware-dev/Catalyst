#pragma once

#include "frontend/parser/gss/node.hpp"
#include "frontend/parser/parser.hpp"
#include "frontend/parser/worklist.hpp"

#include <functional>
#include <map>
#include <set>
#include <tuple>
#include <vector>

namespace frontend {

    class engine {
      public:
        engine(const grammar::Grammar& grammar, const TokenBuffer& tokens, usize start);
        parse_result run(grammar::Rule::ID start_rule, usize start);

      private:
        using node_id = forest_node::ID;
        using key = std::tuple<usize, usize, usize, usize, usize>;
        static usize number(node_id id);

        const grammar::Grammar& grammar;
        const TokenBuffer& tokens;
        parse_result result;
        worklist pending;
        std::map<key, node_id> nodes;
        std::set<std::tuple<usize, usize, usize, usize, usize, usize>> packed_seen;
        std::vector<gss_node> stack;
        std::map<std::tuple<usize, usize, usize>, usize> stacks;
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
