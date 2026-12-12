#pragma once

#include "intermediate/constant_expression.hpp"
#include "intermediate/expr/function.hpp"
#include "intermediate/parser.hpp"

#include <optional>
#include <vector>

namespace intermediate {

    struct DataMemberDecl {
        TypeSyntax type;
        frontend::Token::Symbol name{};
        core::SourceSpan span{};
        MemberAccess access = MemberAccess::none;
        bool is_static = false;
        std::optional<Expr::ID> initializer;
    };

    struct MemberFunctionDecl {
        Expr::ID function{};
        MemberAccess access = MemberAccess::none;
    };

    struct BaseClassDecl {
        TypeSyntax type;
        MemberAccess access = MemberAccess::private_access;
        core::SourceSpan span{};
    };

    struct BaseUsingDecl {
        frontend::Token::Symbol base{};
        frontend::Token::Symbol member{};
        MemberAccess access = MemberAccess::public_access;
        core::SourceSpan span{};
    };

    struct ClassDecl {
        frontend::Token::Symbol name{};
        frontend::Token::Symbol symbol{};
        core::SourceSpan name_span{};
        std::vector<TemplateParameterDecl> template_parameters;
        frontend::Token::Symbol specialization_origin{};
        std::vector<TypeSyntax> specialization_arguments;
        std::vector<BaseClassDecl> base_classes;
        std::vector<BaseUsingDecl> base_usings;
        std::vector<DataMemberDecl> data_members;
        std::vector<MemberFunctionDecl> member_functions;
        bool is_definition = false;
        bool is_exported = false;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_class>();

        static bool matches_special_prefix(detail::Parser& parser) {
            using Kind = frontend::Token::Kind;
            auto token_decomposition = parser.template_angle_token_scope();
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
                        if (parser.peek_kind(offset + 1) == Kind::kw_class) return true;
                        return parser.peek_kind(offset + 1) == Kind::kw_export &&
                               parser.peek_kind(offset + 2) == Kind::kw_class;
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
            ClassDecl declaration = ClassDecl();
            auto template_scope = parser.template_parameter_scope();
            if (parser.match(Kind::kw_template)) {
                auto open_template_parameters = parser.expect(Kind::punc_lchevron);
                if (!open_template_parameters) {
                    return std::unexpected(open_template_parameters.error());
                }
                do {
                    auto parameter = detail::parse_type_template_parameter(parser, template_scope.start_index(), true);
                    if (!parameter) {
                        return std::unexpected(parameter.error());
                    }
                    const bool is_pack = parameter->is_pack;
                    declaration.template_parameters.push_back(std::move(*parameter));
                    if (!parser.match(Kind::punc_comma)) {
                        break;
                    }
                    if (is_pack) {
                        return std::unexpected(core::Error(core::ErrorCode::UnsupportedFeature, parser.current_span(),
                                                           "A type parameter pack must be the final template parameter"));
                    }
                } while (true);
                auto close_template_parameters = parser.expect(Kind::punc_rchevron);
                if (!close_template_parameters) {
                    return std::unexpected(close_template_parameters.error());
                }
            }
            declaration.is_exported = parser.match(frontend::Token::Kind::kw_export);
            auto keyword = parser.expect(frontend::Token::Kind::kw_class);
            if (!keyword) {
                return std::unexpected(keyword.error());
            }

            auto name = parser.expect(frontend::Token::Kind::identifier);
            if (!name) {
                return std::unexpected(name.error());
            }
            declaration.name = name->text;
            declaration.symbol = parser.qualify_symbol(name->text);
            declaration.name_span = parser.span(*name);

            if (parser.match(Kind::punc_colon)) {
                do {
                    MemberAccess base_access = MemberAccess::private_access;
                    if (parser.match(Kind::kw_public)) {
                        base_access = MemberAccess::public_access;
                    } else if (parser.match(Kind::kw_protected)) {
                        base_access = MemberAccess::protected_access;
                    } else if (parser.match(Kind::kw_private)) {
                        base_access = MemberAccess::private_access;
                    }
                    if (parser.check(Kind::kw_virtual)) {
                        return std::unexpected(core::Error(core::ErrorCode::UnsupportedFeature,
                                                           parser.current_span(),
                                                           "Virtual base classes are not supported"));
                    }
                    const core::SourceSpan base_span = parser.current_span();
                    auto base_type = detail::parse_type_name(parser);
                    if (!base_type) {
                        return std::unexpected(base_type.error());
                    }
                    if (base_type->pointer_depth != 0 || !base_type->array_extents.empty() ||
                        base_type->qualifiers.is_slice() || base_type->builtin != core::BuiltinType::none) {
                        return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, base_span,
                                                           "A base specifier must name a class type"));
                    }
                    declaration.base_classes.push_back(BaseClassDecl{std::move(*base_type), base_access, base_span});
                } while (parser.match(Kind::punc_comma));
            }

            if (parser.match(frontend::Token::Kind::punc_semicolon)) {
                return ast.template emplace<ClassDecl>(std::move(declaration));
            }

            auto open_brace = parser.expect(frontend::Token::Kind::punc_lbrace);
            if (!open_brace) {
                return std::unexpected(open_brace.error());
            }
            declaration.is_definition = true;
            auto source_directives = parser.source_directives(false);

