#include "intermediate/ast_lowerer.hpp"
#include "frontend/ast/expr/unary.hpp"

#include "frontend/ast/decl/class.hpp"
#include "frontend/ast/decl/function.hpp"
#include "frontend/ast/decl/variable.hpp"
#include "frontend/ast/expr/call.hpp"
#include "frontend/ast/expr/reference.hpp"

#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace intermediate {

// All construction entry points use the constructor's real ABI result.
// The destination is not read or registered as live until the success edge.
core::Result<Value::ID> ast_lowerer::emit_constructor_call(FunctionBuild& build,
    const frontend::ast::decl::Function& constructor, TypeSubstitution substitution,
    Function::ID callee, std::vector<Value::ID> arguments, Type result_type, bool placement, SourceSpan span) {
    const auto address = arguments.front();
    const auto ordinary = builtin_type(frontend::Token::Kind::kw_void);
    auto transport = resolve_transport(constructor, ordinary, substitution, span);
    if (!transport) return std::unexpected(transport.error());
    Function::Instruction call{};
    call.kind = Function::Instruction::Kind::Call;
    call.type = *transport;
    call.span = span;
    call.callee = callee;
    call.arguments = std::move(arguments);
    if (!is_void_type(*transport)) call.result = make_value(build, *transport, span);
    const auto outcome = call.result;
    append_instruction(build, std::move(call));

    if (*transport != ordinary) {
        auto finished = finish_call(build, outcome, *transport, ordinary, span);
        if (!finished) return finished;
        if (build.raised_outcomes.contains(outcome)) {
            if (is_void_type(result_type))
                return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, span,
                    "compound dispatch requires an explicit construction expression"});
            build.constructor_outcomes.emplace(outcome, FunctionBuild::ConstructorOutcome {result_type, address, placement});
            return outcome;
        }
    }
    if (is_void_type(result_type)) return Value::ID{};
    if (placement) return address;
    const auto result = make_value(build, result_type, span);
    Function::Instruction load{};
    load.kind = Function::Instruction::Kind::Load;
    load.result = result;
    load.type = result_type;
    load.span = span;
    load.arguments = {address};
    append_instruction(build, std::move(load));
    return result;
}

core::Result<Value::ID> ast_lowerer::lower_class_constructor_call(FunctionBuild& build,
    const frontend::ast::expr::Call& call_expression, SourceSpan span) {
    const auto& declarations = context.declarations.pool<frontend::ast::decl::Class>();
    const auto class_kind = context.declarations.kind<frontend::ast::decl::Class>();
    auto selected = lookup_class(call_expression.source_name, span, true);
    if (!selected) return std::unexpected(selected.error());
    const auto selected_class = *selected;

    const auto& declaration = declarations.at(selected_class.index());
    const auto class_location = sources.declaration_name(declaration.span, declaration.name, core::SemanticKind::class_name);
    sources.mark(span, call_expression.source_name, core::SemanticKind::class_name, false, {}, class_location);
    const auto& class_parameters = context.template_parameter_lists.at(declaration.template_parameters.index()).parameters;
    if (!class_parameters.empty()) {
        return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, span,
                                           "class template construction requires explicit type arguments"});
    }

    InstanceKey class_key{};
    class_key.declaration = {class_kind,
        frontend::ast::Declaration::Index{static_cast<u32>(selected_class.index() + 1)}};
    class_key.definition_lookup = {declaration.span.file, declaration.span.offset};
    const auto [class_request, class_inserted] = request_instance(std::move(class_key), span);
    static_cast<void>(class_inserted);
    const Class::ID class_id = ensure_class_slot(class_request);
    const Type object_type{class_id, 0};

    const auto& functions = context.declarations.pool<frontend::ast::decl::Function>();
    std::vector<frontend::ast::decl::Function::ID> constructors;
    for (frontend::ast::decl::Function::ID method_id : declaration.methods) {
        const auto& method = functions.at(method_id.index());
        if (method.kind != frontend::ast::decl::Function::Kind::Constructor || !method.parameters) {
            continue;
        }
        if (context.parameter_lists.at(method.parameters.index()).types.size() == call_expression.arguments.size()) {
            constructors.push_back(method_id);
        }
    }

    if (constructors.empty()) {
        if (call_expression.arguments.empty()) {
            return lower_value_initialization(build, object_type, span);
        }
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
            "no constructor of '" + std::string{sources.identifier_table().find(declaration.name)} +
            "' accepts " + std::to_string(call_expression.arguments.size()) + " argument(s)"});
    }
    if (constructors.size() != 1) {
        return std::unexpected(core::Error{core::ErrorCode::AmbiguousSyntax, span,
                                           "constructor selection is ambiguous"});
    }

    const auto& constructor = functions.at(constructors.front().index());
    sources.mark(span, call_expression.source_name, core::SemanticKind::class_name, false,
        sources.declaration_name(constructor.span, constructor.name, core::SemanticKind::class_name),
        sources.declaration_name(declaration.span, declaration.name, core::SemanticKind::class_name));
    if (!constructor.body.kind)
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "selected constructor is deleted"});
    const auto& constructor_parameters = context.template_parameter_lists.at(constructor.template_parameters.index()).parameters;
    if (!constructor_parameters.empty()) {
        return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, span,
                                           "constructor template deduction is not implemented yet"});
    }

    Type address_type = object_type;
    ++address_type.pointer_depth;
    const Value::ID address = make_value(build, address_type, span);
    Function::Instruction allocation{};
    allocation.kind = Function::Instruction::Kind::Allocate;
    allocation.result = address;
    allocation.type = address_type;
    allocation.operand_type = object_type;
    allocation.span = span;
    append_instruction(build, std::move(allocation));

    std::vector<Value::ID> arguments;
    arguments.reserve(call_expression.arguments.size() + 1);
    arguments.push_back(address);
    const auto& parameter_list = context.parameter_lists.at(constructor.parameters.index());
    for (usize index = 0; index < call_expression.arguments.size(); ++index) {
        auto parameter_type = resolve_type(parameter_list.types[index],
            TypeSubstitution{{}, {}, constructor.owner_class}, constructor.span);
        if (!parameter_type) {
            return std::unexpected(parameter_type.error());
        }

        auto argument = lower_expression(build, call_expression.arguments[index], *parameter_type);
        if (!argument) {
            return std::unexpected(argument.error());
        }
        arguments.push_back(*argument);
    }

    InstanceKey function_key{};
    function_key.declaration = {context.declarations.kind<frontend::ast::decl::Function>(),
        frontend::ast::Declaration::Index{static_cast<u32>(constructors.front().index() + 1)}};
    function_key.owner_arguments = {};
    function_key.definition_lookup = {constructor.span.file, constructor.span.offset};
    const auto [function_request, function_inserted] = request_instance(std::move(function_key), span);
    static_cast<void>(function_inserted);

    return emit_constructor_call(build, constructor, TypeSubstitution{{}, {}, constructor.owner_class},
        ensure_function_slot(function_request), std::move(arguments), object_type, false, span);
}

