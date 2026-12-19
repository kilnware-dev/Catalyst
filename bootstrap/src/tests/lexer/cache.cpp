#include "frontend/lexer/lexer.hpp"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <random>
#include <string>

int main() {
    frontend::LexicalCache cache;
    auto compare = [&](std::string_view text) {
        cache.update(text);
        IdentifierTable expected_ids, actual_ids;
        std::vector<frontend::Token> expected_comments;
        const auto expected = frontend::lex(text, expected_ids, &expected_comments);
        const auto actual = cache.copy_tokens(actual_ids);
        assert(expected.size() == actual.size());
        for (usize i = 0; i < expected.size(); ++i) {
            assert(expected[i].kind == actual[i].kind);
            assert(expected[i].offset == actual[i].offset);
            assert(expected[i].length == actual[i].length);
            assert(bool(expected[i].text) == bool(actual[i].text));
            if (expected[i].text) assert(expected_ids.find(expected[i].text) == actual_ids.find(actual[i].text));
        }
        assert(expected_comments.size() == cache.comments().size());
        for (usize i = 0; i < expected_comments.size(); ++i) {
            assert(expected_comments[i].offset == cache.comments()[i].offset);
            assert(expected_comments[i].length == cache.comments()[i].length);
        }
    };
    std::string source = "fn main() -> i32 {\n";
    for (int i = 0; i < 500; ++i) source += "  discard 12; // comment\n";
    source += "return 0;\n}";
    compare(source);
    source.replace(source.find("12"), 2, "123");
    compare(source);
    assert(cache.relexed_tokens() < 15);
    compare(source);
    assert(cache.relexed_tokens() == 0);
    compare("fn f() { /* a\nb */ discard R\"tag(a\nb)tag\"; }");
    compare("fn f() { /* a\nb  discard R\"tag(a\nb)tag\"; }");
    compare("fn f() { /* a\nb */ discard R\"tag(a\nb)tag\"; }");
    compare("fn f() { discard \"\"\"a\nb\"\"\"; }");
    compare("fn f() { discard \"\"\"a\nb\"\"; }");
    compare("fn f() { discard \"\"\"a\nb\"\"\"; }");

    std::mt19937 rng(42);
    const std::string alphabet = "abR8u0123\n\r /*\\\"'<>;_#.+-";
    source = "fn f() { discard R\"x(abc)x\"; /* comment */ return; }";
    compare(source);
    for (int i = 0; i < 5000; ++i) {
        auto pos = rng() % (source.size() + 1);
        if (!source.empty() && pos < source.size() && rng() % 2) source.erase(pos, 1 + rng() % 3);
        else source.insert(pos, 1, alphabet[rng() % alphabet.size()]);
        compare(source);
    }
}
