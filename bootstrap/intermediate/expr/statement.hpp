#pragma once

#include "intermediate/parser.hpp"

#include <string>

#include <optional>
#include <vector>

namespace intermediate {

    namespace detail {
        bool starts_unambiguous_variable_declaration(Parser& parser);
        template <typename AST>
        bool starts_legacy_ambiguous_variable_declaration(Parser& parser, const AST& ast);
    }

    struct DiscardStmt {
        Expr::ID value{};
        std::optional<Expr::ID> relocated_local;
        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_discard>();

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto keyword = parser.expect(frontend::Token::Kind::kw_discard);
            if (!keyword) {
                return std::unexpected(keyword.error());
            }
            auto value = detail::parse_expression(parser, ast);
            if (!value) {
                return std::unexpected(value.error());
            }
            auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
            if (!semicolon) {
                return std::unexpected(semicolon.error());
            }
            return ast.template emplace<DiscardStmt>(DiscardStmt{*value});
        }
    };

    struct AbandonStmt {
        Expr::ID value{};

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_abandon>();

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto keyword = parser.expect(frontend::Token::Kind::kw_abandon);
            if (!keyword) {
                return std::unexpected(keyword.error());
            }
            auto value = detail::parse_expression(parser, ast);
            if (!value) {
                return std::unexpected(value.error());
            }
            auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
            if (!semicolon) {
                return std::unexpected(semicolon.error());
            }
            return ast.template emplace<AbandonStmt>(AbandonStmt{*value});
        }
    };

    struct RaiseStmt {
        Expr::ID value{};

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_raise>();

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto keyword = parser.expect(frontend::Token::Kind::kw_raise);
            if (!keyword) return std::unexpected(keyword.error());
            auto value = detail::parse_expression(parser, ast);
            if (!value) return std::unexpected(value.error());
            auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
            if (!semicolon) return std::unexpected(semicolon.error());
            return ast.template emplace<RaiseStmt>(RaiseStmt{*value});
        }
    };

    struct YieldStmt {
        std::optional<Expr::ID> value;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_yield>();

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto keyword = parser.expect(frontend::Token::Kind::kw_yield);
            if (!keyword) return std::unexpected(keyword.error());
            YieldStmt statement;
            if (!parser.check(frontend::Token::Kind::punc_semicolon)) {
                auto value = detail::parse_expression(parser, ast);
                if (!value) return std::unexpected(value.error());
                statement.value = *value;
            }
            auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
            if (!semicolon) return std::unexpected(semicolon.error());
            return ast.template emplace<YieldStmt>(std::move(statement));
        }
    };

    struct BlockStmt {
        std::vector<Expr::ID> statements;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::punc_lbrace>();

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto open_brace = parser.expect(frontend::Token::Kind::punc_lbrace);
            if (!open_brace) {
                return std::unexpected(open_brace.error());
            }

            BlockStmt block = BlockStmt();
            while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rbrace)) {
                auto statement = detail::parse_statement(parser, ast);
                if (!statement) {
                    return std::unexpected(statement.error());
                }
                block.statements.push_back(*statement);
            }

            auto close_brace = parser.expect(frontend::Token::Kind::punc_rbrace);
            if (!close_brace) {
                return std::unexpected(close_brace.error());
            }
            return ast.template emplace<BlockStmt>(std::move(block));
        }
    };

    struct IfStmt {
        Expr::ID condition{};
        Expr::ID then_branch{};
        std::optional<Expr::ID> else_branch;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_if>();

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto keyword = parser.expect(frontend::Token::Kind::kw_if);
            if (!keyword) {
                return std::unexpected(keyword.error());
            }
            auto open_paren = parser.expect(frontend::Token::Kind::punc_lparen);
            if (!open_paren) {
                return std::unexpected(open_paren.error());
            }
            auto condition = detail::parse_expression(parser, ast);
            if (!condition) {
                return std::unexpected(condition.error());
            }
            auto close_paren = parser.expect(frontend::Token::Kind::punc_rparen);
            if (!close_paren) {
                return std::unexpected(close_paren.error());
            }

            auto then_branch = detail::parse_statement(parser, ast);
            if (!then_branch) {
                return std::unexpected(then_branch.error());
            }

            IfStmt statement = IfStmt();
            statement.condition = *condition;
            statement.then_branch = *then_branch;
            if (parser.match(frontend::Token::Kind::kw_else)) {
                auto else_branch = detail::parse_statement(parser, ast);
                if (!else_branch) {
                    return std::unexpected(else_branch.error());
                }
                statement.else_branch = *else_branch;
            }
            return ast.template emplace<IfStmt>(std::move(statement));
        }
    };

    struct WhileStmt {
        Expr::ID condition{};
        Expr::ID body{};

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_while>();

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto keyword = parser.expect(frontend::Token::Kind::kw_while);
            if (!keyword) {
                return std::unexpected(keyword.error());
            }
            auto open_paren = parser.expect(frontend::Token::Kind::punc_lparen);
            if (!open_paren) {
                return std::unexpected(open_paren.error());
            }
            auto condition = detail::parse_expression(parser, ast);
            if (!condition) {
                return std::unexpected(condition.error());
            }
            auto close_paren = parser.expect(frontend::Token::Kind::punc_rparen);
            if (!close_paren) {
                return std::unexpected(close_paren.error());
            }
            auto body = detail::parse_statement(parser, ast);
            if (!body) {
                return std::unexpected(body.error());
            }

            return ast.template emplace<WhileStmt>(WhileStmt{*condition, *body});
        }
    };

    struct DoWhileStmt {
        Expr::ID body{};
        Expr::ID condition{};

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_do>();

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto keyword = parser.expect(frontend::Token::Kind::kw_do);
            if (!keyword) {
                return std::unexpected(keyword.error());
            }
            auto body = detail::parse_statement(parser, ast);
            if (!body) {
                return std::unexpected(body.error());
            }
            auto while_keyword = parser.expect(frontend::Token::Kind::kw_while);
            if (!while_keyword) {
                return std::unexpected(while_keyword.error());
            }
            auto open_paren = parser.expect(frontend::Token::Kind::punc_lparen);
            if (!open_paren) {
                return std::unexpected(open_paren.error());
            }
            auto condition = detail::parse_expression(parser, ast);
            if (!condition) {
                return std::unexpected(condition.error());
            }
            auto close_paren = parser.expect(frontend::Token::Kind::punc_rparen);
            if (!close_paren) {
                return std::unexpected(close_paren.error());
            }
            auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
            if (!semicolon) {
                return std::unexpected(semicolon.error());
            }
            return ast.template emplace<DoWhileStmt>(DoWhileStmt{*body, *condition});
        }
    };

    struct ForStmt {
        std::optional<Expr::ID> initializer;
        std::optional<Expr::ID> condition;
        std::optional<Expr::ID> iteration;
        Expr::ID body{};

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_for>();

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto keyword = parser.expect(frontend::Token::Kind::kw_for);
            if (!keyword) {
                return std::unexpected(keyword.error());
            }
            auto open_paren = parser.expect(frontend::Token::Kind::punc_lparen);
            if (!open_paren) {
                return std::unexpected(open_paren.error());
            }
            ForStmt statement = ForStmt();
            if (!parser.check(frontend::Token::Kind::punc_semicolon)) {
                if (detail::starts_unambiguous_variable_declaration(parser) ||
                    detail::starts_legacy_ambiguous_variable_declaration(parser, ast)) {
                    auto initializer = detail::parse_variable_decl(parser, ast);
                    if (!initializer) {
                        return std::unexpected(initializer.error());
                    }
                    statement.initializer = *initializer;
                } else {
                    auto initializer = detail::parse_expression(parser, ast);
                    if (!initializer) {
                        return std::unexpected(initializer.error());
                    }
                    statement.initializer = *initializer;
                    auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
                    if (!semicolon) {
                        return std::unexpected(semicolon.error());
                    }
                }
            } else {
                auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
                if (!semicolon) {
                    return std::unexpected(semicolon.error());
                }
            }
            if (!parser.check(frontend::Token::Kind::punc_semicolon)) {
                auto condition = detail::parse_expression(parser, ast);
                if (!condition) {
                    return std::unexpected(condition.error());
                }
                statement.condition = *condition;
            }
            auto condition_end = parser.expect(frontend::Token::Kind::punc_semicolon);
            if (!condition_end) {
                return std::unexpected(condition_end.error());
            }
            if (!parser.check(frontend::Token::Kind::punc_rparen)) {
                auto iteration = detail::parse_expression(parser, ast);
                if (!iteration) {
                    return std::unexpected(iteration.error());
                }
                statement.iteration = *iteration;
            }
            auto close_paren = parser.expect(frontend::Token::Kind::punc_rparen);
            if (!close_paren) {
                return std::unexpected(close_paren.error());
            }
            auto body = detail::parse_statement(parser, ast);
            if (!body) {
                return std::unexpected(body.error());
            }
            statement.body = *body;
            return ast.template emplace<ForStmt>(std::move(statement));
        }
    };

    struct JumpStmt {
        bool is_continue = false;
        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_break>();

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            const bool is_continue = parser.match(frontend::Token::Kind::kw_continue);
            if (!is_continue) {
                auto keyword = parser.expect(frontend::Token::Kind::kw_break);
                if (!keyword) {
                    return std::unexpected(keyword.error());
                }
            }
            auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
            if (!semicolon) {
                return std::unexpected(semicolon.error());
            }
            return ast.template emplace<JumpStmt>(JumpStmt{is_continue});
        }
    };

    struct SwitchStmt {
        struct Clause {
            std::optional<Expr::ID> value;
            std::vector<Expr::ID> statements;
        };

        Expr::ID condition{};
        std::vector<Clause> clauses;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_switch>();

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto keyword = parser.expect(frontend::Token::Kind::kw_switch);
            if (!keyword) {
                return std::unexpected(keyword.error());
            }
            auto open_paren = parser.expect(frontend::Token::Kind::punc_lparen);
            if (!open_paren) {
                return std::unexpected(open_paren.error());
            }
            auto condition = detail::parse_expression(parser, ast);
            if (!condition) {
                return std::unexpected(condition.error());
            }
            auto close_paren = parser.expect(frontend::Token::Kind::punc_rparen);
            if (!close_paren) {
                return std::unexpected(close_paren.error());
            }
            auto open_brace = parser.expect(frontend::Token::Kind::punc_lbrace);
            if (!open_brace) {
                return std::unexpected(open_brace.error());
            }

            SwitchStmt statement = SwitchStmt();
            statement.condition = *condition;
            while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rbrace)) {
                Clause clause = Clause();
                if (parser.match(frontend::Token::Kind::kw_case)) {
                    auto value = detail::parse_assignment_expression(parser, ast);
                    if (!value) {
                        return std::unexpected(value.error());
                    }
                    clause.value = *value;
                } else if (!parser.match(frontend::Token::Kind::kw_default)) {
                    return std::unexpected(core::Error(core::ErrorCode::ExpectedToken, parser.current_span(),
                                                       "Expected 'case' or 'default' in switch body"));
                }
                auto colon = parser.expect(frontend::Token::Kind::punc_colon);
                if (!colon) {
                    return std::unexpected(colon.error());
                }
                while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rbrace) &&
                       !parser.check(frontend::Token::Kind::kw_case) && !parser.check(frontend::Token::Kind::kw_default)) {
                    auto nested = detail::parse_statement(parser, ast);
                    if (!nested) {
                        return std::unexpected(nested.error());
                    }
                    clause.statements.push_back(*nested);
                }
                statement.clauses.push_back(std::move(clause));
            }
            auto close_brace = parser.expect(frontend::Token::Kind::punc_rbrace);
            if (!close_brace) {
                return std::unexpected(close_brace.error());
            }
            return ast.template emplace<SwitchStmt>(std::move(statement));
        }
    };

    namespace detail {

        inline bool starts_unambiguous_variable_declaration(Parser& parser) {
            using Kind = frontend::Token::Kind;
            if (parser.check(Kind::kw_var) ||
                (parser.check(Kind::kw_const) && parser.peek_kind(1) == Kind::kw_var)) {
                return true;
            }

            auto checkpoint = parser.cursor_checkpoint();
            auto type = parse_type_name(parser);
            // A template-id can also be a relational expression such as `a < b > c`.
            return type && !type->has_template_argument_list && type->pointer_depth == 0 &&
                   type->reference_kind == ReferenceKind::none &&
                   parser.peek_kind() == Kind::identifier;
        }

        template <typename AST>
        bool starts_legacy_ambiguous_variable_declaration(Parser& parser, const AST& ast) {
            // This preserves the existing type-sensitive decision for overlapping
            // declaration/expression forms until semantic disambiguation is available.
            auto token_decomposition = parser.template_angle_token_scope();
            usize offset = parser.peek_kind() == frontend::Token::Kind::kw_const ? 1 : 0;
            const auto kind = parser.peek_kind(offset);
            if (!kind) {
                return false;
            }
            if (*kind == frontend::Token::Kind::kw_var) {
                return true;
            }
            for (const auto candidate : grammar::type_name_kinds) {
                if (*kind == candidate && *kind != frontend::Token::Kind::identifier) {
                    return true;
                }
            }
            if (*kind != frontend::Token::Kind::identifier) {
                return false;
            }
            usize lookahead = offset + 1;
            std::string type_name(parser.text(parser.peek(offset)));
            bool explicitly_qualified = false;
            while (parser.peek_kind(lookahead) == frontend::Token::Kind::punc_coloncolon &&
                   parser.peek_kind(lookahead + 1) == frontend::Token::Kind::identifier) {
                type_name += "::";
                type_name += parser.text(parser.peek(lookahead + 1));
                lookahead += 2;
                explicitly_qualified = true;
            }
            bool known_type = is_declared_class_type(ast, parser.token_buffer(), type_name) ||
                              parser.find_template_parameter(parser.peek(offset).text).has_value();
            if (explicitly_qualified) {
                for (const TypeAliasDecl& alias : ast.template pool<TypeAliasDecl>()) {
                    known_type = known_type || parser.token_buffer().string_interner().find(alias.symbol) == type_name;
                }
            }
            if (!known_type) {
                return false;
            }
            const auto after_template_arguments = skip_type_template_arguments(parser, lookahead);
            if (!after_template_arguments) {
                return false;
            }
            lookahead = *after_template_arguments;
            while (parser.peek_kind(lookahead) == frontend::Token::Kind::punc_star) {
                ++lookahead;
            }
            while (parser.peek_kind(lookahead) == frontend::Token::Kind::punc_lbracket) {
                ++lookahead;
                while (parser.peek_kind(lookahead) && parser.peek_kind(lookahead) != frontend::Token::Kind::punc_rbracket) {
                    ++lookahead;
                }
                if (parser.peek_kind(lookahead) != frontend::Token::Kind::punc_rbracket) {
                    return false;
                }
                ++lookahead;
            }
            return parser.peek_kind(lookahead) == frontend::Token::Kind::identifier;
        }

        template <typename AST>
        core::Result<Expr::ID> parse_statement(Parser& parser, AST& ast) {
            const auto kind = parser.peek_kind();
            if (!kind) {
                return std::unexpected(core::Error(core::ErrorCode::UnexpectedEOF, parser.current_span()));
            }
            if (*kind == frontend::Token::Kind::punc_lbrace) {
                return BlockStmt::parse(parser, ast);
            }
            if (*kind == frontend::Token::Kind::kw_if) {
                return IfStmt::parse(parser, ast);
            }
            if (*kind == frontend::Token::Kind::kw_while) {
                return WhileStmt::parse(parser, ast);
            }
            if (*kind == frontend::Token::Kind::kw_do) {
                return DoWhileStmt::parse(parser, ast);
            }
            if (*kind == frontend::Token::Kind::kw_for) {
                return ForStmt::parse(parser, ast);
            }
            if (*kind == frontend::Token::Kind::kw_switch) {
                return SwitchStmt::parse(parser, ast);
            }
            if (*kind == frontend::Token::Kind::kw_discard) {
                return DiscardStmt::parse(parser, ast);
            }
            if (*kind == frontend::Token::Kind::kw_abandon) {
                return AbandonStmt::parse(parser, ast);
            }
            if (*kind == frontend::Token::Kind::kw_break || *kind == frontend::Token::Kind::kw_continue) {
                return JumpStmt::parse(parser, ast);
            }
            if (*kind == frontend::Token::Kind::kw_return) {
                return ReturnStmt::parse(parser, ast);
            }
            if (*kind == frontend::Token::Kind::kw_raise) {
                return RaiseStmt::parse(parser, ast);
            }
            if (*kind == frontend::Token::Kind::kw_yield) {
                return YieldStmt::parse(parser, ast);
            }

            if (starts_unambiguous_variable_declaration(parser) ||
                starts_legacy_ambiguous_variable_declaration(parser, ast)) {
                return parse_variable_decl(parser, ast);
            }

            auto expression = parse_expression(parser, ast);
            if (!expression) {
                return std::unexpected(expression.error());
            }
            auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
            if (!semicolon) {
                return std::unexpected(semicolon.error());
            }
            return expression;
        }

    } // namespace detail

} // namespace intermediate
