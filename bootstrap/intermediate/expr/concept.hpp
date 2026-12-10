#pragma once

#include "intermediate/parser.hpp"

namespace intermediate {

    struct ConceptDecl {
        frontend::Token::Symbol name{};
        core::SourceSpan name_span{};
        std::vector<TemplateParameterDecl> template_parameters;
        std::vector<OperationRequirement> requirements;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_concept>();

        static bool matches_special_prefix(detail::Parser& parser) {
            using Kind = frontend::Token::Kind;
            auto token_decomposition = parser.template_angle_token_scope();
            if (parser.peek_kind() == Kind::kw_concept) {
                return true;
            }
            if (parser.peek_kind() != Kind::kw_template || parser.peek_kind(1) != Kind::punc_lchevron) {
                return false;
            }

            usize offset = 2;
            usize nested_angle_depth = 0;
            while (const auto kind = parser.peek_kind(offset)) {
                if (*kind == Kind::punc_lchevron) {
                    ++nested_angle_depth;
                } else if (*kind == Kind::punc_rchevron) {
                    if (nested_angle_depth == 0) {
                        return parser.peek_kind(offset + 1) == Kind::kw_concept;
                    }
                    --nested_angle_depth;
                }
                ++offset;
            }
            return false;
        }

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            using Kind = frontend::Token::Kind;
            ConceptDecl declaration;
            auto template_scope = parser.template_parameter_scope();
            auto template_keyword = parser.expect(Kind::kw_template);
            if (!template_keyword) {
                return std::unexpected(template_keyword.error());
            }
            auto open_template_parameters = parser.expect(Kind::punc_lchevron);
            if (!open_template_parameters) {
                return std::unexpected(open_template_parameters.error());
            }
            do {
                auto parameter = detail::parse_type_template_parameter(parser, template_scope.start_index(), false);
                if (!parameter) {
                    return std::unexpected(parameter.error());
                }
                declaration.template_parameters.push_back(std::move(*parameter));
            } while (parser.match(Kind::punc_comma));
            auto close_template_parameters = parser.expect(Kind::punc_rchevron);
            if (!close_template_parameters) {
                return std::unexpected(close_template_parameters.error());
            }

            auto concept_keyword = parser.expect(Kind::kw_concept);
            if (!concept_keyword) {
                return std::unexpected(concept_keyword.error());
            }
            auto name = parser.expect(Kind::identifier);
            if (!name) {
                return std::unexpected(name.error());
            }
            declaration.name = name->text;
            declaration.name_span = parser.span(*name);
            auto open_brace = parser.expect(Kind::punc_lbrace);
            if (!open_brace) {
                return std::unexpected(open_brace.error());
            }

            while (!parser.eof() && !parser.check(Kind::punc_rbrace)) {
                auto requirement = parse_requirement(parser);
                if (!requirement) {
                    return std::unexpected(requirement.error());
                }
                declaration.requirements.push_back(std::move(*requirement));
            }
            auto close_brace = parser.expect(Kind::punc_rbrace);
            if (!close_brace) {
                return std::unexpected(close_brace.error());
            }
            return ast.template emplace<ConceptDecl>(std::move(declaration));
        }

