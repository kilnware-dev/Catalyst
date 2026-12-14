#pragma once

#include "core/identifier.hpp"
#include "core/string_interner.hpp"
#include "intermediate/ast.hpp"
#include "intermediate/declaration_identity.hpp"
#include "intermediate/expr/argument.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace intermediate {

    namespace detail {
        class Parser;
    }

    struct FunctionDecl;

    struct FunctionParameter {
        TypeSyntax type;
        frontend::Token::Symbol name{};
        core::SourceSpan span{};
        std::optional<Expr::ID> default_value;
    };

    struct MemberInitializer {
        frontend::Token::Symbol member{};
        Expr::ID value{};
        core::SourceSpan span{};
        std::optional<MemberAccess> access;
    };

    struct MemberInitializationPlan {
        frontend::Token::Symbol member{};
        MemberAccess access = MemberAccess::none;
        core::SourceSpan source_span{};
        std::optional<Expr::ID> value;
        std::optional<identifier<FunctionDecl>> selected_constructor_id;
        ArgumentList constructor_arguments;
    };

    struct BaseInitializer {
        TypeSyntax type;
        ArgumentList arguments;
        core::SourceSpan span{};
    };

    struct BaseInitializationPlan {
        frontend::Token::Symbol base{};
        core::SourceSpan source_span{};
        std::optional<identifier<FunctionDecl>> selected_constructor_id;
        ArgumentList constructor_arguments;
    };

    struct OrdinaryFunctionForm {
        bool operator==(const OrdinaryFunctionForm&) const = default;
    };

    struct ConstructorFunctionForm {
        bool operator==(const ConstructorFunctionForm&) const = default;
    };

    struct DestructorFunctionForm {
        bool operator==(const DestructorFunctionForm&) const = default;
    };

    struct TokenOperatorFunctionForm {
        frontend::Token::Kind token;
        bool operator==(const TokenOperatorFunctionForm&) const = default;
    };

    struct CallOperatorFunctionForm {
        bool operator==(const CallOperatorFunctionForm&) const = default;
    };

    struct ConversionOperatorFunctionForm {
        bool operator==(const ConversionOperatorFunctionForm&) const = default;
    };

    using FunctionForm = std::variant<OrdinaryFunctionForm, ConstructorFunctionForm, DestructorFunctionForm, TokenOperatorFunctionForm,
                                      CallOperatorFunctionForm, ConversionOperatorFunctionForm>;

    enum class FunctionDeclarationState { declaration, definition, deleted };
    enum class FunctionBodyValidation : unsigned char { eager, deferred };

    struct ClassMethodSpecializationOrigin {
        frontend::Token::Symbol primary_class{};
        identifier<FunctionDecl> source_function{};
        std::vector<identifier<FunctionDecl>> source_declarations;
        std::vector<TypeSyntax> class_arguments;
        FunctionEntity::ID primary_entity{};
    };

    struct FunctionDecl {
        using Name = frontend::Token::Symbol;
        using ID = identifier<FunctionDecl>;

        Name name{};
        Name c_linkage_name{};
        std::optional<Name> owner_class;
        std::optional<TypeSyntax> type_associated_owner;
        core::SourceSpan name_span{};
        bool is_exported = false;
        std::optional<ClassMethodSpecializationOrigin> class_method_origin;
        std::optional<FunctionEntity::ID> declaration_entity;
        FunctionBodyValidation body_validation = FunctionBodyValidation::eager;
        std::vector<TypeSyntax> template_arguments;
        std::vector<TemplateParameterDecl> template_parameters;
        std::optional<ConstraintExpression> constraint;
        TypeSyntax return_type{core::BuiltinType::void_type};
        std::vector<TypeSyntax> return_alternatives;
        std::vector<TypeSyntax> constructor_failures;
        ExpressionDiscardability return_discardability = ExpressionDiscardability::requires_explicit_discard;
        std::vector<FunctionParameter> parameters;
        std::vector<MemberInitializer> member_initializers;
        std::vector<MemberInitializationPlan> member_initialization_plan;
        std::vector<BaseInitializer> base_initializers;
        std::vector<BaseInitializationPlan> base_initialization_plan;
        std::vector<Expr::ID> body;
        FunctionDeclarationState declaration_state = FunctionDeclarationState::declaration;
        bool c_linkage = false;
        bool is_variadic = false;
        bool has_object_parameter = false;
        bool object_is_mutable = false;
        FunctionForm form = OrdinaryFunctionForm{};
        bool is_implicit = false;
        std::string operator_link_name;
        std::string constraint_link_suffix;

        bool is_definition() const noexcept { return declaration_state == FunctionDeclarationState::definition; }
        bool is_deleted() const noexcept { return declaration_state == FunctionDeclarationState::deleted; }
        bool is_declaration() const noexcept { return !is_definition(); }
        bool is_constructor() const noexcept { return std::holds_alternative<ConstructorFunctionForm>(form); }
        bool is_destructor() const noexcept { return std::holds_alternative<DestructorFunctionForm>(form); }
        bool is_token_operator() const noexcept { return std::holds_alternative<TokenOperatorFunctionForm>(form); }
        bool is_call_operator() const noexcept { return std::holds_alternative<CallOperatorFunctionForm>(form); }
        bool is_conversion_operator() const noexcept { return std::holds_alternative<ConversionOperatorFunctionForm>(form); }
        bool is_operator() const noexcept { return is_token_operator() || is_call_operator() || is_conversion_operator(); }

        std::optional<frontend::Token::Kind> operator_token() const noexcept {
            if (const auto* token_operator = std::get_if<TokenOperatorFunctionForm>(&form)) {
                return token_operator->token;
            }
            return std::nullopt;
        }

        static void append_mangled_type(std::string& result, const TypeSyntax& type,
                                        const std::vector<TemplateParameterDecl>* template_parameters = nullptr) {
            if (type.template_parameter && template_parameters != nullptr) {
                const auto parameter = std::find_if(template_parameters->begin(), template_parameters->end(),
                                                    [&](const TemplateParameterDecl& candidate) { return candidate.id == *type.template_parameter; });
                if (parameter == template_parameters->end()) {
                    result += "_invalid_template_parameter";
                } else {
                    result += "_tp" + std::to_string(static_cast<usize>(std::distance(template_parameters->begin(), parameter)));
                }
            } else {
                result += "_t" + std::to_string(type.name.size()) + "_" + type.name;
            }
            result += "_p" + std::to_string(type.pointer_depth);
            if (type.reference_kind == ReferenceKind::ordinary) {
                result += "_ref";
            } else if (type.reference_kind == ReferenceKind::temporary) {
                result += "_tmpref";
            }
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
                    append_mangled_type(result, argument, template_parameters);
                }
            }
        }

        std::string link_name(const StringInterner& interner) const {
            if (is_operator()) {
                return operator_link_name;
            }

            const std::string function_name(interner.find(name));
            if (type_associated_owner) {
                std::string result = "__cinnabar_type_fn_" + std::to_string(function_name.size()) + "_" + function_name + "_owner_";
                append_mangled_type(result, *type_associated_owner,
                                    template_parameters.empty() ? nullptr : &template_parameters);
                result += "_arity_" + std::to_string(parameters.size());
                result += is_variadic ? "_variadic" : "_fixed";
                for (const FunctionParameter& parameter : parameters) {
                    append_mangled_type(result, parameter.type, template_parameters.empty() ? nullptr : &template_parameters);
                }
                return result;
            }
            if (!owner_class) {
                std::string result =
                    "__cinnabar_fn_" + std::to_string(function_name.size()) + "_" + function_name + "_arity_" + std::to_string(parameters.size());
                result += is_variadic ? "_variadic" : "_fixed";
                for (const FunctionParameter& parameter : parameters) {
                    append_mangled_type(result, parameter.type, template_parameters.empty() ? nullptr : &template_parameters);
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

        static constexpr auto grammar = grammar::declaration(grammar::sequence(grammar::optional(grammar::template_head()),
                                                                               grammar::optional(grammar::token<frontend::Token::Kind::kw_export>()),
                                                                               grammar::token<frontend::Token::Kind::kw_fn>()));

        static std::optional<usize> operator_prefix_endpoint(detail::Parser& parser);
        static std::optional<usize> match_declaration_prefix(detail::Parser& parser);
        static bool matches_operator_prefix(detail::Parser& parser);
        static bool matches_special_prefix(detail::Parser& parser);

        template <typename AST>
        static core::Result<Expr::ID> parse_destructor(detail::Parser& parser, AST& ast, Name owner_class);

        template <typename AST>
        static core::Result<Expr::ID> parse_operator(detail::Parser& parser, AST& ast, std::optional<Name> owner_class = std::nullopt);

        template <typename AST>
        static core::Result<Expr::ID> parse(detail::Parser& parser, AST& ast, std::optional<Name> owner_class = std::nullopt,
                                            bool is_implicit = false);
    };

} // namespace intermediate