core::Result<Value::ID> ast_lowerer::lower_value_initialization(FunctionBuild& build, Type type, SourceSpan span) {
    if (type.pointer_depth > 0) {
        const Value::ID result = make_value(build, type, span);
        Function::Instruction instruction{};
        instruction.kind = Function::Instruction::Kind::NullPointer;
        instruction.result = result;
        instruction.type = type;
        instruction.span = span;
        append_instruction(build, std::move(instruction));
        return result;
    }

    const ClassDefinition* definition = program.find(type.class_type);
    if (definition == nullptr || definition->incomplete || definition->result_type || is_void_type(type)) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                           "type cannot be value-initialized"});
    }

    if (definition->builtin_type != frontend::Token::Kind::none) {
        const Value::ID result = make_value(build, type, span);
        Function::Instruction instruction{};
        instruction.kind = Function::Instruction::Kind::ZeroInitialize;
        instruction.result = result;
        instruction.type = type;
        instruction.span = span;
        append_instruction(build, std::move(instruction));
        return result;
    }

    const usize class_index = definition->declaration.index.index();
    const auto& class_declarations = context.declarations.pool<frontend::ast::decl::Class>();
    if (class_index >= class_declarations.size()) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                           "value-initialized class has an invalid source declaration"});
    }
    const frontend::ast::decl::Class& class_declaration = class_declarations[class_index];
    const auto& functions = context.declarations.pool<frontend::ast::decl::Function>();
    std::vector<frontend::ast::decl::Function::ID> constructors;
    for (frontend::ast::decl::Function::ID method_id : definition->methods) {
        const frontend::ast::decl::Function& method = functions.at(method_id.index());
        const auto& parameters = context.parameter_lists.at(method.parameters.index());
        const auto& template_parameters = context.template_parameter_lists.at(method.template_parameters.index()).parameters;
        if (method.kind == frontend::ast::decl::Function::Kind::Constructor && parameters.types.empty() &&
            template_parameters.empty()) {
            constructors.push_back(method_id);
        }
    }
    if (constructors.empty()) {
        const Value::ID result = make_value(build, type, span);
        Function::Instruction instruction{};
        instruction.kind = Function::Instruction::Kind::ZeroInitialize;
        instruction.result = result;
        instruction.type = type;
        instruction.span = span;
        append_instruction(build, std::move(instruction));
        return result;
    }
    if (constructors.size() != 1) {
        return std::unexpected(core::Error{core::ErrorCode::AmbiguousSyntax, span,
                                           "default constructor selection is ambiguous"});
    }

    const frontend::ast::decl::Function::ID constructor_id = constructors.front();
    const frontend::ast::decl::Function& constructor = functions.at(constructor_id.index());
    if (!constructor.body.kind)
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "selected constructor is deleted"});
    Type address_type = type;
    ++address_type.pointer_depth;
    const Value::ID address = make_value(build, address_type, span);
    Function::Instruction allocation{};
    allocation.kind = Function::Instruction::Kind::Allocate;
    allocation.result = address;
    allocation.type = address_type;
    allocation.operand_type = type;
    allocation.span = span;
    append_instruction(build, std::move(allocation));

    InstanceKey key{};
    key.declaration = {context.declarations.kind<frontend::ast::decl::Function>(),
        frontend::ast::Declaration::Index{static_cast<u32>(constructor_id.index() + 1)}};
    key.owner_arguments = definition->template_arguments;
    key.definition_lookup = {constructor.span.file, constructor.span.offset};
    const auto [request, inserted] = request_instance(std::move(key), span);
    static_cast<void>(inserted);

    const auto& owner_parameters = context.template_parameter_lists.at(class_declaration.template_parameters.index()).parameters;
    return emit_constructor_call(build, constructor,
        TypeSubstitution{definition->template_arguments, owner_parameters, constructor.owner_class},
        ensure_function_slot(request), {address}, type, false, span);
}

