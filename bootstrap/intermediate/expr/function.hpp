#pragma once

#include "intermediate/constant_expression.hpp"
#include "intermediate/parser.hpp"

#include <optional>
#include <string>
#include <vector>

namespace intermediate {

    namespace detail {
        template <typename AST>
        core::Result<void> parse_type_suffixes(Parser& parser, AST& ast, TypeSyntax& type) {
            while (parser.match(frontend::Token::Kind::punc_lbracket)) {
                if (parser.match(frontend::Token::Kind::punc_rbracket)) {
                    if (type.qualifiers.is_slice()) {
                        return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
                                                           "A type may have only one outer slice dimension"));
                    }
                    type.qualifiers.shape = TypeShape::slice;
                    if (!type.qualifiers.has_mutable_access()) {
                        type.qualifiers.object_constness = ObjectConstness::const_object;
                    }
                    if (parser.check(frontend::Token::Kind::punc_lbracket)) {
                        return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
                                                           "Array dimensions cannot follow a slice dimension"));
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

    struct FunctionParameter {
        TypeSyntax type;
        frontend::Token::Symbol name{};
        core::SourceSpan span{};
    };

    struct MemberInitializer {
        frontend::Token::Symbol member{};
        Expr::ID value{};
        core::SourceSpan span{};
    };

    struct MemberInitializationPlan {
        frontend::Token::Symbol member{};
        std::optional<Expr::ID> value;
        std::optional<FunctionDeclId> selected_constructor_id;
        std::vector<Expr::ID> constructor_arguments;
        std::vector<bool> mutable_arguments;
    };

    struct FunctionDecl {
        using Name = frontend::Token::Symbol;

        Name name{};
        std::optional<Name> owner_class;
        core::SourceSpan name_span{};
        bool is_template_instance = false;
        std::optional<FunctionDeclId> template_origin;
        std::vector<TypeSyntax> template_arguments;
        std::string template_instance_link_name;
        std::vector<TemplateParameterDecl> template_parameters;
        std::optional<ConstraintExpression> constraint;
        TypeSyntax return_type{core::BuiltinType::void_type};
        ExpressionDiscardability return_discardability = ExpressionDiscardability::requires_explicit_discard;
        std::vector<FunctionParameter> parameters;
        std::vector<MemberInitializer> member_initializers;
        std::vector<MemberInitializationPlan> member_initialization_plan;
        std::vector<Expr::ID> body;
        bool is_definition = false;
        bool c_linkage = false;
        bool is_variadic = false;
        bool has_object_parameter = false;
        bool object_is_mutable = false;
        bool is_constructor = false;
        bool is_destructor = false;
        bool is_implicit = false;
        std::optional<frontend::Token::Kind> operator_kind;
        std::string operator_link_name;

        static void append_mangled_type(std::string& result, const TypeSyntax& type) {
            result += "_t" + std::to_string(type.name.size()) + "_" + type.name;
            result += "_p" + std::to_string(type.pointer_depth);
            if ((type.pointer_depth != 0 || type.qualifiers.is_slice()) && type.qualifiers.object_is_const()) {
                result += "_c";
            }
            if (type.qualifiers.has_mutable_access()) {
                result += "_m";
            }
            if (type.binding_constness == BindingConstness::const_binding) {
                result += "_bc";
            }
            if (type.qualifiers.is_slice()) {
                result += "_s";
            }
            result += "_a" + std::to_string(type.array_extents.size());
            for (const usize extent : type.array_extents) {
                result += "_" + std::to_string(extent);
            }
            if (type.intrinsic_type) {
                const IntrinsicTypeDescriptor* intrinsic = find_intrinsic_type(*type.intrinsic_type);
                if (intrinsic) {
                    result += "_intrinsic_" + std::to_string(intrinsic->name.size()) + "_" + std::string(intrinsic->name);
                }
            }
            if (!type.type_arguments.empty()) {
                result += "_ta" + std::to_string(type.type_arguments.size());
                for (const TypeSyntax& argument : type.type_arguments) {
                    append_mangled_type(result, argument);
                }
            }
        }

