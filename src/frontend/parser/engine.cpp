#include "frontend/parser/engine.hpp"

#include <algorithm>
#if defined(CATALYST_PARSER_PROFILE)
#include <chrono>
#endif
#include <limits>
#include <stdexcept>
#include <utility>

namespace frontend {

    using namespace frontend::grammar;

    usize engine::number(forest_node::ID id) { return id ? id.index() + 1 : 0; }

    engine::engine(const Grammar& grammar, const TokenBuffer& tokens, usize start) : grammar(grammar), tokens(tokens) {
        result.forest.token_count = tokens.size();
        result.statistics.tokens = tokens.size();
#if defined(CATALYST_PARSER_PROFILE)
        result.statistics.descriptors_by_production.resize(grammar.size());
        result.statistics.packed_by_production.resize(grammar.size());
        result.statistics.production_rules.resize(grammar.size());
        for (usize index = 0; index < grammar.size(); ++index) {
            result.statistics.production_rules[index] = grammar.get(Production::ID{static_cast<u32>(index + 1)}).result.index() + 1;
        }
#endif
        if (tokens.size() <= std::numeric_limits<usize>::max() / 96) {
            pending.reserve(tokens.size() * 96);
        }
        if (tokens.size() <= std::numeric_limits<usize>::max() / 64) {
            packed_seen.reserve(tokens.size() * 64);
            result.forest.packed.reserve(tokens.size() * 64);
        }
        if (tokens.size() <= std::numeric_limits<usize>::max() / 16) {
            nodes.reserve(tokens.size() * 16);
            stack.reserve(tokens.size() * 16);
            result.forest.nodes.reserve(tokens.size() * 16);
        }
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
#if defined(CATALYST_PARSER_PROFILE)
            const auto worklist_started = std::chrono::steady_clock::now();
#endif
            descriptor d = pending.pop();
#if defined(CATALYST_PARSER_PROFILE)
            result.statistics.worklist_ns += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - worklist_started).count());
            const auto dispatch_started = std::chrono::steady_clock::now();
            ++result.statistics.descriptors_by_production[d.production.index()];
#endif
            ++result.statistics.descriptors_processed;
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
#if defined(CATALYST_PARSER_PROFILE)
            result.statistics.descriptor_dispatch_ns += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - dispatch_started).count());
#endif
        }

        result.statistics.descriptors_created = pending.descriptors_created();
        result.statistics.gss_nodes = stack.size();
        result.statistics.sppf_nodes = result.forest.nodes.size();

        return std::move(result);
    }

    void engine::add(descriptor d) {
#if defined(CATALYST_PARSER_PROFILE)
        const auto started = std::chrono::steady_clock::now();
        ++result.statistics.worklist_add_attempts;
        const usize created_before = pending.descriptors_created();
#endif
        pending.add(d);
#if defined(CATALYST_PARSER_PROFILE)
        if (pending.descriptors_created() == created_before) {
            ++result.statistics.worklist_add_duplicates;
        }
        result.statistics.worklist_max_size = std::max<std::uint64_t>(result.statistics.worklist_max_size, pending.size());
        result.statistics.worklist_ns += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - started).count());
#endif
    }

    engine::node_id engine::intern(usize kind, usize label, usize offset, usize begin, usize end) {
#if defined(CATALYST_PARSER_PROFILE)
        const auto started = std::chrono::steady_clock::now();
#endif
        key k{kind, label, offset, begin, end};
        auto [it, inserted] = nodes.try_emplace(k);
        if (!inserted) {
#if defined(CATALYST_PARSER_PROFILE)
            ++result.statistics.sppf_intern_hits;
            result.statistics.sppf_intern_ns += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - started).count());
#endif
            return it->second;
        }
#if defined(CATALYST_PARSER_PROFILE)
        ++result.statistics.sppf_intern_misses;
#endif
        if (result.forest.nodes.size() >= static_cast<usize>(std::numeric_limits<u32>::max())) {
            nodes.erase(it);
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
        it->second = id;
#if defined(CATALYST_PARSER_PROFILE)
        result.statistics.sppf_intern_ns += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - started).count());
#endif
        return id;
    }

    void engine::pack(node_id parent, Production::ID production, usize offset, usize pivot, node_id left, node_id right) {
#if defined(CATALYST_PARSER_PROFILE)
        const auto started = std::chrono::steady_clock::now();
#endif
        const std::array<usize, 6> k{number(parent), production.index(), offset, pivot, number(left), number(right)};
        if (!packed_seen.insert(k).second) {
#if defined(CATALYST_PARSER_PROFILE)
            ++result.statistics.packed_node_duplicates;
            result.statistics.sppf_pack_ns += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - started).count());
