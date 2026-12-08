#pragma once

#include "intermediate/parser.hpp"

#include <optional>
#include <vector>

namespace intermediate {

    struct BlockStmt {
        std::vector<Expr::ID> statements;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::punc_lbrace>();

        template<typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto open_brace = parser.expect(frontend::Token::Kind::punc_lbrace);
            if (!open_brace) return std::unexpected(open_brace.error());

            BlockStmt block = BlockStmt();
            while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rbrace)) {
                auto statement = detail::parse_statement(parser, ast);
                if (!statement) return std::unexpected(statement.error());
                block.statements.push_back(*statement);
            }

            auto close_brace = parser.expect(frontend::Token::Kind::punc_rbrace);
            if (!close_brace) return std::unexpected(close_brace.error());
            return ast.template emplace<BlockStmt>(std::move(block));
        }
    };

    struct IfStmt {
        Expr::ID condition{};
        Expr::ID then_branch{};
        std::optional<Expr::ID> else_branch;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_if>();

        template<typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto keyword = parser.expect(frontend::Token::Kind::kw_if);
            if (!keyword) return std::unexpected(keyword.error());
            auto open_paren = parser.expect(frontend::Token::Kind::punc_lparen);
            if (!open_paren) return std::unexpected(open_paren.error());
            auto condition = detail::parse_expression(parser, ast);
            if (!condition) return std::unexpected(condition.error());
            auto close_paren = parser.expect(frontend::Token::Kind::punc_rparen);
            if (!close_paren) return std::unexpected(close_paren.error());

            auto then_branch = detail::parse_statement(parser, ast);
            if (!then_branch) return std::unexpected(then_branch.error());

            IfStmt statement = IfStmt();
            statement.condition = *condition;
            statement.then_branch = *then_branch;
            if (parser.match(frontend::Token::Kind::kw_else)) {
                auto else_branch = detail::parse_statement(parser, ast);
                if (!else_branch) return std::unexpected(else_branch.error());
                statement.else_branch = *else_branch;
            }
            return ast.template emplace<IfStmt>(std::move(statement));
        }
    };

    struct WhileStmt {
        Expr::ID condition{};
        Expr::ID body{};

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_while>();

        template<typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto keyword = parser.expect(frontend::Token::Kind::kw_while);
            if (!keyword) return std::unexpected(keyword.error());
            auto open_paren = parser.expect(frontend::Token::Kind::punc_lparen);
            if (!open_paren) return std::unexpected(open_paren.error());
            auto condition = detail::parse_expression(parser, ast);
            if (!condition) return std::unexpected(condition.error());
            auto close_paren = parser.expect(frontend::Token::Kind::punc_rparen);
            if (!close_paren) return std::unexpected(close_paren.error());
            auto body = detail::parse_statement(parser, ast);
            if (!body) return std::unexpected(body.error());

            return ast.template emplace<WhileStmt>(WhileStmt{*condition, *body});
        }
    };

    namespace detail {

        template<typename AST>
        core::Result<Expr::ID> parse_statement(Parser& parser, AST& ast) {
            const auto kind = parser.peek_kind();
            if (!kind) return std::unexpected(core::Error(core::ErrorCode::UnexpectedEOF, parser.current_span()));
            if (*kind == frontend::Token::Kind::punc_lbrace) return BlockStmt::parse(parser, ast);
            if (*kind == frontend::Token::Kind::kw_if) return IfStmt::parse(parser, ast);
            if (*kind == frontend::Token::Kind::kw_while) return WhileStmt::parse(parser, ast);
            if (*kind == frontend::Token::Kind::kw_return) return ReturnStmt::parse(parser, ast);

            bool is_declaration = *kind == frontend::Token::Kind::kw_var;
            for (const auto candidate : grammar::type_name_kinds) {
                is_declaration = is_declaration || (*kind == candidate && *kind != frontend::Token::Kind::identifier);
            }
            if (*kind == frontend::Token::Kind::identifier &&
                is_declared_class_type(ast, parser.token_buffer(), parser.text(parser.peek()))) {
                usize lookahead = 1;
                while (parser.peek_kind(lookahead) == frontend::Token::Kind::punc_star) ++lookahead;
                is_declaration = parser.peek_kind(lookahead) == frontend::Token::Kind::identifier;
            }
            if (is_declaration) return parse_variable_decl(parser, ast);

            auto expression = parse_expression(parser, ast);
            if (!expression) return std::unexpected(expression.error());
            auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
            if (!semicolon) return std::unexpected(semicolon.error());
            return expression;
        }

    } // namespace detail

} // namespace intermediate
