#include "frontend/parser/engine.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace frontend {

    using namespace frontend::grammar;

    usize engine::number(forest_node::ID id) { return id ? id.index() + 1 : 0; }

    engine::engine(const Grammar& grammar, const TokenBuffer& tokens, usize start) : grammar(grammar), tokens(tokens) {
        result.forest.token_count = tokens.size();
        stack.push_back({{}, 0, start, {}, {}});
    }

    parse_result engine::run(Rule::ID start_rule, usize start) {
        if (start > tokens.size() || !start_rule || grammar.productions_for(start_rule).empty()) {
            throw std::invalid_argument("invalid parse start or rule");
        }

        for (usize i = 0; i < grammar.size(); ++i) {
            const auto& p = grammar.get(Production::ID{static_cast<u32>(i + 1)});
            for (const auto& symbol : p.symbols) {
                if (symbol.kind == SymbolKind::Rule && (!symbol.rule || grammar.productions_for(symbol.rule).empty())) {
                    throw std::invalid_argument("undefined grammar rule");
                }
            }
        }

        for (auto p : grammar.productions_for(start_rule)) {
            add({p, 0, 0, start, {}});
        }
        while (!pending.empty()) {
            descriptor d = pending.pop();
            const auto& p = grammar.get(d.production);

            if (d.offset == p.symbols.size()) {
                finish(d, p);
                continue;
            }

            const auto& symbol = p.symbols[d.offset];

            if (symbol.kind == SymbolKind::Token) {
                const bool is_split = d.position > tokens.size();
                const auto location = result.forest.position(d.position);
                const bool has_token = location.token_index < tokens.size();
                const Token::Kind actual = !has_token ? Token::Kind::none : is_split
                    ? result.forest.split_positions.at(d.position - tokens.size() - 1).remainder
                    : tokens[location.token_index].kind;
                bool matched = false;

                if (has_token && actual == symbol.token) {
                    const usize next = location.token_index + 1;
                    auto terminal = intern(0, static_cast<usize>(symbol.token), 0, d.position, next);
                    auto prefix = combine(d.production, d.offset + 1, d.prefix, terminal);
                    add({d.production, d.offset + 1, d.stack, next, prefix});
                    matched = true;
                }

                if (!is_split && has_token && symbol.split_from != Token::Kind::none && actual == symbol.split_from) {
                    const usize next = split(location.token_index, symbol.token);
                    auto terminal = intern(0, static_cast<usize>(symbol.token), 0, d.position, next);
                    auto prefix = combine(d.production, d.offset + 1, d.prefix, terminal);
                    add({d.production, d.offset + 1, d.stack, next, prefix});
                    matched = true;
                }

                if (!matched) {
                    fail(d.position, symbol.token);
                }
            } else {
                call(d, symbol.rule);
            }
        }

        return std::move(result);
    }

    void engine::add(descriptor d) { pending.add(d); }

    engine::node_id engine::intern(usize kind, usize label, usize offset, usize begin, usize end) {
        key k{kind, label, offset, begin, end};
        auto it = nodes.find(k);
        if (it != nodes.end()) {
            return it->second;
        }
        if (result.forest.nodes.size() >= static_cast<usize>(std::numeric_limits<u32>::max())) {
            throw std::overflow_error("parse forest exhausted");
        }
        node_id id{static_cast<u32>(result.forest.nodes.size() + 1)};
        forest_node node;
        node.begin = begin;
        node.end = end;
        if (kind == 0) {
            node.terminal = static_cast<Token::Kind>(label);
        }
        if (kind == 1) {
            node.rule = Rule::ID{static_cast<u32>(label)};
        }
        if (kind == 2) {
            node.intermediate = slot{Production::ID{static_cast<u32>(label)}, offset};
        }
        result.forest.nodes.push_back(std::move(node));
        nodes.emplace(k, id);
        return id;
    }

    void engine::pack(node_id parent, Production::ID production, usize offset, usize pivot, node_id left, node_id right) {
        auto k = std::make_tuple(number(parent), production.index(), offset, pivot, number(left), number(right));
        if (!packed_seen.insert(k).second) {
            return;
        }
        usize index = result.forest.packed.size();
        result.forest.packed.push_back({{production, offset}, pivot, left, right});
        result.forest.nodes[parent.index()].alternatives.push_back(index);
    }

    engine::node_id engine::combine(Production::ID production, usize offset, node_id left, node_id right) {
        usize begin = left ? result.forest.get(left).begin : result.forest.get(right).begin;
        usize pivot = result.forest.get(right).begin;
        usize end = result.forest.get(right).end;
        auto parent = intern(2, production.index() + 1, offset, begin, end);
        pack(parent, production, offset, pivot, left, right);
        return parent;
    }

    usize engine::split(usize token_index, Token::Kind remainder) {
        const auto key = std::make_pair(token_index, remainder);
        const auto found = split_positions.find(key);
        if (found != split_positions.end()) {
            return found->second;
        }

        if (result.forest.split_positions.size() >= std::numeric_limits<usize>::max() - tokens.size() - 1) {
            throw std::overflow_error("split position limit exceeded");
        }

        const usize position = tokens.size() + 1 + result.forest.split_positions.size();
        result.forest.split_positions.push_back({token_index, remainder});
        split_positions.emplace(key, position);
        return position;
    }

    void engine::fail(usize at, Token::Kind kind) {
        const auto location = result.forest.position(at);
        const auto current = std::make_pair(location.token_index, location.byte_offset);
        if (!result.failure || current > std::make_pair(result.failure->token_index, result.failure->byte_offset)) {
            result.failure = parse_failure{location.token_index, {}, location.byte_offset};
        }
        if (current == std::make_pair(result.failure->token_index, result.failure->byte_offset)) {
            auto& expected = result.failure->expected;
            if (std::find(expected.begin(), expected.end(), kind) == expected.end()) {
                expected.push_back(kind);
            }
        }
    }

    void engine::resume(usize child, gss_edge e, gss_completion c) {
        auto p = stack[child].return_production;
        auto offset = stack[child].return_offset;
        auto prefix = combine(p, offset, e.prefix, c.result);
        add({p, offset, e.parent, c.end, prefix});
    }

    void engine::call(descriptor d, Rule::ID rule) {
        auto k = std::make_tuple(d.production.index(), d.offset + 1, d.position);
        auto it = stacks.find(k);
        usize child;
        if (it == stacks.end()) {
            child = stack.size();
            stack.push_back({d.production, d.offset + 1, d.position, {}, {}});
            stacks.emplace(k, child);
        } else {
            child = it->second;
        }
        auto& edges = stack[child].edges;
        bool fresh = std::none_of(edges.begin(), edges.end(), [&](gss_edge e) { return e.parent == d.stack && e.prefix == d.prefix; });
        if (fresh) {
            edges.push_back({d.stack, d.prefix});
            auto completed = stack[child].completions;
            for (auto c : completed) {
                resume(child, {d.stack, d.prefix}, c);
            }
        }
        for (auto p : grammar.productions_for(rule)) {
            add({p, 0, child, d.position, {}});
        }
    }

    void engine::finish(descriptor d, const Production& p) {
        usize begin = stack[d.stack].position;
        node_id prefix = d.prefix;
        if (!prefix) {
            prefix = intern(3, 0, 0, begin, begin);
        }
        auto symbol = intern(1, p.result.index() + 1, 0, begin, d.position);
        pack(symbol, d.production, d.offset, d.position, {}, prefix);
        if (d.stack == 0) {
            if (std::find(result.roots.begin(), result.roots.end(), symbol) == result.roots.end()) {
                result.roots.push_back(symbol);
            }
            return;
        }
        auto& completed = stack[d.stack].completions;
        if (std::any_of(completed.begin(), completed.end(), [&](gss_completion c) { return c.end == d.position && c.result == symbol; })) {
            return;
        }
        completed.push_back({d.position, symbol});
        auto edges = stack[d.stack].edges;
        for (auto e : edges) {
            resume(d.stack, e, {d.position, symbol});
        }
    }

} // namespace frontend