core::Result<Value::ID> ast_lowerer::lower_placement_construction(FunctionBuild& build,
    const frontend::ast::expr::New& construction, SourceSpan span) {
    auto type = resolve_type(construction.type,
        TypeSubstitution{build.template_arguments, build.template_parameters, build.owner_class}, span);
    if (!type) {
        return std::unexpected(type.error());
    }
    if (type->pointer_depth == std::numeric_limits<u32>::max()) {
        return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, span,
                                           "constructed type pointer depth exceeds the representable range"});
    }

    Type storage_type = *type;
    ++storage_type.pointer_depth;
    auto storage = lower_expression(build, construction.storage, storage_type);
    if (!storage) {
        return std::unexpected(storage.error());
    }
    if (build.value_types.at(*storage) != storage_type) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, construction.storage.span,
                                           "placement storage has the wrong pointer type"});
    }

    const ClassDefinition* definition = program.find(type->class_type);
    if (definition == nullptr || definition->result_type || is_void_type(*type)) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                           "placement construction requires an object type"});
    }

    if (construction.arguments.size() == 1 &&
        construction.arguments.front().kind == context.expressions.kind<frontend::ast::expr::Unary>()) {
        const auto& unary = context.expressions.get<frontend::ast::expr::Unary>(construction.arguments.front());
        if (unary.operation == frontend::Token::Kind::punc_dollar) {
            auto source = relocate_location(build, unary.operand);
            if (!source) return std::unexpected(source.error());
            if (source->type != *type)
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "relocation requires matching object types"});
            auto moved = move_object(build, *type, *storage, source->address, span);
            if (!moved) return std::unexpected(moved.error());
            return *storage;
        }
    }
    if (type->pointer_depth || definition->builtin_type != frontend::Token::Kind::none) {
        if (construction.arguments.size() > 1) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                               "built-in value construction accepts at most one argument"});
        }
        core::Result<Value::ID> value = construction.arguments.empty()
            ? lower_value_initialization(build, *type, span)
            : lower_expression(build, construction.arguments.front(), *type);
        if (!value) {
            return std::unexpected(value.error());
        }

        Function::Instruction store{};
        store.kind = Function::Instruction::Kind::Store;
        store.type = *type;
        store.span = span;
        store.arguments = {*storage, *value};
        append_instruction(build, std::move(store));
        return *storage;
    }

    const auto& functions = context.declarations.pool<frontend::ast::decl::Function>();
    std::vector<frontend::ast::decl::Function::ID> constructors;
    for (frontend::ast::decl::Function::ID method_id : definition->methods) {
        const frontend::ast::decl::Function& method = functions.at(method_id.index());
        if (method.kind != frontend::ast::decl::Function::Kind::Constructor ||
            context.parameter_lists.at(method.parameters.index()).types.size() != construction.arguments.size() ||
            !context.template_parameter_lists.at(method.template_parameters.index()).parameters.empty()) {
            continue;
        }
        constructors.push_back(method_id);
    }
    if (constructors.empty()) {
        if (construction.arguments.empty()) {
            auto value = lower_value_initialization(build, *type, span);
            if (!value) {
                return std::unexpected(value.error());
            }
            Function::Instruction store{};
            store.kind = Function::Instruction::Kind::Store;
            store.type = *type;
            store.span = span;
            store.arguments = {*storage, *value};
            append_instruction(build, std::move(store));
            return *storage;
        }
        const usize class_index = definition->declaration.index.index();
        const auto& classes = context.declarations.pool<frontend::ast::decl::Class>();
        const std::string class_name = class_index < classes.size()
            ? std::string{sources.identifier_table().find(classes[class_index].name)}
            : std::string{"<unknown>"};
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
            "no constructor of '" + class_name + "' accepts " +
            std::to_string(construction.arguments.size()) + " argument(s)"});
    }
    if (constructors.size() != 1) {
        return std::unexpected(core::Error{core::ErrorCode::AmbiguousSyntax, span,
                                           "placement constructor selection is ambiguous"});
    }

    const frontend::ast::decl::Function::ID constructor_id = constructors.front();
    const frontend::ast::decl::Function& constructor = functions.at(constructor_id.index());
    if (!constructor.body.kind)
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "selected constructor is deleted"});
    if (constructor.return_alternatives.size() > 1)
        return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, span,
                                           "constructor ordinary result alternatives are not implemented"});
    const usize class_index = definition->declaration.index.index();
    const auto& classes = context.declarations.pool<frontend::ast::decl::Class>();
    const frontend::ast::decl::Class& owner = classes.at(class_index);
    const auto& owner_parameters = context.template_parameter_lists.at(owner.template_parameters.index()).parameters;
    std::vector<TemplateArgument> arguments_for_substitution = definition->template_arguments;
    std::vector<frontend::ast::TemplateParameterList::Parameter> parameters_for_substitution = owner_parameters;
    const auto& constructor_parameters = context.template_parameter_lists.at(constructor.template_parameters.index()).parameters;
    parameters_for_substitution.insert(parameters_for_substitution.end(),
        constructor_parameters.begin(), constructor_parameters.end());
    const auto& parameter_list = context.parameter_lists.at(constructor.parameters.index());
    std::vector<Value::ID> arguments;
    arguments.reserve(construction.arguments.size() + 1);
    arguments.push_back(*storage);
    for (usize index = 0; index < construction.arguments.size(); ++index) {
        auto parameter_type = [&] {
            LookupGuard guard(instantiation_lookup, parameters_for_substitution.empty() ? SourceSpan{} : usage_lookup(span));
            return resolve_type(parameter_list.types[index],
                TypeSubstitution{arguments_for_substitution, parameters_for_substitution, owner.id}, constructor.span);
        }();
        if (!parameter_type) {
            return std::unexpected(parameter_type.error());
        }
        auto argument = lower_expression(build, construction.arguments[index], *parameter_type);
        if (!argument) {
            return std::unexpected(argument.error());
        }
        if (build.value_types.at(*argument) != *parameter_type) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, construction.arguments[index].span,
                                               "constructor argument has the wrong type"});
        }
        arguments.push_back(*argument);
    }

    InstanceKey key{};
    key.declaration = {context.declarations.kind<frontend::ast::decl::Function>(),
        frontend::ast::Declaration::Index{static_cast<u32>(constructor_id.index() + 1)}};
    key.owner_arguments = definition->template_arguments;
    key.definition_lookup = {constructor.span.file, constructor.span.offset};
    const auto [request, inserted] = request_instance(std::move(key), span);
    static_cast<void>(inserted);

    return emit_constructor_call(build, constructor,
        TypeSubstitution{arguments_for_substitution, parameters_for_substitution, owner.id},
        ensure_function_slot(request), std::move(arguments), storage_type, true, span);
}

