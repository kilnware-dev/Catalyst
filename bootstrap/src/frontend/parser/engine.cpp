#include "frontend/parser/engine.hpp"

#include <algorithm>
#if defined(CRUCIBLE_PARSER_PROFILE)
#include <chrono>
#endif
#include <limits>
#include <stdexcept>
#include <utility>

namespace frontend {

    using namespace frontend::grammar;

    usize engine::number(forest_node::ID id) { return id ? id.index() + 1 : 0; }

    engine::engine(const Grammar& grammar, const TokenBuffer& tokens, usize start) : grammar(grammar), tokens(tokens), pending(start), active_order(start * 2) {
        result.forest.token_count = tokens.size();
        compute_first_sets();
        result.statistics.tokens = tokens.size();
#if defined(CRUCIBLE_PARSER_PROFILE)
        result.statistics.descriptors_by_production.resize(grammar.size());
        result.statistics.packed_by_production.resize(grammar.size());
        result.statistics.production_rules.resize(grammar.size());
        for (usize index = 0; index < grammar.size(); ++index) {
            result.statistics.production_rules[index] = grammar.get(Production::ID{static_cast<u32>(index + 1)}).result.index() + 1;
        }
#endif
        pending.reserve(128);
        if (tokens.size() <= std::numeric_limits<usize>::max() / 12) {
            result.forest.packed.reserve(tokens.size() * 12);
        }
        if (tokens.size() <= std::numeric_limits<usize>::max() / 16) {
            for (auto& index : nodes) index.reserve(128);
            stacks.reserve(64);
            stack.reserve(tokens.size() * 16);
            result.forest.nodes.reserve(tokens.size() * 16);
        }
        stack.emplace_back(start, &gss_arena);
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

        compute_follow_sets(start_rule);
        predictions.resize(rule_first.size() * token_set{}.size());
        schedule_rule(start_rule, 0, start, {});
        while (!pending.empty()) {
#if defined(CRUCIBLE_PARSER_PROFILE)
            const auto worklist_started = std::chrono::steady_clock::now();
#endif
            descriptor d = pending.pop();
            advance_position(d.position);
#if defined(CRUCIBLE_PARSER_PROFILE)
            result.statistics.worklist_ns += static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - worklist_started).count());
            const auto dispatch_started = std::chrono::steady_clock::now();
            ++result.statistics.descriptors_by_production[d.production.index()];
#endif
            ++result.statistics.descriptors_processed;
            const auto& p = grammar.get(d.production);

            if (d.offset == p.symbols.size()) {
                finish(d, p);
#if defined(CRUCIBLE_PARSER_PROFILE)
                result.statistics.descriptor_dispatch_ns += static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - dispatch_started).count());
#endif
                continue;
            }

            const auto& symbol = p.symbols[d.offset];

            if (symbol.kind == SymbolKind::Token) {
                const bool is_split = d.position > tokens.size();
                const auto location = result.forest.position(d.position);
                const bool has_token = location.token_index < tokens.size();
                const Token::Kind actual = !has_token ? Token::Kind::none
                                           : is_split ? result.forest.split_positions.at(d.position - tokens.size() - 1).remainder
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
#if defined(CRUCIBLE_PARSER_PROFILE)
            result.statistics.descriptor_dispatch_ns += static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - dispatch_started).count());
