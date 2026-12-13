#pragma once

#include "intermediate/constant_expression.hpp"
#include "intermediate/declaration_identity.hpp"
#include "intermediate/expr/argument.hpp"
#include "intermediate/expr/function_decl.hpp"
#include "intermediate/parser.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace intermediate {

    namespace detail {
        template <typename AST>
        core::Result<void> parse_type_suffixes(Parser& parser, AST& ast, TypeSyntax& type) {
            while (parser.match(frontend::Token::Kind::punc_lbracket)) {
                if (type.reference_kind != ReferenceKind::none) {
                    return std::unexpected(
                        core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(), "A reference type cannot be an array element type"));
                }
                if (parser.match(frontend::Token::Kind::punc_rbracket)) {
                    if (type.qualifiers.is_slice()) {
                        return std::unexpected(
                            core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(), "A type may have only one outer slice dimension"));
                    }
                    type.qualifiers.shape = TypeShape::slice;
                    if (!type.qualifiers.has_mutable_access()) {
                        type.qualifiers.object_constness = ObjectConstness::const_object;
                    }
                    if (parser.check(frontend::Token::Kind::punc_lbracket)) {
                        return std::unexpected(
                            core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(), "Array dimensions cannot follow a slice dimension"));
                    }
                    return {};
                }
                auto bound = parse_assignment_expression(parser, ast);
                if (!bound) {
                    return std::unexpected(bound.error());
                }
                auto close = parser.expect(frontend::Token::Kind::punc_rbracket);
                if (!close) {
                    return std::unexpected(close.error());
                }
                const auto count = evaluate_integer_constant(ast, *bound);
                if (!count || *count <= 0 || static_cast<u64>(*count) > std::numeric_limits<usize>::max()) {
                    return std::unexpected(core::Error(core::ErrorCode::ExpectedToken, parser.current_span(),
                                                       "An array bound must be a positive integer constant expression"));
                }
                type.array_extents.push_back(static_cast<usize>(*count));
            }
            return {};
        }
    } // namespace detail

    inline std::optional<usize> FunctionDecl::operator_prefix_endpoint(detail::Parser& parser) {
        using Kind = frontend::Token::Kind;
        auto token_decomposition = parser.template_angle_token_scope();
        usize offset = 0;
        if (parser.peek_kind(offset) == Kind::kw_export) ++offset;
        if (parser.peek_kind(offset) == Kind::kw_template) {
            if (parser.peek_kind(offset + 1) != Kind::punc_lchevron) {
                return std::nullopt;
            }
            usize depth = 0;
            bool closed = false;
            for (usize cursor = offset + 1; const auto kind = parser.peek_kind(cursor); ++cursor) {
                if (*kind == Kind::punc_lchevron) {
                    ++depth;
                } else if (*kind == Kind::punc_rchevron) {
                    if (--depth == 0) {
                        offset = cursor + 1;
                        closed = true;
                        break;
                    }
                }
            }
            if (!closed) {
                return std::nullopt;
            }
        }

        if (parser.peek_kind(offset) == Kind::kw_requires) {
            usize parentheses = 0;
            usize brackets = 0;
            usize braces = 0;
            usize angles = 0;
            bool found_declarator = false;
            for (usize cursor = offset + 1; const auto kind = parser.peek_kind(cursor); ++cursor) {
                if (parentheses == 0 && brackets == 0 && braces == 0 && angles == 0 &&
                    (*kind == Kind::kw_fn || *kind == Kind::kw_op)) {
                    offset = cursor;
                    found_declarator = true;
                    break;
                }
                switch (*kind) {
                case Kind::punc_lparen: ++parentheses; break;
                case Kind::punc_rparen: if (parentheses != 0) --parentheses; break;
                case Kind::punc_lbracket: ++brackets; break;
                case Kind::punc_rbracket: if (brackets != 0) --brackets; break;
                case Kind::punc_lbrace: ++braces; break;
                case Kind::punc_rbrace: if (braces != 0) --braces; break;
                case Kind::punc_lchevron: ++angles; break;
                case Kind::punc_rchevron: if (angles != 0) --angles; break;
                case Kind::punc_semicolon:
                    if (parentheses == 0 && brackets == 0 && braces == 0 && angles == 0) return std::nullopt;
                    break;
                default: break;
            }
            }
            if (!found_declarator) return std::nullopt;
        }

        if (parser.peek_kind(offset) == Kind::kw_op) return offset + 1;
        if (parser.peek_kind(offset) != Kind::kw_fn || parser.peek_kind(offset + 1) != Kind::identifier) {
            return std::nullopt;
        }
        const auto name = parser.peek_view(offset + 1);
        return name && parser.text(name->token) == "operator" ? std::optional<usize>{offset + 2} : std::nullopt;
    }

    inline std::optional<usize> FunctionDecl::match_declaration_prefix(detail::Parser& parser) {
        using Kind = frontend::Token::Kind;
        if (operator_prefix_endpoint(parser)) return std::nullopt;
        auto token_decomposition = parser.template_angle_token_scope();
        usize offset = 0;
        if (parser.peek_kind(offset) == Kind::kw_export) ++offset;
        if (parser.peek_kind(offset) == Kind::kw_template) {
            if (parser.peek_kind(offset + 1) != Kind::punc_lchevron) return std::nullopt;
            usize depth = 0;
            bool closed = false;
            for (usize cursor = offset + 1; const auto kind = parser.peek_kind(cursor); ++cursor) {
                if (*kind == Kind::punc_lchevron) ++depth;
                else if (*kind == Kind::punc_rchevron && --depth == 0) {
                    offset = cursor + 1;
                    closed = true;
                    break;
                }
            }
            if (!closed) return std::nullopt;
        }
        if (parser.peek_kind(offset) == Kind::kw_requires) {
            usize parentheses = 0;
            usize brackets = 0;
            usize braces = 0;
            usize angles = 0;
            bool found_function = false;
            for (usize cursor = offset + 1; const auto kind = parser.peek_kind(cursor); ++cursor) {
                if (parentheses == 0 && brackets == 0 && braces == 0 && angles == 0 &&
                    *kind == Kind::kw_fn) {
                    offset = cursor;
                    found_function = true;
                    break;
                }
                switch (*kind) {
                case Kind::punc_lparen: ++parentheses; break;
                case Kind::punc_rparen: if (parentheses != 0) --parentheses; break;
                case Kind::punc_lbracket: ++brackets; break;
                case Kind::punc_rbracket: if (brackets != 0) --brackets; break;
                case Kind::punc_lbrace: ++braces; break;
                case Kind::punc_rbrace: if (braces != 0) --braces; break;
                case Kind::punc_lchevron: ++angles; break;
                case Kind::punc_rchevron: if (angles != 0) --angles; break;
                case Kind::punc_semicolon:
                    if (parentheses == 0 && brackets == 0 && braces == 0 && angles == 0) return std::nullopt;
                    break;
                default: break;
                }
            }
            if (!found_function) return std::nullopt;
        }
        if (parser.peek_kind(offset) == Kind::kw_extern) {
            if (parser.peek_kind(offset + 1) != Kind::string_literal) return std::nullopt;
            offset += 2;
        }
        return parser.peek_kind(offset) == Kind::kw_fn ? std::optional<usize>{offset + 1} : std::nullopt;
    }

    inline bool FunctionDecl::matches_operator_prefix(detail::Parser& parser) {
        return operator_prefix_endpoint(parser).has_value();
    }
    inline bool FunctionDecl::matches_special_prefix(detail::Parser& parser) {
        using Kind = frontend::Token::Kind;
        auto token_decomposition = parser.template_angle_token_scope();
        usize offset = 0;
        if (parser.peek_kind() == Kind::kw_template && parser.peek_kind(1) == Kind::punc_lchevron) {
            offset = 2;
            usize nested_angle_depth = 0;
            while (const auto kind = parser.peek_kind(offset)) {
                if (*kind == Kind::punc_lchevron) {
                    ++nested_angle_depth;
                } else if (*kind == Kind::punc_rchevron) {
                    if (nested_angle_depth == 0) {
                        ++offset;
                        break;
                    }
                    --nested_angle_depth;
                }
                ++offset;
            }
        } else if (parser.peek_kind() != Kind::kw_requires) {
            return false;
        }

        if (parser.peek_kind(offset) == Kind::kw_fn) {
            return !matches_operator_prefix(parser);
        }
        if (parser.peek_kind(offset) != Kind::kw_requires && parser.peek_kind() != Kind::kw_requires) {
            return false;
        }
        usize inline_concept_depth = 0;
        while (const auto kind = parser.peek_kind(offset)) {
            if (*kind == Kind::punc_lbrace) {
                ++inline_concept_depth;
            } else if (*kind == Kind::punc_rbrace && inline_concept_depth != 0) {
                --inline_concept_depth;
            }
            if (*kind == Kind::kw_fn && inline_concept_depth == 0) {
                return !matches_operator_prefix(parser);
            }
            if (inline_concept_depth == 0 &&
                (*kind == Kind::kw_using || *kind == Kind::kw_class || *kind == Kind::punc_semicolon || *kind == Kind::punc_lbrace)) {
                return false;
            }
            ++offset;
        }
        return false;
    }
    template <typename AST>
    core::Result<Expr::ID> FunctionDecl::parse_destructor(detail::Parser& parser, AST& ast, FunctionDecl::Name owner_class) {
        using Kind = frontend::Token::Kind;
        FunctionDecl function;
        function.owner_class = owner_class;
        function.form = DestructorFunctionForm{};
        auto keyword = parser.expect(Kind::kw_fn);
        if (!keyword) {
            return std::unexpected(keyword.error());
        }
        auto tilde = parser.expect(Kind::punc_tilde);
        if (!tilde) {
            return std::unexpected(tilde.error());
        }
        auto name = parser.expect(Kind::identifier);
        if (!name) {
            return std::unexpected(name.error());
        }
        const std::string_view owner_name = parser.token_buffer().string_interner().find(owner_class);
        const usize separator = owner_name.rfind("::");
        if (parser.token_buffer().string_interner().find(name->text) !=
            (separator == std::string_view::npos ? owner_name : owner_name.substr(separator + 2))) {
            return std::unexpected(core::Error(core::ErrorCode::SemanticError, parser.span(*name), "A destructor name must match its class name"));
        }
        function.name = name->text;
        function.name_span = parser.span(*name);
        auto open_paren = parser.expect(Kind::punc_lparen);
        if (!open_paren) {
            return std::unexpected(open_paren.error());
        }
        auto object_parameter = parser.expect(Kind::kw_this);
        if (!object_parameter) {
            return std::unexpected(object_parameter.error());
        }
        auto close_paren = parser.expect(Kind::punc_rparen);
        if (!close_paren) {
            return std::unexpected(close_paren.error());
        }
        function.has_object_parameter = true;
        TypeSyntax object_type(parser.token_buffer().string_interner().find(owner_class), owner_class);
        object_type.qualifiers.object_constness = ObjectConstness::const_object;
        function.parameters.push_back(FunctionParameter{std::move(object_type), object_parameter->text, parser.span(*object_parameter)});
        if (parser.match(Kind::punc_arrow)) {
            return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(), "A destructor cannot declare a return type"));
        }
        if (!parser.match(Kind::punc_semicolon)) {
            function.declaration_state = FunctionDeclarationState::definition;
            std::monostate ignored;
            auto body = detail::evaluate(grammar::CompoundBlock{}, parser, ast, function, function.body);
            if (!body) {
                return std::unexpected(body.error());
            }
        }
        return ast.template emplace<FunctionDecl>(std::move(function));
    }
    template <typename AST>
    core::Result<Expr::ID> FunctionDecl::parse_operator(detail::Parser& parser, AST& ast, std::optional<FunctionDecl::Name> owner_class) {
        using Kind = frontend::Token::Kind;
        const bool is_exported = parser.match(Kind::kw_export);
        if (parser.peek_kind() == Kind::kw_template) {
            return std::unexpected(core::Error(core::ErrorCode::UnsupportedFeature, parser.current_span(),
                                               "Template heads on operator declarations are not specified yet"));
        }
        std::optional<ConstraintExpression> constraint;
        if (parser.match(Kind::kw_requires)) {
            auto parsed_constraint = detail::parse_constraint_expression(parser, ast);
            if (!parsed_constraint) {
                return std::unexpected(parsed_constraint.error());
            }
            constraint = std::move(*parsed_constraint);
        }
        const bool modern = parser.peek_kind() == Kind::kw_fn;
        if (modern) {
            auto function_keyword = parser.expect(Kind::kw_fn);
            if (!function_keyword) {
                return std::unexpected(function_keyword.error());
            }
            auto operator_name = parser.expect(Kind::identifier);
            if (!operator_name || parser.token_buffer().string_interner().find(operator_name->text) != "operator") {
                return std::unexpected(core::Error(core::ErrorCode::ExpectedToken, parser.current_span(), "Expected operator name after 'fn'"));
            }
        } else {
            auto keyword = parser.expect(Kind::kw_op);
            if (!keyword) {
                return std::unexpected(keyword.error());
            }
        }
        auto operation = parser.consume();
        if (!operation) {
            return std::unexpected(operation.error());
        }
        using Kind = frontend::Token::Kind;
        const Kind kind = operation->kind;
        const bool call_operator = kind == Kind::punc_lparen;
        const bool subscript_operator = kind == Kind::punc_lbracket;
        if (modern && kind == Kind::identifier) {
            FunctionDecl conversion;
            conversion.owner_class = owner_class;
            conversion.is_exported = is_exported;
            conversion.form = ConversionOperatorFunctionForm{};
            conversion.constraint = constraint;
            conversion.name_span = parser.span(*operation);
            std::string target_name(parser.token_buffer().string_interner().find(operation->text));
            while (parser.match(Kind::punc_coloncolon)) {
                auto component = parser.expect(Kind::identifier);
                if (!component) {
                    return std::unexpected(component.error());
                }
                target_name += "::";
                target_name += parser.token_buffer().string_interner().find(component->text);
            }
            auto target_symbol = parser.token_buffer().intern(target_name);
            conversion.return_type = TypeSyntax(target_name, target_symbol);
            if (!owner_class) {
                return std::unexpected(
                    core::Error(core::ErrorCode::SemanticError, parser.span(*operation), "Conversion operators must be declared in a class"));
            }
            auto open = parser.expect(Kind::punc_lparen);
            if (!open) {
                return std::unexpected(open.error());
            }
            auto close = parser.expect(Kind::punc_rparen);
            if (!close) {
                return std::unexpected(close.error());
            }
            conversion.name =
                parser.token_buffer().intern("__cinnabar_conversion_" + std::string(parser.token_buffer().string_interner().find(*owner_class)) +
                                             "_" + conversion.return_type.name);
            conversion.operator_link_name = std::string(parser.token_buffer().string_interner().find(conversion.name));
            TypeSyntax object_type(parser.token_buffer().string_interner().find(*owner_class), *owner_class);
            object_type.qualifiers.object_constness = ObjectConstness::const_object;
            conversion.has_object_parameter = true;
            conversion.parameters.push_back(FunctionParameter{std::move(object_type), parser.token_buffer().intern("this"), parser.span(*operation)});
            if (!parser.match(Kind::punc_semicolon)) {
                conversion.declaration_state = FunctionDeclarationState::definition;
                std::monostate ignored;
                auto body = detail::evaluate(grammar::CompoundBlock{}, parser, ast, conversion, conversion.body);
                if (!body) {
                    return std::unexpected(body.error());
                }
            }
            return ast.template emplace<FunctionDecl>(std::move(conversion));
        }
        const bool supported =
            call_operator || kind == Kind::punc_plus || kind == Kind::punc_minus || kind == Kind::punc_comma || kind == Kind::punc_star ||
            kind == Kind::punc_slash || kind == Kind::punc_percent || kind == Kind::punc_ampersand || kind == Kind::punc_pipe ||
            kind == Kind::punc_caret || kind == Kind::punc_exclamation || kind == Kind::punc_tilde || kind == Kind::punc_plusplus ||
            kind == Kind::punc_minusminus || kind == Kind::punc_lchevron_lchevron || kind == Kind::punc_rchevron_rchevron ||
            kind == Kind::punc_ampersandampersand || kind == Kind::punc_pipepipe || kind == Kind::punc_spaceship || kind == Kind::punc_equal ||
            kind == Kind::punc_plusequal || kind == Kind::punc_minusequal || kind == Kind::punc_starequal || kind == Kind::punc_slashequal ||
            kind == Kind::punc_percentequal || kind == Kind::punc_ampersandequal || kind == Kind::punc_pipeequal || kind == Kind::punc_caretequal ||
            kind == Kind::punc_lchevron_lchevron_equal || kind == Kind::punc_rchevron_rchevron_equal || kind == Kind::punc_equalequal ||
            kind == Kind::punc_exclamationequal || kind == Kind::punc_lbracket || kind == Kind::punc_lchevron || kind == Kind::punc_rchevron ||
            kind == Kind::punc_lchevron_equal || kind == Kind::punc_rchevron_equal;
        if (!supported) {
            return std::unexpected(
                core::Error(core::ErrorCode::UnsupportedFeature, parser.span(*operation), "This operator spelling is not supported yet"));
        }

        FunctionDecl function;
        function.form = call_operator ? FunctionForm{CallOperatorFunctionForm{}} : FunctionForm{TokenOperatorFunctionForm{kind}};
        function.owner_class = owner_class;
        function.is_exported = is_exported;
        function.constraint = std::move(constraint);
        function.name_span = parser.span(*operation);
        std::string mangled_name = call_operator ? "__cinnabar_callop" : "__cinnabar_op_" + std::to_string(static_cast<unsigned>(kind));
        if (owner_class) {
            mangled_name += "_class_" + std::string(parser.token_buffer().string_interner().find(*owner_class));
        }
        if (call_operator) {
            auto close_operator = parser.expect(Kind::punc_rparen);
            if (!close_operator) {
                return std::unexpected(close_operator.error());
            }
        } else if (subscript_operator) {
            auto close_operator = parser.expect(Kind::punc_rbracket);
            if (!close_operator) {
                return std::unexpected(close_operator.error());
            }
        }
        auto open_paren = parser.expect(Kind::punc_lparen);
        if (!open_paren) {
            return std::unexpected(open_paren.error());
        }
        while (!parser.eof() && !parser.check(Kind::punc_rparen)) {
            const bool mutable_this = parser.peek_kind() == Kind::kw_mut && parser.peek_kind(1) == Kind::kw_this;
            if (parser.peek_kind() == Kind::kw_this || mutable_this) {
                if (!owner_class || !function.parameters.empty()) {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
                                                       "An operator object parameter must be first and belong to a class"));
                }
                if (mutable_this) {
                    parser.match(Kind::kw_mut);
                }
                auto object_parameter = parser.expect(Kind::kw_this);
                if (!object_parameter) {
                    return std::unexpected(object_parameter.error());
                }
                TypeSyntax object_type(parser.token_buffer().string_interner().find(*owner_class), *owner_class);
                object_type.qualifiers.object_constness = mutable_this ? ObjectConstness::mutable_object : ObjectConstness::const_object;
                function.has_object_parameter = true;
                function.object_is_mutable = mutable_this;
                function.parameters.push_back(FunctionParameter{std::move(object_type), object_parameter->text, parser.span(*object_parameter)});
                mangled_name += mutable_this ? "_mutthis" : "_this";
                if (!parser.match(Kind::punc_comma)) {
                    break;
                }
                continue;
            }
            auto parameter_type = detail::parse_type_name(parser);
            if (!parameter_type) {
                return std::unexpected(parameter_type.error());
            }
            auto array_adjustment = detail::parse_type_suffixes(parser, ast, *parameter_type);
            if (!array_adjustment) {
                return std::unexpected(array_adjustment.error());
            }
            auto parameter_name = parser.expect(Kind::identifier);
            if (!parameter_name) {
                return std::unexpected(parameter_name.error());
            }
            std::optional<Expr::ID> default_value;
            if (parser.match(Kind::punc_equal)) {
                auto value = detail::parse_assignment_expression(parser, ast);
                if (!value) {
                    return std::unexpected(value.error());
                }
                default_value = *value;
            }
            mangled_name += "_" + parameter_type->name + std::string(parameter_type->pointer_depth, 'p');
            if (parameter_type->qualifiers.object_is_const()) {
                mangled_name += "_c";
            }
            if (parameter_type->qualifiers.has_mutable_access()) {
                mangled_name += "_m";
            }
            for (const usize extent : parameter_type->array_extents) {
                mangled_name += "_a" + std::to_string(extent);
            }
            if (parameter_type->qualifiers.is_slice()) {
                mangled_name += "_s";
            }
            function.parameters.push_back(
                FunctionParameter{std::move(*parameter_type), parameter_name->text, parser.span(*parameter_name), default_value});
            if (!parser.match(Kind::punc_comma)) {
                break;
            }
        }
        auto close_paren = parser.expect(Kind::punc_rparen);
        if (!close_paren) {
            return std::unexpected(close_paren.error());
        }
        if (owner_class && !function.has_object_parameter) {
            return std::unexpected(
                core::Error(core::ErrorCode::UnexpectedToken, function.name_span, "A member operator must declare its explicit object parameter"));
        }
        function.name = operation->text;
        function.operator_link_name = std::move(mangled_name);

        if (parser.match(Kind::punc_arrow)) {
            function.return_discardability =
                parser.match(Kind::kw_discard) ? ExpressionDiscardability::may_be_discarded : ExpressionDiscardability::requires_explicit_discard;
            auto return_type = detail::parse_type_name(parser);
            if (!return_type) {
                return std::unexpected(return_type.error());
            }
            auto suffixes = detail::parse_type_suffixes(parser, ast, *return_type);
            if (!suffixes) {
                return std::unexpected(suffixes.error());
            }
            function.return_type = std::move(*return_type);
            while (parser.match(Kind::punc_pipe)) {
                auto alternative = detail::parse_type_name(parser);
                if (!alternative) {
                    return std::unexpected(alternative.error());
                }
                auto alternative_suffixes = detail::parse_type_suffixes(parser, ast, *alternative);
                if (!alternative_suffixes) {
                    return std::unexpected(alternative_suffixes.error());
                }
                function.return_alternatives.push_back(std::move(*alternative));
            }
        }
        if (parser.match(Kind::punc_equal)) {
            auto deleted = parser.expect(Kind::identifier);
            if (!deleted || parser.token_buffer().string_interner().find(deleted->text) != "delete") {
                return std::unexpected(core::Error(core::ErrorCode::ExpectedToken, parser.current_span(), "Expected 'delete' after '='"));
            }
            auto semicolon = parser.expect(Kind::punc_semicolon);
            if (!semicolon) {
                return std::unexpected(semicolon.error());
            }
            function.declaration_state = FunctionDeclarationState::deleted;
            return ast.template emplace<FunctionDecl>(std::move(function));
        }
        if (!parser.match(Kind::punc_semicolon)) {
            function.declaration_state = FunctionDeclarationState::definition;
            std::monostate ignored;
            auto body = detail::evaluate(grammar::CompoundBlock{}, parser, ast, function, function.body);
            if (!body) {
                return std::unexpected(body.error());
            }
        }
        return ast.template emplace<FunctionDecl>(std::move(function));
    }
    template <typename AST>
    core::Result<Expr::ID> FunctionDecl::parse(detail::Parser& parser, AST& ast, std::optional<FunctionDecl::Name> owner_class, bool is_implicit) {
        FunctionDecl function;
        function.owner_class = owner_class;
        function.is_implicit = is_implicit;
        function.is_exported = parser.match(frontend::Token::Kind::kw_export);
        auto template_scope = parser.template_parameter_scope();
        if (parser.match(frontend::Token::Kind::kw_template)) {
            using Kind = frontend::Token::Kind;
            auto open_template_parameters = parser.expect(Kind::punc_lchevron);
            if (!open_template_parameters) {
                return std::unexpected(open_template_parameters.error());
            }
            do {
                auto parameter = detail::parse_type_template_parameter(parser, template_scope.start_index(), false);
                if (!parameter) {
                    return std::unexpected(parameter.error());
                }
                function.template_parameters.push_back(std::move(*parameter));
            } while (parser.match(Kind::punc_comma));
            auto close_template_parameters = parser.expect(Kind::punc_rchevron);
            if (!close_template_parameters) {
                return std::unexpected(close_template_parameters.error());
            }
        }
        if (parser.match(frontend::Token::Kind::kw_requires)) {
            auto constraint = detail::parse_constraint_expression(parser, ast);
            if (!constraint) {
                return std::unexpected(constraint.error());
            }
            function.constraint = std::move(*constraint);
        }
        if (parser.match(frontend::Token::Kind::kw_extern)) {
            auto linkage = parser.expect(frontend::Token::Kind::string_literal);
            if (!linkage) {
                return std::unexpected(linkage.error());
            }
            if (parser.text(*linkage) != "\"C\"") {
                return std::unexpected(
                    core::Error(core::ErrorCode::UnsupportedFeature, parser.span(*linkage), "Only C function linkage is supported"));
            }
            function.c_linkage = true;
        }

        auto keyword = parser.expect(frontend::Token::Kind::kw_fn);
        if (!keyword) {
            return std::unexpected(keyword.error());
        }

        frontend::Token function_name{};
        if (owner_class) {
            auto name = parser.expect(frontend::Token::Kind::identifier);
            if (!name) {
                return std::unexpected(name.error());
            }
            function_name = *name;
        } else {
            const frontend::Token first_name = parser.peek();
            auto declarator_prefix = detail::parse_type_name(parser, true);
            if (!declarator_prefix) {
                return std::unexpected(declarator_prefix.error());
            }
            if (parser.match(frontend::Token::Kind::punc_coloncolon)) {
                function.type_associated_owner = std::move(*declarator_prefix);
                auto name = parser.expect(frontend::Token::Kind::identifier);
                if (!name) {
                    return std::unexpected(name.error());
                }
                function_name = *name;
            } else {
                function_name = first_name;
            }
        }
        function.name = owner_class ? function_name.text : parser.qualify_symbol(function_name.text);
        if (function.c_linkage) {
            function.c_linkage_name = function_name.text;
        }
        function.name_span = parser.span(function_name);

        auto open_paren = parser.expect(frontend::Token::Kind::punc_lparen);
        if (!open_paren) {
            return std::unexpected(open_paren.error());
        }
        while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rparen)) {
            if (parser.match(frontend::Token::Kind::punc_ellipsis)) {
                function.is_variadic = true;
                break;
            }
            const bool mutable_this = parser.peek_kind() == frontend::Token::Kind::kw_mut && parser.peek_kind(1) == frontend::Token::Kind::kw_this;
            if (parser.peek_kind() == frontend::Token::Kind::kw_this || mutable_this) {
                if (!owner_class) {
                    return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
                                                       "An explicit object parameter is only valid on a class member"));
                }
                if (!function.parameters.empty()) {
                    return std::unexpected(
                        core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(), "The explicit object parameter must be first"));
                }
                if (mutable_this) {
                    parser.match(frontend::Token::Kind::kw_mut);
                }
                auto object_parameter = parser.expect(frontend::Token::Kind::kw_this);
                if (!object_parameter) {
                    return std::unexpected(object_parameter.error());
                }
                TypeSyntax object_type(parser.token_buffer().string_interner().find(*owner_class), *owner_class);
                object_type.qualifiers.object_constness = mutable_this ? ObjectConstness::mutable_object : ObjectConstness::const_object;
                function.has_object_parameter = true;
                function.object_is_mutable = mutable_this;
                function.parameters.push_back(FunctionParameter{std::move(object_type), object_parameter->text, parser.span(*object_parameter)});
                if (!parser.match(frontend::Token::Kind::punc_comma)) {
                    break;
                }
                continue;
            }
            auto parameter_type = detail::parse_type_name(parser);
            if (!parameter_type) {
                return std::unexpected(parameter_type.error());
            }
            auto array_adjustment = detail::parse_type_suffixes(parser, ast, *parameter_type);
            if (!array_adjustment) {
                return std::unexpected(array_adjustment.error());
            }
            auto parameter_name = parser.expect(frontend::Token::Kind::identifier);
            if (!parameter_name) {
                return std::unexpected(parameter_name.error());
            }
            std::optional<Expr::ID> default_value;
            if (parser.match(frontend::Token::Kind::punc_equal)) {
                auto value = detail::parse_assignment_expression(parser, ast);
                if (!value) {
                    return std::unexpected(value.error());
                }
                default_value = *value;
            }
            function.parameters.push_back(
                FunctionParameter{std::move(*parameter_type), parameter_name->text, parser.span(*parameter_name), default_value});
            if (!parser.match(frontend::Token::Kind::punc_comma)) {
                break;
            }
        }
        auto close_paren = parser.expect(frontend::Token::Kind::punc_rparen);
        if (!close_paren) {
            return std::unexpected(close_paren.error());
        }

        if (parser.match(frontend::Token::Kind::punc_arrow)) {
            function.return_discardability = parser.match(frontend::Token::Kind::kw_discard) ? ExpressionDiscardability::may_be_discarded
                                                                                             : ExpressionDiscardability::requires_explicit_discard;
            auto return_type = detail::parse_type_name(parser);
            if (!return_type) {
                return std::unexpected(return_type.error());
            }
            auto suffixes = detail::parse_type_suffixes(parser, ast, *return_type);
            if (!suffixes) {
                return std::unexpected(suffixes.error());
            }
            function.return_type = std::move(*return_type);
            while (parser.match(frontend::Token::Kind::punc_pipe)) {
                auto alternative = detail::parse_type_name(parser);
                if (!alternative) {
                    return std::unexpected(alternative.error());
                }
                auto alternative_suffixes = detail::parse_type_suffixes(parser, ast, *alternative);
                if (!alternative_suffixes) {
                    return std::unexpected(alternative_suffixes.error());
                }
                function.return_alternatives.push_back(std::move(*alternative));
            }
        }

        const std::string_view owner_name = owner_class ? parser.token_buffer().string_interner().find(*owner_class) : std::string_view{};
        const usize owner_separator = owner_name.rfind("::");
        const std::string_view unqualified_owner = owner_separator == std::string_view::npos ? owner_name : owner_name.substr(owner_separator + 2);
        if (owner_class && parser.token_buffer().string_interner().find(function.name) == unqualified_owner) {
            function.form = ConstructorFunctionForm{};
            if (!function.has_object_parameter || !function.object_is_mutable) {
                return std::unexpected(
                    core::Error(core::ErrorCode::SemanticError, function.name_span, "A constructor must declare 'mut this' as its first parameter"));
            }
            if (function.return_type.builtin != core::BuiltinType::void_type || function.return_type.pointer_depth != 0 ||
                !function.return_type.array_extents.empty() || function.return_type.reference_kind != ReferenceKind::none ||
                !function.return_alternatives.empty() || function.return_type.qualifiers.is_slice()) {
                return std::unexpected(core::Error(core::ErrorCode::SemanticError, function.name_span, "A constructor cannot declare a return type"));
            }
            if (parser.match(frontend::Token::Kind::punc_exclamation)) {
                do {
                    auto failure_type = detail::parse_type_name(parser);
                    if (!failure_type) {
                        return std::unexpected(failure_type.error());
                    }
                    auto failure_suffixes = detail::parse_type_suffixes(parser, ast, *failure_type);
                    if (!failure_suffixes) {
                        return std::unexpected(failure_suffixes.error());
                    }
                    function.constructor_failures.push_back(std::move(*failure_type));
                } while (parser.match(frontend::Token::Kind::punc_pipe));
            }
        } else if (is_implicit) {
            return std::unexpected(
                core::Error(core::ErrorCode::SemanticError, function.name_span, "The 'implicit' modifier is only valid on a constructor"));
        }

        if (function.is_constructor() && parser.match(frontend::Token::Kind::punc_colon)) {
            do {
                std::optional<MemberAccess> member_access;
                if (parser.match(frontend::Token::Kind::kw_public)) {
                    member_access = MemberAccess::public_access;
                } else if (parser.match(frontend::Token::Kind::kw_protected)) {
                    member_access = MemberAccess::protected_access;
                } else if (parser.match(frontend::Token::Kind::kw_private)) {
                    member_access = MemberAccess::private_access;
                }
                if (member_access || parser.check(frontend::Token::Kind::kw_this)) {
                    auto object = parser.expect(frontend::Token::Kind::kw_this);
                    if (!object) {
                        return std::unexpected(object.error());
                    }
                    auto dot = parser.expect(frontend::Token::Kind::punc_dot);
                    if (!dot) {
                        return std::unexpected(dot.error());
                    }
                    auto member = parser.expect(frontend::Token::Kind::identifier);
                    if (!member) {
                        return std::unexpected(member.error());
                    }
                    auto equal = parser.expect(frontend::Token::Kind::punc_equal);
                    if (!equal) {
                        return std::unexpected(equal.error());
                    }
                    auto value = detail::parse_assignment_expression(parser, ast);
                    if (!value) {
                        return std::unexpected(value.error());
                    }
                    function.member_initializers.push_back(MemberInitializer{member->text, *value, parser.span(*member), member_access});
                } else {
                    auto base_type = detail::parse_type_name(parser);
                    if (!base_type) {
                        return std::unexpected(base_type.error());
                    }
                    if (base_type->pointer_depth != 0 || !base_type->array_extents.empty() || base_type->qualifiers.is_slice() ||
                        base_type->builtin != core::BuiltinType::none) {
                        return std::unexpected(
                            core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(), "A base initializer must name a direct base class"));
                    }
                    const core::SourceSpan base_span = parser.current_span();
                    auto open = parser.expect(frontend::Token::Kind::punc_lparen);
                    if (!open) {
                        return std::unexpected(open.error());
                    }
                    BaseInitializer initializer;
                    initializer.type = std::move(*base_type);
                    initializer.span = base_span;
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
                        initializer.arguments.push_back(Argument{*argument, access, access_marker});
                        if (!parser.match(frontend::Token::Kind::punc_comma)) {
                            break;
                        }
                    }
                    auto close = parser.expect(frontend::Token::Kind::punc_rparen);
                    if (!close) {
                        return std::unexpected(close.error());
                    }
                    function.base_initializers.push_back(std::move(initializer));
                }
            } while (parser.match(frontend::Token::Kind::punc_comma));
        }

        if (parser.match(frontend::Token::Kind::punc_equal)) {
            auto deleted = parser.expect(frontend::Token::Kind::identifier);
            if (!deleted || parser.token_buffer().string_interner().find(deleted->text) != "delete") {
                return std::unexpected(core::Error(core::ErrorCode::ExpectedToken, parser.current_span(), "Expected 'delete' after '='"));
            }
            auto semicolon = parser.expect(frontend::Token::Kind::punc_semicolon);
            if (!semicolon) {
                return std::unexpected(semicolon.error());
            }
            function.declaration_state = FunctionDeclarationState::deleted;
            return ast.template emplace<FunctionDecl>(std::move(function));
        }

        if (!parser.match(frontend::Token::Kind::punc_semicolon)) {
            function.declaration_state = FunctionDeclarationState::definition;
            std::monostate ignored;
            auto body = detail::evaluate(grammar::CompoundBlock{}, parser, ast, function, function.body);
            if (!body) {
                return std::unexpected(body.error());
            }
        }
        return ast.template emplace<FunctionDecl>(std::move(function));
    }
struct OperatorDecl {
    static constexpr auto grammar = grammar::declaration(grammar::alternative(grammar::token<frontend::Token::Kind::kw_op>(),
                                                                               grammar::token<frontend::Token::Kind::kw_fn>()));

    static std::optional<usize> match_declaration_prefix(detail::Parser& parser) {
        return FunctionDecl::operator_prefix_endpoint(parser);
    }
    static bool matches_special_prefix(detail::Parser& parser) { return FunctionDecl::matches_operator_prefix(parser); }

    template <typename AST>
    static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
        return FunctionDecl::parse_operator(parser, ast);
    }
};

} // namespace intermediate
