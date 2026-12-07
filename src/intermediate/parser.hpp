#pragma once

#include "ast.hpp"
#include "frontend/token.hpp"

#include <array>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace intermediate {

    namespace detail {

        using TokenKind = decltype(frontend::Token::kind);

        inline constexpr auto eof_kind = static_cast<TokenKind>(5);
        inline constexpr auto semicolon_kind = static_cast<TokenKind>(83);

        class Parser {
          public:
            explicit Parser(const frontend::TokenBuffer& tokens)
                : tokens(tokens), current(tokens.begin()), end(tokens.end()) {}

            bool eof() const { return current == end || current->kind == eof_kind; }

            const frontend::Token& peek() const {
                if (eof()) {
                    throw std::runtime_error("Unexpected EOF");
                }

                return *current;
            }

            frontend::Token consume() {
                auto token = peek();
                ++current;
                return token;
            }

            bool check(TokenKind kind) const { return !eof() && peek().kind == kind; }

            bool match(TokenKind kind) {
                if (!check(kind)) {
                    return false;
                }

                consume();
                return true;
            }

            frontend::Token expect(TokenKind kind) {
                if (!check(kind)) {
                    std::cerr << "Expected token kind: " << static_cast<int>(kind);

                    if (eof()) {
                        std::cerr << ", but got EOF\n";
                    } else {
                        std::cerr << ", but got: " << static_cast<int>(peek().kind) << " ('" << text(peek()) << "')\n";
                    }

                    throw std::runtime_error("Unexpected token");
                }

                return consume();
            }

            void terminate() { expect(semicolon_kind); }

            std::string_view text(const frontend::Token& token) const { return tokens.string_interner().find(token.text); }

            auto position() const { return current; }

          private:
            using Iterator = decltype(std::declval<const frontend::TokenBuffer&>().begin());

            const frontend::TokenBuffer& tokens;

            Iterator current;
            Iterator end;
        };

        template <typename... Exprs> struct Dispatch {
            using AST = AbstractSyntaxTree<Exprs...>;
            using Handler = Expr::ID (*)(Parser&, AST&);

            static consteval usize table_size() {
                usize max = 0;

                ((max = static_cast<usize>(Exprs::trigger) > max ? static_cast<usize>(Exprs::trigger) : max), ...);

                return max + 1;
            }

            static consteval auto make_table() {
                std::array<Handler, table_size()> table{};

                auto register_expr = [&]<typename T>() {
                    auto index = static_cast<usize>(T::trigger);

                    if (table[index] != nullptr) {
                        throw "Duplicate expression trigger";
                    }

                    table[index] = &T::template parse<AST>;
                };

                (register_expr.template operator()<Exprs>(), ...);

                return table;
            }

            static constexpr auto table = make_table();

            static Expr::ID parse(Parser& parser, AST& ast) {
                auto index = static_cast<usize>(parser.peek().kind);

                if (index >= table.size() || !table[index]) {
                    throw std::runtime_error("No parser registered for token kind");
                }

                auto before = parser.position();
                auto id = table[index](parser, ast);

                if (parser.position() == before) {
                    throw std::logic_error("Expression parser did not consume input");
                }

                return id;
            }
        };

    } // namespace detail

    template <typename... Exprs> AbstractSyntaxTree<Exprs...> parse(const frontend::TokenBuffer& tokens) {
        AbstractSyntaxTree<Exprs...> ast;
        detail::Parser parser(tokens);

        while (!parser.eof()) {
            detail::Dispatch<Exprs...>::parse(parser, ast);
        }

        return ast;
    }

} // namespace intermediate