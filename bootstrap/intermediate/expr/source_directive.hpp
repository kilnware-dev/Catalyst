#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct SourceDirective {
        enum class Kind { include_file, include_library, import_file, import_module };

        Kind kind = Kind::include_file;
        frontend::Token::Symbol operand{};
        core::SourceSpan span{};

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();

        static bool matches_special_prefix(detail::Parser& parser) {
            return parser.source_directives_are_allowed() && (parser.peek_kind() == frontend::Token::Kind::kw_include ||
                                                              parser.peek_kind() == frontend::Token::Kind::kw_import);
        }

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            using Kind = frontend::Token::Kind;
            const usize start = parser.current_span().offset;
            const bool is_include = parser.match(Kind::kw_include);
            if (!is_include && !parser.match(Kind::kw_import)) {
                return std::unexpected(
                    core::Error(core::ErrorCode::ExpectedToken, parser.current_span(), "Expected 'include' or 'import'"));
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
                auto close = parser.expect(Kind::punc_rchevron);
                if (!close) {
                    return std::unexpected(close.error());
                }
                directive.kind = is_include ? SourceDirective::Kind::include_library : SourceDirective::Kind::import_module;
                directive.operand = name->text;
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

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();

        static bool matches_special_prefix(detail::Parser& parser) {
            return parser.source_directives_are_allowed() && parser.peek_kind() == frontend::Token::Kind::kw_export;
        }

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto exported = parser.expect(frontend::Token::Kind::kw_export);
            if (!exported) {
                return std::unexpected(exported.error());
            }
            auto target = [&]<typename... Nodes>(std::tuple<Nodes...>*) {
                return detail::Dispatch<Nodes...>::parse(parser, ast);
            }(static_cast<typename AST::Types*>(nullptr));
            if (!target) {
                return std::unexpected(target.error());
            }

            const bool exportable_declaration =
                ast.template is<VariableDecl>(*target) || ast.template is<VariableDeclGroup>(*target) ||
                ast.template is<ClassDecl>(*target) || ast.template is<TypeAliasDecl>(*target) ||
                ast.template is<ConceptDecl>(*target) || ast.template is<FunctionDecl>(*target) ||
                ast.template is<OperatorDecl>(*target) || ast.template is<ExternalFunctionDecl>(*target);
            const bool reexported_import =
                ast.template is<SourceDirective>(*target) &&
                ast.template get<SourceDirective>(*target).kind != SourceDirective::Kind::include_file &&
                ast.template get<SourceDirective>(*target).kind != SourceDirective::Kind::include_library;
            if (!exportable_declaration && !reexported_import) {
                return std::unexpected(core::Error(core::ErrorCode::ExpectedToken, target->span,
                                                   "Expected an exportable declaration or import after 'export'"));
            }

            ExportDecl declaration;
            declaration.declaration = *target;
            declaration.span = parser.span_from(exported->offset);
            return ast.template emplace<ExportDecl>(std::move(declaration));
        }
    };

} // namespace intermediate