core::Result<Value::ID> ast_lowerer::lower_member_call(FunctionBuild& build,
    const frontend::ast::expr::Call& call_expression, SourceSpan span) {
    auto receiver_info = inspect_argument(build, call_expression.receiver);
    if (!receiver_info) return std::unexpected(receiver_info.error());
    if (call_expression.mutable_receiver && (receiver_info->location.readonly ||
        (build.readonly_receiver && call_expression.receiver.kind == context.expressions.kind<frontend::ast::expr::Reference>() &&
         sources.identifier_table().find(context.expressions.get<frontend::ast::expr::Reference>(call_expression.receiver).name) == "this")))
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "mutable call on immutable receiver"});
    auto receiver_value = lower_expression(build, call_expression.receiver);
    if (!receiver_value) {
        return std::unexpected(receiver_value.error());
    }

    const Type receiver_type = build.value_types.at(*receiver_value);
    if (receiver_type.pointer_depth > 1) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                           "member calls require an object or a single-level object pointer"});
    }

    Value::ID receiver_argument = *receiver_value;
    if (receiver_type.pointer_depth == 0) {
        auto location = lower_lvalue(build, call_expression.receiver);
        if (!location) return std::unexpected(location.error());
        if (call_expression.mutable_receiver && location->readonly)
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "mutable call on immutable receiver"});
        receiver_argument = location->address;
    }

    Type receiver_object = receiver_type;
    receiver_object.pointer_depth = 0;
    if (auto completed = complete_class(receiver_object, span); !completed)
        return std::unexpected(completed.error());
    const ClassDefinition* receiver_class = program.find(receiver_type.class_type);
    if (receiver_class == nullptr || receiver_class->builtin_type != frontend::Token::Kind::none ||
        receiver_class->result_type) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                           "member call receiver is not a class object"});
    }

    const usize class_index = receiver_class->declaration.index.index();
    const auto& class_declarations = context.declarations.pool<frontend::ast::decl::Class>();
    if (class_index >= class_declarations.size()) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                           "member call receiver has an invalid class declaration"});
    }

    const frontend::ast::decl::Class& owner = class_declarations[class_index];
    const auto& owner_parameters = context.template_parameter_lists.at(owner.template_parameters.index()).parameters;
    const TypeSubstitution owner_substitution{receiver_class->template_arguments, owner_parameters, owner.id};
    const auto& functions = context.declarations.pool<frontend::ast::decl::Function>();
    const auto& call_arguments = call_expression.arguments;
    const auto integer_kind = context.expressions.kind<frontend::ast::expr::Integer>();
    const auto nullptr_kind = context.expressions.kind<frontend::ast::expr::Nullptr>();

    struct MethodCandidate {
        frontend::ast::decl::Function::ID declaration;
        std::vector<Type> parameter_types;
        std::vector<std::pair<IdentifierTable::Symbol, bool>> mutabilities;
    };

    std::vector<Value::ID> argument_values(call_arguments.size());
    std::vector<Type> argument_types(call_arguments.size());
    std::vector<Value::ID> argument_addresses(call_arguments.size());
    std::vector<CallArgument> designations;
    std::vector<bool> deferred_arguments(call_arguments.size());
    for (usize index = 0; index < call_arguments.size(); ++index) {
        auto info = inspect_argument(build, call_arguments[index]);
        if (!info) return std::unexpected(info.error());
        designations.push_back(*info);
        const auto argument = info->expression;
        if (argument.kind == integer_kind || argument.kind == nullptr_kind) {
            deferred_arguments[index] = true;
            continue;
        }

        if (argument.kind == context.expressions.kind<frontend::ast::expr::Reference>()) {
            const auto& ref = context.expressions.get<frontend::ast::expr::Reference>(argument);
            for (auto scope = build.scopes.rbegin(); scope != build.scopes.rend() && !argument_addresses[index]; ++scope)
                for (auto& binding : *scope)
                    if (binding.name == ref.name) { argument_addresses[index] = binding.address; break; }
        }
        auto value = lower_expression(build, argument);
        if (!value) {
            return std::unexpected(value.error());
        }
        argument_values[index] = *value;
        argument_types[index] = build.value_types.at(*value);
    }

    std::vector<MethodCandidate> candidates;
    const std::string_view requested_name{sources.identifier_table().find(call_expression.source_name)};
    usize same_name_count = 0;
    usize receiver_method_count = 0;
    usize matching_arity_count = 0;
    usize rejected_type_count = 0;
    for (frontend::ast::decl::Function::ID method_id : receiver_class->methods) {
        const frontend::ast::decl::Function& method = functions.at(method_id.index());
        const std::string_view declared_name{sources.identifier_table().find(method.name)};
        const std::string qualified_suffix = "::" + std::string{requested_name};
        const bool same_name = declared_name == requested_name || declared_name.ends_with(qualified_suffix);
        if (!same_name) {
            continue;
        }
        ++same_name_count;
        if (!method.has_receiver ||
            method.kind == frontend::ast::decl::Function::Kind::Constructor ||
            method.kind == frontend::ast::decl::Function::Kind::Destructor ||
            (!method.receiver_deduced && method.receiver_mutable != call_expression.mutable_receiver)) {
            continue;
        }
        ++receiver_method_count;

        const auto& method_template_parameters = context.template_parameter_lists.at(method.template_parameters.index()).parameters;
        if (!method_template_parameters.empty()) {
            continue;
        }

        const auto& parameters = context.parameter_lists.at(method.parameters.index());
        if (parameters.types.size() != call_arguments.size()) {
            continue;
        }
        ++matching_arity_count;

        MethodCandidate candidate{};
        candidate.declaration = method_id;
        auto mutabilities = deduce_mutabilities(method, designations, call_expression.mutable_receiver);
        if (!mutabilities) continue;
        candidate.mutabilities = std::move(*mutabilities);
        auto substitution = owner_substitution;
        substitution.mutabilities = candidate.mutabilities;
        bool matches = true;
        for (usize index = 0; index < parameters.types.size(); ++index) {
            LookupGuard guard(instantiation_lookup, owner_parameters.empty() ? SourceSpan{} : usage_lookup(span));
            auto parameter_type = resolve_type(parameters.types[index], substitution, method.span);
            if (!parameter_type) {
                return std::unexpected(parameter_type.error());
            }
            if (deferred_arguments[index]) {
                if (call_arguments[index].kind == integer_kind && !is_integer_type(*parameter_type)) {
                    matches = false;
                }
                if (call_arguments[index].kind == nullptr_kind && parameter_type->pointer_depth == 0) {
                    matches = false;
                }
            } else if (reference_kind(parameters.types[index]) == frontend::Token::Kind::punc_ampersand) {
                Type address_type = argument_types[index];
                ++address_type.pointer_depth;
                address_type.reference_access = parameter_type->reference_access;
                if (!argument_addresses[index] || address_type != *parameter_type) matches = false;
            } else if (argument_types[index] != *parameter_type) {
                matches = false;
            }
            candidate.parameter_types.push_back(*parameter_type);
        }
        if (matches) {
            candidates.push_back(std::move(candidate));
        } else {
            ++rejected_type_count;
        }
    }

    if (candidates.empty()) {
        const std::string class_name{sources.identifier_table().find(owner.name)};
        const std::string method_name{sources.identifier_table().find(call_expression.source_name)};
        std::string message = "no visible member function '" + class_name + "::" + method_name +
                              "' accepts " + std::to_string(call_arguments.size()) + " argument(s)";
        core::Error error{core::ErrorCode::SemanticError, span, std::move(message)};
        if (!same_name_count) {
            error.add_help("Declare an accessible member with this name, or check the receiver type and spelling.");
        } else {
            for (auto id : receiver_class->methods) {
                const auto& method = functions.at(id.index());
                if (sources.identifier_table().find(method.name) != class_name + "::" + method_name || method.private_member) continue;
                error.add_label(method.span, "candidate takes " + std::to_string(context.parameter_lists.at(method.parameters.index()).types.size()) +
                    " argument(s)" + (method.receiver_mutable ? " and requires a mutable receiver" : ""));
            }
            error.add_help("Check the argument types, argument count and receiver mutability.");
        }
        return std::unexpected(std::move(error));
    }
    if (candidates.size() != 1) {
        return std::unexpected(core::Error{core::ErrorCode::AmbiguousSyntax, span,
                                           "member function selection is ambiguous"});
    }

    MethodCandidate selected = std::move(candidates.front());
    const auto& selected_types = context.parameter_lists.at(function(selected.declaration).parameters.index()).types;
    for (usize index = 0; index < call_arguments.size(); ++index) {
        if (deferred_arguments[index]) {
            auto value = lower_expression(build, call_arguments[index], selected.parameter_types[index]);
            if (!value) {
                return std::unexpected(value.error());
            }
            argument_values[index] = *value;
        } else if (reference_kind(selected_types[index]) == frontend::Token::Kind::punc_ampersand) {
            auto reference = qualify_reference(build, argument_addresses[index], selected.parameter_types[index], call_arguments[index].span);
            if (!reference) return reference;
            argument_values[index] = *reference;
        }
    }

    std::vector<TemplateArgument> result_arguments = receiver_class->template_arguments;
    std::vector<frontend::ast::TemplateParameterList::Parameter> result_parameters = owner_parameters;
    const frontend::ast::decl::Function& selected_method = functions.at(selected.declaration.index());
    sources.mark(span, call_expression.source_name, core::SemanticKind::method, false,
        sources.declaration_name(selected_method.span, selected_method.name, core::SemanticKind::method));
    const auto& method_template_parameters = context.template_parameter_lists.at(selected_method.template_parameters.index()).parameters;
    result_parameters.insert(result_parameters.end(), method_template_parameters.begin(), method_template_parameters.end());
    InstanceKey function_key{};
    function_key.declaration = {context.declarations.kind<frontend::ast::decl::Function>(),
        frontend::ast::Declaration::Index{static_cast<u32>(selected.declaration.index() + 1)}};
    function_key.owner_arguments = receiver_class->template_arguments;
    function_key.mutabilities = selected.mutabilities;
    function_key.definition_lookup = {selected_method.span.file, selected_method.span.offset};
    const auto [function_request, inserted] = request_instance(std::move(function_key), span);
    static_cast<void>(inserted);

    LookupGuard signature_lookup(instantiation_lookup, result_parameters.empty() ? SourceSpan{} : usage_lookup(span));
    auto result_type = resolve_function_result(selected_method,
        TypeSubstitution{result_arguments, result_parameters, owner.id, selected.mutabilities}, selected_method.span);
    if (!result_type) {
        return std::unexpected(result_type.error());
    }

    auto transport = resolve_transport(selected_method, *result_type,
        TypeSubstitution{result_arguments, result_parameters, owner.id, selected.mutabilities}, selected_method.span);
    if (!transport) return std::unexpected(transport.error());
    const Value::ID result = is_void_type(*transport)
        ? Value::ID{} : make_value(build, *transport, span);
    Function::Instruction instruction{};
    instruction.kind = Function::Instruction::Kind::Call;
    instruction.result = result;
    instruction.type = *transport;
    instruction.span = span;
    instruction.callee = ensure_function_slot(function_request);
    if (result && selected_method.discardable) build.discardable_calls.insert(result);
    instruction.arguments.reserve(argument_values.size() + 1);
    instruction.arguments.push_back(receiver_argument);
    instruction.arguments.insert(instruction.arguments.end(), argument_values.begin(), argument_values.end());
    append_instruction(build, std::move(instruction));
    return finish_call(build, result, *transport, *result_type, span);
}

