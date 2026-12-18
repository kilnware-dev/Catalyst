#include "intermediate/lifetime_lowering.hpp"
#include "frontend/ast/decl/class.hpp"
#include "frontend/ast/decl/function.hpp"
#include "frontend/ast/expr/reference.hpp"
#include "intermediate/ast_lowerer.hpp"

namespace intermediate {

core::Result<LValue> ast_lowerer::relocate_location(FunctionBuild& build, frontend::ast::Expression::ID operand) {
    auto location = lower_lvalue(build, operand);
    if (!location) return std::unexpected(location.error());
    if (location->readonly) return std::unexpected(core::Error{core::ErrorCode::SemanticError, operand.span, "cannot relocate immutable designation"});
    if (operand.kind == context.expressions.kind<frontend::ast::expr::Reference>()) {
        auto name = context.expressions.get<frontend::ast::expr::Reference>(operand).name;
        for (auto scope = build.scopes.rbegin(); scope != build.scopes.rend(); ++scope) {
            for (auto& binding : *scope) {
                if (binding.name != name) continue;
                if (binding.relocated)
                    return std::unexpected(core::Error{core::ErrorCode::SemanticError, operand.span, "object already relocated"});
                if (binding.borrowed)
                    return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, operand.span, "relocating a borrowed reference is not supported"});
                binding.relocated = true;
                return location;
            }
        }
    }
    return location;
}

core::Result<void> ast_lowerer::destroy_unused_value(FunctionBuild& build, Value::ID value, SourceSpan span) {
    if (!value) return {};
    Type type = build.value_types.at(value);
    const auto* definition = program.find(type.class_type);
    if (!definition || type.pointer_depth || definition->builtin_type != frontend::Token::Kind::none) return {};
    if (definition->result_type) {
        const auto alternatives = definition->result_alternatives;
        const auto origin = build.current_block;
        const auto continuation = add_block(build);
        build.current_block = origin;
        for (usize index = 0; index < alternatives.size(); ++index) {
            const auto test = build.current_block;
            const auto matched = add_block(build);
            const auto next = index + 1 == alternatives.size() ? continuation : add_block(build);
            // add_block changes the insertion point; define the tag test in its own block.
            build.current_block = test;
            const auto condition = make_value(build, builtin_type(frontend::Token::Kind::kw_bool), span);
            Function::Instruction check{};
            check.kind = Function::Instruction::Kind::ResultAlternativeCheck;
            check.result = condition; check.type = builtin_type(frontend::Token::Kind::kw_bool);
            check.operand_type = type; check.result_alternative_index = index;
            check.span = span; check.arguments = {value};
            append_instruction(build, std::move(check));
            build.function.blocks.at(test.index()).terminator = Function::BasicBlock::Terminator{
                .kind = Function::BasicBlock::Terminator::Kind::ConditionalBranch, .condition = condition,
                .target = matched, .alternate_target = next, .span = span};
            build.current_block = matched;
            auto payload = lower_result_payload(build, value, type, index, span);
            if (!payload) return std::unexpected(payload.error());
            auto destroyed = destroy_unused_value(build, *payload, span);
            if (!destroyed) return destroyed;
            build.function.blocks.at(build.current_block.index()).terminator = Function::BasicBlock::Terminator{
                .kind = Function::BasicBlock::Terminator::Kind::Branch, .target = continuation, .span = span};
            build.current_block = next;
        }
        build.current_block = continuation;
        return {};
    }
    Type pointer = type;
    ++pointer.pointer_depth;
    auto address = make_value(build, pointer, span);
    Function::Instruction allocation{};
    allocation.kind = Function::Instruction::Kind::Allocate; allocation.result = address;
    allocation.type = pointer; allocation.operand_type = type; allocation.span = span;
    append_instruction(build, std::move(allocation));
    Function::Instruction store{};
    store.kind = Function::Instruction::Kind::Store; store.type = type; store.span = span;
    store.arguments = {address, value};
    append_instruction(build, std::move(store));
    return destroy_object(build, type, address, span);
}

core::Result<void> ast_lowerer::destroy_object(FunctionBuild& build, Type type, Value::ID address, SourceSpan span) {
    const auto* definition = program.find(type.class_type);
    if (type.pointer_depth || !definition || definition->builtin_type != frontend::Token::Kind::none ||
        definition->result_type) return {};
    // A completed enclosing layout already validated its by-value fields in
    // their declaration and instantiation contexts. Lifetime operations do
    // not perform a new source-level lookup of those field types.
    auto completed = definition->layout_complete ? core::Result<void>{} : complete_class(type, span);
    if (!completed) return completed;
    definition = program.find(type.class_type);
    for (auto method_id : definition->methods) {
        const auto& method = function(method_id);
        if (method.kind != frontend::ast::decl::Function::Kind::Destructor) continue;
        InstanceKey key{};
        key.declaration = {context.declarations.kind<frontend::ast::decl::Function>(),
            frontend::ast::Declaration::Index{static_cast<u32>(method_id.index() + 1)}};
        key.owner_arguments = definition->template_arguments;
        key.definition_lookup = {method.span.file, method.span.offset};
        const auto [request, inserted] = request_instance(std::move(key), span);
        Function::Instruction call{};
        call.kind = Function::Instruction::Kind::Call;
        call.type = builtin_type(frontend::Token::Kind::kw_void);
        call.span = span;
        call.callee = ensure_function_slot(request);
        call.arguments = {address};
        append_instruction(build, std::move(call));
        break;
    }
    // A destructor body does not replace destruction of its live members.
    const auto fields = definition->fields;
    for (usize index = fields.size(); index > 0; --index) {
        const auto& field = fields[index - 1];
        const auto* member = program.find(field.type.class_type);
        if (field.type.pointer_depth || !member || member->builtin_type != frontend::Token::Kind::none || member->result_type) continue;
        Type pointer = field.type;
        ++pointer.pointer_depth;
        auto field_address = make_value(build, pointer, span);
        Function::Instruction access{};
        access.kind = Function::Instruction::Kind::FieldAddress;
        access.result = field_address;
        access.type = pointer;
        access.operand_type = type;
        access.field_index = index - 1;
        access.span = span;
        access.arguments = {address};
        append_instruction(build, std::move(access));
        auto destroyed = destroy_object(build, field.type, field_address, field.span);
        if (!destroyed) return destroyed;
    }
    return {};
}