#endif
            return;
        }
#if defined(CATALYST_PARSER_PROFILE)
        ++result.statistics.packed_nodes_created;
        ++result.statistics.packed_by_production[production.index()];
#endif
        usize index = result.forest.packed.size();
        result.forest.packed.push_back({{production, offset}, pivot, left, right});
        result.forest.nodes[parent.index()].alternatives.push_back(index);
#if defined(CATALYST_PARSER_PROFILE)
        result.statistics.sppf_pack_ns += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - started).count());
#endif
    }

    engine::node_id engine::combine(Production::ID production, usize offset, node_id left, node_id right) {
#if defined(CATALYST_PARSER_PROFILE)
        const auto started = std::chrono::steady_clock::now();
#endif
        usize begin = left ? result.forest.get(left).begin : result.forest.get(right).begin;
        usize pivot = result.forest.get(right).begin;
        usize end = result.forest.get(right).end;
        auto parent = intern(2, production.index() + 1, offset, begin, end);
        pack(parent, production, offset, pivot, left, right);
#if defined(CATALYST_PARSER_PROFILE)
        result.statistics.sppf_combine_ns += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - started).count());
#endif
        return parent;
    }

    usize engine::split(usize token_index, Token::Kind remainder) {
        const auto key = std::make_pair(token_index, remainder);
        const auto [found, inserted] = split_positions.try_emplace(key, 0);
        if (!inserted) {
            return found->second;
        }
        if (result.forest.split_positions.size() >= std::numeric_limits<usize>::max() - tokens.size() - 1) {
            split_positions.erase(found);
            throw std::overflow_error("split position limit exceeded");
        }

        const usize position = tokens.size() + 1 + result.forest.split_positions.size();
        found->second = position;
        result.forest.split_positions.push_back({token_index, remainder});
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
#if defined(CATALYST_PARSER_PROFILE)
        const auto started = std::chrono::steady_clock::now();
#endif
        const std::array<usize, 3> k{d.production.index(), d.offset + 1, d.position};
        const auto [it, inserted] = stacks.try_emplace(k, stack.size());
        const usize child = it->second;
        if (inserted) {
            stack.push_back({d.production, d.offset + 1, d.position, {}, {}});
        }
        auto& edges = stack[child].edges;
        const bool fresh = std::none_of(edges.begin(), edges.end(), [&](gss_edge e) {
#if defined(CATALYST_PARSER_PROFILE)
            ++result.statistics.gss_edge_comparisons;
#endif
            return e.parent == d.stack && e.prefix == d.prefix;
        });
        if (fresh) {
            edges.push_back({d.stack, d.prefix});
#if defined(CATALYST_PARSER_PROFILE)
            ++result.statistics.gss_edges_created;
#endif
            for (const auto& c : stack[child].completions) {
                resume(child, {d.stack, d.prefix}, c);
            }
        }
        for (auto p : grammar.productions_for(rule)) {
            add({p, 0, child, d.position, {}});
        }
#if defined(CATALYST_PARSER_PROFILE)
        result.statistics.gss_ns += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - started).count());
#endif
    }

    void engine::finish(descriptor d, const Production& p) {
#if defined(CATALYST_PARSER_PROFILE)
        const auto started = std::chrono::steady_clock::now();
#endif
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
#if defined(CATALYST_PARSER_PROFILE)
            result.statistics.gss_ns += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - started).count());
#endif
            return;
        }
        auto& completed = stack[d.stack].completions;
#if defined(CATALYST_PARSER_PROFILE)
        ++result.statistics.gss_completion_attempts;
#endif
        if (std::any_of(completed.begin(), completed.end(), [&](gss_completion c) {
            return c.end == d.position && c.result == symbol;
        })) {
#if defined(CATALYST_PARSER_PROFILE)
            ++result.statistics.gss_completion_duplicates;
            result.statistics.gss_ns += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - started).count());
#endif
            return;
        }
        completed.push_back({d.position, symbol});
#if defined(CATALYST_PARSER_PROFILE)
        ++result.statistics.gss_completions_created;
#endif
        for (const auto& e : stack[d.stack].edges) {
            resume(d.stack, e, {d.position, symbol});
        }
#if defined(CATALYST_PARSER_PROFILE)
        result.statistics.gss_ns += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - started).count());
#endif
    }

} // namespace frontend
