#pragma once

#include "frontend/parser/gss/node.hpp"
#include "frontend/parser/parser.hpp"
#include "frontend/parser/worklist.hpp"
#include "frontend/parser/flat_map.hpp"
#include <memory_resource>

#include <array>
#include <bitset>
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
        using token_set = std::bitset<static_cast<usize>(Token::Kind::punc_ellipsis) + 1>;

        struct array_hash {
            template <usize Size>
            usize operator()(const std::array<usize, Size>& value) const noexcept {
                u64 hash = 0xcbf29ce484222325ULL;
                for (usize part : value) {
                    hash = (hash ^ static_cast<u64>(part)) * 0x100000001b3ULL;
                }
                hash ^= hash >> 33;
                hash *= 0xff51afd7ed558ccdULL;
                hash ^= hash >> 33;
                return static_cast<usize>(hash);
            }
        };

        static usize number(node_id id);

        const grammar::Grammar& grammar;
        const TokenBuffer& tokens;
        parse_result result;
        worklist pending;
        std::array<flat_map<key, node_id, array_hash>, 3> nodes;
        usize active_order;
        usize position_order(usize position) const;
        void advance_position(usize position);

        std::pmr::monotonic_buffer_resource gss_arena;
        std::vector<gss_node> stack;
        flat_map<std::array<usize, 2>, usize, array_hash> stacks;
        std::map<std::pair<usize, Token::Kind>, usize> split_positions;
        std::vector<token_set> production_first;
        std::vector<token_set> production_expected;
        std::vector<std::uint8_t> production_nullable;
        std::vector<token_set> rule_first;
        std::vector<token_set> rule_expected;
        std::vector<std::uint8_t> rule_nullable;
        std::vector<token_set> rule_follow;
        token_set failure_expected;
        struct prediction {
            std::vector<grammar::Production::ID> accepted;
            token_set rejected;
            bool ready{};
        };
        std::vector<prediction> predictions;

        void compute_first_sets();
        void compute_follow_sets(grammar::Rule::ID start_rule);
        Token::Kind lookahead(usize position) const;
        void schedule_rule(grammar::Rule::ID rule, usize stack, usize position, node_id prefix);
        void add(descriptor item);
        node_id intern(usize kind, usize label, usize offset, usize begin, usize end);
        void pack(node_id parent, grammar::Production::ID production, usize offset, usize pivot, node_id left, node_id right);
        node_id combine(grammar::Production::ID production, usize offset, node_id left, node_id right);
        usize split(usize token_index, Token::Kind remainder);
        void fail(usize at, Token::Kind kind);
        bool terminal_viable(grammar::Production::ID production, usize offset, usize position);
        void resume(gss_edge edge, gss_completion completion);
        void call(descriptor item, grammar::Rule::ID rule);
        void finish(descriptor item, const grammar::Production& production);
    };

} // namespace frontend
