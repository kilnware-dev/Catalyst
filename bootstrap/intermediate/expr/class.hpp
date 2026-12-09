#pragma once

#include "intermediate/constant_expression.hpp"
#include "intermediate/expr/function.hpp"
#include "intermediate/parser.hpp"

#include <optional>
#include <vector>

namespace intermediate {

    enum class MemberAccess : unsigned char {
        none,
        public_access,
        protected_access,
        private_access,
    };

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

    struct ClassDecl {
        frontend::Token::Symbol name{};
        core::SourceSpan name_span{};
        std::vector<DataMemberDecl> data_members;
        std::vector<MemberFunctionDecl> member_functions;
        bool is_definition = false;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_class>();

        template<typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            auto keyword = parser.expect(frontend::Token::Kind::kw_class);
            if (!keyword) return std::unexpected(keyword.error());

            ClassDecl declaration = ClassDecl();
            auto name = parser.expect(frontend::Token::Kind::identifier);
            if (!name) return std::unexpected(name.error());
            declaration.name = name->text;
            declaration.name_span = parser.span(*name);

            if (parser.match(frontend::Token::Kind::punc_semicolon)) {
                return ast.template emplace<ClassDecl>(std::move(declaration));
            }

            auto open_brace = parser.expect(frontend::Token::Kind::punc_lbrace);
            if (!open_brace) return std::unexpected(open_brace.error());
            declaration.is_definition = true;

            MemberAccess access = MemberAccess::none;
            while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rbrace)) {
                if (parser.match(frontend::Token::Kind::kw_public)) {
                    access = MemberAccess::public_access;
                    auto colon = parser.expect(frontend::Token::Kind::punc_colon);
                    if (!colon) return std::unexpected(colon.error());
                    continue;
                }
                if (parser.match(frontend::Token::Kind::kw_protected)) {
                    access = MemberAccess::protected_access;
                    auto colon = parser.expect(frontend::Token::Kind::punc_colon);
                    if (!colon) return std::unexpected(colon.error());
                    continue;
                }
                if (parser.match(frontend::Token::Kind::kw_private)) {
                    access = MemberAccess::private_access;
                    auto colon = parser.expect(frontend::Token::Kind::punc_colon);
                    if (!colon) return std::unexpected(colon.error());
                    continue;
                }

                if (access == MemberAccess::none) {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
                                                       "A class member requires an explicit access label"));
                }

                const bool is_implicit = parser.match(frontend::Token::Kind::kw_implicit);
                const auto next_kind = parser.peek_kind();
                if (next_kind == frontend::Token::Kind::kw_fn &&
                    parser.peek_kind(1) == frontend::Token::Kind::punc_tilde) {
                    if (is_implicit) {
                        return std::unexpected(core::Error(core::ErrorCode::SemanticError,
                            parser.current_span(), "A destructor cannot be implicit"));
                    }
                    auto function = FunctionDecl::parse_destructor(parser, ast, declaration.name);
                    if (!function) return std::unexpected(function.error());
                    for (const MemberFunctionDecl& existing : declaration.member_functions) {
                        if (ast.template get<FunctionDecl>(existing.function).is_destructor) {
                            return std::unexpected(core::Error(core::ErrorCode::SemanticError,
                                parser.current_span(), "A class may declare only one destructor"));
                        }
                    }
                    declaration.member_functions.push_back(MemberFunctionDecl{*function, access});
                    continue;
                }
                if (next_kind && *next_kind == frontend::Token::Kind::kw_fn) {
                    auto function = FunctionDecl::parse(parser, ast, declaration.name, is_implicit);
                    if (!function) return std::unexpected(function.error());
                    const FunctionDecl& member_function = ast.template get<FunctionDecl>(*function);
                    const auto& interner = parser.token_buffer().string_interner();
                    if (!member_function.is_constructor && !member_function.is_destructor) {
                        for (const MemberFunctionDecl& existing : declaration.member_functions) {
                            const FunctionDecl& existing_function = ast.template get<FunctionDecl>(existing.function);
                            if (!existing_function.is_constructor &&
                                interner.find(existing_function.name) == interner.find(member_function.name)) {
                                return std::unexpected(core::Error(core::ErrorCode::UnsupportedFeature,
                                    member_function.name_span,
                                    "Overloaded class methods are not supported by this bootstrap compiler yet"));
                            }
                        }
                    }
                    declaration.member_functions.push_back(MemberFunctionDecl{*function, access});
                    continue;
                }
                if (is_implicit) {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
                        "Expected a constructor declaration after 'implicit'"));
                }
                if (next_kind && *next_kind == frontend::Token::Kind::kw_op) {
                    auto function = FunctionDecl::parse_operator(parser, ast, declaration.name);
                    if (!function) return std::unexpected(function.error());
                    declaration.member_functions.push_back(MemberFunctionDecl{*function, access});
                    continue;
                }
                DataMemberDecl member = DataMemberDecl();
                member.access = access;
                member.is_static = parser.match(frontend::Token::Kind::kw_static);

                auto member_type = detail::parse_type_name(parser);
                if (!member_type) return std::unexpected(member_type.error());
                member.type = std::move(*member_type);
                auto suffixes = detail::parse_type_suffixes(parser, ast, member.type);
                if (!suffixes) return std::unexpected(suffixes.error());

                auto member_name = parser.expect(frontend::Token::Kind::identifier);
                if (!member_name) return std::unexpected(member_name.error());
                member.name = member_name->text;
                member.span = parser.span(*member_name);

                if (parser.match(frontend::Token::Kind::punc_equal)) {
                    auto initializer = detail::parse_expression(parser, ast);
                    if (!initializer) return std::unexpected(initializer.error());
                    member.initializer = *initializer;
                }

                auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
                if (!semicolon) return std::unexpected(semicolon.error());
                declaration.data_members.push_back(std::move(member));
            }

            auto close_brace = parser.expect(frontend::Token::Kind::punc_rbrace);
            if (!close_brace) return std::unexpected(close_brace.error());
            parser.match(frontend::Token::Kind::punc_semicolon);
            return ast.template emplace<ClassDecl>(std::move(declaration));
        }
    };

    namespace detail {
        template<typename AST>
        bool is_declared_class_type(const AST& ast, const frontend::TokenBuffer& tokens,
                                    std::string_view name) {
            for (const ClassDecl& declaration : ast.template pool<ClassDecl>()) {
                if (tokens.string_interner().find(declaration.name) == name) return true;
            }
            return false;
        }
    }

} // namespace intermediate