#endif
        }

        result.statistics.descriptors_created = pending.descriptors_created();
        result.statistics.gss_nodes = stack.size();
        result.statistics.sppf_nodes = result.forest.nodes.size();
        if (result.failure) {
            result.failure->expected.reserve(failure_expected.count());
            for (usize expected = 0; expected < failure_expected.size(); ++expected) {
                if (failure_expected.test(expected)) {
                    result.failure->expected.push_back(static_cast<Token::Kind>(expected));
                }
            }
        }

        return std::move(result);
    }

    void engine::compute_follow_sets(Rule::ID start_rule) {
        rule_follow.resize(rule_first.size());
        rule_follow[start_rule.index()].set();

        bool changed;
        do {
            changed = false;
            for (usize index = 0; index < grammar.size(); ++index) {
                const Production& production = grammar.get(Production::ID{static_cast<u32>(index + 1)});
                for (usize offset = 0; offset < production.symbols.size(); ++offset) {
                    const Symbol& symbol = production.symbols[offset];
                    if (symbol.kind != SymbolKind::Rule) {
                        continue;
                    }

                    token_set suffix_first;
                    bool suffix_nullable = true;
                    for (usize suffix = offset + 1; suffix < production.symbols.size(); ++suffix) {
                        const Symbol& next = production.symbols[suffix];
                        if (next.kind == SymbolKind::Token) {
                            suffix_first.set(static_cast<usize>(next.token));
                            if (next.split_from != Token::Kind::none) {
                                suffix_first.set(static_cast<usize>(next.split_from));
                            }
                            suffix_nullable = false;
                            break;
                        }

                        const usize next_rule = next.rule.index();
                        suffix_first |= rule_first[next_rule];
                        if (rule_nullable[next_rule] == 0) {
                            suffix_nullable = false;
                            break;
                        }
                    }

                    const usize child = symbol.rule.index();
                    const token_set previous = rule_follow[child];
                    rule_follow[child] |= suffix_first;
                    if (suffix_nullable) {
                        rule_follow[child] |= rule_follow[production.result.index()];
                    }
                    changed |= previous != rule_follow[child];
                }
            }
        } while (changed);
    }

    void engine::compute_first_sets() {
        usize rule_count = 0;
        for (usize index = 0; index < grammar.size(); ++index) {
            const Production& production = grammar.get(Production::ID{static_cast<u32>(index + 1)});
            rule_count = std::max(rule_count, production.result.index() + 1);
            for (const Symbol& symbol : production.symbols) {
                if (symbol.kind == SymbolKind::Rule && symbol.rule) {
                    rule_count = std::max(rule_count, symbol.rule.index() + 1);
                }
            }
        }

        rule_first.resize(rule_count);
        rule_expected.resize(rule_count);
        rule_nullable.resize(rule_count);
        bool changed;
        do {
            changed = false;
            for (usize index = 0; index < grammar.size(); ++index) {
                const Production& production = grammar.get(Production::ID{static_cast<u32>(index + 1)});
                const usize result_index = production.result.index();
                bool nullable_prefix = true;
                for (const Symbol& symbol : production.symbols) {
                    if (symbol.kind == SymbolKind::Token) {
                        const usize expected = static_cast<usize>(symbol.token);
                        if (!rule_expected[result_index].test(expected)) {
                            rule_expected[result_index].set(expected);
                            changed = true;
                        }
                        if (!rule_first[result_index].test(expected)) {
                            rule_first[result_index].set(expected);
                            changed = true;
                        }
                        if (symbol.split_from != Token::Kind::none) {
                            const usize split_from = static_cast<usize>(symbol.split_from);
                            if (!rule_first[result_index].test(split_from)) {
                                rule_first[result_index].set(split_from);
                                changed = true;
                            }
                        }
                        nullable_prefix = false;
                        break;
                    }

                    if (!symbol.rule) {
                        nullable_prefix = false;
                        break;
                    }

                    const usize child = symbol.rule.index();
                    const auto previous_first = rule_first[result_index];
                    const auto previous_expected = rule_expected[result_index];
                    rule_first[result_index] |= rule_first[child];
                    rule_expected[result_index] |= rule_expected[child];
                    changed |= previous_first != rule_first[result_index] || previous_expected != rule_expected[result_index];
                    if (rule_nullable[child] == 0) {
                        nullable_prefix = false;
                        break;
                    }
                }
                if (nullable_prefix && rule_nullable[result_index] == 0) {
                    rule_nullable[result_index] = 1;
                    changed = true;
                }
            }
        } while (changed);

        production_first.resize(grammar.size());
        production_expected.resize(grammar.size());
        production_nullable.resize(grammar.size());
        for (usize index = 0; index < grammar.size(); ++index) {
            const Production& production = grammar.get(Production::ID{static_cast<u32>(index + 1)});
            bool nullable_prefix = true;
            for (const Symbol& symbol : production.symbols) {
                if (symbol.kind == SymbolKind::Token) {
                    production_expected[index].set(static_cast<usize>(symbol.token));
                    production_first[index].set(static_cast<usize>(symbol.token));
                    if (symbol.split_from != Token::Kind::none) {
                        production_first[index].set(static_cast<usize>(symbol.split_from));
                    }
                    nullable_prefix = false;
                    break;
                }

                if (!symbol.rule) {
                    nullable_prefix = false;
                    break;
                }

                const usize child = symbol.rule.index();
                production_first[index] |= rule_first[child];
                production_expected[index] |= rule_expected[child];
                if (rule_nullable[child] == 0) {
                    nullable_prefix = false;
                    break;
                }
            }
            production_nullable[index] = nullable_prefix ? 1 : 0;
        }
    }

    Token::Kind engine::lookahead(usize position) const {
        const bool is_split = position > tokens.size();
        const auto location = result.forest.position(position);
        if (location.token_index >= tokens.size()) {
            return Token::Kind::none;
        }
        return is_split ? result.forest.split_positions.at(position - tokens.size() - 1).remainder : tokens[location.token_index].kind;
    }

    void engine::schedule_rule(Rule::ID rule, usize stack_index, usize position, node_id prefix) {
        const usize actual = static_cast<usize>(lookahead(position));
        auto& prediction = predictions[rule.index() * token_set{}.size() + actual];
        if (!prediction.ready) {
            const token_set& follow = rule_follow[rule.index()];
            bool rejected_nullable = false;
            for (Production::ID production : grammar.productions_for(rule)) {
                const usize index = production.index();
                if (production_first[index].test(actual) || (production_nullable[index] != 0 && follow.test(actual))) {
                    prediction.accepted.push_back(production);
                } else {
                    prediction.rejected |= production_expected[index];
                    rejected_nullable |= production_nullable[index] != 0;
                }
            }
            if (rejected_nullable) {
                token_set expected_follow = follow;
                expected_follow.set(0, false);
                prediction.rejected |= expected_follow;
            }
            prediction.ready = true;
        }
        for (auto production : prediction.accepted) {
            add({production, 0, stack_index, position, prefix});
        }
        const auto& rejected = prediction.rejected;
        if (rejected.none()) {
            return;
        }
        const auto location = result.forest.position(position);
        const auto current = std::make_pair(location.token_index, location.byte_offset);
        if (!result.failure || current > std::make_pair(result.failure->token_index, result.failure->byte_offset)) {
            result.failure = parse_failure{location.token_index, {}, location.byte_offset};
            failure_expected = rejected;
        } else if (current == std::make_pair(result.failure->token_index, result.failure->byte_offset)) {
            failure_expected |= rejected;
        }
    }

    void engine::add(descriptor d) {
#if defined(CRUCIBLE_PARSER_PROFILE)
        const auto started = std::chrono::steady_clock::now();
        ++result.statistics.worklist_add_attempts;
        const usize created_before = pending.descriptors_created();
#endif
        const auto location = result.forest.position(d.position);
        pending.add(d, location.token_index, location.byte_offset);
#if defined(CRUCIBLE_PARSER_PROFILE)
        if (pending.descriptors_created() == created_before) {
            ++result.statistics.worklist_add_duplicates;
        }
        result.statistics.worklist_max_size = std::max<std::uint64_t>(result.statistics.worklist_max_size, pending.size());
        result.statistics.worklist_ns +=
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count());
#endif
    }

    usize engine::position_order(usize position) const {
        const auto loc = result.forest.position(position);
        return loc.token_index * 2 + loc.byte_offset;
    }

    void engine::advance_position(usize position) {
        const usize next = position_order(position);
        if (next == active_order) return;
        // The position-ordered descriptor queue never goes backwards:
        // only nodes ending at the current position or a terminal's next
        // position can still be interned. Existing forest IDs remain valid.
        while (active_order < next) {
            nodes[active_order % nodes.size()].clear();
            ++active_order;
        }
        stacks.clear();
    }

    engine::node_id engine::intern(usize kind, usize label, usize offset, usize begin, usize end) {
#if defined(CRUCIBLE_PARSER_PROFILE)
        const auto started = std::chrono::steady_clock::now();
#endif
        key k{kind, label, offset, begin, end};
        const auto end_order = position_order(end);
        if (end_order < active_order || end_order - active_order > 2)
            throw std::logic_error("non-monotonic forest node");
        auto [it, inserted] = nodes[end_order % nodes.size()].try_emplace(k);
        if (!inserted) {
#if defined(CRUCIBLE_PARSER_PROFILE)
            ++result.statistics.sppf_intern_hits;
            result.statistics.sppf_intern_ns +=
                static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count());
#endif
            return it;
        }
