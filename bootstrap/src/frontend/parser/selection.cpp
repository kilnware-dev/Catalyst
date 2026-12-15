#include "frontend/parser/selection.hpp"

#include <algorithm>
#include <vector>

namespace frontend {

std::expected<Match, selection_error> select_match(const grammar::Grammar& grammar, const parse_forest& forest,
                                                  forest_node::ID node_id) {
    const forest_node& node = forest.get(node_id);
    if (!node.rule || node.alternatives.empty()) {
        return std::unexpected(selection_error{selection_error_kind::invalid_forest, node_id});
    }
    if (node.alternatives.size() != 1) {
        return std::unexpected(selection_error{selection_error_kind::ambiguous, node_id});
    }

    const packed_node& selected = forest.packed.at(node.alternatives.front());
    const grammar::Production& production = grammar.get(selected.slot.production);
    if (production.result != node.rule || selected.slot.offset != production.symbols.size() || selected.left || !selected.right) {
        return std::unexpected(selection_error{selection_error_kind::invalid_forest, node_id});
    }

    Match match{selected.slot.production, node.begin, node.end, {}};
    match.captures.reserve(production.symbols.size());
    std::vector<forest_node::ID> active;
    auto collect = [&](auto&& self, forest_node::ID part_id) -> std::expected<void, selection_error> {
        if (!part_id || part_id.index() >= forest.nodes.size() ||
            std::find(active.begin(), active.end(), part_id) != active.end()) {
            return std::unexpected(selection_error{selection_error_kind::invalid_forest, part_id});
        }
        active.push_back(part_id);
        const auto collect_part = [&]() -> std::expected<void, selection_error> {
        const forest_node& part = forest.get(part_id);
        if (part.intermediate) {
            if (part.alternatives.empty()) {
                return std::unexpected(selection_error{selection_error_kind::invalid_forest, part_id});
            }
            if (part.alternatives.size() != 1) {
                return std::unexpected(selection_error{selection_error_kind::ambiguous, part_id});
            }
            const packed_node& packed = forest.packed.at(part.alternatives.front());
            if (packed.slot.production != selected.slot.production || !packed.right) {
                return std::unexpected(selection_error{selection_error_kind::invalid_forest, part_id});
            }
            if (packed.left) {
                auto left = self(self, packed.left);
                if (!left) {
                    return left;
                }
            }
            return self(self, packed.right);
        }
        if (!part.terminal && !part.rule) {
            if (part.begin == part.end) {
                return {};
            }
            return std::unexpected(selection_error{selection_error_kind::invalid_forest, part_id});
        }
        const usize index = match.captures.size();
        if (index >= production.symbols.size()) {
            return std::unexpected(selection_error{selection_error_kind::invalid_forest, part_id});
        }
        const grammar::Symbol& symbol = production.symbols[index];
        const bool valid_terminal = part.terminal && symbol.kind == grammar::SymbolKind::Token && *part.terminal == symbol.token;
        const bool valid_rule = part.rule && symbol.kind == grammar::SymbolKind::Rule && part.rule == symbol.rule;
        if (!valid_terminal && !valid_rule) {
            return std::unexpected(selection_error{selection_error_kind::invalid_forest, part_id});
        }
        match.captures.push_back({symbol.kind, index, part.begin, part.end, part_id});
        return {};
        };
        auto result = collect_part();
        active.pop_back();
        return result;
    };

    if (auto result = collect(collect, selected.right); !result) {
        return std::unexpected(result.error());
    }
    if (match.captures.size() != production.symbols.size()) {
        return std::unexpected(selection_error{selection_error_kind::invalid_forest, node_id});
    }
    return match;
}

} // namespace frontend
