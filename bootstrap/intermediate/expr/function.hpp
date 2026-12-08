#pragma once

#include "intermediate/parser.hpp"

#include <string>
#include <vector>

namespace intermediate {

    struct FunctionParameter {
        TypeSyntax type;
        frontend::Token::Symbol name{};
        core::SourceSpan span{};
    };

    struct FunctionDecl {
        using Name = frontend::Token::Symbol;

        Name name{};
        core::SourceSpan name_span{};
        TypeSyntax return_type{"void"};
        std::vector<FunctionParameter> parameters;
        std::vector<Expr::ID> body;
        bool is_definition = false;
        bool c_linkage = false;
        bool is_variadic = false;

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_fn>();

        template<typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            FunctionDecl function;
            if (parser.match(frontend::Token::Kind::kw_extern)) {
                auto linkage = parser.expect(frontend::Token::Kind::string_literal);
                if (!linkage) return std::unexpected(linkage.error());
                if (parser.text(*linkage) != "\"C\"") {
                    return std::unexpected(core::Error(core::ErrorCode::UnsupportedFeature, parser.span(*linkage),
                                                       "Only C function linkage is supported"));
                }
                function.c_linkage = true;
            }

            auto keyword = parser.expect(frontend::Token::Kind::kw_fn);
            if (!keyword) return std::unexpected(keyword.error());

            auto name = parser.expect(frontend::Token::Kind::identifier);
            if (!name) return std::unexpected(name.error());
            function.name = name->text;
            function.name_span = parser.span(*name);

            auto open_paren = parser.expect(frontend::Token::Kind::punc_lparen);
            if (!open_paren) return std::unexpected(open_paren.error());
            while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rparen)) {
                if (parser.match(frontend::Token::Kind::punc_ellipsis)) {
                    function.is_variadic = true;
                    break;
                }
                auto parameter_type = detail::parse_type_name(parser);
                if (!parameter_type) return std::unexpected(parameter_type.error());
                auto parameter_name = parser.expect(frontend::Token::Kind::identifier);
                if (!parameter_name) return std::unexpected(parameter_name.error());
                function.parameters.push_back(FunctionParameter{
                    std::move(*parameter_type), parameter_name->text, parser.span(*parameter_name)});
                if (!parser.match(frontend::Token::Kind::punc_comma)) break;
            }
            auto close_paren = parser.expect(frontend::Token::Kind::punc_rparen);
            if (!close_paren) return std::unexpected(close_paren.error());

            if (parser.match(frontend::Token::Kind::punc_arrow)) {
                auto return_type = detail::parse_type_name(parser);
                if (!return_type) return std::unexpected(return_type.error());
                function.return_type = std::move(*return_type);
            }

            if (parser.match(frontend::Token::Kind::punc_semicolon)) {
                function.is_definition = false;
            } else {
                function.is_definition = true;
                std::monostate ignored;
                auto body = detail::evaluate(grammar::CompoundBlock{}, parser, ast, function, function.body);
                if (!body) return std::unexpected(body.error());
            }
            return ast.template emplace<FunctionDecl>(std::move(function));
        }
    };

} // namespace intermediate