#if defined(CRUCIBLE_PARSER_PROFILE)
        ++result.statistics.sppf_intern_misses;
#endif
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
        it = id;
#if defined(CRUCIBLE_PARSER_PROFILE)
        result.statistics.sppf_intern_ns +=
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count());
#endif
        return id;
    }

    void engine::pack(node_id parent, Production::ID production, usize offset, usize pivot, node_id left, node_id right) {
#if defined(CRUCIBLE_PARSER_PROFILE)
        const auto started = std::chrono::steady_clock::now();
#endif
        const auto& alternatives = result.forest.nodes[parent.index()].alternatives;
        if (std::any_of(alternatives.begin(), alternatives.end(), [&](usize index) {
            const auto& existing = result.forest.packed[index];
            return existing.slot.production == production && existing.slot.offset == offset &&
                   existing.pivot == pivot && existing.left == left && existing.right == right;
        })) {
#if defined(CRUCIBLE_PARSER_PROFILE)
            ++result.statistics.packed_node_duplicates;
            result.statistics.sppf_pack_ns +=
                static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count());
#endif
            return;
        }
#if defined(CRUCIBLE_PARSER_PROFILE)
        ++result.statistics.packed_nodes_created;
        ++result.statistics.packed_by_production[production.index()];
#endif
        usize index = result.forest.packed.size();
        result.forest.packed.push_back({{production, offset}, pivot, left, right});
        result.forest.nodes[parent.index()].alternatives.push_back(index);
