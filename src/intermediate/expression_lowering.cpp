#include "intermediate/expression_lowering.hpp"
#include "intermediate/ast_lowerer.hpp"

#include "frontend/ast/expr/call.hpp"
#include "frontend/ast/expr/boolean.hpp"
#include "frontend/ast/expr/nullptr.hpp"
#include "frontend/ast/expr/binary.hpp"
#include "frontend/ast/expr/conversion.hpp"
#include "frontend/ast/expr/integer.hpp"
#include "frontend/ast/expr/reference.hpp"
#include "frontend/ast/expr/string.hpp"
#include "frontend/ast/expr/size.hpp"
#include "frontend/ast/expr/unary.hpp"
#include "frontend/ast/expr/result_dispatch.hpp"

#include <string>
#include <string_view>
#include <utility>

namespace intermediate {

core::Result<Value::ID> ast_lowerer::lower_expression(FunctionBuild& build, frontend::ast::Expression::ID expression,
                                                       Type expected) {
    const auto& interner = sources.identifier_table();
    const auto integer_kind = context.expressions.kind<frontend::ast::expr::Integer>();
    const auto boolean_kind = context.expressions.kind<frontend::ast::expr::Boolean>();
    const auto nullptr_kind = context.expressions.kind<frontend::ast::expr::Nullptr>();
    const auto string_kind = context.expressions.kind<frontend::ast::expr::String>();
    const auto reference_kind = context.expressions.kind<frontend::ast::expr::Reference>();
    const auto member_kind = context.expressions.kind<frontend::ast::expr::MemberAccess>();
    const auto subscript_kind = context.expressions.kind<frontend::ast::expr::Subscript>();
    const auto call_kind = context.expressions.kind<frontend::ast::expr::Call>();
    const auto new_kind = context.expressions.kind<frontend::ast::expr::New>();
    const auto binary_kind = context.expressions.kind<frontend::ast::expr::Binary>();
    const auto conversion_kind = context.expressions.kind<frontend::ast::expr::Conversion>();
    const auto size_of_kind = context.expressions.kind<frontend::ast::expr::SizeOf>();
    const auto align_of_kind = context.expressions.kind<frontend::ast::expr::AlignOf>();
    const auto unary_kind = context.expressions.kind<frontend::ast::expr::Unary>();
    const auto result_dispatch_kind = context.expressions.kind<frontend::ast::expr::ResultDispatch>();
    if (expression.kind == result_dispatch_kind) {
        return lower_result_dispatch(build, context.expressions.get<frontend::ast::expr::ResultDispatch>(expression),
                                     expression.span);
    }
    if (expression.kind == size_of_kind || expression.kind == align_of_kind) {
        const frontend::ast::Type::ID operand_syntax = expression.kind == size_of_kind
            ? context.expressions.get<frontend::ast::expr::SizeOf>(expression).type
            : context.expressions.get<frontend::ast::expr::AlignOf>(expression).type;
        const TypeSubstitution substitution{build.template_arguments, build.template_parameters};
        auto operand_type = resolve_type(operand_syntax, substitution, expression.span);
        if (!operand_type) {
            return std::unexpected(operand_type.error());
        }

        auto measured = expression.kind == size_of_kind
            ? size_of_type(*operand_type, expression.span)
            : alignment_of_type(*operand_type, expression.span);
        if (!measured) {
            return std::unexpected(measured.error());
        }

        const Type result_type = builtin_type(frontend::Token::Kind::kw_usize);
        if (result_type == Type{} || (expected != Type{} && expected != result_type)) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                               "type query result requires usize"});
        }

        const Value::ID result = make_value(build, result_type, expression.span);
        Function::Instruction instruction{};
        instruction.kind = Function::Instruction::Kind::Integer;
        instruction.result = result;
        instruction.type = result_type;
        instruction.span = expression.span;
        instruction.integer = std::to_string(*measured);
        append_instruction(build, std::move(instruction));
        return result;
    }

    if (expression.kind == unary_kind) {
        const auto& unary = context.expressions.get<frontend::ast::expr::Unary>(expression);
        auto operand = lower_expression(build, unary.operand);
        if (!operand) {
            return std::unexpected(operand.error());
        }

        const Type operand_type = build.value_types.at(*operand);
        if (unary.operation == frontend::Token::Kind::punc_plusplus ||
            unary.operation == frontend::Token::Kind::punc_minusminus) {
            if (unary.operand.kind != reference_kind) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                                   "increment and decrement require a local variable"});
            }

            const auto& reference = context.expressions.get<frontend::ast::expr::Reference>(unary.operand);
            Value::ID address{};
            for (auto scope = build.scopes.rbegin(); scope != build.scopes.rend() && !address; ++scope) {
                for (auto binding = scope->rbegin(); binding != scope->rend(); ++binding) {
                    if (binding->name == reference.name) {
                        address = binding->address;
                        break;
                    }
                }
            }
            if (!address) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                                   "increment and decrement require a mutable local variable"});
            }

            const Value::ID one = make_value(build, operand_type, expression.span);
            Function::Instruction literal{};
            literal.kind = Function::Instruction::Kind::Integer;
            literal.result = one;
            literal.type = operand_type;
            literal.span = expression.span;
            literal.integer = "1";
            append_instruction(build, std::move(literal));

            const Value::ID result = make_value(build, operand_type, expression.span);
            Function::Instruction update{};
            update.kind = Function::Instruction::Kind::Binary;
            update.result = result;
            update.type = operand_type;
            update.span = expression.span;
            update.operation = unary.operation == frontend::Token::Kind::punc_plusplus
                ? frontend::Token::Kind::punc_plus : frontend::Token::Kind::punc_minus;
            update.operand_type = operand_type;
            update.arguments = {*operand, one};
            append_instruction(build, std::move(update));

            Function::Instruction store{};
            store.kind = Function::Instruction::Kind::Store;
            store.type = operand_type;
            store.span = expression.span;
            store.arguments = {address, result};
            append_instruction(build, std::move(store));
            return result;
        }

        if (unary.operation == frontend::Token::Kind::punc_dollar) {
            if (unary.operand.kind == reference_kind) {
                const auto& reference = context.expressions.get<frontend::ast::expr::Reference>(unary.operand);
                for (auto scope = build.scopes.rbegin(); scope != build.scopes.rend(); ++scope) {
                    bool found = false;
                    for (auto binding = scope->rbegin(); binding != scope->rend(); ++binding) {
                        if (binding->name == reference.name) {
                            binding->relocated = true;
                            found = true;
                            break;
                        }
                    }
                    if (found) {
                        break;
                    }
                }
            }
            return *operand;
        }

        if (unary.operation == frontend::Token::Kind::punc_plus) {
            return *operand;
        }

        if (unary.operation == frontend::Token::Kind::punc_star) {
            if (operand_type.pointer_depth == 0) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                                   "indirection requires a pointer operand"});
            }

            Type result_type = operand_type;
            --result_type.pointer_depth;
            const Value::ID result = make_value(build, result_type, expression.span);
            Function::Instruction instruction{};
            instruction.kind = Function::Instruction::Kind::Load;
            instruction.result = result;
            instruction.type = result_type;
            instruction.span = expression.span;
            instruction.arguments = {*operand};
            append_instruction(build, std::move(instruction));
            return result;
        }

        if (unary.operation == frontend::Token::Kind::punc_minus) {
            const Value::ID zero = make_value(build, operand_type, expression.span);
            Function::Instruction literal{};
            literal.kind = Function::Instruction::Kind::Integer;
            literal.result = zero;
            literal.type = operand_type;
            literal.span = expression.span;
            literal.integer = "0";
            append_instruction(build, std::move(literal));

            const Value::ID result = make_value(build, operand_type, expression.span);
            Function::Instruction instruction{};
            instruction.kind = Function::Instruction::Kind::Binary;
            instruction.result = result;
            instruction.type = operand_type;
            instruction.span = expression.span;
            instruction.operation = frontend::Token::Kind::punc_minus;
            instruction.operand_type = operand_type;
            instruction.arguments = {zero, *operand};
            append_instruction(build, std::move(instruction));
            return result;
        }

        return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, expression.span,
                                           "this unary operator is not lowerable yet"});
    }

    if (expression.kind == new_kind) {
        return lower_placement_construction(build, context.expressions.get<frontend::ast::expr::New>(expression),
                                            expression.span);
    }

    if (expression.kind == integer_kind) {
        const auto& integer = context.expressions.get<frontend::ast::expr::Integer>(expression);
        const Type type = expected == Type{} ? builtin_type(frontend::Token::Kind::kw_i32) : expected;
        if (builtin_kind(type) == frontend::Token::Kind::none || is_void_type(type) || type.pointer_depth != 0) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "integer value cannot be used as void"});
        }

        const Value::ID result = make_value(build, type, expression.span);
        Function::Instruction instruction{};
        instruction.kind = Function::Instruction::Kind::Integer;
        instruction.result = result;
        instruction.type = type;
        instruction.span = expression.span;
        instruction.integer = std::string{interner.find(integer.digits)};
        append_instruction(build, std::move(instruction));
        return result;
    }
    if (expression.kind == boolean_kind) {
        const auto& literal = context.expressions.get<frontend::ast::expr::Boolean>(expression);
        const Type type = builtin_type(frontend::Token::Kind::kw_bool);
        if (expected != Type{} && expected != type) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                               "boolean literal has the wrong type"});
        }

        const Value::ID result = make_value(build, type, expression.span);
        Function::Instruction instruction{};
        instruction.kind = Function::Instruction::Kind::Boolean;
        instruction.result = result;
        instruction.type = type;
        instruction.span = expression.span;
        instruction.boolean = literal.value;
        append_instruction(build, std::move(instruction));
        return result;
    }
    if (expression.kind == nullptr_kind) {
        if (expected.pointer_depth == 0) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                               "nullptr requires a pointer context"});
        }

        const Value::ID result = make_value(build, expected, expression.span);
        Function::Instruction instruction{};
        instruction.kind = Function::Instruction::Kind::NullPointer;
        instruction.result = result;
        instruction.type = expected;
        instruction.span = expression.span;
        append_instruction(build, std::move(instruction));
        return result;
    }
    if (expression.kind == string_kind) {
        const auto& string = context.expressions.get<frontend::ast::expr::String>(expression);
        const Value::ID result = make_value(build, builtin_type(frontend::Token::Kind::kw_char, 1), expression.span);
        Function::Instruction instruction{};
        instruction.kind = Function::Instruction::Kind::String;
        instruction.result = result;
        instruction.type = builtin_type(frontend::Token::Kind::kw_char, 1);
        instruction.span = expression.span;
        instruction.string_literal = std::string{interner.find(string.value)};
        append_instruction(build, std::move(instruction));
        return result;
    }
    if (expression.kind == member_kind || expression.kind == subscript_kind) {
        auto lvalue = lower_lvalue(build, expression);
        if (!lvalue) {
            return std::unexpected(lvalue.error());
        }

        const Value::ID result = make_value(build, lvalue->type, expression.span);
        Function::Instruction load{};
        load.kind = Function::Instruction::Kind::Load;
        load.result = result;
        load.type = lvalue->type;
        load.span = expression.span;
        load.arguments.push_back(lvalue->address);
        append_instruction(build, std::move(load));
        return result;
    }
    if (expression.kind == reference_kind) {
        const auto& reference = context.expressions.get<frontend::ast::expr::Reference>(expression);
        for (auto scope = build.scopes.rbegin(); scope != build.scopes.rend(); ++scope) {
            for (auto binding = scope->rbegin(); binding != scope->rend(); ++binding) {
                if (binding->name == reference.name) {
                    if (!binding->address) {
                        return binding->value;
                    }

                    const Value::ID result = make_value(build, binding->type, expression.span);
                    Function::Instruction load{};
                    load.kind = Function::Instruction::Kind::Load;
                    load.result = result;
                    load.type = binding->type;
                    load.span = expression.span;
                    load.arguments.push_back(binding->address);
                    append_instruction(build, std::move(load));
                    return result;
                }
            }
        }

        const std::string_view qualified_name{interner.find(reference.name)};
        const usize separator = qualified_name.rfind("::");
        if (separator != std::string_view::npos) {
            const std::string_view class_name = qualified_name.substr(0, separator);
            const std::string_view constant_name = qualified_name.substr(separator + 2);
            for (const ClassDefinition& definition : program.classes) {
                if (interner.find(definition.name) != class_name) {
                    continue;
                }
                if (definition.declaration.index &&
                    !declaration_is_visible(definition.declaration, expression.span.file, expression.span.offset)) {
                    continue;
                }

                for (const ClassDefinition::Constant& constant : definition.constants) {
                    if (interner.find(constant.name) != constant_name) {
                        continue;
                    }
                    if (expected != Type{} && expected != constant.type) {
                        return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                                           "static constant has the wrong type"});
                    }

                    const Value::ID result = make_value(build, constant.type, expression.span);
                    Function::Instruction instruction{};
                    instruction.kind = Function::Instruction::Kind::Integer;
                    instruction.result = result;
                    instruction.type = constant.type;
                    instruction.span = expression.span;
                    instruction.integer = constant.integer;
                    append_instruction(build, std::move(instruction));
                    return result;
                }
            }
        }

        return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                           "unknown local name '" + std::string{interner.find(reference.name)} + "'"});
    }

    if (expression.kind == binary_kind) {
        const auto& binary = context.expressions.get<frontend::ast::expr::Binary>(expression);
        if (binary.operation == frontend::Token::Kind::punc_equal) {
            auto lvalue = lower_lvalue(build, binary.left);
            if (!lvalue) {
                return std::unexpected(lvalue.error());
            }
            auto value = lower_expression(build, binary.right, lvalue->type);
            if (!value) {
                return std::unexpected(value.error());
            }
            if (build.value_types.at(*value) != lvalue->type) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, binary.right.span,
                                                   "assigned value has the wrong type"});
            }

            Function::Instruction store{};
            store.kind = Function::Instruction::Kind::Store;
            store.type = lvalue->type;
            store.span = expression.span;
            store.arguments = {lvalue->address, *value};
            append_instruction(build, std::move(store));
            return *value;
        }

        const bool comparison = binary.operation == frontend::Token::Kind::punc_equalequal ||
                                binary.operation == frontend::Token::Kind::punc_exclamationequal ||
                                binary.operation == frontend::Token::Kind::punc_lchevron ||
                                binary.operation == frontend::Token::Kind::punc_rchevron ||
                                binary.operation == frontend::Token::Kind::punc_lchevron_equal ||
                                binary.operation == frontend::Token::Kind::punc_rchevron_equal;
        auto left = lower_expression(build, binary.left, comparison ? Type{} : expected);
        if (!left) {
            return std::unexpected(left.error());
        }

        const Type left_type = build.value_types.at(*left);
        auto right = lower_expression(build, binary.right, comparison ? left_type : expected);
        if (!right) {
            return std::unexpected(right.error());
        }

        const Type right_type = build.value_types.at(*right);
        if (binary.operation == frontend::Token::Kind::punc_plus &&
            ((left_type.pointer_depth > 0 && is_integer_type(right_type)) ||
             (right_type.pointer_depth > 0 && is_integer_type(left_type)))) {
            const Type pointer_type = left_type.pointer_depth > 0 ? left_type : right_type;
            if (expected != Type{} && pointer_type != expected) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                                   "pointer arithmetic result has the wrong type"});
            }
            Type element_type = pointer_type;
            --element_type.pointer_depth;
            const Value::ID result = make_value(build, pointer_type, expression.span);
            Function::Instruction offset{};
            offset.kind = Function::Instruction::Kind::PointerOffset;
            offset.result = result;
            offset.type = pointer_type;
            offset.operand_type = element_type;
            offset.span = expression.span;
            offset.arguments = left_type.pointer_depth > 0 ? std::vector<Value::ID>{*left, *right}
                                                           : std::vector<Value::ID>{*right, *left};
            append_instruction(build, std::move(offset));
            return result;
        }

        const bool pointer_comparison = comparison && left_type.pointer_depth > 0 && left_type == right_type;
        if (left_type != right_type || builtin_kind(left_type) == frontend::Token::Kind::none ||
            (builtin_kind(left_type) == frontend::Token::Kind::kw_void && !pointer_comparison)) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                               "binary operator operands must have the same scalar type"});
        }

        const bool any_comparison = comparison ||
                                binary.operation == frontend::Token::Kind::punc_lchevron ||
                                binary.operation == frontend::Token::Kind::punc_rchevron ||
                                binary.operation == frontend::Token::Kind::punc_lchevron_equal ||
                                binary.operation == frontend::Token::Kind::punc_rchevron_equal;
        const bool logical = binary.operation == frontend::Token::Kind::punc_ampersandampersand ||
                             binary.operation == frontend::Token::Kind::punc_pipepipe;
        const bool arithmetic = binary.operation == frontend::Token::Kind::punc_plus ||
                                binary.operation == frontend::Token::Kind::punc_minus ||
                                binary.operation == frontend::Token::Kind::punc_star ||
                                binary.operation == frontend::Token::Kind::punc_slash ||
                                binary.operation == frontend::Token::Kind::punc_percent ||
                                binary.operation == frontend::Token::Kind::punc_ampersand ||
                                binary.operation == frontend::Token::Kind::punc_pipe ||
                                binary.operation == frontend::Token::Kind::punc_caret ||
                                binary.operation == frontend::Token::Kind::punc_lchevron_lchevron ||
                                binary.operation == frontend::Token::Kind::punc_rchevron_rchevron;
        if (!any_comparison && !logical && !arithmetic) {
            return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, expression.span,
                                               "this binary operator has no IR operation yet"});
        }

        if (any_comparison || logical) {
            if (logical && builtin_kind(left_type) != frontend::Token::Kind::kw_bool) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                                   "logical operators require boolean operands"});
            }
        } else if (builtin_kind(left_type) == frontend::Token::Kind::kw_bool) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                               "arithmetic operators do not accept boolean operands"});
        }

        const Type result_type = any_comparison || logical
            ? builtin_type(frontend::Token::Kind::kw_bool)
            : left_type;
        const Value::ID result = make_value(build, result_type, expression.span);
        Function::Instruction instruction{};
        instruction.kind = Function::Instruction::Kind::Binary;
        instruction.result = result;
        instruction.type = result_type;
        instruction.span = expression.span;
        instruction.operation = binary.operation;
        instruction.operand_type = left_type;
        instruction.arguments = {*left, *right};
        append_instruction(build, std::move(instruction));
        return result;
    }

    if (expression.kind == conversion_kind) {
        const auto& conversion = context.expressions.get<frontend::ast::expr::Conversion>(expression);
        auto operand = lower_expression(build, conversion.operand);
        if (!operand) {
            return std::unexpected(operand.error());
        }

        const Type source_type = build.value_types.at(*operand);
        auto explicit_target = resolve_type(conversion.target,
            TypeSubstitution{build.template_arguments, build.template_parameters, build.owner_class}, expression.span);
        if (!explicit_target) {
            return std::unexpected(explicit_target.error());
        }
        const Type target_type = conversion.kind == frontend::ast::expr::ConversionKind::Explicit
            ? *explicit_target : (expected == Type{} ? source_type : expected);
        if (builtin_kind(source_type) == frontend::Token::Kind::none || builtin_kind(target_type) == frontend::Token::Kind::none) {
            return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, expression.span,
                                               "class conversions are not represented in the current IR"});
        }

        if (conversion.kind == frontend::ast::expr::ConversionKind::Identity) {
            if (source_type != target_type) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                                   "identity conversion changes the value type"});
            }

            return *operand;
        }

        const Value::ID result = make_value(build, target_type, expression.span);
        Function::Instruction instruction{};
        instruction.kind = Function::Instruction::Kind::Conversion;
        instruction.result = result;
        instruction.type = target_type;
        instruction.span = expression.span;
        instruction.conversion = conversion.kind == frontend::ast::expr::ConversionKind::Explicit
            ? Function::Instruction::ConversionKind::Explicit : Function::Instruction::ConversionKind::NumericPromotion;
        instruction.operand_type = source_type;
        instruction.arguments.push_back(*operand);
        append_instruction(build, std::move(instruction));
        return result;
    }

    if (expression.kind == call_kind) {
        const auto& call = context.expressions.get<frontend::ast::expr::Call>(expression);
        if (call.receiver.kind && call.receiver.index) {
            return lower_member_call(build, call, expression.span);
        }

        if (call.arguments.empty()) {
            for (usize index = 0; index < build.template_parameters.size(); ++index) {
                const auto& parameter = build.template_parameters[index];
                if (parameter.kind != frontend::ast::TemplateParameterList::Parameter::Kind::Type ||
                    parameter.name != call.source_name) {
                    continue;
                }
                if (index >= build.template_arguments.size() ||
                    build.template_arguments[index].kind != TemplateArgument::Kind::Type) {
                    return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                                       "type parameter has no concrete type argument"});
                }
                auto type = materialize_type(build.template_arguments[index].type, expression.span);
                if (!type) {
                    return std::unexpected(type.error());
                }
                return lower_value_initialization(build, *type, expression.span);
            }
        }

        const auto& class_declarations = context.declarations.pool<frontend::ast::decl::Class>();
        const auto class_kind = context.declarations.kind<frontend::ast::decl::Class>();
        bool names_visible_class = false;
        for (usize index = 0; index < class_declarations.size(); ++index) {
            const auto& declaration = class_declarations[index];
            if (declaration.name != call.source_name) {
                continue;
            }

            const frontend::ast::Declaration::ID declaration_id{
                class_kind, frontend::ast::Declaration::Index{static_cast<u32>(index + 1)}, declaration.span};
            if (declaration_is_visible(declaration_id, expression.span.file, expression.span.offset)) {
                names_visible_class = true;
                break;
            }
        }
        if (names_visible_class) {
            return lower_class_constructor_call(build, call, expression.span);
        }

        std::vector<Value::ID> arguments(call.arguments.size());
        std::vector<Type> argument_types;
        argument_types.reserve(call.arguments.size());
        for (usize index = 0; index < call.arguments.size(); ++index) {
            const frontend::ast::Expression::ID argument = call.arguments[index];
            if (argument.kind == integer_kind) {
                argument_types.push_back(Type{});
                continue;
            }

            auto value = lower_expression(build, argument);
            if (!value) {
                return std::unexpected(value.error());
            }

            if (!build.value_types.contains(*value)) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, argument.span, "cannot determine argument type"});
            }

            arguments[index] = *value;
            argument_types.push_back(build.value_types.at(*value));
        }
        auto candidates = visible_candidates(expression, call, argument_types);
        if (!candidates) {
            return std::unexpected(candidates.error());
        }

        const CandidateMatch& selected = candidates->front();
        const auto& selected_function = function(selected.declaration);
        const auto& selected_parameters = context.parameter_lists.at(selected_function.parameters.index());
        const auto& selected_template_parameters = context.template_parameter_lists.at(selected_function.template_parameters.index()).parameters;
        const TypeSubstitution substitution{selected.arguments, selected_template_parameters};
        for (usize index = 0; index < call.arguments.size(); ++index) {
            auto parameter_type = resolve_type(selected_parameters.types[index], substitution, expression.span);
            if (!parameter_type) {
                return std::unexpected(parameter_type.error());
            }

            if (!arguments[index]) {
                auto value = lower_expression(build, call.arguments[index], *parameter_type);
                if (!value) {
                    return std::unexpected(value.error());
                }
                arguments[index] = *value;
            } else if (build.value_types.at(arguments[index]) != *parameter_type) {
                const Type source_type = build.value_types.at(arguments[index]);
                if (!converts_to_void_pointer(source_type, *parameter_type)) {
                    return std::unexpected(core::Error{core::ErrorCode::SemanticError, call.arguments[index].span,
                                                       "argument cannot be converted to the parameter type"});
                }
                const Value::ID converted = make_value(build, *parameter_type, call.arguments[index].span);
                Function::Instruction conversion{};
                conversion.kind = Function::Instruction::Kind::Conversion;
                conversion.conversion = Function::Instruction::ConversionKind::NumericPromotion;
                conversion.result = converted;
                conversion.type = *parameter_type;
                conversion.operand_type = source_type;
                conversion.span = call.arguments[index].span;
                conversion.arguments.push_back(arguments[index]);
                append_instruction(build, std::move(conversion));
                arguments[index] = converted;
            }
        }

        InstanceKey key{};
        key.declaration = {context.declarations.kind<frontend::ast::decl::Function>(),
                           frontend::ast::Declaration::Index{static_cast<u32>(selected.declaration.index() + 1)}};
        key.template_arguments = selected.arguments;
        key.definition_lookup = {selected_function.span.file, selected_function.span.offset};
        const auto [request, inserted] = instantiator.request(std::move(key));
        static_cast<void>(inserted);
        const Function::ID callee = ensure_function_slot(request);
        auto return_type = resolve_function_result(selected_function, substitution, expression.span);
        if (!return_type) {
            return std::unexpected(return_type.error());
        }

        const Value::ID result = is_void_type(*return_type)
            ? Value::ID{} : make_value(build, *return_type, expression.span);
        Function::Instruction instruction{};
        instruction.kind = Function::Instruction::Kind::Call;
        instruction.result = result;
        instruction.type = *return_type;
        instruction.span = expression.span;
        instruction.callee = callee;
        instruction.arguments = std::move(arguments);
        append_instruction(build, std::move(instruction));

        if (!result && expected != Type{}) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                               "void function call cannot be used as a value"});
        }

        return result;
    }
    return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, expression.span, "expression kind is not lowerable yet"});
}


} // namespace intermediate