        std::string link_name(const StringInterner& interner) const {
            if (is_template_instance && template_origin) {
                return template_instance_link_name;
            }
            if (operator_kind) {
                return operator_link_name;
            }
            const std::string function_name(interner.find(name));
            if (is_destructor && owner_class) {
                const std::string class_name(interner.find(*owner_class));
                return "__cinnabar_dtor_" + std::to_string(class_name.size()) + "_" + class_name;
            }
            if (is_constructor && owner_class) {
                const std::string class_name(interner.find(*owner_class));
                std::string result = "__cinnabar_ctor_" + std::to_string(class_name.size()) + "_" + class_name;
                for (const FunctionParameter& parameter : parameters) {
                    result += "_" + std::to_string(parameter.type.name.size()) + "_" + parameter.type.name;
                    result.append(parameter.type.pointer_depth, 'p');
                    for (const usize extent : parameter.type.array_extents) {
                        result += "_a" + std::to_string(extent);
                    }
                    if (parameter.type.qualifiers.is_slice()) {
                        result += "_s";
                    }
                    if (parameter.type.intrinsic_type) {
                        append_mangled_type(result, parameter.type);
                    }
                    if (parameter.type.qualifiers.object_is_const()) {
                        result += "_c";
                    }
                    if (parameter.type.qualifiers.has_mutable_access()) {
                        result += "_m";
                    }
                }
                return result;
            }
            if (!owner_class) {
                if (c_linkage || function_name == "main") {
                    return function_name;
                }

                std::string result = "__cinnabar_fn_" + std::to_string(function_name.size()) + "_" + function_name +
                                     "_arity_" + std::to_string(parameters.size());
                result += is_variadic ? "_variadic" : "_fixed";
                for (const FunctionParameter& parameter : parameters) {
                    append_mangled_type(result, parameter.type);
                }
                return result;
            }

            const std::string class_name(interner.find(*owner_class));
            std::string result = "__cinnabar_member_" + std::to_string(class_name.size()) + "_" + class_name + "_" +
                                 std::to_string(function_name.size()) + "_" + function_name;
            if (has_object_parameter) {
                result += object_is_mutable ? "_mutthis" : "_this";
            } else {
                result += "_static";
            }
            result += "_arity_" + std::to_string(parameters.size());
            for (const FunctionParameter& parameter : parameters) {
                append_mangled_type(result, parameter.type);
            }
            return result;
        }

        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_fn>();

        static bool matches_special_prefix(detail::Parser& parser) {
            using Kind = frontend::Token::Kind;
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
                    } else if (*kind == Kind::punc_rchevron_rchevron) {
                        if (nested_angle_depth == 1) {
                            ++offset;
                            break;
                        }
                        if (nested_angle_depth == 0) {
                            return false;
                        }
                        nested_angle_depth -= 2;
                    }
                    ++offset;
                }
            } else if (parser.peek_kind() != Kind::kw_requires) {
                return false;
            }