#if defined(CRUCIBLE_PARSER_PROFILE)
        result.statistics.sppf_pack_ns +=
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count());
#endif
    }

    engine::node_id engine::combine(Production::ID production, usize offset, node_id left, node_id right) {
#if defined(CRUCIBLE_PARSER_PROFILE)
        const auto started = std::chrono::steady_clock::now();
#endif
        usize begin = left ? result.forest.get(left).begin : result.forest.get(right).begin;
        usize pivot = result.forest.get(right).begin;
        usize end = result.forest.get(right).end;
        if (!left && offset == 1) {
#if defined(CRUCIBLE_PARSER_PROFILE)
            result.statistics.sppf_combine_ns += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - started).count());
#endif
            return right;
        }
        auto parent = intern(2, production.index() + 1, offset, begin, end);
        pack(parent, production, offset, pivot, left, right);
#if defined(CRUCIBLE_PARSER_PROFILE)
        result.statistics.sppf_combine_ns +=
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count());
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
            failure_expected.reset();
        }
        if (current == std::make_pair(result.failure->token_index, result.failure->byte_offset)) {
            failure_expected.set(static_cast<usize>(kind));
        }
    }

    // Reject only a provably mismatching immediate terminal. Record exactly
    // the failure that dispatching that descriptor would have recorded.
    bool engine::terminal_viable(Production::ID p, usize offset, usize position) {
        const auto& symbols = grammar.get(p).symbols;
        if (offset == symbols.size() || symbols[offset].kind != SymbolKind::Token)
            return true;
        const auto& symbol = symbols[offset];
        const auto location = result.forest.position(position);
        if (location.token_index < tokens.size()) {
            const auto actual = lookahead(position);
            if (actual == symbol.token ||
                (position <= tokens.size() && symbol.split_from != Token::Kind::none && actual == symbol.split_from))
                return true;
        }
        fail(position, symbol.token);
        return false;
    }

    void engine::resume(gss_edge e, gss_completion c) {
        auto p = e.return_production;
        auto offset = e.return_offset;
        if (!terminal_viable(p, offset, c.end)) return;
        auto prefix = combine(p, offset, e.prefix, c.result);
        add({p, offset, e.parent, c.end, prefix});
    }

    void engine::call(descriptor d, Rule::ID rule) {
#if defined(CRUCIBLE_PARSER_PROFILE)
        const auto started = std::chrono::steady_clock::now();
#endif
        const std::array<usize, 2> k{rule.index(), d.position};
        const auto [it, inserted] = stacks.try_emplace(k, stack.size());
        const usize child = it;
        if (inserted) {
            stack.emplace_back(d.position, &gss_arena);
        }
        auto& edges = stack[child].edges;
        // A processed descriptor determines exactly one edge (including the
        // return slot). The worklist already deduplicates all such descriptors.
        const gss_edge edge{d.stack, d.prefix, d.production, d.offset + 1};
        edges.push_back(edge);
#if defined(CRUCIBLE_PARSER_PROFILE)
        ++result.statistics.gss_edges_created;
#endif
        for (const auto& c : stack[child].completions) {
            resume(edge, c);
        }
        if (inserted) {
            schedule_rule(rule, child, d.position, {});
        }
#if defined(CRUCIBLE_PARSER_PROFILE)
        result.statistics.gss_ns +=
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count());
#endif
    }

    void engine::finish(descriptor d, const Production& p) {
#if defined(CRUCIBLE_PARSER_PROFILE)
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
#if defined(CRUCIBLE_PARSER_PROFILE)
            result.statistics.gss_ns +=
                static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count());
#endif
            return;
        }
        auto& completed = stack[d.stack].completions;
#if defined(CRUCIBLE_PARSER_PROFILE)
        ++result.statistics.gss_completion_attempts;
#endif
        if (std::any_of(completed.begin(), completed.end(), [&](gss_completion c) { return c.end == d.position && c.result == symbol; })) {
#if defined(CRUCIBLE_PARSER_PROFILE)
            ++result.statistics.gss_completion_duplicates;
            result.statistics.gss_ns +=
                static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count());
#endif
            return;
        }
        completed.push_back({d.position, symbol});
#if defined(CRUCIBLE_PARSER_PROFILE)
        ++result.statistics.gss_completions_created;
#endif
        for (const auto& e : stack[d.stack].edges) {
            resume(e, {d.position, symbol});
        }
#if defined(CRUCIBLE_PARSER_PROFILE)
        result.statistics.gss_ns +=
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - started).count());
#endif
    }

} // namespace frontend
