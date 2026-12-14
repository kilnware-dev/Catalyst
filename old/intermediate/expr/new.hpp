#pragma once

#include "intermediate/expr/argument.hpp"
#include "intermediate/parser.hpp"

namespace intermediate {

    struct NewExpr {
        static constexpr bool is_expression_node = true;
        TypeSyntax type;
        ArgumentList arguments;
        Expr::ID storage{};
        core::SourceSpan span{};

        static constexpr auto grammar = grammar::expression(grammar::token<frontend::Token::Kind::kw_new>());

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            using Kind = frontend::Token::Kind;
            auto keyword = parser.expect(Kind::kw_new);
            if (!keyword) {
                return std::unexpected(keyword.error());
            }

            NewExpr expression;
            auto type = detail::parse_type_name(parser);
            if (!type) {
                return std::unexpected(type.error());
            }
            expression.type = std::move(*type);

            auto open = parser.expect(Kind::punc_lparen);
            if (!open) {
                return std::unexpected(open.error());
            }
            while (!parser.eof() && !parser.check(Kind::punc_rparen)) {
                AccessRequest access = AccessRequest::ordinary;
                std::optional<core::SourceSpan> access_marker;
                if (parser.check(Kind::punc_at)) {
                    auto marker = parser.consume();
                    if (!marker) {
                        return std::unexpected(marker.error());
                    }
                    access = AccessRequest::mutable_access;
                    access_marker = parser.span(*marker);
                }
                auto argument = detail::parse_assignment_expression(parser, ast);
                if (!argument) {
                    return std::unexpected(argument.error());
                }
                expression.arguments.push_back(Argument{*argument, access, access_marker});
                if (!parser.match(Kind::punc_comma)) {
                    break;
                }
            }
            auto close = parser.expect(Kind::punc_rparen);
            if (!close) {
                return std::unexpected(close.error());
            }
            auto separator = parser.expect(Kind::punc_at);
            if (!separator) {
                return std::unexpected(separator.error());
            }
            auto storage = detail::parse_assignment_expression(parser, ast);
            if (!storage) {
                return std::unexpected(storage.error());
            }
            expression.storage = *storage;
            expression.span = parser.span_from(keyword->offset);
            return ast.template emplace<NewExpr>(std::move(expression));
        }
    };

} // namespace intermediate