      private:
        static core::Result<OperationRequirement> parse_requirement(detail::Parser& parser) {
            using Kind = frontend::Token::Kind;
            OperationRequirement requirement;
            requirement.span = parser.current_span();
            if (parser.match(Kind::kw_fn)) {
                requirement.kind = OperationRequirement::Kind::function;
                if (parser.peek_kind() == Kind::identifier && parser.peek_kind(1) == Kind::punc_coloncolon) {
                    auto owner = detail::parse_type_name(parser);
                    if (!owner) {
                        return std::unexpected(owner.error());
                    }
                    auto separator = parser.expect(Kind::punc_coloncolon);
                    if (!separator) {
                        return std::unexpected(separator.error());
                    }
                    requirement.member_owner = std::move(*owner);
                }
                auto name = parser.expect(Kind::identifier);
                if (!name) {
                    return std::unexpected(name.error());
                }
                requirement.name = name->text;
                auto open_paren = parser.expect(Kind::punc_lparen);
                if (!open_paren) {
                    return std::unexpected(open_paren.error());
                }
                while (!parser.eof() && !parser.check(Kind::punc_rparen)) {
                    auto parameter_type = detail::parse_type_name(parser);
                    if (!parameter_type) {
                        return std::unexpected(parameter_type.error());
                    }
                    requirement.parameter_types.push_back(std::move(*parameter_type));
                    if (!parser.match(Kind::punc_comma)) {
                        break;
                    }
                }
                auto close_paren = parser.expect(Kind::punc_rparen);
                if (!close_paren) {
                    return std::unexpected(close_paren.error());
                }
            } else if (parser.match(Kind::kw_op)) {
                requirement.kind = OperationRequirement::Kind::operator_overload;
                auto operation = parser.consume();
                if (!operation) {
                    return std::unexpected(operation.error());
                }
                const bool supported_operator =
                    operation->kind == Kind::punc_plus || operation->kind == Kind::punc_minus ||
                    operation->kind == Kind::punc_star || operation->kind == Kind::punc_slash ||
                    operation->kind == Kind::punc_percent || operation->kind == Kind::punc_ampersand ||
                    operation->kind == Kind::punc_pipe || operation->kind == Kind::punc_caret ||
                    operation->kind == Kind::punc_exclamation || operation->kind == Kind::punc_tilde ||
                    operation->kind == Kind::punc_plusplus || operation->kind == Kind::punc_minusminus ||
                    operation->kind == Kind::punc_lchevron_lchevron || operation->kind == Kind::punc_rchevron_rchevron ||
                    operation->kind == Kind::punc_ampersandampersand || operation->kind == Kind::punc_pipepipe ||
                    operation->kind == Kind::punc_spaceship || operation->kind == Kind::punc_equalequal ||
                    operation->kind == Kind::punc_exclamationequal || operation->kind == Kind::punc_lchevron ||
                    operation->kind == Kind::punc_rchevron || operation->kind == Kind::punc_lchevron_equal ||
                    operation->kind == Kind::punc_rchevron_equal;
                if (!supported_operator) {
                    return std::unexpected(core::Error(core::ErrorCode::UnsupportedFeature, parser.span(*operation),
                                                       "This operator cannot be used in a concept requirement"));
                }
                requirement.operator_kind = operation->kind;
                auto open_paren = parser.expect(Kind::punc_lparen);
                if (!open_paren) {
                    return std::unexpected(open_paren.error());
                }
                while (!parser.eof() && !parser.check(Kind::punc_rparen)) {
                    auto parameter_type = detail::parse_type_name(parser);
                    if (!parameter_type) {
                        return std::unexpected(parameter_type.error());
                    }
                    requirement.parameter_types.push_back(std::move(*parameter_type));
                    if (!parser.match(Kind::punc_comma)) {
                        break;
                    }
                }
                auto close_paren = parser.expect(Kind::punc_rparen);
                if (!close_paren) {
                    return std::unexpected(close_paren.error());
                }
                if (requirement.parameter_types.empty() || requirement.parameter_types.size() > 2) {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.span(*close_paren),
                                                       "An operator requirement must declare one or two operand types"));
                }
                const bool unary_only = operation->kind == Kind::punc_exclamation || operation->kind == Kind::punc_tilde ||
                                        operation->kind == Kind::punc_plusplus || operation->kind == Kind::punc_minusminus;
                const bool binary_only =
                    operation->kind == Kind::punc_slash || operation->kind == Kind::punc_percent ||
                    operation->kind == Kind::punc_pipe || operation->kind == Kind::punc_caret ||
                    operation->kind == Kind::punc_lchevron_lchevron || operation->kind == Kind::punc_rchevron_rchevron ||
                    operation->kind == Kind::punc_ampersandampersand || operation->kind == Kind::punc_pipepipe ||
                    operation->kind == Kind::punc_spaceship || operation->kind == Kind::punc_equalequal ||
                    operation->kind == Kind::punc_exclamationequal || operation->kind == Kind::punc_lchevron ||
                    operation->kind == Kind::punc_rchevron || operation->kind == Kind::punc_lchevron_equal ||
                    operation->kind == Kind::punc_rchevron_equal;
                if ((unary_only && requirement.parameter_types.size() != 1) ||
                    (binary_only && requirement.parameter_types.size() != 2)) {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.span(*close_paren),
                                                       "The operator requirement has the wrong number of operand types"));
                }
            } else {
                return std::unexpected(core::Error(core::ErrorCode::ExpectedToken, parser.current_span(),
                                                   "Expected a function or operator requirement"));
            }

            auto arrow = parser.expect(Kind::punc_arrow);
            if (!arrow) {
                return std::unexpected(arrow.error());
            }
            auto return_type = detail::parse_type_name(parser);
            if (!return_type) {
                return std::unexpected(return_type.error());
            }
            requirement.return_type = std::move(*return_type);
            auto semicolon = parser.expect(Kind::punc_semicolon);
            if (!semicolon) {
                return std::unexpected(semicolon.error());
            }
            requirement.span.length = semicolon->offset + semicolon->length - requirement.span.offset;
            return requirement;
        }
    };

} // namespace intermediate