core::Result<void> ast_lowerer::lower_object_construction(FunctionBuild& build,
    const frontend::ast::decl::Variable& variable, Type type, SourceSpan span) {
    std::vector<frontend::ast::Expression::ID> constructor_arguments = variable.constructor_arguments;
    if (variable.initializer.kind && variable.initializer.index) {
        constructor_arguments.push_back(variable.initializer);
    }

    if (type.pointer_depth > 0) {
        Type address_type = type;
        if (address_type.pointer_depth == std::numeric_limits<u32>::max()) {
            return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, span,
                                               "local pointer depth exceeds the representable range"});
        }
        ++address_type.pointer_depth;
        const Value::ID address = make_value(build, address_type, span);
        Function::Instruction allocation{};
        allocation.kind = Function::Instruction::Kind::Allocate;
        allocation.result = address;
        allocation.type = address_type;
        allocation.operand_type = type;
        allocation.span = span;
        append_instruction(build, std::move(allocation));
        if (constructor_arguments.size() > 1)
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "pointer initialization accepts at most one argument"});
        auto initial = constructor_arguments.empty()
            ? lower_value_initialization(build, type, span)
            : lower_expression(build, constructor_arguments.front(), type);
        if (!initial) return std::unexpected(initial.error());
        if (!*initial || build.value_types.at(*initial) != type)
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "pointer initializer has the wrong type"});
        Function::Instruction store{};
        store.kind = Function::Instruction::Kind::Store;
        store.type = type; store.span = span; store.arguments = {address, *initial};
        append_instruction(build, std::move(store));
        build.scopes.back().push_back(LocalBinding{variable.name, {}, address, type});
        describe_local(build.scopes.back().back(), span, core::SemanticKind::variable);
        return {};
    }

    const ClassDefinition* definition = program.find(type.class_type);
    if (definition == nullptr) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                           "class type has no registered intermediate definition"});
    }
    const std::vector<TemplateArgument> class_arguments = definition->template_arguments;
    if (definition->builtin_type != frontend::Token::Kind::none) {
        if (!variable.constructor_arguments.empty()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                               "built-in scalar types do not have class constructors"});
        }
        Type address_type = type;
        ++address_type.pointer_depth;
        const Value::ID address = make_value(build, address_type, span);
        Function::Instruction allocation{};
        allocation.kind = Function::Instruction::Kind::Allocate;
        allocation.result = address;
        allocation.type = address_type;
        allocation.operand_type = type;
        allocation.span = span;
        append_instruction(build, std::move(allocation));
        auto initial = lower_value_initialization(build, type, span);
        if (!initial) return std::unexpected(initial.error());
        Function::Instruction store{};
        store.kind = Function::Instruction::Kind::Store;
        store.type = type; store.span = span; store.arguments = {address, *initial};
        append_instruction(build, std::move(store));
        build.scopes.back().push_back(LocalBinding{variable.name, {}, address, type});
        describe_local(build.scopes.back().back(), span, core::SemanticKind::variable);
        return {};
    }

    if (!definition->declaration.index) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                           "class type is missing its source declaration"});
    }
    const auto& class_declarations = context.declarations.pool<frontend::ast::decl::Class>();
    const usize class_index = definition->declaration.index.index();
    if (class_index >= class_declarations.size()) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                           "class type refers to an invalid source declaration"});
    }
    const auto& declaration = class_declarations[class_index];

    if (constructor_arguments.size() == 1 &&
        constructor_arguments.front().kind == context.expressions.kind<frontend::ast::expr::Unary>()) {
        const auto& unary = context.expressions.get<frontend::ast::expr::Unary>(constructor_arguments.front());
        if (unary.operation == frontend::Token::Kind::punc_dollar) {
            auto value = lower_expression(build, constructor_arguments.front(), type);
            if (!value) return std::unexpected(value.error());
            if (build.value_types.at(*value) != type)
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "moved initializer has wrong type"});
            auto local = allocate_local(build, variable.name, type, *value, span);
            if (!local) return std::unexpected(local.error());
            return {};
        }
    }
    Value::ID elided_value{};
    const auto call_kind = context.expressions.kind<frontend::ast::expr::Call>();
    if (constructor_arguments.size() == 1 && (constructor_arguments.front().kind == call_kind ||
         constructor_arguments.front().kind == context.expressions.kind<frontend::ast::expr::ResultDispatch>())) {
        auto value = lower_expression(build, constructor_arguments.front());
        if (!value) {
            return std::unexpected(value.error());
        }
        if (build.value_types.at(*value) == type) {
            auto local = allocate_local(build, variable.name, type, *value, span);
            if (!local) {
                return std::unexpected(local.error());
            }
            return {};
        }
        elided_value = *value;
    }

    std::vector<frontend::ast::decl::Function::ID> constructors;
    const auto& functions = context.declarations.pool<frontend::ast::decl::Function>();
    for (frontend::ast::decl::Function::ID method_id : definition->methods) {
        const auto& method = functions.at(method_id.index());
        if (method.kind == frontend::ast::decl::Function::Kind::Constructor &&
            method.parameters && context.parameter_lists.at(method.parameters.index()).types.size() ==
                constructor_arguments.size()) {
            constructors.push_back(method_id);
        }
    }

    if (constructors.empty()) {
        if (constructor_arguments.empty()) {
            auto initial_value = lower_value_initialization(build, type, span);
            if (!initial_value) {
                return std::unexpected(initial_value.error());
            }
            auto local = allocate_local(build, variable.name, type, *initial_value, span);
            if (!local) {
                return std::unexpected(local.error());
            }
            return {};
        }
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
            "no constructor of '" + std::string{sources.identifier_table().find(declaration.name)} +
            "' accepts " + std::to_string(constructor_arguments.size()) + " argument(s)"});
    }
    if (constructors.size() != 1) {
        return std::unexpected(core::Error{core::ErrorCode::AmbiguousSyntax, span,
                                           "constructor selection is ambiguous"});
    }

    const auto& constructor = functions.at(constructors.front().index());
    if (!constructor.body.kind)
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "selected constructor is deleted"});
    const auto& constructor_parameters = context.template_parameter_lists.at(constructor.template_parameters.index()).parameters;
    if (!constructor_parameters.empty()) {
        return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, span,
                                           "method template deduction during construction is not implemented yet"});
    }
    const auto& owner_template_parameters = context.template_parameter_lists.at(declaration.template_parameters.index()).parameters;
    std::vector<TemplateArgument> constructor_arguments_for_substitution = class_arguments;
    std::vector<frontend::ast::TemplateParameterList::Parameter> constructor_parameters_for_substitution = owner_template_parameters;
    constructor_parameters_for_substitution.insert(constructor_parameters_for_substitution.end(),
        constructor_parameters.begin(), constructor_parameters.end());
    const auto& parameter_list = context.parameter_lists.at(constructor.parameters.index());

    Type address_type = type;
    if (address_type.pointer_depth == std::numeric_limits<u32>::max()) {
        return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, span,
                                           "local pointer depth exceeds the representable range"});
    }
    ++address_type.pointer_depth;
    const Value::ID address = make_value(build, address_type, span);
    Function::Instruction allocation{};
    allocation.kind = Function::Instruction::Kind::Allocate;
    allocation.result = address;
    allocation.type = address_type;
    allocation.operand_type = type;
    allocation.span = span;
    append_instruction(build, std::move(allocation));

    std::vector<Value::ID> arguments;
    arguments.reserve(constructor_arguments.size() + 1);
    arguments.push_back(address);
    for (usize index = 0; index < constructor_arguments.size(); ++index) {
        auto parameter_type = [&] {
            LookupGuard guard(instantiation_lookup, constructor_parameters_for_substitution.empty() ? SourceSpan{} : usage_lookup(span));
            return resolve_type(parameter_list.types[index],
                TypeSubstitution{constructor_arguments_for_substitution, constructor_parameters_for_substitution, declaration.id}, constructor.span);
        }();
        if (!parameter_type) {
            return std::unexpected(parameter_type.error());
        }
        Value::ID argument{};
        if (index == 0 && elided_value) {
            argument = elided_value;
        } else {
            auto lowered_argument = lower_expression(build, constructor_arguments[index], *parameter_type);
            if (!lowered_argument) {
                return std::unexpected(lowered_argument.error());
            }
            argument = *lowered_argument;
        }
        if (build.value_types.at(argument) != *parameter_type) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError,
                constructor_arguments[index].span, "constructor argument has the wrong type"});
        }
        arguments.push_back(argument);
    }

    InstanceKey key{};
    key.declaration = {context.declarations.kind<frontend::ast::decl::Function>(),
        frontend::ast::Declaration::Index{static_cast<u32>(constructors.front().index() + 1)}};
    key.owner_arguments = class_arguments;
    key.definition_lookup = {constructor.span.file, constructor.span.offset};
    const auto [request, inserted] = request_instance(std::move(key), span);
    static_cast<void>(inserted);
    const Function::ID callee = ensure_function_slot(request);
    auto constructed = emit_constructor_call(build, constructor,
        TypeSubstitution{constructor_arguments_for_substitution, constructor_parameters_for_substitution, declaration.id},
        callee, std::move(arguments), builtin_type(frontend::Token::Kind::kw_void), false, span);
    if (!constructed) return std::unexpected(constructed.error());

    build.scopes.back().push_back(LocalBinding{variable.name, {}, address, type});
    describe_local(build.scopes.back().back(), span, core::SemanticKind::variable);
    return {};
}

} // namespace intermediate
