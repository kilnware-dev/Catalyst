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

core::Result<Value::ID> ast_lowerer::qualify_reference(FunctionBuild& build, Value::ID value, Type target, SourceSpan span) {
    if (!value) return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "reference requires a designation"});
    const Type source = build.value_types.at(value);
    if (source.class_type != target.class_type || source.pointer_depth != target.pointer_depth ||
        (target.reference_access == 2 && source.reference_access == 1))
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "reference qualification would grant mutable access or change its type"});
    if (source == target) return value;
    const auto result = make_value(build, target, span);
    Function::Instruction conversion{};
    conversion.kind = Function::Instruction::Kind::Conversion;
    conversion.conversion = Function::Instruction::ConversionKind::Identity;
    conversion.type = target;
    conversion.operand_type = source;
    conversion.result = result;
    conversion.span = span;
    conversion.arguments = {value};
    append_instruction(build, std::move(conversion));
    return result;
}

core::Result<Value::ID> ast_lowerer::bind_reference(FunctionBuild& build, frontend::ast::Expression::ID expression, Type target) {
    if (expression.kind == context.expressions.kind<frontend::ast::expr::New>()) {
        auto value = lower_expression(build, expression);
        if (!value) return value;
        return qualify_reference(build, *value, target, expression.span);
    }
    auto location = lower_lvalue(build, expression);
    if (!location) return std::unexpected(location.error());
    if (target.reference_access == 2 && location->readonly)
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "cannot bind mutable reference to immutable designation"});
    Type wanted = target;
    wanted.reference_access = 0;
    --wanted.pointer_depth;
    if (location->type != wanted)
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "reference initializer has the wrong designated type"});
    return qualify_reference(build, location->address, target, expression.span);
}

core::Result<ast_lowerer::CallArgument> ast_lowerer::inspect_argument(FunctionBuild& build, frontend::ast::Expression::ID expression) {
    CallArgument info{expression};
    if (expression.kind == context.expressions.kind<frontend::ast::expr::Unary>()) {
        const auto& unary = context.expressions.get<frontend::ast::expr::Unary>(expression);
        if (unary.operation == frontend::Token::Kind::punc_dollar) {
            info.consuming = true;
            info.expression = unary.operand;
        } else if (unary.operation == frontend::Token::Kind::punc_at) {
            info.marked = true;
            info.expression = unary.operand;
        }
    }
    if (info.expression.kind == context.expressions.kind<frontend::ast::expr::Reference>()) {
        const auto name = context.expressions.get<frontend::ast::expr::Reference>(info.expression).name;
        for (auto scope = build.scopes.rbegin(); scope != build.scopes.rend(); ++scope)
            for (auto binding = scope->rbegin(); binding != scope->rend(); ++binding)
                if (binding->name == name) {
                    if (binding->relocated) return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "use of relocated argument"});
                    info.location = {binding->address, binding->type, binding->readonly};
                    if (info.marked && (!info.location.address || info.location.readonly))
                        return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "mutable argument requires a mutable designation"});
                    return info;
                }
    }
    if (info.marked) return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "mutable argument requires an addressable local"});
    return info;
}

core::Result<std::vector<std::pair<IdentifierTable::Symbol, bool>>> ast_lowerer::deduce_mutabilities(
    const frontend::ast::decl::Function& declaration, std::span<const CallArgument> arguments, bool mutable_receiver) {
    using K = frontend::Token::Kind;
    std::vector<std::pair<IdentifierTable::Symbol, bool>> result;
    if (declaration.receiver_deduced) result.emplace_back(sources.identifier_table().intern("this"), mutable_receiver);
    const auto& params = context.parameter_lists.at(declaration.parameters.index());
    for (usize i = 0; i < params.types.size(); ++i) {
        const auto* syntax = type_syntax(params.types[i]);
        if (syntax && syntax->qualifier == K::kw_auto && syntax->qualifier_source == params.names[i])
            result.emplace_back(params.names[i], arguments[i].marked);
    }
    for (usize i = 0; i < params.types.size(); ++i) {
        const auto* syntax = type_syntax(params.types[i]);
        if (!syntax || syntax->reference_kind != K::punc_ampersand) {
            if (arguments[i].marked) return std::unexpected(core::Error{core::ErrorCode::SemanticError, declaration.span, "unexpected mutable argument marker"});
            continue;
        }
        bool mut = syntax->qualifier == K::kw_mut;
        if (syntax->qualifier == K::kw_auto) {
            const auto it = std::find_if(result.begin(), result.end(), [&](const auto& entry) { return entry.first == syntax->qualifier_source; });
            if (it == result.end()) return std::unexpected(core::Error{core::ErrorCode::SemanticError, declaration.span, "undeduced mutability source"});
            mut = it->second;
        }
        if (!arguments[i].location.address || (mut && (!arguments[i].marked || arguments[i].location.readonly)) ||
            (arguments[i].marked && !mut && syntax->qualifier != K::kw_auto))
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, declaration.span, "reference argument does not satisfy its mutability qualifier"});
    }
    return result;
}

