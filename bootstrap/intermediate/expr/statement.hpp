#pragma once

#include "intermediate/parser.hpp"

#include <string>

#include <optional>
#include <vector>

namespace intermediate {

    struct DeferredStatement {
        enum class TerminatorKind : unsigned char { statement, for_initializer };

        core::SourceSpan span{};
        usize first_token = 0;
        usize end_token = 0;
        std::string candidate_type_name;
        bool explicitly_qualified_type = false;
        TerminatorKind terminator = TerminatorKind::statement;
        SyntaxContextSnapshot context;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

    namespace detail {
        enum class VariableDeclarationShape : unsigned char { none, declaration, ambiguous };

        struct VariableDeclarationDecision {
            VariableDeclarationShape shape = VariableDeclarationShape::none;
            std::string candidate_type_name;
            bool explicitly_qualified_type = false;
        };

        VariableDeclarationDecision classify_variable_declaration(Parser& parser);
        template <typename AST>
        core::Result<Expr::ID> defer_ambiguous_statement(Parser& parser, AST& ast, const VariableDeclarationDecision& decision,
                                                         DeferredStatement::TerminatorKind terminator);
    } // namespace detail

    struct DiscardStmt {
        Expr::ID value{};
        static constexpr bool is_statement = true;
        static constexpr auto grammar = grammar::statement(grammar::token<frontend::Token::Kind::kw_discard>());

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

        static constexpr bool is_statement = true;
        static constexpr auto grammar = grammar::statement(grammar::token<frontend::Token::Kind::kw_abandon>());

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

        static constexpr bool is_statement = true;
        static constexpr auto grammar = grammar::statement(grammar::token<frontend::Token::Kind::kw_raise>());

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto keyword = parser.expect(frontend::Token::Kind::kw_raise);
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
            return ast.template emplace<RaiseStmt>(RaiseStmt{*value});
        }
    };

    struct YieldStmt {
        std::optional<Expr::ID> value;

