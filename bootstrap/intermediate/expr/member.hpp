#pragma once

#include "intermediate/expr/argument.hpp"
#include "intermediate/expr/call.hpp"
#include "intermediate/expr/function_decl.hpp"
#include "intermediate/parser.hpp"

#include <vector>

namespace intermediate {

    struct SubscriptExpr {
        static constexpr bool is_expression_node = true;
        Expr::ID object{};
        Expr::ID index{};

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

    struct MemberExpr {
        static constexpr bool is_expression_node = true;
        Expr::ID object{};
        frontend::Token::Symbol member{};
        bool through_pointer = false;
        core::SourceSpan span{};
        std::optional<MemberAccess> access;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

    struct MemberCallExpr {
        static constexpr bool is_expression_node = true;
        using Kind = frontend::Token::Kind;

        Expr::ID object{};
        frontend::Token::Symbol member{};
        bool through_pointer = false;
        AccessRequest receiver_access = AccessRequest::ordinary;
        std::optional<core::SourceSpan> receiver_access_marker;
        core::SourceSpan span{};
        ArgumentList arguments;
        std::optional<MemberAccess> access;

        static constexpr auto grammar = grammar::token<Kind::none>();
    };

    namespace detail {
        template <typename AST>
        core::Result<Expr::ID> parse_member_access(Parser& parser, AST& ast, Expr::ID object, AccessRequest receiver_access = AccessRequest::ordinary,
                                                   std::optional<core::SourceSpan> receiver_access_marker = std::nullopt) {
            while (true) {
                bool through_pointer = false;
                if (parser.match(frontend::Token::Kind::punc_dot)) {
                    through_pointer = false;
                } else if (parser.match(frontend::Token::Kind::punc_arrow)) {
                    through_pointer = true;
                } else if (parser.match(frontend::Token::Kind::punc_lbracket)) {
                    auto index = parse_expression(parser, ast);
                    if (!index) {
                        return std::unexpected(index.error());
                    }
                    auto close = parser.expect(frontend::Token::Kind::punc_rbracket);
                    if (!close) {
                        return std::unexpected(close.error());
                    }
                    object = ast.template emplace<SubscriptExpr>(SubscriptExpr{object, *index});
                    continue;
                } else {
                    break;
                }
                auto member = parser.expect(frontend::Token::Kind::identifier);
                if (!member) {
                    return std::unexpected(member.error());
                }
                const core::SourceSpan member_span = parser.span(*member);
                if (parser.text(*member) == "operator") {
                    auto operation = parser.consume();
                    if (!operation) {
                        return std::unexpected(operation.error());
                    }
                    if (!is_operator_spelling(operation->kind)) {
                        return std::unexpected(
                            core::Error(core::ErrorCode::UnexpectedToken, parser.span(*operation), "Expected an operator spelling after 'operator'"));
                    }
                    OperatorCallExpr call;
                    call.operation = operation->kind;
                    call.receiver = object;
                    call.receiver_through_pointer = through_pointer;
                    call.receiver_access = receiver_access;
                    call.receiver_access_marker = receiver_access_marker;
                    auto arguments = parse_operator_arguments(parser, ast, call);
                    if (!arguments) {
                        return std::unexpected(arguments.error());
                    }
                    object = ast.template emplace<OperatorCallExpr>(std::move(call));
                    receiver_access = AccessRequest::ordinary;
                    receiver_access_marker.reset();
                    continue;
                }
                if (parser.match(frontend::Token::Kind::punc_lparen)) {
                    MemberCallExpr call;
                    call.object = object;
                    call.member = member->text;
                    call.through_pointer = through_pointer;
                    call.receiver_access = receiver_access;
                    call.receiver_access_marker = receiver_access_marker;
                    call.span = member_span;
                    while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rparen)) {
                        AccessRequest access = AccessRequest::ordinary;
                        std::optional<core::SourceSpan> access_marker;
                        if (parser.check(frontend::Token::Kind::punc_at)) {
                            auto marker = parser.consume();
                            if (!marker) {
                                return std::unexpected(marker.error());
                            }
                            access = AccessRequest::mutable_access;
                            access_marker = parser.span(*marker);
                        }
                        auto argument = parse_assignment_expression(parser, ast);
                        if (!argument) {
                            return std::unexpected(argument.error());
                        }
                        call.arguments.push_back(Argument{*argument, access, access_marker});
                        if (!parser.match(frontend::Token::Kind::punc_comma)) {
                            break;
                        }
                    }
                    auto close = parser.expect(frontend::Token::Kind::punc_rparen);
                    if (!close) {
                        return std::unexpected(close.error());
                    }
                    object = ast.template emplace<MemberCallExpr>(std::move(call));
                    receiver_access = AccessRequest::ordinary;
                    receiver_access_marker.reset();
                } else {
                    object = ast.template emplace<MemberExpr>(MemberExpr{object, member->text, through_pointer, member_span});
                }
            }
            if (receiver_access == AccessRequest::mutable_access) {
                return std::unexpected(
                    core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(), "'@' before a receiver requires a member call"));
            }
            return object;
        }
    } // namespace detail

} // namespace intermediate