            if (parser.peek_kind(offset) == Kind::kw_fn) {
                return true;
            }
            if (parser.peek_kind(offset) != Kind::kw_requires && parser.peek_kind() != Kind::kw_requires) {
                return false;
            }
            while (const auto kind = parser.peek_kind(offset)) {
                if (*kind == Kind::kw_fn) {
                    return true;
                }
                if (*kind == Kind::kw_using || *kind == Kind::kw_class || *kind == Kind::punc_semicolon ||
                    *kind == Kind::punc_lbrace) {
                    return false;
                }
                ++offset;
            }
            return false;
        }

        template <typename AST>
        static core::Result<Expr::ID> parse_destructor(detail::Parser& parser, AST& ast, Name owner_class) {
            using Kind = frontend::Token::Kind;
            FunctionDecl function;
            function.owner_class = owner_class;
            function.is_destructor = true;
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
            if (parser.token_buffer().string_interner().find(name->text) !=
                parser.token_buffer().string_interner().find(owner_class)) {
                return std::unexpected(core::Error(core::ErrorCode::SemanticError, parser.span(*name),
                                                   "A destructor name must match its class name"));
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
            function.parameters.push_back(
                FunctionParameter{std::move(object_type), object_parameter->text, parser.span(*object_parameter)});
            if (parser.match(Kind::punc_arrow)) {
                return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
                                                   "A destructor cannot declare a return type"));
            }
            if (parser.match(Kind::punc_semicolon)) {
                function.is_definition = false;
            } else {
                function.is_definition = true;
                std::monostate ignored;
                auto body = detail::evaluate(grammar::CompoundBlock{}, parser, ast, function, function.body);
                if (!body) {
                    return std::unexpected(body.error());
                }
            }
            return ast.template emplace<FunctionDecl>(std::move(function));
        }

        template <typename AST>
        static core::Result<Expr::ID> parse_operator(detail::Parser& parser, AST& ast,
                                                     std::optional<Name> owner_class = std::nullopt) {
            auto keyword = parser.expect(frontend::Token::Kind::kw_op);
            if (!keyword) {
                return std::unexpected(keyword.error());
            }
            auto operation = parser.consume();
            if (!operation) {
                return std::unexpected(operation.error());
            }
            using Kind = frontend::Token::Kind;
            const Kind kind = operation->kind;
            const bool supported =
                kind == Kind::punc_plus || kind == Kind::punc_minus || kind == Kind::punc_comma || kind == Kind::punc_star ||
                kind == Kind::punc_slash || kind == Kind::punc_percent || kind == Kind::punc_ampersand ||
                kind == Kind::punc_pipe || kind == Kind::punc_caret || kind == Kind::punc_exclamation ||
                kind == Kind::punc_tilde || kind == Kind::punc_plusplus || kind == Kind::punc_minusminus ||
                kind == Kind::punc_lchevron_lchevron || kind == Kind::punc_rchevron_rchevron ||
                kind == Kind::punc_ampersandampersand || kind == Kind::punc_pipepipe || kind == Kind::punc_spaceship ||
                kind == Kind::punc_equalequal || kind == Kind::punc_exclamationequal || kind == Kind::punc_lchevron ||
                kind == Kind::punc_rchevron || kind == Kind::punc_lchevron_equal || kind == Kind::punc_rchevron_equal;
            if (!supported) {
                return std::unexpected(core::Error(core::ErrorCode::UnsupportedFeature, parser.span(*operation),
                                                   "This operator spelling is not supported yet"));
            }

            FunctionDecl function;
            function.operator_kind = kind;
            function.owner_class = owner_class;
            function.name_span = parser.span(*operation);
            std::string mangled_name = "__cinnabar_op_" + std::to_string(static_cast<unsigned>(kind));
            if (owner_class) {
                mangled_name += "_class_" + std::string(parser.token_buffer().string_interner().find(*owner_class));
            }
            auto open_paren = parser.expect(Kind::punc_lparen);
            if (!open_paren) {
                return std::unexpected(open_paren.error());
            }
            while (!parser.eof() && !parser.check(Kind::punc_rparen)) {
                const bool mutable_this = parser.peek_kind() == Kind::kw_mut && parser.peek_kind(1) == Kind::kw_this;
                if (parser.peek_kind() == Kind::kw_this || mutable_this) {
                    if (!owner_class || !function.parameters.empty()) {
                        return std::unexpected(
                            core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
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
                    object_type.qualifiers.object_constness =
                        mutable_this ? ObjectConstness::mutable_object : ObjectConstness::const_object;
                    function.has_object_parameter = true;
                    function.object_is_mutable = mutable_this;
                    function.parameters.push_back(
                        FunctionParameter{std::move(object_type), object_parameter->text, parser.span(*object_parameter)});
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
                    FunctionParameter{std::move(*parameter_type), parameter_name->text, parser.span(*parameter_name)});
                if (!parser.match(Kind::punc_comma)) {
                    break;
                }
            }
            auto close_paren = parser.expect(Kind::punc_rparen);
            if (!close_paren) {
                return std::unexpected(close_paren.error());
            }
            if (owner_class && !function.has_object_parameter) {
                return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, function.name_span,
                                                   "A member operator must declare its explicit object parameter"));
            }
            function.name = operation->text;
            function.operator_link_name = std::move(mangled_name);

            if (parser.match(Kind::punc_arrow)) {
                function.return_discardability = parser.match(Kind::kw_discard)
                                                     ? ExpressionDiscardability::may_be_discarded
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
            }
            if (parser.match(Kind::punc_semicolon)) {
                function.is_definition = false;
            } else {
                function.is_definition = true;
                std::monostate ignored;
                auto body = detail::evaluate(grammar::CompoundBlock{}, parser, ast, function, function.body);
                if (!body) {
                    return std::unexpected(body.error());
                }
            }
            return ast.template emplace<FunctionDecl>(std::move(function));
        }

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast, std::optional<Name> owner_class = std::nullopt,
                                            bool is_implicit = false) {
            FunctionDecl function;
            function.owner_class = owner_class;
            function.is_implicit = is_implicit;
            auto template_scope = parser.template_parameter_scope();
            if (parser.match(frontend::Token::Kind::kw_template)) {
                using Kind = frontend::Token::Kind;
                auto open_template_parameters = parser.expect(Kind::punc_lchevron);
                if (!open_template_parameters) {
                    return std::unexpected(open_template_parameters.error());
                }
                do {
                    auto type_keyword = parser.expect(Kind::kw_typename);
                    if (!type_keyword) {
                        return std::unexpected(type_keyword.error());
                    }
                    auto parameter_name = parser.expect(Kind::identifier);
                    if (!parameter_name) {
                        return std::unexpected(parameter_name.error());
                    }
                    if (parser.has_template_parameter_in_current_scope(parameter_name->text, template_scope.start_index())) {
                        return std::unexpected(core::Error(core::ErrorCode::SemanticError, parser.span(*parameter_name),
                                                           "Duplicate template parameter name"));
                    }
                    std::optional<TypeSyntax> default_type;
                    if (parser.match(Kind::punc_equal)) {
                        auto parsed_default = detail::parse_type_name(parser);
                        if (!parsed_default) {
                            return std::unexpected(parsed_default.error());
                        }
                        default_type = std::move(*parsed_default);
                    }
                    const TemplateParameterId id = parser.declare_template_parameter(parameter_name->text);
                    function.template_parameters.push_back(TemplateParameterDecl{
                        id, parameter_name->text, parser.span(*parameter_name), std::move(default_type)});
                } while (parser.match(Kind::punc_comma));
                auto close_template_parameters = parser.expect(Kind::punc_rchevron);
                if (!close_template_parameters) {
                    return std::unexpected(close_template_parameters.error());
                }
            }
            if (parser.match(frontend::Token::Kind::kw_requires)) {
                auto constraint = detail::parse_constraint_expression(parser);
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
                    return std::unexpected(core::Error(core::ErrorCode::UnsupportedFeature, parser.span(*linkage),
                                                       "Only C function linkage is supported"));
                }
                function.c_linkage = true;
            }

            auto keyword = parser.expect(frontend::Token::Kind::kw_fn);
            if (!keyword) {
                return std::unexpected(keyword.error());
            }

            auto name = parser.expect(frontend::Token::Kind::identifier);
            if (!name) {
                return std::unexpected(name.error());
            }
            function.name = name->text;
            function.name_span = parser.span(*name);

            auto open_paren = parser.expect(frontend::Token::Kind::punc_lparen);
            if (!open_paren) {
                return std::unexpected(open_paren.error());
            }
            while (!parser.eof() && !parser.check(frontend::Token::Kind::punc_rparen)) {
                if (parser.match(frontend::Token::Kind::punc_ellipsis)) {
                    function.is_variadic = true;
                    break;
                }
                const bool mutable_this = parser.peek_kind() == frontend::Token::Kind::kw_mut &&
                                          parser.peek_kind(1) == frontend::Token::Kind::kw_this;
                if (parser.peek_kind() == frontend::Token::Kind::kw_this || mutable_this) {
                    if (!owner_class) {
                        return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
                                                           "An explicit object parameter is only valid on a class member"));
                    }
                    if (!function.parameters.empty()) {
                        return std::unexpected(core::Error(core::ErrorCode::UnexpectedToken, parser.current_span(),
                                                           "The explicit object parameter must be first"));
                    }
                    if (mutable_this) {
                        parser.match(frontend::Token::Kind::kw_mut);
                    }
                    auto object_parameter = parser.expect(frontend::Token::Kind::kw_this);
                    if (!object_parameter) {
                        return std::unexpected(object_parameter.error());
                    }
                    TypeSyntax object_type(parser.token_buffer().string_interner().find(*owner_class), *owner_class);
                    object_type.qualifiers.object_constness =
                        mutable_this ? ObjectConstness::mutable_object : ObjectConstness::const_object;
                    function.has_object_parameter = true;
                    function.object_is_mutable = mutable_this;
                    function.parameters.push_back(
                        FunctionParameter{std::move(object_type), object_parameter->text, parser.span(*object_parameter)});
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
                function.parameters.push_back(
                    FunctionParameter{std::move(*parameter_type), parameter_name->text, parser.span(*parameter_name)});
                if (!parser.match(frontend::Token::Kind::punc_comma)) {
                    break;
                }
            }
            auto close_paren = parser.expect(frontend::Token::Kind::punc_rparen);
            if (!close_paren) {
                return std::unexpected(close_paren.error());
            }

            if (parser.match(frontend::Token::Kind::punc_arrow)) {
                function.return_discardability = parser.match(frontend::Token::Kind::kw_discard)
                                                     ? ExpressionDiscardability::may_be_discarded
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
            }

            if (owner_class && parser.token_buffer().string_interner().find(function.name) ==
                                   parser.token_buffer().string_interner().find(*owner_class)) {
                function.is_constructor = true;
                if (!function.has_object_parameter || !function.object_is_mutable) {
                    return std::unexpected(core::Error(core::ErrorCode::SemanticError, function.name_span,
                                                       "A constructor must declare 'mut this' as its first parameter"));
                }
                if (function.return_type.builtin != core::BuiltinType::void_type ||
                    function.return_type.pointer_depth != 0 || !function.return_type.array_extents.empty() ||
                    function.return_type.qualifiers.is_slice()) {
                    return std::unexpected(core::Error(core::ErrorCode::SemanticError, function.name_span,
                                                       "A constructor cannot declare a return type"));
                }
            } else if (is_implicit) {
                return std::unexpected(core::Error(core::ErrorCode::SemanticError, function.name_span,
                                                   "The 'implicit' modifier is only valid on a constructor"));
            }

            if (function.is_constructor && parser.match(frontend::Token::Kind::punc_colon)) {
                do {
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
                    function.member_initializers.push_back(MemberInitializer{member->text, *value, parser.span(*member)});
                } while (parser.match(frontend::Token::Kind::punc_comma));
            }

            if (parser.match(frontend::Token::Kind::punc_semicolon)) {
                function.is_definition = false;
            } else {
                function.is_definition = true;
                std::monostate ignored;
                auto body = detail::evaluate(grammar::CompoundBlock{}, parser, ast, function, function.body);
                if (!body) {
                    return std::unexpected(body.error());
                }
            }
            return ast.template emplace<FunctionDecl>(std::move(function));
        }
    };

    struct OperatorDecl {
        static constexpr auto grammar = grammar::token<frontend::Token::Kind::kw_op>();

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast) {
            return FunctionDecl::parse_operator(parser, ast);
        }
    };

} // namespace intermediate