        static constexpr bool is_statement = true;
        static constexpr auto grammar = grammar::statement(grammar::token<frontend::Token::Kind::kw_yield>());

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto keyword = parser.expect(frontend::Token::Kind::kw_yield);
            if (!keyword) {
                return std::unexpected(keyword.error());
            }
            YieldStmt statement;
            if (!parser.check(frontend::Token::Kind::punc_semicolon)) {
                auto value = detail::parse_expression(parser, ast);
                if (!value) {
                    return std::unexpected(value.error());
                }
                statement.value = *value;
            }
            auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
            if (!semicolon) {
                return std::unexpected(semicolon.error());
            }
            return ast.template emplace<YieldStmt>(std::move(statement));
        }
    };

    struct BlockStmt {
        std::vector<Expr::ID> statements;

        static constexpr bool is_statement = true;
        static constexpr auto grammar = grammar::statement(grammar::token<frontend::Token::Kind::punc_lbrace>());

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

        static constexpr bool is_statement = true;
        static constexpr auto grammar = grammar::statement(grammar::token<frontend::Token::Kind::kw_if>());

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

        static constexpr bool is_statement = true;
        static constexpr auto grammar = grammar::statement(grammar::token<frontend::Token::Kind::kw_while>());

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

        static constexpr bool is_statement = true;
        static constexpr auto grammar = grammar::statement(grammar::token<frontend::Token::Kind::kw_do>());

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

        static constexpr bool is_statement = true;
        static constexpr auto grammar = grammar::statement(grammar::token<frontend::Token::Kind::kw_for>());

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
                auto declaration = [&]<typename... Nodes>(std::tuple<Nodes...>*) {
                    return detail::Dispatch<Nodes...>::classify(parser, grammar::declaration_role);
                }(static_cast<typename AST::Types*>(nullptr));
                if (!declaration) {
                    return std::unexpected(declaration.error());
                }
                if (*declaration) {
                    auto initializer = [&]<typename... Nodes>(std::tuple<Nodes...>*) {
                        return detail::Dispatch<Nodes...>::parse_selected(**declaration, parser, ast, detail::ParseContext::for_initializer);
                    }(static_cast<typename AST::Types*>(nullptr));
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
        static constexpr bool is_statement = true;
        static constexpr auto grammar = grammar::statement(grammar::alternative(grammar::token<frontend::Token::Kind::kw_break>(),
                                                                                 grammar::token<frontend::Token::Kind::kw_continue>()));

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

        static constexpr bool is_statement = true;
        static constexpr auto grammar = grammar::statement(grammar::token<frontend::Token::Kind::kw_switch>());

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
                    return std::unexpected(
                        core::Error(core::ErrorCode::ExpectedToken, parser.current_span(), "Expected 'case' or 'default' in switch body"));
                }
                auto colon = parser.expect(frontend::Token::Kind::punc_colon);
                if (!colon) {
                    return std::unexpected(colon.error());
                }
                while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rbrace) && !parser.check(frontend::Token::Kind::kw_case) &&
                       !parser.check(frontend::Token::Kind::kw_default)) {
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

        template <typename Node>
        consteval bool is_statement_node() {
            if constexpr (requires { Node::is_statement; }) {
                return Node::is_statement;
            } else {
                return false;
            }
        }

        template <typename AST, typename... Nodes>
        struct StatementRegistry {
            using Handler = core::Result<Expr::ID> (*)(Parser&, AST&);

            struct Decision {
                Handler handler;
                Parser::ClassificationCheckpoint checkpoint;
            };

            static core::Result<std::optional<Decision>> classify(Parser& parser) {
                std::optional<Handler> selected;
                bool ambiguous = false;
                const auto consider = [&]<typename Node>() {
                    if constexpr (is_statement_node<Node>()) {
                        const auto before = parser.classification_checkpoint();
                        const bool matches = matches_prefix<Node>(parser);
                        if (!(before == parser.classification_checkpoint())) {
                            throw std::logic_error("A statement prefix matcher changed parser state");
                        }
                        if (matches) {
                            if (selected) {
                                ambiguous = true;
                            } else {
                                selected = &parse_node<Node, AST>;
                            }
                        }
                    }
                };
                (consider.template operator()<Nodes>(), ...);

                if (ambiguous) {
                    return std::unexpected(
                        core::Error(core::ErrorCode::AmbiguousSyntax, parser.current_span(), "More than one statement parser matches this prefix"));
                }
                if (!selected) {
                    return std::optional<Decision>{};
                }
                return std::optional<Decision>{Decision{*selected, parser.classification_checkpoint()}};
            }

            static core::Result<Expr::ID> parse_selected(const Decision& decision, Parser& parser, AST& ast) {
                if (decision.handler == nullptr || !(decision.checkpoint == parser.classification_checkpoint())) {
                    return std::unexpected(
                        core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(), "Parser state changed after statement classification"));
                }
                const Parser::Position before = parser.position();
                auto result = decision.handler(parser, ast);
                if (!result) {
                    return std::unexpected(result.error());
                }
                if (parser.position() == before) {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(), "Statement parser made no progress"));
                }
                return result;
            }

          private:
            template <typename Node>
            static bool matches_prefix(Parser& parser) {
                if constexpr (requires { Node::matches_statement_prefix(parser); }) {
                    return Node::matches_statement_prefix(parser);
                } else if constexpr (requires { Node::grammar.kind; }) {
                    return parser.peek_kind() == Node::grammar.kind;
                } else {
                    return false;
                }
            }
        };

        inline VariableDeclarationDecision classify_variable_declaration(Parser& parser) {
            using Kind = frontend::Token::Kind;
            auto token_decomposition = parser.template_angle_token_scope();
            usize offset = 0;
            bool has_leading_qualifier = false;
            if (parser.peek_kind(offset) == Kind::kw_const || parser.peek_kind(offset) == Kind::kw_mut) {
                has_leading_qualifier = true;
                ++offset;
            }
            if (parser.peek_kind(offset) == Kind::kw_const || parser.peek_kind(offset) == Kind::kw_mut) {
                return {};
            }
            if (parser.peek_kind(offset) == Kind::kw_var) {
                return {VariableDeclarationShape::declaration, {}, false};
            }

            const auto base_kind = parser.peek_kind(offset);
            if (!base_kind) {
                return {};
            }
            const bool named_type = *base_kind == Kind::identifier;
            bool valid_type_start = false;
            for (const Kind candidate : grammar::type_name_kinds) {
                valid_type_start = valid_type_start || *base_kind == candidate;
            }
            if (!valid_type_start) {
                return {};
            }

            std::string type_name;
            bool explicitly_qualified = false;
            bool has_template_arguments = false;
            if (named_type) {
                const auto base = parser.peek_view(offset);
                if (!base) {
                    return {};
                }
                type_name = std::string(parser.text(base->token));
                ++offset;
                while (parser.peek_kind(offset) == Kind::punc_coloncolon && parser.peek_kind(offset + 1) == Kind::identifier) {
                    const auto component = parser.peek_view(offset + 1);
                    if (!component) {
                        return {};
                    }
                    type_name += "::";
                    type_name += parser.text(component->token);
                    explicitly_qualified = true;
                    offset += 2;
                }
                if (parser.peek_kind(offset) == Kind::punc_lchevron) {
                    const auto after_arguments = skip_type_template_arguments(parser, offset);
                    if (!after_arguments) {
                        return {};
                    }
                    offset = *after_arguments;
                    has_template_arguments = true;
                }
            } else {
                // Built-in integer names followed by :: may be the expression
                // forms `usize::min` and `usize::max`.
                if (parser.peek_kind(offset + 1) == Kind::punc_coloncolon) {
                    return {};
                }
                ++offset;
            }

            usize pointer_depth = 0;
            while (parser.peek_kind(offset) == Kind::punc_star) {
                ++pointer_depth;
                ++offset;
            }
            bool ordinary_reference = false;
            if (parser.peek_kind(offset) == Kind::punc_ampersand) {
                ordinary_reference = true;
                ++offset;
            } else if (parser.peek_kind(offset) == Kind::punc_dollar) {
                ++offset;
            }
            while (parser.peek_kind(offset) == Kind::punc_lbracket) {
                usize depth = 1;
                ++offset;
                while (depth != 0) {
                    const auto kind = parser.peek_kind(offset);
                    if (!kind) {
                        return {};
                    }
                    if (*kind == Kind::punc_lbracket) {
                        ++depth;
                    } else if (*kind == Kind::punc_rbracket) {
                        --depth;
                    }
                    ++offset;
                }
            }
            if (parser.peek_kind(offset) != Kind::identifier) {
                return {};
            }

            const bool ambiguous = named_type && !has_leading_qualifier && (pointer_depth != 0 || ordinary_reference || has_template_arguments);
            return {ambiguous ? VariableDeclarationShape::ambiguous : VariableDeclarationShape::declaration, std::move(type_name),
                    explicitly_qualified};
        }

        struct StatementTokenRange {
            usize begin;
            usize end;
            core::SourceSpan span;
        };

        inline core::Result<StatementTokenRange> scan_statement_tokens(Parser& parser) {
            const Parser::Position start = parser.position();
            if (start.fragment_index != 0 || start.raw_index >= parser.token_buffer().size()) {
                return std::unexpected(
                    core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(), "Cannot preserve this statement as a raw token range"));
            }
            const auto& tokens = parser.token_buffer();
            usize parentheses = 0;
            usize brackets = 0;
            usize braces = 0;
            for (usize index = start.raw_index; index < tokens.size(); ++index) {
                const auto kind = tokens[index].kind;
                if (kind == frontend::Token::Kind::end_of_file) {
                    break;
                }
                if (kind == frontend::Token::Kind::punc_semicolon && parentheses == 0 && brackets == 0 && braces == 0) {
                    core::SourceSpan span = parser.current_span();
                    span.length = tokens[index].offset + tokens[index].length - span.offset;
                    return StatementTokenRange{start.raw_index, index + 1, span};
                }
                switch (kind) {
                case frontend::Token::Kind::punc_lparen:
                    ++parentheses;
                    break;
                case frontend::Token::Kind::punc_rparen:
                    if (parentheses != 0) {
                        --parentheses;
                    }
                    break;
                case frontend::Token::Kind::punc_lbracket:
                    ++brackets;
                    break;
                case frontend::Token::Kind::punc_rbracket:
                    if (brackets != 0) {
                        --brackets;
                    }
                    break;
                case frontend::Token::Kind::punc_lbrace:
                    ++braces;
                    break;
                case frontend::Token::Kind::punc_rbrace:
                    if (braces != 0) {
                        --braces;
                    }
                    break;
                default:
                    break;
                }
            }
            return std::unexpected(
                core::Error(core::ErrorCode::UnexpectedEOF, parser.current_span(), "Expected ';' before the end of this statement"));
        }

        template <typename T, typename Tuple>
        struct TupleContains;
        template <typename T, typename... Values>
        struct TupleContains<T, std::tuple<Values...>> : std::bool_constant<(std::is_same_v<T, Values> || ...)> {};

        template <typename AST>
        core::Result<Expr::ID> defer_ambiguous_statement(Parser& parser, AST& ast, const VariableDeclarationDecision& decision,
                                                         DeferredStatement::TerminatorKind terminator) {
            if constexpr (!TupleContains<DeferredStatement, typename AST::Types>::value) {
                return std::unexpected(core::Error(core::ErrorCode::UnsupportedFeature, parser.current_span(),
                                                   "This AST does not support deferred declaration disambiguation"));
            } else {
                auto range = scan_statement_tokens(parser);
                if (!range) {
                    return std::unexpected(range.error());
                }
                const SyntaxContextSnapshot context = parser.syntax_context_snapshot();
                auto consumed = parser.consume_raw_tokens_until(range->end);
                if (!consumed) {
                    return std::unexpected(consumed.error());
                }
                DeferredStatement deferred{range->span, range->begin, range->end, decision.candidate_type_name, decision.explicitly_qualified_type,
                                           terminator,  context};
                Expr::ID id = ast.template emplace<DeferredStatement>(std::move(deferred));
                id.span = range->span;
                return id;
            }
        }

        template <typename AST>
        core::Result<Expr::ID> parse_statement(Parser& parser, AST& ast) {
            auto registered = [&]<typename... Nodes>(std::tuple<Nodes...>*) {
                return Dispatch<Nodes...>::classify(parser, grammar::statement_role);
            }(static_cast<typename AST::Types*>(nullptr));
            if (!registered) {
                return std::unexpected(registered.error());
            }
            if (*registered) {
                return [&]<typename... Nodes>(std::tuple<Nodes...>*) {
                    return Dispatch<Nodes...>::parse_selected(**registered, parser, ast, ParseContext::statement);
                }(static_cast<typename AST::Types*>(nullptr));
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
