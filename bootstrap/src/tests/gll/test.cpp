#include "frontend/ast/storage.hpp"
#include "frontend/grammar/trie.hpp"
#include "frontend/parser/parser.hpp"
#include "frontend/parser/selection.hpp"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>

using namespace frontend;
using namespace frontend::grammar;

Symbol terminal(Token::Kind kind) {
    return {SymbolKind::Token, kind, {}};
}

Symbol rule(Rule::ID id) {
    return {SymbolKind::Rule, {}, id};
}

TokenBuffer input(IdentifierTable& table, std::initializer_list<Token::Kind> kinds) {
    TokenBuffer tokens(table);
    for (auto k : kinds) {
        tokens.push_back(Token::make_punctuator(k));
    }
    return tokens;
}

bool accepts(const parse_result& result, usize end) {
    return std::any_of(result.roots.begin(), result.roots.end(),
                       [&](auto id) { return result.forest.get(id).end == end; });
}
TEST_CASE("GLL engine and core AST storage") {
    IdentifierTable table;
    const auto a = Token::Kind::punc_plus;
    const auto b = Token::Kind::punc_minus;
    Rule::ID S{1};
    Rule::ID A{2};
    {
        Grammar g;
        auto first = g.add({S, {terminal(a), terminal(a)}, 0});
        auto second = g.add({S, {terminal(a), terminal(b)}, 0});
        ProductionTrie trie;
        trie.insert(g.get(first), first);
        trie.insert(g.get(second), second);
        REQUIRE(trie.root().edges.size() == 1);
        auto t = input(table, {a, b});
        auto r = frontend::parser(g).parse(S, t);
        REQUIRE(accepts(r, 2));
        auto selected = select_match(g, r.forest, r.roots.front());
        REQUIRE((selected && selected->production == second && selected->captures.size() == 2));
        REQUIRE((selected->captures[0].token_begin == 0 && selected->captures[1].token_end == 2));
        auto bad = input(table, {a});
        auto failure = frontend::parser(g).parse(S, bad);
        REQUIRE((!accepts(failure, 1) && failure.failure && failure.failure->token_index == 1 &&
                 failure.failure->expected.size() == 2));
    }
    {
        Grammar g;
        g.add({S, {rule(S), terminal(a)}, 0});
        g.add({S, {terminal(a)}, 0});
        auto t = input(table, {a, a, a});
        auto r = frontend::parser(g).parse(S, t);
        REQUIRE(accepts(r, 3));
    }
    {
        Grammar g;
        g.add({S, {rule(A)}, 0});
        g.add({A, {rule(S), terminal(a)}, 0});
        g.add({A, {}, 0});
        auto t = input(table, {a, a});
        auto r = frontend::parser(g).parse(S, t);
        REQUIRE((accepts(r, 0) && accepts(r, 2)));
    }
    {
        Grammar g;
        g.add({S, {rule(S), rule(S)}, 0});
        g.add({S, {terminal(a)}, 0});
        auto t = input(table, {a, a, a});
        auto r = frontend::parser(g).parse(S, t);
        REQUIRE(accepts(r, 3));
        auto root = *std::find_if(r.roots.begin(), r.roots.end(), [&](auto id) { return r.forest.get(id).end == 3; });
        REQUIRE(!r.forest.get(root).alternatives.empty());
        auto selected = select_match(g, r.forest, root);
        REQUIRE((!selected && selected.error().kind == selection_error_kind::ambiguous));
        bool ambiguous = false;
        for (const auto& node : r.forest.nodes) {
            if (node.alternatives.size() > 1) {
                ambiguous = true;
            }
        }
        REQUIRE(ambiguous);
    }
    {
        Grammar g;
        g.add({S, {rule(A), rule(A)}, 0});
        g.add({A, {}, 0});
        g.add({A, {terminal(a)}, 0});
        auto t = input(table, {a});
        auto r = frontend::parser(g).parse(S, t);
        REQUIRE((accepts(r, 0) && accepts(r, 1)));
        bool ambiguous = false;
        for (const auto& node : r.forest.nodes) {
            if (node.alternatives.size() > 1) {
                ambiguous = true;
            }
        }
        REQUIRE(ambiguous);
    }
    {
        Grammar g;
        g.add({S, {rule(S)}, 0});
        g.add({S, {}, 0});
        auto t = input(table, {});
        auto r = frontend::parser(g).parse(S, t);
        REQUIRE(accepts(r, 0));
        REQUIRE(r.forest.get(r.roots.front()).alternatives.size() == 2);
    }
    {
        Grammar grammar;
        grammar.add({S, {terminal(a)}, 0});
        grammar.add({S, {terminal(a), terminal(a)}, 0});
        frontend::parser parser(grammar);

        auto complete_tokens = input(table, {a});
        complete_tokens.push_back(Token::make_end_of_file());
        auto complete = parser.parse_complete(S, complete_tokens);
        REQUIRE(complete.roots.size() == 1);
        REQUIRE(!complete.failure);

        auto extra_tokens = input(table, {a, b});
        extra_tokens.push_back(Token::make_end_of_file());
        auto extra = parser.parse_complete(S, extra_tokens);
        REQUIRE(extra.roots.empty());
        REQUIRE((extra.failure && extra.failure->token_index == 1));
        REQUIRE(std::find(extra.failure->expected.begin(), extra.failure->expected.end(), Token::Kind::end_of_file) !=
                extra.failure->expected.end());
        REQUIRE(std::find(extra.failure->expected.begin(), extra.failure->expected.end(), a) !=
                extra.failure->expected.end());

        Grammar consuming_eof;
        consuming_eof.add({S, {terminal(a), terminal(Token::Kind::end_of_file)}, 0});
        auto consumed = frontend::parser(consuming_eof).parse_complete(S, complete_tokens);
        REQUIRE(consumed.roots.size() == 1);
    }
    {
        const auto greater = Token::Kind::punc_rchevron;
        const auto shift = Token::Kind::punc_rchevron_rchevron;
        const Symbol close{SymbolKind::Token, greater, {}, shift};
        Grammar grammar;
        grammar.add({S, {close, close}, 0});

        auto tokens = input(table, {shift});
        auto parsed = frontend::parser(grammar).parse_complete(S, tokens);
        REQUIRE(parsed.roots.size() == 1);

        bool first_half = false;
        bool second_half = false;
        for (const auto& node : parsed.forest.nodes) {
            if (node.terminal != greater) {
                continue;
            }
            const auto begin = parsed.forest.position(node.begin);
            const auto end = parsed.forest.position(node.end);
            first_half |=
                begin.token_index == 0 && begin.byte_offset == 0 && end.token_index == 0 && end.byte_offset == 1;
            second_half |=
                begin.token_index == 0 && begin.byte_offset == 1 && end.token_index == 1 && end.byte_offset == 0;
        }
        REQUIRE((first_half && second_half));

        Grammar shift_grammar;
        shift_grammar.add({S, {terminal(shift)}, 0});
        REQUIRE(frontend::parser(shift_grammar).parse_complete(S, tokens).roots.size() == 1);

        Grammar not_split;
        not_split.add({S, {terminal(greater), terminal(greater)}, 0});
        REQUIRE(frontend::parser(not_split).parse_complete(S, tokens).roots.empty());

        Grammar missing_second_half;
        missing_second_half.add({S, {close, terminal(a)}, 0});
        auto failed = frontend::parser(missing_second_half).parse_complete(S, tokens);
        REQUIRE((failed.roots.empty() && failed.failure));
        REQUIRE((failed.failure->token_index == 0 && failed.failure->byte_offset == 1));

        Grammar partial;
        partial.add({S, {close}, 0});
        auto unfinished = frontend::parser(partial).parse_complete(S, tokens);
        REQUIRE((unfinished.roots.empty() && unfinished.failure));
        REQUIRE((unfinished.failure->token_index == 0 && unfinished.failure->byte_offset == 1));

        Grammar alternatives;
        alternatives.add({S, {close, close}, 0});
        alternatives.add({S, {terminal(shift)}, 0});
        auto ambiguous = frontend::parser(alternatives).parse_complete(S, tokens);
        REQUIRE(ambiguous.roots.size() == 1);
        REQUIRE(ambiguous.forest.get(ambiguous.roots.front()).alternatives.size() == 2);
    }
    {
        frontend::ast::ExpressionStorage storage;
        REQUIRE(!storage.contains(frontend::ast::Expression::ID{}));
        frontend::ast::Expression::ID invalid{
            frontend::ast::Expression::Kind{6}, frontend::ast::Expression::Index{1}, {}};
        REQUIRE(!storage.contains(invalid));
        frontend::ast::Expression::ID missing{
            frontend::ast::Expression::Kind{1}, frontend::ast::Expression::Index{1}, {}};
        REQUIRE(!storage.contains(missing));
    }
}
