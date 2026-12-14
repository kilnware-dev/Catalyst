#pragma once

#include "intermediate/expr/argument.hpp"
#include "intermediate/expr/function_decl.hpp"
#include "intermediate/parser.hpp"

#include <optional>
#include <vector>

namespace intermediate {

    struct OperatorCallExpr {
        static constexpr bool is_expression_node = true;
        using Kind = frontend::Token::Kind;

        Kind operation{};
        std::optional<Expr::ID> receiver;
        bool receiver_through_pointer = false;
        AccessRequest receiver_access = AccessRequest::ordinary;
        std::optional<core::SourceSpan> receiver_access_marker;
        ArgumentList arguments;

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
            return {};
        }
    } // namespace detail

    struct CallExpr {
        static constexpr bool is_expression_node = true;
        using Kind = frontend::Token::Kind;

        frontend::Token::Symbol callee{};
        core::SourceSpan callee_span{};
        bool explicitly_qualified = false;
        std::optional<TypeSyntax> qualified_owner_candidate;
        ArgumentList arguments;

        static constexpr auto grammar = grammar::expression(
            grammar::sequence(grammar::qualified_name(), grammar::token<Kind::punc_lparen>(),
                              grammar::capture<"arguments">(grammar::delimited_list<Kind::punc_comma, Kind::punc_rparen>(grammar::expression())),
                              grammar::token<Kind::punc_rparen>()));

        static bool matches_special_prefix(detail::Parser& parser) {
            if (parser.peek_kind() != Kind::identifier) {
                return false;
            }
            if (parser.text(parser.peek()) == "operator" && parser.peek_kind(1) && detail::is_operator_spelling(*parser.peek_kind(1))) {
                return true;
            }
            usize offset = 1;
            bool qualified = false;
            while (true) {
                if (parser.peek_kind(offset) == Kind::punc_lchevron) {
                    usize depth = 1;
                    ++offset;
                    while (depth != 0 && parser.peek_kind(offset)) {
                        if (*parser.peek_kind(offset) == Kind::punc_lchevron) {
                            ++depth;
                        } else if (*parser.peek_kind(offset) == Kind::punc_rchevron) {
                            --depth;
                        }
                        ++offset;
                    }
                    if (depth != 0) {
                        return false;
                    }
                    continue;
                }
                if (parser.peek_kind(offset) != Kind::punc_coloncolon) {
                    break;
                }
                if (parser.peek_kind(offset + 1) != Kind::identifier) {
                    return false;
                }
                qualified = true;
                offset += 2;
            }
            return qualified && parser.peek_kind(offset) == Kind::punc_lparen;
        }

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            CallExpr call = CallExpr();
            detail::Parser qualifier_parser = parser;
            auto owner_candidate = detail::parse_type_name(qualifier_parser, true);
            if (owner_candidate && qualifier_parser.match(Kind::punc_coloncolon) &&
                qualifier_parser.peek_kind() == Kind::identifier && qualifier_parser.peek_kind(1) == Kind::punc_lparen) {
                call.qualified_owner_candidate = std::move(*owner_candidate);
            }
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
                    return std::unexpected(
                        core::Error(core::ErrorCode::UnexpectedToken, parser.span(*operation), "Expected an operator spelling after 'operator'"));
                }
                OperatorCallExpr explicit_call;
                explicit_call.operation = operation->kind;
                auto arguments = detail::parse_operator_arguments(parser, ast, explicit_call);
                if (!arguments) {
                    return std::unexpected(arguments.error());
                }
                return ast.template emplace<OperatorCallExpr>(std::move(explicit_call));
            }
            std::string callee_name(parser.text(*callee));
            frontend::Token callee_end = *callee;
            bool explicitly_qualified = false;
            const auto append_template_arguments = [&]() -> core::Result<void> {
                if (!parser.match(Kind::punc_lchevron)) {
                    return {};
                }
                auto decomposition = parser.template_angle_token_scope();
                callee_name += "<";
                usize depth = 1;
                while (!parser.eof() && depth != 0) {
                    auto token = parser.consume();
                    if (!token) {
                        return std::unexpected(token.error());
                    }
                    if (token->kind == Kind::punc_lchevron) {
                        ++depth;
                    } else if (token->kind == Kind::punc_rchevron) {
                        --depth;
                    }
                    callee_name += parser.text(*token);
                }
                if (depth != 0) {
                    return std::unexpected(core::Error(core::ErrorCode::ExpectedToken, parser.current_span(),
                                                       "Expected '>' in a type-associated function qualifier"));
                }
                return {};
            };
            auto initial_template_arguments = append_template_arguments();
            if (!initial_template_arguments) {
                return std::unexpected(initial_template_arguments.error());
            }
            while (parser.match(Kind::punc_coloncolon)) {
                auto component = parser.expect(Kind::identifier);
                if (!component) {
                    return std::unexpected(component.error());
                }
                callee_name += "::";
                callee_name += parser.text(*component);
                callee_end = *component;
                explicitly_qualified = true;
                auto template_arguments = append_template_arguments();
                if (!template_arguments) {
                    return std::unexpected(template_arguments.error());
                }
            }
            call.callee = explicitly_qualified ? parser.intern_name(callee_name) : parser.qualify_symbol(callee->text);
            call.explicitly_qualified = explicitly_qualified;
            call.callee_span = {callee->offset, callee_end.offset + callee_end.length - callee->offset, parser.span(*callee).file};

            auto open_paren = parser.expect(frontend::Token::Kind::punc_lparen);
            if (!open_paren) {
                return std::unexpected(open_paren.error());
            }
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
                auto argument = detail::parse_assignment_expression(parser, ast);
                if (!argument) {
                    return std::unexpected(argument.error());
                }
                call.arguments.push_back(Argument{*argument, access, access_marker});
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
