#include "intermediate/ast_lowerer.hpp"

#include "frontend/ast/expr/member_access.hpp"
#include "frontend/ast/expr/reference.hpp"
#include "frontend/ast/expr/unary.hpp"

#include <limits>
#include <string>

namespace intermediate {

core::Result<LValue> ast_lowerer::lower_lvalue(FunctionBuild& build,
    frontend::ast::Expression::ID expression) {
    const auto reference_kind = context.expressions.kind<frontend::ast::expr::Reference>();
    const auto member_kind = context.expressions.kind<frontend::ast::expr::MemberAccess>();
    const auto subscript_kind = context.expressions.kind<frontend::ast::expr::Subscript>();
    const auto unary_kind = context.expressions.kind<frontend::ast::expr::Unary>();

    if (expression.kind == reference_kind) {
        const auto& reference = context.expressions.get<frontend::ast::expr::Reference>(expression);
        for (auto scope = build.scopes.rbegin(); scope != build.scopes.rend(); ++scope) {
            for (auto binding = scope->rbegin(); binding != scope->rend(); ++binding) {
                if (binding->name == reference.name && binding->address) {
                    return LValue{binding->address, binding->type};
                }
            }
        }
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
            "name '" + std::string{sources.identifier_table().find(reference.name)} + "' is not an addressable local"});
    }

    if (expression.kind == member_kind) {
        const auto& member = context.expressions.get<frontend::ast::expr::MemberAccess>(expression);
        auto object_value = lower_expression(build, member.object);
        if (!object_value) {
            return std::unexpected(object_value.error());
        }

        Type object_type = build.value_types.at(*object_value);
        Value::ID object_address = *object_value;
        if (object_type.pointer_depth == 0) {
            auto object_lvalue = lower_lvalue(build, member.object);
            if (!object_lvalue) {
                return std::unexpected(object_lvalue.error());
            }
            object_type = object_lvalue->type;
            object_address = object_lvalue->address;
        } else if (object_type.pointer_depth == 1) {
            --object_type.pointer_depth;
        } else {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                "member access requires an object or a single-level object pointer"});
        }

        const ClassDefinition* definition = program.find(object_type.class_type);
        if (definition == nullptr || definition->builtin_type != frontend::Token::Kind::none || definition->result_type) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                               "member access requires a class object"});
        }

        usize field_index = 0;
        while (field_index < definition->fields.size() && definition->fields[field_index].name != member.member) {
            ++field_index;
        }
        if (field_index == definition->fields.size()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                "class has no member named '" + std::string{sources.identifier_table().find(member.member)} + "'"});
        }

        const Type field_type = definition->fields[field_index].type;
        if (field_type.pointer_depth == std::numeric_limits<u32>::max()) {
            return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, expression.span,
                                               "member pointer depth exceeds the representable range"});
        }

        Type field_address_type = field_type;
        ++field_address_type.pointer_depth;
        const Value::ID address = make_value(build, field_address_type, expression.span);
        Function::Instruction instruction{};
        instruction.kind = Function::Instruction::Kind::FieldAddress;
        instruction.result = address;
        instruction.type = field_address_type;
        instruction.operand_type = object_type;
        instruction.field_index = field_index;
        instruction.span = expression.span;
        instruction.arguments.push_back(object_address);
        append_instruction(build, std::move(instruction));
        return LValue{address, field_type};
    }

    if (expression.kind == subscript_kind) {
        const auto& subscript = context.expressions.get<frontend::ast::expr::Subscript>(expression);
        auto object = lower_expression(build, subscript.object);
        if (!object) {
            return std::unexpected(object.error());
        }
        const Type object_type = build.value_types.at(*object);
        if (object_type.pointer_depth == 0) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                               "subscript requires a pointer operand"});
        }

        auto index = lower_expression(build, subscript.index);
        if (!index) {
            return std::unexpected(index.error());
        }
        const Type index_type = build.value_types.at(*index);
        if (!is_integer_type(index_type)) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, subscript.index.span,
                                               "subscript index must have an integer type"});
        }

        Type element_type = object_type;
        --element_type.pointer_depth;
        const Value::ID address = make_value(build, object_type, expression.span);
        Function::Instruction instruction{};
        instruction.kind = Function::Instruction::Kind::PointerOffset;
        instruction.result = address;
        instruction.type = object_type;
        instruction.operand_type = element_type;
        instruction.span = expression.span;
        instruction.arguments = {*object, *index};
        append_instruction(build, std::move(instruction));
        return LValue{address, element_type};
    }

    if (expression.kind == unary_kind) {
        const auto& unary = context.expressions.get<frontend::ast::expr::Unary>(expression);
        if (unary.operation == frontend::Token::Kind::punc_star) {
            auto pointer = lower_expression(build, unary.operand);
            if (!pointer) {
                return std::unexpected(pointer.error());
            }
            Type type = build.value_types.at(*pointer);
            if (type.pointer_depth == 0) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                                   "indirection requires a pointer operand"});
            }
            --type.pointer_depth;
            return LValue{*pointer, type};
        }
    }

    return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
                                       "expression is not an assignable location"});
}

} // namespace intermediate