core::Result<void> ast_lowerer::move_object(FunctionBuild& build, Type type, Value::ID destination, Value::ID source, SourceSpan span) {
    const auto* definition = program.find(type.class_type);
    if (!definition || definition->result_type)
        return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, span, "cannot move this object type"});
    if (type.pointer_depth || definition->builtin_type != frontend::Token::Kind::none) {
        auto value = make_value(build, type, span);
        Function::Instruction load{};
        load.kind = Function::Instruction::Kind::Load; load.result = value;
        load.type = type; load.span = span; load.arguments = {source};
        append_instruction(build, std::move(load));
        Function::Instruction store{};
        store.kind = Function::Instruction::Kind::Store; store.type = type;
        store.span = span; store.arguments = {destination, value};
        append_instruction(build, std::move(store));
        return {};
    }
    // A completed enclosing layout already validated its by-value fields in
    // their declaration and instantiation contexts. Lifetime operations do
    // not perform a new source-level lookup of those field types.
    auto completed = definition->layout_complete ? core::Result<void>{} : complete_class(type, span);
    if (!completed) return completed;
    definition = program.find(type.class_type);
    const auto& owner = context.declarations.pool<frontend::ast::decl::Class>().at(definition->declaration.index.index());
    const auto& parameters = context.template_parameter_lists.at(owner.template_parameters.index()).parameters;
    frontend::ast::decl::Function::ID selected{};
    for (auto id : definition->methods) {
        const auto& method = function(id);
        if (method.kind != frontend::ast::decl::Function::Kind::Constructor) continue;
        const auto& args = context.parameter_lists.at(method.parameters.index()).types;
        if (args.size() != 1 || reference_kind(args.front()) != frontend::Token::Kind::punc_dollar) continue;
        LookupGuard guard(instantiation_lookup, parameters.empty() ? SourceSpan{} : usage_lookup(span));
        auto argument = resolve_type(args.front(), TypeSubstitution{definition->template_arguments, parameters, owner.id}, method.span);
        if (!argument) return std::unexpected(argument.error());
        if (argument->class_type != type.class_type || argument->pointer_depth != 1) continue;
        if (selected) return std::unexpected(core::Error{core::ErrorCode::AmbiguousSyntax, span, "ambiguous move constructor"});
        selected = id;
    }
    if (selected) {
        const auto& method = function(selected);
        if (!method.failure_types.empty() || method.return_alternatives.size() > 1 || !method.body.kind)
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "move constructor must be defined and non-fallible"});
        InstanceKey key{};
        key.declaration = {context.declarations.kind<frontend::ast::decl::Function>(),
            frontend::ast::Declaration::Index{static_cast<u32>(selected.index() + 1)}};
        key.owner_arguments = definition->template_arguments;
        key.definition_lookup = {method.span.file, method.span.offset};
        const auto [request, inserted] = request_instance(std::move(key), span);
        Function::Instruction call{};
        call.kind = Function::Instruction::Kind::Call; call.type = builtin_type(frontend::Token::Kind::kw_void);
        call.span = span; call.callee = ensure_function_slot(request); call.arguments = {destination, source};
        append_instruction(build, std::move(call));
        return {};
    }
    // Generated move is member-wise, not a byte copy. The source destructor
    // must not run after either the user-defined or generated move.
    const auto fields = definition->fields;
    for (usize index = 0; index < fields.size(); ++index) {
        const auto field = fields[index];
        Type pointer = field.type;
        ++pointer.pointer_depth;
        auto field_address = [&](Value::ID object) {
            const auto address = make_value(build, pointer, span);
            Function::Instruction access{};
            access.kind = Function::Instruction::Kind::FieldAddress;
            access.result = address; access.type = pointer; access.operand_type = type;
            access.field_index = index; access.span = span; access.arguments = {object};
            append_instruction(build, std::move(access));
            return address;
        };
        auto target = field_address(destination);
        auto origin = field_address(source);
        auto moved = move_object(build, field.type, target, origin, field.span);
        if (!moved) return moved;
    }
    return {};
}

core::Result<void> lifetime_lowering::lower_scope_destruction(ast_lowerer& lowerer, FunctionBuild& build,
                                                               usize first_scope, SourceSpan span) {
    if (first_scope > build.scopes.size())
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "invalid lifetime scope range"});
    for (usize index = build.scopes.size(); index > first_scope; --index) {
        const auto& scope = build.scopes[index - 1];
        for (auto binding = scope.rbegin(); binding != scope.rend(); ++binding) {
            if (!binding->address || binding->relocated || binding->borrowed) continue;
            auto destroyed = lowerer.destroy_object(build, binding->type, binding->address, span);
            if (!destroyed) return destroyed;
        }
    }
    return {};
}
core::Result<void> ast_lowerer::lower_scope_destruction(FunctionBuild& build, usize first_scope, SourceSpan span) {
    return lifetime_lowering::lower_scope_destruction(*this, build, first_scope, span);
}

} // namespace intermediate
