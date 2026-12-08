#pragma once

#include "ast.hpp"
#include "core/diagnostic.hpp"
#include "frontend/token.hpp"
#include "grammar/grammar.hpp"

#include <array>
#include <expected>
#include <charconv>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace intermediate {

    namespace detail {

        using TokenKind = decltype(frontend::Token::kind);

        inline constexpr auto eof_kind = frontend::Token::Kind::end_of_file;
        inline constexpr auto semicolon_kind = frontend::Token::Kind::punc_semicolon;

        class Parser {
          public:
            explicit Parser(const frontend::TokenBuffer& tokens, core::Diagnostics& diagnostics)
                : tokens(tokens), diagnostics(diagnostics), current(tokens.begin()), end(tokens.end()) {}

            bool eof() const { return current == end || current->kind == eof_kind; }

            const frontend::Token& peek() const {
                if (eof()) {
                    throw std::runtime_error("Unexpected EOF");
                }

                return *current;
            }

            core::Result<frontend::Token> consume() {
                if (eof()) { return std::unexpected(core::Error(core::ErrorCode::UnexpectedEOF, current_span())); }
                auto token = *current;
                ++current;
                return token;
            }

            bool check(TokenKind kind) const { return !eof() && peek().kind == kind; }

            bool match(TokenKind kind) {
                if (!check(kind)) {
                    return false;
                }

                ++current;
                return true;
            }

            core::Result<frontend::Token> expect(TokenKind kind) {
                if (!check(kind)) {
                    return std::unexpected(core::Error(
                        eof() ? core::ErrorCode::UnexpectedEOF : core::ErrorCode::ExpectedToken,
                        current_span(), "Expected token kind " + std::to_string(static_cast<int>(kind))));
                }
                auto token = *current++;
                return token;
            }

            core::Result<void> terminate() { auto result = expect(semicolon_kind); if (!result) return std::unexpected(result.error()); return {}; }

            std::string_view text(const frontend::Token& token) const { return tokens.string_interner().find(token.text); }

            auto position() const { return current; }
            std::optional<TokenKind> peek_kind(usize lookahead = 0) const {
                auto token = current;
                while (lookahead-- > 0 && token != end) ++token;
                if (token == end || token->kind == eof_kind) return std::nullopt;
                return token->kind;
            }
            core::SourceSpan span(const frontend::Token& token) const { return {token.offset, token.length}; }
            core::SourceSpan current_span() const {
                return current == end ? core::SourceSpan{} : core::SourceSpan{current->offset, current->length};
            }
            void synchronize() { while (!eof()) { if (match(semicolon_kind)) return; ++current; } }
            void report(core::Error error) { diagnostics.errors.push_back(std::move(error)); }

          private:
            using Iterator = decltype(std::declval<const frontend::TokenBuffer&>().begin());

            const frontend::TokenBuffer& tokens;
            core::Diagnostics& diagnostics;

            Iterator current;
            Iterator end;
        };

        template<typename AST> core::Result<Expr::ID> parse_expression(Parser&, AST&);
        template<typename... Exprs> struct Dispatch;

        template<typename Rule, typename AST, typename State, typename Value>
        core::Result<void> evaluate(const Rule&, Parser&, AST&, State&, Value&);
        template<typename AST, typename State>
        core::Result<void> evaluate(grammar::CompoundBlock, Parser&, AST&, State&, std::vector<Expr::ID>&);

        template<frontend::Token::Kind Kind, typename AST, typename State, typename Value>
        core::Result<void> evaluate(grammar::Token<Kind>, Parser& parser, AST&, State&, Value& value) {
            auto token = parser.expect(Kind);
            if (!token) return std::unexpected(token.error());
            if constexpr (std::is_same_v<Value, frontend::Token::Symbol>) {
                value = token->text;
            } else if constexpr (std::is_integral_v<Value>) {
                const std::string_view text = parser.text(*token);
                const bool hexadecimal = text.starts_with("0x") || text.starts_with("0X");
                const bool binary = text.starts_with("0b") || text.starts_with("0B");
                const bool floating = hexadecimal
                    ? text.find_first_of(".pP") != std::string_view::npos
                    : text.find_first_of(".eE") != std::string_view::npos;
                if (floating) {
                    return std::unexpected(core::Error(core::ErrorCode::UnsupportedFeature, parser.span(*token),
                                                       "Floating-point literals are recognized but not yet supported by this bootstrap compiler"));
                }

                unsigned base = 10;
                if (hexadecimal) {
                    base = 16;
                } else if (binary) {
                    base = 2;
                } else if (text.size() > 1 && text.front() == '0') {
                    base = 8;
                }

                std::string digits = std::string();
                digits.reserve(text.size());
                for (const char character : text) {
                    if (character != '\'') {
                        digits.push_back(character);
                    }
                }
                if (hexadecimal || binary) {
                    digits.erase(0, 2);
                }

                auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value,
                                                    static_cast<int>(base));
                if (error != std::errc{} || end != digits.data() + digits.size())
                    return std::unexpected(core::Error(core::ErrorCode::InvalidIntegerLiteral, parser.span(*token)));
            }
            return {};
        }

        template<typename AST, typename State>
        core::Result<void> evaluate(grammar::Expression, Parser& parser, AST& ast, State&, Expr::ID& value) {
            auto result = parse_expression(parser, ast);
            if (!result) return std::unexpected(result.error());
            value = *result;
            return {};
        }

        template<typename AST, typename State>
        core::Result<void> evaluate(grammar::TypeName, Parser& parser, AST&, State&, frontend::Token::Symbol& value) {
            auto kind = parser.peek_kind();
            bool is_type = false;
            if (kind) for (auto candidate : grammar::type_name_kinds) is_type = is_type || *kind == candidate;
            if (!is_type)
                return std::unexpected(core::Error(core::ErrorCode::ExpectedToken, parser.current_span(), "Expected a type name"));
            auto token = parser.consume();
            if (!token) return std::unexpected(token.error());
            value = token->text;
            return {};
        }

        template<auto Member, typename Rule, typename AST, typename State>
        core::Result<void> evaluate(grammar::Capture<Member, Rule> capture, Parser& parser, AST& ast, State& state, std::monostate&) {
            return evaluate(capture.rule, parser, ast, state, state.*Member);
        }

        template<std::size_t Index, typename... Rules, typename AST, typename State>
        core::Result<void> evaluate_sequence(const grammar::Sequence<Rules...>& sequence, Parser& parser, AST& ast, State& state) {
            if constexpr (Index == sizeof...(Rules)) return {};
            else {
                std::monostate ignored;
                auto result = evaluate(std::get<Index>(sequence.rules), parser, ast, state, ignored);
                if (!result) return std::unexpected(result.error());
                return evaluate_sequence<Index + 1>(sequence, parser, ast, state);
            }
        }

        template<typename... Rules, typename AST, typename State>
        core::Result<void> evaluate(grammar::Sequence<Rules...> sequence, Parser& parser, AST& ast, State& state, std::monostate&) {
            return evaluate_sequence<0>(sequence, parser, ast, state);
        }

        template<typename Rule, typename AST, typename State, typename Value>
        core::Result<void> evaluate(const Rule&, Parser&, AST&, State&, Value&) {
            static_assert(sizeof(Rule) == 0, "Unsupported grammar rule or capture type");
            std::unreachable();
        }

        template<typename Node, typename AST>
        core::Result<Expr::ID> parse_node(Parser& parser, AST& ast) {
            Node node{};
            std::monostate ignored;
            auto result = evaluate(Node::grammar, parser, ast, node, ignored);
            if (!result) return std::unexpected(result.error());
            return ast.template emplace<Node>(std::move(node));
        }

        inline constexpr usize token_kind_count =
            static_cast<usize>(frontend::Token::Kind::punc_ellipsis) + 1;

        struct TrieNode {
            std::array<int, token_kind_count> edges{};
            int handler = -1;
            TrieNode() { edges.fill(-1); }
        };

        template <typename... Exprs> struct Dispatch {
            using AST = AbstractSyntaxTree<Exprs...>;
            using Handler = core::Result<Expr::ID> (*)(Parser&, AST&);

            struct Registry {
                std::vector<TrieNode> nodes{TrieNode{}};
                std::vector<Handler> handlers;

                int child(int node, frontend::Token::Kind kind) {
                    auto& edge = nodes[static_cast<usize>(node)].edges[static_cast<usize>(kind)];
                    if (edge < 0) {
                        const int next = static_cast<int>(nodes.size());
                        edge = next;
                        nodes.emplace_back();
                        return next;
                    }
                    return edge;
                }

                template<frontend::Token::Kind Kind>
                bool insert(grammar::Token<Kind>, int& node) {
                    node = child(node, Kind);
                    return true;
                }
                bool insert(grammar::Expression, int&) { return false; }
                bool insert(grammar::CompoundBlock, int&) { return false; }
                bool insert(grammar::TypeName, int& node) {
                    const int parent = node;
                    int next = -1;
                    for (auto kind : grammar::type_name_kinds) {
                        const int edge = nodes[static_cast<usize>(parent)].edges[static_cast<usize>(kind)];
                        if (edge >= 0) {
                            if (next >= 0 && next != edge)
                                throw std::logic_error("Cannot merge divergent type-name grammar prefixes");
                            next = edge;
                        }
                    }
                    if (next < 0) { next = static_cast<int>(nodes.size()); nodes.emplace_back(); }
                    for (auto kind : grammar::type_name_kinds)
                        nodes[static_cast<usize>(parent)].edges[static_cast<usize>(kind)] = next;
                    node = next;
                    return true;
                }
                template<auto Member, typename Rule>
                bool insert(grammar::Capture<Member, Rule> capture, int& node) {
                    return insert(capture.rule, node);
                }
                template<std::size_t Index, typename... Rules>
                bool insert_sequence(const grammar::Sequence<Rules...>& sequence, int& node) {
                    if constexpr (Index == sizeof...(Rules)) return true;
                    else if (!insert(std::get<Index>(sequence.rules), node)) return false;
                    else return insert_sequence<Index + 1>(sequence, node);
                }
                template<typename... Rules>
                bool insert(grammar::Sequence<Rules...> sequence, int& node) {
                    return insert_sequence<0>(sequence, node);
                }

                template<typename Node>
                void add() {
                    const int handler_index = static_cast<int>(handlers.size());
                    handlers.push_back(&parse_node<Node, AST>);
                    int node = 0;
                    insert(Node::grammar, node);
                    if (nodes[static_cast<usize>(node)].handler >= 0)
                        throw std::logic_error("Ambiguous identical grammar productions");
                    nodes[static_cast<usize>(node)].handler = handler_index;
                }

                Registry() { (add<Exprs>(), ...); }
            };

            static const Registry& registry() { static const Registry value; return value; }

            static core::Result<Expr::ID> parse(Parser& parser, AST& ast) {
                const auto& grammar = registry();
                int node = 0;
                int selected = grammar.nodes[0].handler;
                for (usize offset = 0;; ++offset) {
                    auto kind = parser.peek_kind(offset);
                    if (!kind) break;
                    const int next = grammar.nodes[static_cast<usize>(node)].edges[static_cast<usize>(*kind)];
                    if (next < 0) break;
                    node = next;
                    const int handler = grammar.nodes[static_cast<usize>(node)].handler;
                    if (handler >= 0) selected = handler;
                }
                if (selected < 0) {
                    return std::unexpected(core::Error(core::ErrorCode::UnregisteredExpression, parser.current_span()));
                }

                auto before = parser.position();
                auto id = grammar.handlers[static_cast<usize>(selected)](parser, ast);

                if (!id) return std::unexpected(id.error());
                if (parser.position() == before) {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(), "Parser made no progress"));
                }

                return id;
            }
        };

        template<typename AST, typename State>
        core::Result<void> evaluate(grammar::CompoundBlock, Parser& parser, AST& ast, State&, std::vector<Expr::ID>& body) {
            auto open = parser.expect(frontend::Token::Kind::punc_lbrace);
            if (!open) return std::unexpected(open.error());

            while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rbrace)) {
                auto parsed = [&]<typename... Ts>(std::tuple<Ts...>*) {
                    return Dispatch<Ts...>::parse(parser, ast);
                }(static_cast<typename AST::Types*>(nullptr));
                if (!parsed) return std::unexpected(parsed.error());
                body.push_back(*parsed);
            }

            auto close = parser.expect(frontend::Token::Kind::punc_rbrace);
            if (!close) return std::unexpected(close.error());
            return {};
        }

        template<typename AST>
        core::Result<Expr::ID> parse_expression(Parser& parser, AST& ast) {
            return [&]<typename... Ts>(std::tuple<Ts...>*) {
                return Dispatch<Ts...>::parse(parser, ast);
            }(static_cast<typename AST::Types*>(nullptr));
        }

    } // namespace detail

    template<typename AST> struct ParseResult {
        AST ast;
        core::Diagnostics diagnostics;
        explicit operator bool() const noexcept { return diagnostics.ok(); }
    };

    template <typename... Exprs> ParseResult<AbstractSyntaxTree<Exprs...>> parse(const frontend::TokenBuffer& tokens) {
        ParseResult<AbstractSyntaxTree<Exprs...>> result;
        detail::Parser parser(tokens, result.diagnostics);

        while (!parser.eof()) {
            auto before = parser.position();
            auto parsed = detail::Dispatch<Exprs...>::parse(parser, result.ast);
            if (!parsed) {
                parser.report(std::move(parsed.error()));
                parser.synchronize();
            }
            if (!parser.eof() && parser.position() == before) {
                auto consumed = parser.consume();
                if (!consumed) parser.report(std::move(consumed.error()));
            }
        }

        return result;
    }

} // namespace intermediate
