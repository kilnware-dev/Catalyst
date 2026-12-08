#pragma once

#include "intermediate/parser.hpp"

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

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

    namespace detail {
        template<typename AST>
        core::Result<Expr::ID> parse_member_access(Parser& parser, AST& ast, Expr::ID object) {
            while (true) {
                bool through_pointer = false;
                if (parser.match(frontend::Token::Kind::punc_dot)) {
                    through_pointer = false;
                } else if (parser.match(frontend::Token::Kind::punc_arrow)) {
                    through_pointer = true;
                } else if (parser.match(frontend::Token::Kind::punc_lbracket)) {
                    auto index = parse_expression(parser, ast);
                    if (!index) return std::unexpected(index.error());
                    auto close = parser.expect(frontend::Token::Kind::punc_rbracket);
                    if (!close) return std::unexpected(close.error());
                    object = ast.template emplace<SubscriptExpr>(SubscriptExpr{object, *index});
                    continue;
                } else {
                    break;
                }
                auto member = parser.expect(frontend::Token::Kind::identifier);
                if (!member) return std::unexpected(member.error());
                object = ast.template emplace<MemberExpr>(
                    MemberExpr{object, member->text, through_pointer, parser.span(*member)});
            }
            return object;
        }
    }

} // namespace intermediate