core::Result<Value::ID> ast_lowerer::lower_expression(FunctionBuild& build, frontend::ast::Expression::ID expression, Type expected) {
    const Type boolean_type = builtin_type(frontend::Token::Kind::kw_bool);
    if (expected == boolean_type) {
        const auto null_kind = context.expressions.kind<frontend::ast::expr::Nullptr>();
        auto value = lower_expression_raw(build, expression, expression.kind == null_kind
            ? builtin_type(frontend::Token::Kind::kw_void, 1) : Type{});
        if (!value || !*value) return value;
        const Type source = build.value_types.at(*value);
        if (source == boolean_type) return value;
        if (!source.reference_access && (source.pointer_depth || is_integer_type(source))) {
            Function::Instruction conversion{};
            conversion.kind = Function::Instruction::Kind::Conversion;
            conversion.result = make_value(build, boolean_type, expression.span);
            conversion.type = boolean_type;
            conversion.operand_type = source;
            conversion.span = expression.span;
            conversion.arguments = {*value};
            const auto result = conversion.result;
            append_instruction(build, std::move(conversion));
            return result;
        }
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                           "operand cannot implicitly convert to bool"});
    }
    auto value = lower_expression_raw(build, expression, expected);
    if (!value || !*value || expected == Type{} || expected.reference_access) return value;
    Type designated = build.value_types.at(*value);
    if (!designated.reference_access) return value;
    --designated.pointer_depth;
    designated.reference_access = 0;
    if (designated != expected) return value;
    auto loaded = make_value(build, designated, expression.span);
    Function::Instruction load{};
    load.kind = Function::Instruction::Kind::Load;
    load.type = designated; load.result = loaded;
    load.span = expression.span; load.arguments = {*value};
    append_instruction(build, std::move(load));
    return loaded;
}

core::Result<std::pair<frontend::ast::Declaration::ID, Type>> ast_lowerer::select_function_address(IdentifierTable::Symbol name,
                                                            Type expected, SourceSpan span) {
    const auto& declarations = context.declarations.pool<frontend::ast::decl::Function>();
    const auto kind = context.declarations.kind<frontend::ast::decl::Function>();
    const auto& names = sources.identifier_table();
    IdentifierTable::Symbol qualified{};
    if (names.find(name).find("::") == std::string_view::npos) {
        for (const auto& enclosing : declarations) {
            if (enclosing.span.file != span.file || span.offset < enclosing.span.offset ||
                span.offset >= enclosing.span.offset + enclosing.span.length) continue;
            const auto full = names.find(enclosing.name);
            const auto separator = full.rfind("::");
            if (separator != std::string_view::npos)
                qualified = sources.identifier_table().intern(std::string(full.substr(0, separator + 2)) + std::string(names.find(name)));
            break;
        }
    }
    frontend::ast::Declaration::ID selected{};
    Type selected_type{};
    for (usize index = 0; index < declarations.size(); ++index) {
        const auto& fn = declarations[index];
        const frontend::ast::Declaration::ID id{kind, frontend::ast::Declaration::Index{static_cast<u32>(index + 1)}, fn.span};
        if ((fn.name != name && fn.name != qualified) || fn.owner_class || !fn.failure_types.empty() || fn.return_alternatives.size() > 1 ||
            !context.template_parameter_lists.at(fn.template_parameters.index()).parameters.empty() ||
            !declaration_is_visible(id, span.file, span.offset)) continue;
        auto result = resolve_function_result(fn, {}, fn.span);
        if (!result) return std::unexpected(result.error());
        std::vector<Type> signature{*result};
        for (auto parameter : context.parameter_lists.at(fn.parameters.index()).types) {
            auto type = resolve_type(parameter, {}, fn.span);
            if (!type) return std::unexpected(type.error());
            signature.push_back(*type);
        }
        const Type pointer = intern_function_signature(fn.function_abi, std::move(signature), 1);
        if (expected != Type{} && pointer != expected) continue;
        if (selected.index)
            return std::unexpected(core::Error{core::ErrorCode::AmbiguousSyntax, span, "ambiguous function address"});
        selected = id;
        selected_type = pointer;
    }
    if (!selected.index)
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "no compatible visible function for address"});
    return std::pair{selected, selected_type};
}

