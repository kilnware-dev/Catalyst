#pragma once

#include "intermediate/expr/function.hpp"
#include "intermediate/parser.hpp"

namespace intermediate {

    struct TypeAliasDecl {
        frontend::Token::Symbol name{};
        frontend::Token::Symbol symbol{};
        core::SourceSpan name_span{};
        std::vector<TemplateParameterDecl> template_parameters;
        TypeSyntax target;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_using>();

        static bool matches_special_prefix(detail::Parser& parser) {
            using Kind = frontend::Token::Kind;
            auto token_decomposition = parser.template_angle_token_scope();
            const auto requires_alias = [&](usize offset) {
                // @GPT : dont do this weird ; stuff please
                for (; parser.peek_kind(offset); ++offset) {
                    const auto kind = parser.peek_kind(offset);
                    if (*kind == Kind::kw_fn || *kind == Kind::kw_class || *kind == Kind::punc_semicolon ||
                        *kind == Kind::punc_lbrace) {
                        return false;
                    }
                    if (*kind == Kind::kw_using) {
                        return parser.peek_kind(offset + 1) == Kind::identifier &&
                               parser.peek_kind(offset + 2) == Kind::punc_equal;
                    }
                }
                return false;
            };
            if (parser.peek_kind() == Kind::kw_requires) {
                return requires_alias(1);
            }
            if (parser.peek_kind() != Kind::kw_template || parser.peek_kind(1) != Kind::punc_lchevron) {
                return false;
            }
            usize offset = 2;
            usize nested_angle_depth = 0;
            while (const auto kind = parser.peek_kind(offset)) {
                if (*kind == Kind::punc_lchevron) {
                    ++nested_angle_depth;
                } else if (*kind == Kind::punc_rchevron) {
                    if (nested_angle_depth == 0) {
                        const auto next_kind = parser.peek_kind(offset + 1);
                        return next_kind == Kind::kw_using || (next_kind == Kind::kw_requires && requires_alias(offset + 2));
                    }
                    --nested_angle_depth;
                }
                ++offset;
            }
            return false;
        }

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            using Kind = frontend::Token::Kind;
            TypeAliasDecl declaration;
            auto template_scope = parser.template_parameter_scope();
            if (parser.match(Kind::kw_template)) {
                auto open_template_parameters = parser.expect(Kind::punc_lchevron);
                if (!open_template_parameters) {
                    return std::unexpected(open_template_parameters.error());
                }
                // @GPT : do while ? DO WHILE TRUE ?? WHAT bro...
                do {
                    auto parameter = detail::parse_type_template_parameter(parser, template_scope.start_index(), true);
                    if (!parameter) {
                        return std::unexpected(parameter.error());
                    }
                    const bool is_pack = parameter->is_pack;
                    declaration.template_parameters.push_back(std::move(*parameter));
                    if (!parser.match(Kind::punc_comma)) {
                        break;
                    }
                    if (is_pack) {
                        return std::unexpected(core::Error(core::ErrorCode::UnsupportedFeature, parser.current_span(),
                                                           "A type parameter pack must be the final template parameter"));
                    }
                } while (true);
                auto close_template_parameters = parser.expect(Kind::punc_rchevron);
                if (!close_template_parameters) {
                    return std::unexpected(close_template_parameters.error());
                }
                if (parser.check(Kind::kw_requires)) {
                    return std::unexpected(core::Error(core::ErrorCode::UnsupportedFeature, parser.current_span(),
                                                       "Constrained type aliases are not supported yet"));
                }
            } else if (parser.check(Kind::kw_requires)) {
                return std::unexpected(core::Error(core::ErrorCode::UnsupportedFeature, parser.current_span(),
                                                   "Constrained type aliases are not supported yet"));
            }
            auto keyword = parser.expect(Kind::kw_using);
            if (!keyword) {
                return std::unexpected(keyword.error());
            }
            auto name = parser.expect(Kind::identifier);
            if (!name) {
                return std::unexpected(name.error());
            }
            auto equals = parser.expect(Kind::punc_equal);
            if (!equals) {
                return std::unexpected(equals.error());
            }
            auto target = detail::parse_type_name(parser);
            if (!target) {
                return std::unexpected(target.error());
            }
            auto suffixes = detail::parse_type_suffixes(parser, ast, *target);
            if (!suffixes) {
                return std::unexpected(suffixes.error());
            }
            auto semicolon = parser.expect(Kind::punc_semicolon);
            if (!semicolon) {
                return std::unexpected(semicolon.error());
            }
            declaration.name = name->text;
            declaration.symbol = parser.qualify_symbol(name->text);
            declaration.name_span = parser.span(*name);
            declaration.target = std::move(*target);
            return ast.template emplace<TypeAliasDecl>(std::move(declaration));
        }
    };

} // namespace intermediate
