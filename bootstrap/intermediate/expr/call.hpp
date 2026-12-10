#pragma once

#include "intermediate/parser.hpp"

#include <optional>
#include <vector>

namespace intermediate {

    struct OperatorCallExpr {
        using Kind = frontend::Token::Kind;

        Kind operation{};
        std::optional<Expr::ID> receiver;
        bool receiver_through_pointer = false;
        bool receiver_requires_mutable_access = false;
        std::vector<Expr::ID> arguments;
        std::vector<bool> mutable_arguments;
        std::optional<FunctionDeclId> selected_function;

        static constexpr auto grammar = grammar::token<Kind::none>();
    };

    namespace detail {
        inline bool is_operator_spelling(frontend::Token::Kind kind) {
            using Kind = frontend::Token::Kind;
            switch (kind) {
            case Kind::punc_plus:
            case Kind::punc_minus:
            case Kind::punc_comma:
            case Kind::punc_star:
            case Kind::punc_slash:
            case Kind::punc_percent:
            case Kind::punc_ampersand:
            case Kind::punc_pipe:
            case Kind::punc_caret:
            case Kind::punc_exclamation:
            case Kind::punc_tilde:
            case Kind::punc_plusplus:
            case Kind::punc_minusminus:
            case Kind::punc_lchevron_lchevron:
            case Kind::punc_rchevron_rchevron:
            case Kind::punc_ampersandampersand:
            case Kind::punc_pipepipe:
            case Kind::punc_spaceship:
            case Kind::punc_equalequal:
            case Kind::punc_exclamationequal:
            case Kind::punc_lchevron:
            case Kind::punc_rchevron:
            case Kind::punc_lchevron_equal:
            case Kind::punc_rchevron_equal:
                return true;
            default:
                return false;
            }
        }

        template <typename AST>
        core::Result<void> parse_operator_arguments(Parser& parser, AST& ast, OperatorCallExpr& call) {
            auto open = parser.expect(frontend::Token::Kind::punc_lparen);
            if (!open) {
                return std::unexpected(open.error());
            }
            while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rparen)) {
                const bool mutable_argument = parser.match(frontend::Token::Kind::punc_at);
                auto argument = parse_assignment_expression(parser, ast);
                if (!argument) {
                    return std::unexpected(argument.error());
                }
                call.arguments.push_back(*argument);
                call.mutable_arguments.push_back(mutable_argument);
                if (!parser.match(frontend::Token::Kind::punc_comma)) {
                    break;
                }
            }
            auto close = parser.expect(frontend::Token::Kind::punc_rparen);
            if (!close) {
                return std::unexpected(close.error());
            }
            return {};
        }
    } // namespace detail

    struct CallExpr {
        using Kind = frontend::Token::Kind;

        frontend::Token::Symbol callee{};
        core::SourceSpan callee_span{};
        std::vector<Expr::ID> arguments;
        std::vector<bool> mutable_arguments;
        std::optional<FunctionDeclId> selected_function;
        std::optional<TypeSyntax> resolved_return_type;

        static constexpr auto grammar = grammar::sequence(
            grammar::capture<&CallExpr::callee>(grammar::token<Kind::identifier>()), grammar::token<Kind::punc_lparen>(),
            grammar::capture<&CallExpr::arguments>(
                grammar::delimited_list<Kind::punc_comma, Kind::punc_rparen>(grammar::expression())),
            grammar::token<Kind::punc_rparen>());

        static bool matches_special_prefix(detail::Parser& parser) {
            return parser.peek_kind() == Kind::identifier && parser.text(parser.peek()) == "operator" &&
                   parser.peek_kind(1) && detail::is_operator_spelling(*parser.peek_kind(1));
        }

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            CallExpr call = CallExpr();
            auto callee = parser.expect(frontend::Token::Kind::identifier);
            if (!callee) {
                return std::unexpected(callee.error());
            }
            if (parser.text(*callee) == "operator" && parser.peek_kind() != Kind::punc_lparen) {
                auto operation = parser.consume();
                if (!operation) {
                    return std::unexpected(operation.error());
                }
                if (!detail::is_operator_spelling(operation->kind)) {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.span(*operation),
                                                       "Expected an operator spelling after 'operator'"));
                }
                OperatorCallExpr explicit_call;
                explicit_call.operation = operation->kind;
                auto arguments = detail::parse_operator_arguments(parser, ast, explicit_call);
                if (!arguments) {
                    return std::unexpected(arguments.error());
                }
                return ast.template emplace<OperatorCallExpr>(std::move(explicit_call));
            }
            call.callee = callee->text;
            call.callee_span = parser.span(*callee);

            auto open_paren = parser.expect(frontend::Token::Kind::punc_lparen);
            if (!open_paren) {
                return std::unexpected(open_paren.error());
            }
            while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rparen)) {
                const bool mutable_argument = parser.match(frontend::Token::Kind::punc_at);
                auto argument = detail::parse_assignment_expression(parser, ast);
                if (!argument) {
                    return std::unexpected(argument.error());
                }
                call.arguments.push_back(*argument);
                call.mutable_arguments.push_back(mutable_argument);
                if (!parser.match(frontend::Token::Kind::punc_comma)) {
                    break;
                }
            }
            auto close_paren = parser.expect(frontend::Token::Kind::punc_rparen);
            if (!close_paren) {
                return std::unexpected(close_paren.error());
            }
            return ast.template emplace<CallExpr>(std::move(call));
        }
    };

} // namespace intermediate