core::Result<Value::ID> ast_lowerer::lower_function_address(FunctionBuild& build, IdentifierTable::Symbol name, Type expected, SourceSpan span) {
    auto match = select_function_address(name, expected, span);
    if (!match) return std::unexpected(match.error());
    const auto [selected, selected_type] = *match;
    sources.mark(span, name, core::SemanticKind::function, false, sources.declaration_name(context.declarations.get<frontend::ast::decl::Function>(selected).span, name, core::SemanticKind::function));
    InstanceKey key{};
    key.declaration = {selected.kind, selected.index};
    key.definition_lookup = {selected.span.file, selected.span.offset};
    const auto [request, inserted] = request_instance(std::move(key), span);
    Function::Instruction instruction{};
    instruction.kind = Function::Instruction::Kind::FunctionAddress;
    instruction.callee = ensure_function_slot(request);
    instruction.type = selected_type;
    instruction.result = make_value(build, selected_type, span);
    instruction.span = span;
    const auto value = instruction.result;
    append_instruction(build, std::move(instruction));
    return value;
}

core::Result<Value::ID> ast_lowerer::lower_indirect_call(FunctionBuild& build, Value::ID callee,
    std::span<const frontend::ast::Expression::ID> arguments, SourceSpan span) {
    const auto pointer = build.value_types.at(callee);
    const auto* def = program.find(pointer.class_type);
    if (!def || !def->function_signature || pointer.pointer_depth != 1)
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "called value is not a function pointer"});
    const auto signature = def->signature_types;
    if (signature.size() != arguments.size() + 1)
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "incorrect indirect call argument count"});
    Function::Instruction instruction{};
    instruction.kind = Function::Instruction::Kind::IndirectCall;
    instruction.operand_type = pointer;
    instruction.type = signature.front();
    instruction.span = span;
    instruction.arguments.push_back(callee);
    for (usize i = 0; i < arguments.size(); ++i) {
        auto argument = lower_expression(build, arguments[i], signature[i + 1]);
        if (!argument) return argument;
        if (!*argument || build.value_types.at(*argument) != signature[i + 1])
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "incompatible indirect call argument"});
        instruction.arguments.push_back(*argument);
    }
    if (!is_void_type(instruction.type))
        instruction.result = make_value(build, instruction.type, span);
    auto result = instruction.result;
    append_instruction(build, std::move(instruction));
    return result;
}

