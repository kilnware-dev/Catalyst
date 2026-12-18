#include "frontend/ast/grammar.hpp"
#include "frontend/grammar/language.hpp"
#include "frontend/lexer/lexer.hpp"
#include "frontend/parser/parser.hpp"
#include "frontend/parser/selection.hpp"

#include <catch2/catch_test_macros.hpp>
#include <functional>
#include <string_view>

TEST_CASE("Cinnabar grammar and syntax selection") {
    IdentifierTable identifiers;
    auto grammar = frontend::ast::make_grammar();
    frontend::parser parser(grammar);

    const auto accepts = [&](std::string_view source) {
        auto tokens = frontend::lex(source, identifiers);
        return !parser.parse_complete(frontend::grammar::language_rules::translation_unit(), tokens).roots.empty();
    };

    REQUIRE(accepts("using Function = fn(i32, i32) -> i32;"));
    REQUIRE(accepts("using Callback = (fn(i32, i32) -> i32)*;"));
    REQUIRE(accepts("using Callback = (extern \"system\" fn() -> void)**;"));
    REQUIRE(accepts("using Function = fn() -> i32*;"));
    REQUIRE(!accepts("using Callback = fn*(i32) -> i32;"));
    REQUIRE(!accepts("using Callback = (fn(i32,) -> i32)*;"));
    REQUIRE(accepts("fn main() -> i32 { return 42; }"));
    REQUIRE(accepts("fn answer() -> i32 { return 41; } fn main() -> i32 { return answer(); }"));
    REQUIRE(accepts("fn f(i32 a, i32 b) -> i32 { var x = (a); { i32 y = b; return y; } }"));
    REQUIRE(accepts("fn f() { return; }"));
    REQUIRE(accepts("fn main() -> i32 { if (true) { return 73; } else { return 0; } }"));
    REQUIRE(accepts("class Item { public: i32 value; fn Item(mut this) : this.value = 1 {} }"));
    REQUIRE(accepts("fn check(mut void* value) -> i32 { if (value == nullptr) { return 1; } return 0; }"));
    REQUIRE(accepts("namespace std::io { export class source::native { win32::HANDLE handle; } }"));
    REQUIRE(accepts("namespace std::io { export class sink::native { i32 descriptor; } }"));
    REQUIRE(!accepts("namespace std::io { export class source:: { i32 handle; } }"));
    REQUIRE(!accepts("import\n\nnamespace std::io {}"));
    REQUIRE(accepts("namespace std::io { namespace detail::internal { fn f() {} } }"));
    REQUIRE(!accepts("namespace std:: { }"));
    REQUIRE(!accepts("namespace ::std { }"));
    REQUIRE(accepts("namespace std { export template<typename char_t> class basic_string { fn operator[](this, usize index) -> char_t& { return this.data[index]; } }; }"));
    REQUIRE(accepts("template<typename object_t> requires concept { fn object_t::to_string(object_t value) -> string; } fn to_string(object_t value) -> string { return value.to_string(); }"));
    REQUIRE(accepts("module std { import \"clib.cb\"; }"));
    REQUIRE(accepts("fn loop() { for (usize index = 3; index > 0; --index) { if (index == 1) { break; } } }"));
    REQUIRE(accepts("template<typename... Ts> class Tuple { fn count(this) -> usize { return #countof(Ts); } }"));
    REQUIRE(accepts("using Empty = Tuple<>;"));
    REQUIRE(!accepts("fn bad() -> usize { return #countof(i32); }"));
    REQUIRE(accepts("fn layout() -> usize { return #sizeof(i32) + #alignof(i32); }"));
    REQUIRE(accepts("fn dispatch() { value ?? { case void: yield; case failure error: raise $error; }; }"));
    REQUIRE(!accepts("fn main() -> i32 { return 42 }"));
    REQUIRE(!accepts("fn main( -> i32 { return 42; }"));

    auto tokens = frontend::lex("fn main() -> i32 { return 42; }", identifiers);
    auto parsed = parser.parse_complete(frontend::grammar::language_rules::translation_unit(), tokens);
    REQUIRE(parsed.roots.size() == 1);

    std::function<void(frontend::forest_node::ID)> select_all = [&](frontend::forest_node::ID id) {
        auto match = frontend::select_match(grammar, parsed.forest, id);
        REQUIRE(match);
        for (const auto& capture : match->captures) {
            if (capture.kind == frontend::grammar::SymbolKind::Rule) {
                select_all(capture.node);
            }
        }
    };
    select_all(parsed.roots.front());
}
