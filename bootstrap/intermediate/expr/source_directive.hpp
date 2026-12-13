#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct SourceDirective {
        enum class Kind { include_file, include_library, import_file, import_module };

        Kind kind = Kind::include_file;
        frontend::Token::Symbol operand{};
        core::SourceSpan span{};

        static constexpr auto grammar = grammar::declaration(
            grammar::alternative(grammar::token<frontend::Token::Kind::kw_include>(), grammar::token<frontend::Token::Kind::kw_import>()));

        static bool matches_special_prefix(detail::Parser& parser) {
            return parser.source_directives_are_allowed() &&
                   (parser.peek_kind() == frontend::Token::Kind::kw_include || parser.peek_kind() == frontend::Token::Kind::kw_import);
        }

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            using Kind = frontend::Token::Kind;
            const usize start = parser.current_span().offset;
            const bool is_include = parser.match(Kind::kw_include);
            if (!is_include && !parser.match(Kind::kw_import)) {
                return std::unexpected(core::Error(core::ErrorCode::ExpectedToken, parser.current_span(), "Expected 'include' or 'import'"));
            }

            SourceDirective directive;
            if (parser.check(Kind::string_literal)) {
                auto path = parser.expect(Kind::string_literal);
                if (!path) {
                    return std::unexpected(path.error());
                }
                directive.kind = is_include ? SourceDirective::Kind::include_file : SourceDirective::Kind::import_file;
                directive.operand = path->text;
            } else {
                auto open = parser.expect(Kind::punc_lchevron);
                if (!open) {
                    return std::unexpected(open.error());
                }
                auto name = parser.expect(Kind::identifier);
                if (!name) {
                    return std::unexpected(name.error());
                }
                std::string qualified_name(parser.token_buffer().string_interner().find(name->text));
                if (!is_include) {
                    while (parser.match(Kind::punc_coloncolon)) {
                        auto component = parser.expect(Kind::identifier);
                        if (!component) {
                            return std::unexpected(component.error());
                        }
                        qualified_name += "::";
                        qualified_name += parser.token_buffer().string_interner().find(component->text);
                    }
                }
                auto close = parser.expect(Kind::punc_rchevron);
                if (!close) {
                    return std::unexpected(close.error());
                }
                directive.kind = is_include ? SourceDirective::Kind::include_library : SourceDirective::Kind::import_module;
                directive.operand = is_include ? name->text : parser.token_buffer().intern(qualified_name);
            }

            auto semicolon = parser.expect(Kind::punc_semicolon);
            if (!semicolon) {
                return std::unexpected(semicolon.error());
            }
            directive.span = parser.span_from(start);
            return ast.template emplace<SourceDirective>(std::move(directive));
        }
    };

    struct ExportDecl {
        Expr::ID declaration{};
        core::SourceSpan span{};

        static constexpr auto grammar = grammar::declaration(grammar::token<frontend::Token::Kind::kw_export>());

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto exported = parser.expect(frontend::Token::Kind::kw_export);
            if (!exported) {
                return std::unexpected(exported.error());
            }
            auto target = [&]<typename... Nodes>(std::tuple<Nodes...>*) {
                using ExportTargetDispatch = detail::Dispatch<Nodes...>;
                auto decision = ExportTargetDispatch::classify(parser, grammar::declaration_role);
                if (!decision) {
                    return core::Result<Expr::ID>(std::unexpected(decision.error()));
                }
                if (!*decision) {
                    return core::Result<Expr::ID>(
                        std::unexpected(core::Error(core::ErrorCode::ExpectedToken, parser.current_span(), "Expected an exportable declaration")));
                }
                return ExportTargetDispatch::parse_selected(**decision, parser, ast, detail::ParseContext::declaration);
            }(static_cast<typename AST::Types*>(nullptr));
            if (!target) {
                return std::unexpected(target.error());
            }

            if (ast.template is<SourceDirective>(*target) &&
                (ast.template get<SourceDirective>(*target).kind == SourceDirective::Kind::include_file ||
                 ast.template get<SourceDirective>(*target).kind == SourceDirective::Kind::include_library)) {
                return std::unexpected(
                    core::Error(core::ErrorCode::ExpectedToken, target->span, "A source registration directive cannot be exported"));
            }

            ExportDecl declaration;
            declaration.declaration = *target;
            declaration.span = parser.span_from(exported->offset);
            return ast.template emplace<ExportDecl>(std::move(declaration));
        }
    };

} // namespace intermediate