            MemberAccess access = MemberAccess::public_access;
            while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rbrace)) {
                if (parser.match(frontend::Token::Kind::kw_public)) {
                    access = MemberAccess::public_access;
                    auto colon = parser.expect(frontend::Token::Kind::punc_colon);
                    if (!colon) {
                        return std::unexpected(colon.error());
                    }
                    continue;
                }
                if (parser.match(frontend::Token::Kind::kw_protected)) {
                    access = MemberAccess::protected_access;
                    auto colon = parser.expect(frontend::Token::Kind::punc_colon);
                    if (!colon) {
                        return std::unexpected(colon.error());
                    }
                    continue;
                }
                if (parser.match(frontend::Token::Kind::kw_private)) {
                    access = MemberAccess::private_access;
                    auto colon = parser.expect(frontend::Token::Kind::punc_colon);
                    if (!colon) {
                        return std::unexpected(colon.error());
                    }
                    continue;
                }

                if (parser.check(frontend::Token::Kind::kw_using) &&
                    parser.peek_kind(2) == frontend::Token::Kind::punc_coloncolon) {
                    auto using_keyword = parser.consume();
                    if (!using_keyword) return std::unexpected(using_keyword.error());
                    auto base = parser.expect(frontend::Token::Kind::identifier);
                    if (!base) return std::unexpected(base.error());
                    auto separator = parser.expect(frontend::Token::Kind::punc_coloncolon);
                    if (!separator) return std::unexpected(separator.error());
                    auto member = parser.expect(frontend::Token::Kind::identifier);
                    if (!member) return std::unexpected(member.error());
                    auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
                    if (!semicolon) return std::unexpected(semicolon.error());
                    declaration.base_usings.push_back(BaseUsingDecl{
                        parser.qualify_symbol(base->text), member->text, access, parser.span(*member)});
                    continue;
                }

                const bool is_implicit = parser.match(frontend::Token::Kind::kw_implicit);
                const auto next_kind = parser.peek_kind();
                if (next_kind == frontend::Token::Kind::kw_fn && parser.peek_kind(1) == frontend::Token::Kind::punc_tilde) {
                    if (is_implicit) {
                        return std::unexpected(core::Error(core::ErrorCode::SemanticError, parser.current_span(),
                                                           "A destructor cannot be implicit"));
                    }
                    auto function = FunctionDecl::parse_destructor(parser, ast, declaration.symbol);
                    if (!function) {
                        return std::unexpected(function.error());
                    }
                    for (const MemberFunctionDecl& existing : declaration.member_functions) {
                        if (ast.template get<FunctionDecl>(existing.function).is_destructor()) {
                            return std::unexpected(core::Error(core::ErrorCode::SemanticError, parser.current_span(),
                                                               "A class may declare only one destructor"));
                        }
                    }
                    declaration.member_functions.push_back(MemberFunctionDecl{*function, access});
                    continue;
                }
                const bool modern_operator = next_kind && *next_kind == frontend::Token::Kind::kw_fn &&
                    parser.peek_kind(1) == frontend::Token::Kind::identifier &&
                    parser.token_buffer().string_interner().find(parser.peek(1).text) == "operator";
                if (next_kind && (*next_kind == frontend::Token::Kind::kw_op || modern_operator)) {
                    auto function = FunctionDecl::parse_operator(parser, ast, declaration.symbol);
                    if (!function) return std::unexpected(function.error());
                    declaration.member_functions.push_back(MemberFunctionDecl{*function, access});
                    continue;
                }
                if (next_kind &&
                    (*next_kind == frontend::Token::Kind::kw_fn || *next_kind == frontend::Token::Kind::kw_template ||
                     *next_kind == frontend::Token::Kind::kw_requires)) {
                    auto function = FunctionDecl::parse(parser, ast, declaration.symbol, is_implicit);
                    if (!function) {
                        return std::unexpected(function.error());
                    }
                    declaration.member_functions.push_back(MemberFunctionDecl{*function, access});
                    continue;
                }
                if (is_implicit) {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
                                                       "Expected a constructor declaration after 'implicit'"));
                }
                DataMemberDecl member = DataMemberDecl();
                member.access = access;
                member.is_static = parser.match(frontend::Token::Kind::kw_static);

                auto member_type = detail::parse_type_name(parser);
                if (!member_type) {
                    return std::unexpected(member_type.error());
                }
                member.type = std::move(*member_type);
                auto suffixes = detail::parse_type_suffixes(parser, ast, member.type);
                if (!suffixes) {
                    return std::unexpected(suffixes.error());
                }

                auto member_name = parser.expect(frontend::Token::Kind::identifier);
                if (!member_name) {
                    return std::unexpected(member_name.error());
                }
                member.name = member_name->text;
                member.span = parser.span(*member_name);

                if (parser.match(frontend::Token::Kind::punc_equal)) {
                    auto initializer = detail::parse_expression(parser, ast);
                    if (!initializer) {
                        return std::unexpected(initializer.error());
                    }
                    member.initializer = *initializer;
                }

                auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
                if (!semicolon) {
                    return std::unexpected(semicolon.error());
                }
                declaration.data_members.push_back(std::move(member));
            }

            auto close_brace = parser.expect(frontend::Token::Kind::punc_rbrace);
            if (!close_brace) {
                return std::unexpected(close_brace.error());
            }
            parser.match(frontend::Token::Kind::punc_semicolon);
            return ast.template emplace<ClassDecl>(std::move(declaration));
        }
    };

    namespace detail {
        template <typename AST>
        bool is_declared_class_type(const AST& ast, const frontend::TokenBuffer& tokens, std::string_view name) {
            if (is_declared_type_alias(tokens, name)) {
                return true;
            }
            for (const ClassDecl& declaration : ast.template pool<ClassDecl>()) {
                if (tokens.string_interner().find(declaration.name) == name ||
                    tokens.string_interner().find(declaration.symbol) == name) {
                    return true;
                }
            }
            return false;
        }
    } // namespace detail

} // namespace intermediate
