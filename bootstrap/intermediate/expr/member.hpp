#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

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
