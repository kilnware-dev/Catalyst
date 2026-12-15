#include "frontend/parser/parser.hpp"
#include "frontend/parser/engine.hpp"

#include <algorithm>
#include <utility>

namespace frontend {

    parse_result parser::parse(grammar::Rule::ID start_rule, const TokenBuffer& tokens, usize start) const {
        return engine(grammar, tokens, start).run(start_rule, start);
    }

    parse_result parser::parse_complete(grammar::Rule::ID start_rule, const TokenBuffer& tokens, usize start) const {
        parse_result result = parse(start_rule, tokens, start);
        const bool has_eof = !tokens.empty() && tokens[tokens.size() - 1].kind == Token::Kind::end_of_file;
        const usize input_end = has_eof ? tokens.size() - 1 : tokens.size();
        source_position furthest_partial{start, 0};
        bool has_partial = false;

        for (forest_node::ID root : result.roots) {
            const usize end = result.forest.get(root).end;
            if (end != input_end && !(has_eof && end == tokens.size())) {
                const source_position position = result.forest.position(end);
                if (!has_partial || std::make_pair(position.token_index, position.byte_offset) >
                                        std::make_pair(furthest_partial.token_index, furthest_partial.byte_offset)) {
                    furthest_partial = position;
                }
                has_partial = true;
            }
        }

        std::erase_if(result.roots, [&](forest_node::ID root) {
            const usize end = result.forest.get(root).end;
            return end != input_end && !(has_eof && end == tokens.size());
        });

        if (!result.roots.empty()) {
            result.failure.reset();
#if defined(CRUCIBLE_PARSER_PROFILE)
            result.statistics.accepted_packed_by_production.resize(result.statistics.packed_by_production.size());
            std::vector<std::uint8_t> reached_nodes(result.forest.nodes.size());
            std::vector<std::uint8_t> reached_packed(result.forest.packed.size());
            std::vector<forest_node::ID> pending_nodes(result.roots.begin(), result.roots.end());
            while (!pending_nodes.empty()) {
                const forest_node::ID current = pending_nodes.back();
                pending_nodes.pop_back();
                if (!current || current.index() >= reached_nodes.size() || reached_nodes[current.index()] != 0) {
                    continue;
                }
                reached_nodes[current.index()] = 1;
                const forest_node& node = result.forest.nodes[current.index()];
                for (usize alternative : node.alternatives) {
                    if (alternative >= result.forest.packed.size() || reached_packed[alternative] != 0) {
                        continue;
                    }
                    reached_packed[alternative] = 1;
                    const packed_node& packed = result.forest.packed[alternative];
                    ++result.statistics.accepted_packed_by_production[packed.slot.production.index()];
                    if (packed.left) {
                        pending_nodes.push_back(packed.left);
                    }
                    if (packed.right) {
                        pending_nodes.push_back(packed.right);
                    }
                }
            }
#endif
            return result;
        }

        const auto partial = std::make_pair(furthest_partial.token_index, furthest_partial.byte_offset);
        if (has_partial && (!result.failure || partial > std::make_pair(result.failure->token_index, result.failure->byte_offset))) {
            result.failure = parse_failure{furthest_partial.token_index, {Token::Kind::end_of_file}, furthest_partial.byte_offset};
        } else if (has_partial && result.failure && partial == std::make_pair(result.failure->token_index, result.failure->byte_offset) &&
                   std::find(result.failure->expected.begin(), result.failure->expected.end(), Token::Kind::end_of_file) ==
                       result.failure->expected.end()) {
            result.failure->expected.push_back(Token::Kind::end_of_file);
        }

        return result;
    }

} // namespace frontend
