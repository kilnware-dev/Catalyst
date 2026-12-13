#pragma once

#include "intermediate/parser.hpp"

#include <string>
#include <vector>

namespace intermediate {

    struct NamespaceDecl {
        frontend::Token::Symbol name{};
        core::SourceSpan name_span{};
        core::SourceSpan span{};
        std::vector<frontend::Token::Symbol> qualified_path;

        static constexpr auto grammar = grammar::declaration(grammar::token<frontend::Token::Kind::kw_namespace>());

        static bool matches_special_prefix(detail::Parser& parser) { return parser.peek_kind() == frontend::Token::Kind::kw_namespace; }

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            using Kind = frontend::Token::Kind;
            const usize start = parser.current_span().offset;
            auto keyword = parser.expect(Kind::kw_namespace);
            if (!keyword) {
                return std::unexpected(keyword.error());
            }

            std::vector<frontend::Token::Symbol> components;
            std::string spelling;
            auto component = parser.expect(Kind::identifier);
            if (!component) {
                return std::unexpected(component.error());
            }
            const core::SourceSpan first_component_span = parser.span(*component);
            components.push_back(component->text);
            spelling = std::string(parser.text(*component));
            while (parser.match(Kind::punc_coloncolon)) {
                component = parser.expect(Kind::identifier);
                if (!component) {
                    return std::unexpected(component.error());
                }
                components.push_back(component->text);
                spelling += "::";
                spelling += parser.text(*component);
            }

            auto open = parser.expect(Kind::punc_lbrace);
            if (!open) {
                return std::unexpected(open.error());
            }

            NamespaceDecl declaration;
            declaration.name = parser.qualify_name(spelling);
            declaration.name_span = first_component_span;
            declaration.qualified_path = components;
            auto scope = parser.namespace_scope(components);
            auto source_directives = parser.source_directives(false);
            while (!parser.eof() && !parser.check(Kind::punc_rbrace)) {
                const auto before = parser.position();
                auto parsed = [&]<typename... Nodes>(std::tuple<Nodes...>*) {
                    using DeclarationDispatch = detail::Dispatch<Nodes...>;
                    auto decision = DeclarationDispatch::classify(parser, grammar::declaration_role);
                    if (!decision) {
                        return core::Result<Expr::ID>(std::unexpected(decision.error()));
                    }
                    if (!*decision) {
                        return core::Result<Expr::ID>(
                            std::unexpected(core::Error(core::ErrorCode::ExpectedToken, parser.current_span(), "Expected a namespace declaration")));
                    }
                    return DeclarationDispatch::parse_selected(**decision, parser, ast, detail::ParseContext::declaration);
                }(static_cast<typename AST::Types*>(nullptr));
                if (!parsed) {
                    parser.report(std::move(parsed.error()));
                    parser.synchronize();
                } else {
                    declaration.declarations.push_back(*parsed);
                    ast.top_level_declarations.push_back(*parsed);
                }
                if (!parser.eof() && parser.position() == before) {
                    auto consumed = parser.consume();
                    if (!consumed) {
                        parser.report(std::move(consumed.error()));
                    }
                }
            }
            auto close = parser.expect(Kind::punc_rbrace);
            if (!close) {
                return std::unexpected(close.error());
            }
            declaration.span = parser.span_from(start);
            return ast.template emplace<NamespaceDecl>(std::move(declaration));
        }

        std::vector<Expr::ID> declarations;
    };

} // namespace intermediate
