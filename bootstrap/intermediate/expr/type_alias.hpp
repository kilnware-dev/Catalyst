#pragma once

#include "intermediate/expr/function.hpp"
#include "intermediate/parser.hpp"

namespace intermediate {

    struct TypeAliasDecl {
        frontend::Token::Symbol name{};
        frontend::Token::Symbol symbol{};
        core::SourceSpan name_span{};
        TypeSyntax target;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_using>();

        static bool matches_special_prefix(detail::Parser& parser) {
            using Kind = frontend::Token::Kind;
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
                        return parser.peek_kind(offset + 1) == Kind::kw_using;
                    }
                    --nested_angle_depth;
                } else if (*kind == Kind::punc_rchevron_rchevron) {
                    if (nested_angle_depth == 1) {
                        return parser.peek_kind(offset + 1) == Kind::kw_using;
                    }
                    if (nested_angle_depth == 0) {
                        return false;
                    }
                    nested_angle_depth -= 2;
                }
                ++offset;
            }
            return false;
        }

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            using Kind = frontend::Token::Kind;
            if (parser.check(Kind::kw_template)) {
                return std::unexpected(core::Error(core::ErrorCode::UnsupportedFeature, parser.current_span(),
                                                   "Type alias templates are not supported yet"));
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
            return ast.template emplace<TypeAliasDecl>(
                TypeAliasDecl{name->text, name->text, parser.span(*name), std::move(*target)});
        }
    };

} // namespace intermediate
