#pragma once

#include "intermediate/expr/call.hpp"
#include "intermediate/parser.hpp"

#include <vector>

namespace intermediate {

    struct SubscriptExpr {
        Expr::ID object{};
        Expr::ID index{};

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

    struct MemberExpr {
        Expr::ID object{};
        frontend::Token::Symbol member{};
        bool through_pointer = false;
        core::SourceSpan span{};
        std::optional<MemberAccess> access;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

    struct MemberCallExpr {
        using Kind = frontend::Token::Kind;

        Expr::ID object{};
        frontend::Token::Symbol member{};
        bool through_pointer = false;
        bool requests_mutable_access = false;
        core::SourceSpan span{};
        std::vector<Expr::ID> arguments;
        std::vector<bool> mutable_arguments;
        std::optional<FunctionDeclId> selected_function;
        std::vector<usize> receiver_base_path;
        std::optional<MemberAccess> access;

        static constexpr auto grammar = grammar::token<Kind::none>();
    };

    namespace detail {
        template <typename AST>
        core::Result<Expr::ID> parse_member_access(Parser& parser, AST& ast, Expr::ID object,
                                                   bool requests_mutable_access = false) {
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
                        return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.span(*operation),
                                                           "Expected an operator spelling after 'operator'"));
                    }
                    OperatorCallExpr call;
                    call.operation = operation->kind;
                    call.receiver = object;
                    call.receiver_through_pointer = through_pointer;
                    call.receiver_requires_mutable_access = requests_mutable_access;
                    auto arguments = parse_operator_arguments(parser, ast, call);
                    if (!arguments) {
                        return std::unexpected(arguments.error());
                    }
                    object = ast.template emplace<OperatorCallExpr>(std::move(call));
                    requests_mutable_access = false;
                    continue;
                }
                if (parser.match(frontend::Token::Kind::punc_lparen)) {
                    MemberCallExpr call;
                    call.object = object;
                    call.member = member->text;
                    call.through_pointer = through_pointer;
                    call.requests_mutable_access = requests_mutable_access;
                    call.span = member_span;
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
                    object = ast.template emplace<MemberCallExpr>(std::move(call));
                    requests_mutable_access = false;
                } else {
                    object =
                        ast.template emplace<MemberExpr>(MemberExpr{object, member->text, through_pointer, member_span});
                }
            }
            if (requests_mutable_access) {
                return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
                                                   "'@' before a receiver requires a member call"));
            }
            return object;
        }
    } // namespace detail

} // namespace intermediate
