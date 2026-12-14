#pragma once

#include "source_directive.hpp"

namespace intermediate {

    struct ModuleDecl {
        frontend::Token::Symbol name{};
        core::SourceSpan span{};
        std::vector<Expr::ID> directives;
        std::vector<Expr::ID> nested_modules;

        static constexpr auto grammar = grammar::declaration(grammar::token<frontend::Token::Kind::kw_module>());

        static bool matches_special_prefix(detail::Parser& parser) { return parser.peek_kind() == frontend::Token::Kind::kw_module; }

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            using Kind = frontend::Token::Kind;
            auto module_token = parser.expect(Kind::kw_module);
            if (!module_token) {
                return std::unexpected(module_token.error());
            }
            auto name = parser.expect(Kind::identifier);
            if (!name) {
                return std::unexpected(name.error());
            }
            std::string local_name(parser.token_buffer().string_interner().find(name->text));
            while (parser.match(Kind::punc_coloncolon)) {
                auto component = parser.expect(Kind::identifier);
                if (!component) {
                    return std::unexpected(component.error());
                }
                local_name += "::";
                local_name += parser.token_buffer().string_interner().find(component->text);
            }
            auto open = parser.expect(Kind::punc_lbrace);
            if (!open) {
                return std::unexpected(open.error());
            }

            ModuleDecl declaration;
            declaration.name = parser.qualify_module(local_name);
            auto module_scope = parser.module_scope(declaration.name);
            auto directive_context = parser.source_directives(true);
            while (!parser.eof() && !parser.check(Kind::punc_rbrace)) {
                const auto kind = parser.peek_kind();
                if (kind == Kind::kw_module) {
                    auto nested = parse(parser, ast);
                    if (!nested) {
                        return std::unexpected(nested.error());
                    }
                    declaration.nested_modules.push_back(*nested);
                    continue;
                }
                if (kind != Kind::kw_include && kind != Kind::kw_import) {
                    return std::unexpected(core::Error(core::ErrorCode::ExpectedToken, parser.current_span(),
                                                       "Expected a source registration or import in module body"));
                }
                auto directive = SourceDirective::parse(parser, ast);
                if (!directive) {
                    return std::unexpected(directive.error());
                }
                declaration.directives.push_back(*directive);
            }

            auto close = parser.expect(Kind::punc_rbrace);
            if (!close) {
                return std::unexpected(close.error());
            }
            declaration.span = parser.span_from(module_token->offset);
            return ast.template emplace<ModuleDecl>(std::move(declaration));
        }
    };

} // namespace intermediate