core::Result<Value::ID> ast_lowerer::lower_expression_raw(FunctionBuild& build, frontend::ast::Expression::ID expression,
                                                       Type expected) {
    const auto& interner = sources.identifier_table();
    if (expected.reference_access) return bind_reference(build, expression, expected);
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
    if (expression.kind == context.expressions.kind<frontend::ast::expr::CountOf>()) {
        const auto name = context.expressions.get<frontend::ast::expr::CountOf>(expression).pack;
        for (usize i = build.template_parameters.size(); i > 0; --i) {
            const usize index = i - 1;
            if (build.template_parameters[index].name != name) continue;
            if (!build.template_parameters[index].pack || index >= build.template_arguments.size() ||
                build.template_arguments[index].kind != TemplateArgument::Kind::Pack) break;
            const Type type = builtin_type(frontend::Token::Kind::kw_usize);
            if (expected != Type{} && expected != type)
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "pack cardinality requires usize"});
            const auto result = make_value(build, type, expression.span);
            Function::Instruction instruction{};
            instruction.kind = Function::Instruction::Kind::Integer;
            instruction.result = result;
            instruction.type = type;
            instruction.span = expression.span;
            instruction.integer = std::to_string(build.template_arguments[index].elements.size());
            append_instruction(build, std::move(instruction));
            return result;
        }
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "#countof requires a bound template parameter pack"});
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

        if (auto completed = complete_class(*operand_type, expression.span); !completed) return std::unexpected(completed.error());
        if (is_void_type(*operand_type))
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                               "cannot measure void"});

        const Type result_type = builtin_type(frontend::Token::Kind::kw_usize);
        if (result_type == Type{} || (expected != Type{} && expected != result_type)) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                               "type query result requires usize"});
        }

        const Value::ID result = make_value(build, result_type, expression.span);
        Function::Instruction instruction{};
        instruction.kind = expression.kind == size_of_kind
            ? Function::Instruction::Kind::SizeOf : Function::Instruction::Kind::AlignOf;
        instruction.result = result;
        instruction.type = result_type;
        instruction.operand_type = *operand_type;
        instruction.span = expression.span;
        append_instruction(build, std::move(instruction));
        return result;
    }

    if (expression.kind == unary_kind) {
        const auto& unary = context.expressions.get<frontend::ast::expr::Unary>(expression);
        if (unary.operation == frontend::Token::Kind::punc_ampersand) {
            auto location = lower_lvalue(build, unary.operand);
            if (!location && unary.operand.kind == reference_kind)
                return lower_function_address(build, context.expressions.get<frontend::ast::expr::Reference>(unary.operand).name, expected, expression.span);
            if (!location) return std::unexpected(location.error());
            return location->address;
        }
        if (unary.operation == frontend::Token::Kind::punc_dollar) {
            auto source = relocate_location(build, unary.operand);
            if (!source) return std::unexpected(source.error());
            if (source->type.pointer_depth || builtin_kind(source->type) != frontend::Token::Kind::none) {
                auto value = make_value(build, source->type, expression.span);
                Function::Instruction load{};
                load.kind = Function::Instruction::Kind::Load; load.result = value;
                load.type = source->type; load.span = expression.span; load.arguments = {source->address};
                append_instruction(build, std::move(load));
                return value;
            }
            Type pointer = source->type;
            ++pointer.pointer_depth;
            auto destination = make_value(build, pointer, expression.span);
            Function::Instruction allocation{};
            allocation.kind = Function::Instruction::Kind::Allocate;
            allocation.result = destination; allocation.type = pointer;
            allocation.operand_type = source->type; allocation.span = expression.span;
            append_instruction(build, std::move(allocation));
            auto moved = move_object(build, source->type, destination, source->address, expression.span);
            if (!moved) return std::unexpected(moved.error());
            auto value = make_value(build, source->type, expression.span);
            Function::Instruction load{};
            load.kind = Function::Instruction::Kind::Load; load.result = value;
            load.type = source->type; load.span = expression.span; load.arguments = {destination};
            append_instruction(build, std::move(load));
            return value;
        }
        auto operand = lower_expression(build, unary.operand,
            unary.operation == frontend::Token::Kind::punc_exclamation
                ? builtin_type(frontend::Token::Kind::kw_bool) : Type{});
        if (!operand) {
            return std::unexpected(operand.error());
        }

        const Type operand_type = build.value_types.at(*operand);
        if (const auto* def = program.find(operand_type.class_type); def && def->scoped_enum && !operand_type.pointer_depth)
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "unary arithmetic on scoped enum is prohibited"});
        if (operand_type.pointer_depth && (unary.operation == frontend::Token::Kind::punc_plusplus ||
            unary.operation == frontend::Token::Kind::punc_minusminus || unary.operation == frontend::Token::Kind::punc_minus))
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "invalid unary pointer arithmetic"});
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
                        if (binding->readonly) return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "increment through immutable designation"});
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

        if (unary.operation == frontend::Token::Kind::punc_exclamation ||
            unary.operation == frontend::Token::Kind::punc_tilde) {
            const bool logical = unary.operation == frontend::Token::Kind::punc_exclamation;
            if (!logical && !is_integer_type(operand_type))
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                                   "bitwise complement requires an integer"});
            Function::Instruction literal{};
            literal.kind = logical ? Function::Instruction::Kind::Boolean : Function::Instruction::Kind::Integer;
            literal.result = make_value(build, operand_type, expression.span);
            literal.type = operand_type;
            literal.span = expression.span;
            literal.boolean = true;
            literal.integer = "-1";
            const auto mask = literal.result;
            append_instruction(build, std::move(literal));
            Function::Instruction operation{};
            operation.kind = Function::Instruction::Kind::Binary;
            operation.result = make_value(build, operand_type, expression.span);
            operation.type = operand_type;
            operation.operand_type = operand_type;
            operation.operation = frontend::Token::Kind::punc_caret;
            operation.span = expression.span;
            operation.arguments = {*operand, mask};
            const auto result = operation.result;
            append_instruction(build, std::move(operation));
            return result;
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
            if (auto completed = complete_class(result_type, expression.span); !completed) return std::unexpected(completed.error());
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
        if (const auto* def = program.find(type.class_type); def && def->scoped_enum)
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "integer cannot implicitly convert to scoped enum"});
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
        const auto spelling = interner.find(string.value);
        const auto type = builtin_type(spelling.starts_with("L\"") ? frontend::Token::Kind::kw_wchar : frontend::Token::Kind::kw_char, 1);
        const Value::ID result = make_value(build, type, expression.span);
        Function::Instruction instruction{};
        instruction.kind = Function::Instruction::Kind::String;
        instruction.result = result;
        instruction.type = type;
        instruction.span = expression.span;
        instruction.string_literal = std::string{interner.find(string.value)};
        append_instruction(build, std::move(instruction));
        return result;
    }
    if (expression.kind == subscript_kind) {
        auto overloaded = lower_class_subscript(build, expression);
        if (!overloaded) return std::unexpected(overloaded.error());
        if (overloaded->has_value()) {
            const auto value = **overloaded;
            if (!value || build.raised_outcomes.contains(value)) return value;
            Type type = build.value_types.at(value);
            if (!type.reference_access) return value;
            type.reference_access = 0;
            --type.pointer_depth;
            const auto loaded = make_value(build, type, expression.span);
            Function::Instruction load{};
            load.kind = Function::Instruction::Kind::Load; load.result = loaded;
            load.type = type; load.arguments = {value}; load.span = expression.span;
            append_instruction(build, std::move(load));
            return loaded;
        }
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
                    sources.mark(expression.span, reference.name, binding->parameter ? core::SemanticKind::parameter : core::SemanticKind::variable, false, binding->declaration, type_definition(binding->type));
                    if (binding->relocated)
                        return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "use of relocated binding"});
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

        if (const auto* def = program.find(expected.class_type); def && def->function_signature && expected.pointer_depth == 1)
            return lower_function_address(build, reference.name, expected, expression.span);

        const std::string_view qualified_name{interner.find(reference.name)};
        const usize separator = qualified_name.rfind("::");
        if (separator != std::string_view::npos) {
            const std::string_view class_name = qualified_name.substr(0, separator);
            const std::string_view constant_name = qualified_name.substr(separator + 2);
            // An enum may first be used through a qualified enumerator, before
            // any declaration has required its underlying nominal type.
            const auto& declarations = context.declarations.pool<frontend::ast::decl::Class>();
            for (usize index = 0; index < declarations.size(); ++index) {
                const auto& decl = declarations[index];
                if (decl.enum_base == frontend::Token::Kind::none || interner.find(decl.name) != class_name) continue;
                frontend::ast::Declaration::ID id{context.declarations.kind<frontend::ast::decl::Class>(),
                    frontend::ast::Declaration::Index{static_cast<u32>(index + 1)}, decl.span};
                if (!declaration_is_visible(id, expression.span.file, expression.span.offset)) continue;
                InstanceKey key{};
                key.declaration = {id.kind, id.index};
                key.definition_lookup = {decl.span.file, decl.span.offset};
                auto [request, inserted] = request_instance(std::move(key), expression.span);
                ensure_class_slot(request);
            }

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
                    sources.mark(expression.span, constant.name, core::SemanticKind::enum_member, false,
                        sources.declaration_name(definition.span, constant.name, core::SemanticKind::enum_member),
                        type_definition(constant.type));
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
        if (binary.operation == frontend::Token::Kind::punc_ampersandampersand ||
            binary.operation == frontend::Token::Kind::punc_pipepipe) {
            const Type type = builtin_type(frontend::Token::Kind::kw_bool);
            auto left = lower_expression(build, binary.left, type);
            if (!left) return left;
            Type address_type = type;
            ++address_type.pointer_depth;
            const auto address = make_value(build, address_type, expression.span);
            Function::Instruction allocation{};
            allocation.kind = Function::Instruction::Kind::Allocate;
            allocation.result = address;
            allocation.type = address_type;
            allocation.operand_type = type;
            allocation.span = expression.span;
            append_instruction(build, std::move(allocation));
            const auto store = [&](Value::ID value) {
                Function::Instruction instruction{};
                instruction.kind = Function::Instruction::Kind::Store;
                instruction.type = type;
                instruction.span = expression.span;
                instruction.arguments = {address, value};
                append_instruction(build, std::move(instruction));
            };
            store(*left);
            const auto origin = build.current_block;
            const auto rhs = add_block(build);
            const auto merge = add_block(build);
            const bool conjunction = binary.operation == frontend::Token::Kind::punc_ampersandampersand;
            build.function.blocks.at(origin.index()).terminator = Function::BasicBlock::Terminator {
                .kind = Function::BasicBlock::Terminator::Kind::ConditionalBranch,
                .condition = *left,
                .target = conjunction ? rhs : merge,
                .alternate_target = conjunction ? merge : rhs,
                .span = expression.span
            };
            build.current_block = rhs;
            auto right = lower_expression(build, binary.right, type);
            if (!right) return right;
            store(*right);
            build.function.blocks.at(build.current_block.index()).terminator = Function::BasicBlock::Terminator {
                .kind = Function::BasicBlock::Terminator::Kind::Branch,
                .target = merge,
                .span = expression.span
            };
            build.current_block = merge;
            Function::Instruction load{};
            load.kind = Function::Instruction::Kind::Load;
            load.result = make_value(build, type, expression.span);
            load.type = type;
            load.span = expression.span;
            load.arguments = {address};
            const auto result = load.result;
            append_instruction(build, std::move(load));
            return result;
        }
        auto compound_operation = frontend::Token::Kind::none;
        switch (binary.operation) {
        case frontend::Token::Kind::punc_plusequal: compound_operation = frontend::Token::Kind::punc_plus; break;
        case frontend::Token::Kind::punc_minusequal: compound_operation = frontend::Token::Kind::punc_minus; break;
        case frontend::Token::Kind::punc_starequal: compound_operation = frontend::Token::Kind::punc_star; break;
        case frontend::Token::Kind::punc_slashequal: compound_operation = frontend::Token::Kind::punc_slash; break;
        case frontend::Token::Kind::punc_percentequal: compound_operation = frontend::Token::Kind::punc_percent; break;
        case frontend::Token::Kind::punc_ampersandequal: compound_operation = frontend::Token::Kind::punc_ampersand; break;
        case frontend::Token::Kind::punc_pipeequal: compound_operation = frontend::Token::Kind::punc_pipe; break;
        case frontend::Token::Kind::punc_caretequal: compound_operation = frontend::Token::Kind::punc_caret; break;
        case frontend::Token::Kind::punc_lchevron_lchevron_equal: compound_operation = frontend::Token::Kind::punc_lchevron_lchevron; break;
        case frontend::Token::Kind::punc_rchevron_rchevron_equal: compound_operation = frontend::Token::Kind::punc_rchevron_rchevron; break;
        default: break;
        }
        if (compound_operation != frontend::Token::Kind::none) {
            auto location = lower_lvalue(build, binary.left);
            if (!location) return std::unexpected(location.error());
            if (location->readonly || !is_integer_type(location->type))
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                                   "compound assignment requires a mutable integer designation"});
            auto right = lower_expression(build, binary.right, location->type);
            if (!right) return right;
            if (!*right || build.value_types.at(*right) != location->type)
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                                   "compound assignment operand has the wrong type"});
            Function::Instruction load{};
            load.kind = Function::Instruction::Kind::Load;
            load.type = location->type;
            load.result = make_value(build, location->type, expression.span);
            load.span = expression.span;
            load.arguments = {location->address};
            const auto left = load.result;
            append_instruction(build, std::move(load));
            Function::Instruction operation{};
            operation.kind = Function::Instruction::Kind::Binary;
            operation.type = location->type;
            operation.operand_type = location->type;
            operation.result = make_value(build, location->type, expression.span);
            operation.span = expression.span;
            operation.operation = compound_operation;
            operation.arguments = {left, *right};
            const auto result = operation.result;
            append_instruction(build, std::move(operation));
            Function::Instruction store{};
            store.kind = Function::Instruction::Kind::Store;
            store.type = location->type;
            store.span = expression.span;
            store.arguments = {location->address, result};
            append_instruction(build, std::move(store));
            return result;
        }
        if (binary.operation == frontend::Token::Kind::punc_equal) {
            auto lvalue = lower_lvalue(build, binary.left);
            if (!lvalue) {
                return std::unexpected(lvalue.error());
            }
            if (lvalue->readonly) return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "assignment through immutable designation"});
            if (auto completed = complete_class(lvalue->type, expression.span); !completed) return std::unexpected(completed.error());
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
        Value::ID contextual_right{};
        Type contextual_left = comparison ? Type{} : expected;
        if (comparison && binary.left.kind == nullptr_kind) {
            auto right = lower_expression(build, binary.right);
            if (!right) return right;
            contextual_right = *right;
            contextual_left = build.value_types.at(*right);
        }
        auto left = lower_expression(build, binary.left, contextual_left);
        if (!left) {
            return std::unexpected(left.error());
        }

        const Type left_type = build.value_types.at(*left);
        Type right_expected = comparison ? left_type : expected;
        if (binary.right.kind == integer_kind && !comparison)
            right_expected = left_type.pointer_depth ? builtin_type(frontend::Token::Kind::kw_usize) : left_type;
        auto right = contextual_right ? core::Result<Value::ID>{contextual_right} : lower_expression(build, binary.right, right_expected);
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
            if (const auto* def = program.find(pointer_type.class_type); def && def->function_signature && pointer_type.pointer_depth == 1)
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "function pointer arithmetic is invalid"});
            Type element_type = pointer_type;
            --element_type.pointer_depth;
            if (auto completed = complete_class(element_type, expression.span); !completed) return std::unexpected(completed.error());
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

        if (const auto* def = program.find(left_type.class_type); def && def->scoped_enum && !left_type.pointer_depth && !comparison)
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "arithmetic on scoped enum is prohibited"});
        const bool pointer_comparison = comparison && left_type.pointer_depth > 0 && left_type == right_type;
        if ((left_type.pointer_depth || right_type.pointer_depth) && !pointer_comparison)
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "invalid pointer operation"});
        if (left_type != right_type || (builtin_kind(left_type) == frontend::Token::Kind::none && !pointer_comparison) ||
            (builtin_kind(left_type) == frontend::Token::Kind::kw_void && !pointer_comparison)) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                               "binary operator operands must have the same scalar type"});
        }

        if ((binary.operation == frontend::Token::Kind::punc_ampersand ||
             binary.operation == frontend::Token::Kind::punc_pipe ||
             binary.operation == frontend::Token::Kind::punc_caret ||
             binary.operation == frontend::Token::Kind::punc_lchevron_lchevron ||
             binary.operation == frontend::Token::Kind::punc_rchevron_rchevron) && !is_integer_type(left_type))
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                               "bitwise and shift operators require integer operands"});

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
        const auto* source_def = program.find(source_type.class_type);
        const auto* target_def = program.find(target_type.class_type);
        const bool source_enum = source_def && source_def->scoped_enum && !source_type.pointer_depth;
        const bool target_enum = target_def && target_def->scoped_enum && !target_type.pointer_depth;
        if (source_type != target_type && (source_enum || target_enum) &&
            conversion.kind != frontend::ast::expr::ConversionKind::Explicit)
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "enum conversion requires an explicit cast"});
        if (source_type != target_type &&
            ((source_enum && !is_integer_type(target_type)) || (target_enum && !is_integer_type(source_type))))
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "scoped enum conversion requires an integer type"});
        if (!(source_type.pointer_depth && target_type.pointer_depth) &&
            (builtin_kind(source_type) == frontend::Token::Kind::none || builtin_kind(target_type) == frontend::Token::Kind::none)) {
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
        if (call.callee_expression.index) {
            auto designator = call.callee_expression;
            if (designator.kind == unary_kind) {
                const auto& unary = context.expressions.get<frontend::ast::expr::Unary>(designator);
                if (unary.operation == frontend::Token::Kind::punc_star) {
                    auto operand = lower_expression(build, unary.operand);
                    if (!operand) return operand;
                    const auto type = build.value_types.at(*operand);
                    if (const auto* def = program.find(type.class_type); def && def->function_signature) {
                        if (type.pointer_depth == 1)
                            return lower_indirect_call(build, *operand, call.arguments, expression.span);
                        if (type.pointer_depth == 2) {
                            Type loaded_type{type.class_type, 1};
                            const auto loaded = make_value(build, loaded_type, expression.span);
                            Function::Instruction load{};
                            load.kind = Function::Instruction::Kind::Load;
                            load.type = loaded_type;
                            load.result = loaded;
                            load.span = expression.span;
                            load.arguments = {*operand};
                            append_instruction(build, std::move(load));
                            return lower_indirect_call(build, loaded, call.arguments, expression.span);
                        }
                    }
                    return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "indirect callee must designate a function pointer"});
                }
            }
            auto callee = lower_expression(build, designator);
            if (!callee) return callee;
            return lower_indirect_call(build, *callee, call.arguments, expression.span);
        }
        // Primitive type names are reserved tokens, not function designators.
        // The AST also retains the spelling before lexical namespace qualification.
        if (!call.receiver.index && call.arguments.empty()) {
            const auto name = call.unqualified_name ? call.unqualified_name : call.source_name;
            for (const auto& definition : program.classes) {
                if (!definition.scoped_enum && definition.builtin_type != frontend::Token::Kind::none &&
                    definition.name == name) {
                    return lower_value_initialization(build, Type{definition.id, 0}, expression.span);
                }
            }
        }
        if (!call.receiver.index) {
            bool local = false;
            const auto local_name = call.unqualified_name ? call.unqualified_name : call.source_name;
            for (const auto& scope : build.scopes)
                for (const auto& binding : scope)
                    if (binding.name == local_name) local = true;
            if (local) {
                sources.mark(expression.span, local_name, core::SemanticKind::variable);
                auto reference = context.expressions.emplace<frontend::ast::expr::Reference>(
                    expression.span, frontend::ast::expr::Reference{local_name});
                auto callee = lower_expression(build, reference);
                if (!callee) return callee;
                return lower_indirect_call(build, *callee, call.arguments, expression.span);
            }
        }
        if (call.receiver.kind && call.receiver.index) {
            // A field holding a callable pointer uses the same indirect-call
            // operation as a local pointer, rather than member overload lookup.
            auto member = context.expressions.emplace<frontend::ast::expr::MemberAccess>(expression.span,
                frontend::ast::expr::MemberAccess{call.receiver, call.source_name});
            auto field = lower_lvalue(build, member);
            if (field) {
                if (const auto* def = program.find(field->type.class_type);
                    def && def->function_signature && field->type.pointer_depth == 1) {
                    auto callee = make_value(build, field->type, expression.span);
                    Function::Instruction load{};
                    load.kind = Function::Instruction::Kind::Load;
                    load.type = field->type;
                    load.result = callee;
                    load.span = expression.span;
                    load.arguments = {field->address};
                    append_instruction(build, std::move(load));
                    return lower_indirect_call(build, callee, call.arguments, expression.span);
                }
            }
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
            sources.mark(expression.span, call.source_name, core::SemanticKind::class_name);
            return lower_class_constructor_call(build, call, expression.span);
        }

        std::vector<CallArgument> designations;
        std::vector<Value::ID> arguments(call.arguments.size());
        std::vector<Type> argument_types;
        argument_types.reserve(call.arguments.size());
        for (usize index = 0; index < call.arguments.size(); ++index) {
            auto info = inspect_argument(build, call.arguments[index]);
            if (!info) return std::unexpected(info.error());
            const auto argument = info->expression;
            auto designator = argument;
            if (argument.kind == unary_kind) {
                const auto& unary = context.expressions.get<frontend::ast::expr::Unary>(argument);
                if (unary.operation == frontend::Token::Kind::punc_ampersand) designator = unary.operand;
            }
            if (designator.kind == reference_kind && !info->location.address) {
                const auto name = context.expressions.get<frontend::ast::expr::Reference>(designator).name;
                bool local = false;
                for (const auto& scope : build.scopes)
                    for (const auto& binding : scope) if (binding.name == name) local = true;
                if (!local) {
                    const auto& functions = context.declarations.pool<frontend::ast::decl::Function>();
                    for (usize i = 0; i < functions.size(); ++i) {
                        const auto& fn = functions[i];
                        frontend::ast::Declaration::ID id{context.declarations.kind<frontend::ast::decl::Function>(),
                            frontend::ast::Declaration::Index{static_cast<u32>(i + 1)}, fn.span};
                        if (fn.name == name && declaration_is_visible(id, expression.span.file, expression.span.offset)) {
                            info->function_name = name;
                            break;
                        }
                    }
                }
            }
            designations.push_back(*info);
            if (info->consuming && info->location.address) {
                argument_types.push_back(info->location.type);
                continue;
            }
            if (argument.kind == integer_kind || argument.kind == nullptr_kind || info->function_name) {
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
        auto candidates = visible_candidates(expression, call, argument_types, designations);
        if (!candidates) {
            return std::unexpected(candidates.error());
        }

        const CandidateMatch& selected = candidates->front();
        const auto& selected_function = function(selected.declaration);
        sources.mark(expression.span, call.source_name, core::SemanticKind::function, false,
            sources.declaration_name(selected_function.span, selected_function.name, core::SemanticKind::function));
        const auto& selected_parameters = context.parameter_lists.at(selected_function.parameters.index());
        const auto& selected_template_parameters = context.template_parameter_lists.at(selected_function.template_parameters.index()).parameters;
        const TypeSubstitution substitution{selected.arguments, selected_template_parameters, {}, selected.mutabilities};
        for (usize index = 0; index < call.arguments.size(); ++index) {
            auto parameter_type = [&] {
                LookupGuard guard(instantiation_lookup, selected_template_parameters.empty() ? SourceSpan{} : usage_lookup(expression.span));
                return resolve_type(selected_parameters.types[index], substitution, selected_function.span);
            }();
            if (!parameter_type) {
                return std::unexpected(parameter_type.error());
            }

            if (parameter_type->reference_access) {
                if (parameter_type->reference_access == 3) {
                    auto source = relocate_location(build, designations[index].expression);
                    if (!source) return std::unexpected(source.error());
                    designations[index].location = *source;
                }
                auto value = qualify_reference(build, designations[index].location.address, *parameter_type, call.arguments[index].span);
                if (!value) return value;
                arguments[index] = *value;
            } else if (!arguments[index]) {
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
        key.mutabilities = selected.mutabilities;
        key.definition_lookup = {selected_function.span.file, selected_function.span.offset};
        const auto [request, inserted] = request_instance(std::move(key), expression.span);
        static_cast<void>(inserted);
        const Function::ID callee = ensure_function_slot(request);
        LookupGuard signature_lookup(instantiation_lookup, selected_template_parameters.empty() ? SourceSpan{} : usage_lookup(expression.span));
        auto return_type = resolve_function_result(selected_function, substitution, selected_function.span);
        if (!return_type) {
            return std::unexpected(return_type.error());
        }

        auto transport = resolve_transport(selected_function, *return_type, substitution, selected_function.span);
        if (!transport) return std::unexpected(transport.error());
        const Value::ID result = is_void_type(*transport)
            ? Value::ID{} : make_value(build, *transport, expression.span);
        Function::Instruction instruction{};
        instruction.kind = Function::Instruction::Kind::Call;
        instruction.result = result;
        instruction.type = *transport;
        instruction.span = expression.span;
        instruction.callee = callee;
        if (result && selected_function.discardable) build.discardable_calls.insert(result);
        instruction.arguments = std::move(arguments);
        append_instruction(build, std::move(instruction));

        if (!result && expected != Type{}) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                               "void function call cannot be used as a value"});
        }

        return finish_call(build, result, *transport, *return_type, expression.span);
    }
    return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, expression.span, "expression kind is not lowerable yet"});
}


} // namespace intermediate

