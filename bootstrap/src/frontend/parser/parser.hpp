#pragma once

#include "frontend/parser/sppf/forest.hpp"
#include "frontend/token.hpp"
#include <cstdint>
#include <optional>
#include <vector>

namespace frontend {

struct parse_failure {
    usize token_index{};
    std::vector<Token::Kind> expected;
    usize byte_offset{};
};

struct ParserStatistics {
    std::uint64_t tokens = 0;
    std::uint64_t descriptors_created = 0;
    std::uint64_t descriptors_processed = 0;
    std::uint64_t gss_nodes = 0;
    std::uint64_t sppf_nodes = 0;
#if defined(CRUCIBLE_PARSER_PROFILE)
    std::uint64_t descriptor_dispatch_ns = 0;
    std::uint64_t worklist_ns = 0;
    std::uint64_t gss_ns = 0;
    std::uint64_t sppf_intern_ns = 0;
    std::uint64_t sppf_pack_ns = 0;
    std::uint64_t sppf_combine_ns = 0;
    std::uint64_t worklist_add_attempts = 0;
    std::uint64_t worklist_add_duplicates = 0;
    std::uint64_t worklist_max_size = 0;
    std::uint64_t gss_edge_comparisons = 0;
    std::uint64_t gss_completion_attempts = 0;
    std::uint64_t gss_completion_duplicates = 0;
    std::uint64_t gss_edges_created = 0;
    std::uint64_t gss_completions_created = 0;
    std::uint64_t sppf_intern_hits = 0;
    std::uint64_t sppf_intern_misses = 0;
    std::uint64_t packed_nodes_created = 0;
    std::uint64_t packed_node_duplicates = 0;
    std::vector<std::uint64_t> descriptors_by_production;
    std::vector<std::uint64_t> packed_by_production;
    std::vector<std::uint64_t> accepted_packed_by_production;
    std::vector<std::uint64_t> production_rules;
#endif
};

struct parse_result {
    parse_forest forest;
    std::vector<forest_node::ID> roots;
    std::optional<parse_failure> failure;
    ParserStatistics statistics;
};

// The grammar outlives the parser and is immutable during each parse.
// Roots cover all endpoints; callers decide whether EOF must be consumed.
class parser {
public:
    explicit parser(const grammar::Grammar& grammar) : grammar(grammar) {}
    parse_result parse(grammar::Rule::ID start_rule, const TokenBuffer& tokens, usize start = 0) const;
    parse_result parse_complete(grammar::Rule::ID start_rule, const TokenBuffer& tokens, usize start = 0) const;
private:
    const grammar::Grammar& grammar;
};

} // namespace frontend
