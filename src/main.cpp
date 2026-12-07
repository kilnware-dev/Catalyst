#include "frontend/lexer.hpp"
#include "intermediate/parser.hpp"

#include <charconv>
#include <iostream>

using namespace intermediate;

struct IntegerExpr {
    static constexpr auto trigger = static_cast<detail::TokenKind>(3);

    i64 value;

    template <typename AST> static Expr::ID parse(detail::Parser& parser, AST& ast) {
        auto token = parser.expect(trigger);
        auto text = parser.text(token);

        i64 value{};

        auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);

        if (ec != std::errc{} || ptr != text.data() + text.size()) {
            throw std::runtime_error("Invalid integer literal");
        }

        parser.terminate();

        return ast.template emplace<IntegerExpr>(value);
    }
};

const char* source = R"(
    10;
    20
    42;
)";

int main() {
    auto tokens = frontend::lex(source);

    for (const auto& token : tokens) {
        std::cout << "Token kind: " << static_cast<int>(token.kind)
                  << ", value: " << tokens.string_interner().find(token.text) << '\n';
    }

    try {
        auto ast = intermediate::parse<IntegerExpr>(tokens);

        std::cout << "\nParsed integers:\n";

        for (const auto& expr : ast.pool<IntegerExpr>()) {
            std::cout << expr.value << '\n';
        }
    } catch (const std::exception& error) {
        std::cerr << "Parsing failed: " << error.what() << '\n';
        return 1;
    }

    return 0;
}