#include "frontend/parser/parser.hpp"
#include "frontend/grammar/trie.hpp"
#include "frontend/ast/storage.hpp"
#include <algorithm>
#include <cassert>
#include <iostream>
using namespace frontend;
using namespace frontend::grammar;
using namespace frontend::parser;

Symbol terminal(Token::Kind kind) { return {SymbolKind::Token, kind, {}}; }
Symbol rule(Rule::ID id) { return {SymbolKind::Rule, {}, id}; }
TokenBuffer input(IdentifierTable& table, std::initializer_list<Token::Kind> kinds) {
    TokenBuffer tokens(table);
    for (auto k : kinds) tokens.push_back(Token::make_punctuator(k));
    return tokens;
}
bool accepts(const parse_result& result, usize end) {
    return std::any_of(result.roots.begin(), result.roots.end(), [&](auto id) { return result.forest.get(id).end == end; });
}
int main() {
    IdentifierTable table;
    auto a = Token::Kind::punc_plus, b = Token::Kind::punc_minus;
    Rule::ID S{1}, A{2};
    {
        Grammar g;
        auto first = g.add({S, {terminal(a), terminal(a)}, 0});
        auto second = g.add({S, {terminal(a), terminal(b)}, 0});
        ProductionTrie trie; trie.insert(g.get(first), first); trie.insert(g.get(second), second);
        assert(trie.root().edges.size() == 1);
        auto t = input(table, {a,b}); auto r = frontend::parser::parser(g).parse(S,t);
        assert(accepts(r,2));
        auto bad = input(table, {a}); auto failure = frontend::parser::parser(g).parse(S,bad);
        assert(!accepts(failure,1) && failure.failure && failure.failure->token_index == 1 && failure.failure->expected.size() == 2);
    }
    {
        Grammar g; g.add({S,{rule(S),terminal(a)},0}); g.add({S,{terminal(a)},0});
        auto t=input(table,{a,a,a}); auto r=frontend::parser::parser(g).parse(S,t); assert(accepts(r,3));
    }
    {
        Grammar g; g.add({S,{rule(A)},0}); g.add({A,{rule(S),terminal(a)},0}); g.add({A,{},0});
        auto t=input(table,{a,a}); auto r=frontend::parser::parser(g).parse(S,t); assert(accepts(r,0) && accepts(r,2));
    }
    {
        Grammar g; g.add({S,{rule(S),rule(S)},0}); g.add({S,{terminal(a)},0});
        auto t=input(table,{a,a,a}); auto r=frontend::parser::parser(g).parse(S,t); assert(accepts(r,3));
        auto root=*std::find_if(r.roots.begin(),r.roots.end(),[&](auto id){return r.forest.get(id).end==3;});
        assert(!r.forest.get(root).alternatives.empty());
        bool ambiguous=false; for (const auto& node:r.forest.nodes) if (node.alternatives.size()>1) ambiguous=true;
        assert(ambiguous);
    }
    {
        Grammar g; g.add({S,{rule(A),rule(A)},0}); g.add({A,{},0}); g.add({A,{terminal(a)},0});
        auto t=input(table,{a}); auto r=frontend::parser::parser(g).parse(S,t); assert(accepts(r,0) && accepts(r,1));
        bool ambiguous=false; for (const auto& node:r.forest.nodes) if (node.alternatives.size()>1) ambiguous=true;
        assert(ambiguous);
    }
    {
        Grammar g; g.add({S,{rule(S)},0}); g.add({S,{},0});
        auto t=input(table,{}); auto r=frontend::parser::parser(g).parse(S,t);
        assert(accepts(r,0));
        assert(r.forest.get(r.roots.front()).alternatives.size()==2);
    }
    {
        frontend::ast::ExpressionStorage storage;
        assert(!storage.contains(frontend::ast::Expression::ID{}));
        frontend::ast::Expression::ID invalid{frontend::ast::Expression::Kind{6}, frontend::ast::Expression::Index{1}, {}};
        assert(!storage.contains(invalid));
        frontend::ast::Expression::ID missing{frontend::ast::Expression::Kind{1}, frontend::ast::Expression::Index{1}, {}};
        assert(!storage.contains(missing));
    }
    std::cout << "GLL tests passed\n";
}
