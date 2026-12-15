#include "intermediate/function_instance.hpp"
#include "intermediate/ast_lowerer.hpp"

#include <utility>

namespace intermediate {

core::Result<void> ast_lowerer::lower_instance(InstanceRequest::ID request) {
    const InstanceRequest queued = instantiator.get(request);
    const auto expected_kind = context.declarations.kind<frontend::ast::decl::Function>();
    const auto class_kind = context.declarations.kind<frontend::ast::decl::Class>();
    if (queued.key.declaration.kind == class_kind) {
        return ClassInstance::lower(*this, request);
    }

    if (queued.key.declaration.kind != expected_kind) {
        return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, {}, "this declaration kind cannot be instantiated by the IR"});
    }

    const frontend::ast::decl::Function::ID declaration_id{static_cast<u32>(queued.key.declaration.index.index() + 1)};
    const frontend::ast::decl::Function& declaration = function(declaration_id);
    const auto& template_parameters = context.template_parameter_lists.at(declaration.template_parameters.index()).parameters;
    const auto& parameter_list = context.parameter_lists.at(declaration.parameters.index());
    std::vector<frontend::ast::TemplateParameterList::Parameter> substitution_parameters;
    std::vector<TemplateArgument> substitution_arguments;
    std::vector<TemplateArgument> owner_arguments = queued.key.owner_arguments;
    if (declaration.owner_class) {
        const auto& class_declarations = context.declarations.pool<frontend::ast::decl::Class>();
        const frontend::ast::decl::Class& owner = class_declarations.at(declaration.owner_class.index());
        const auto& owner_parameters = context.template_parameter_lists.at(owner.template_parameters.index()).parameters;
        if (owner_arguments.size() != owner_parameters.size()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, declaration.span,
                "member function instance has an incorrect number of class template arguments"});
        }
        substitution_parameters.insert(substitution_parameters.end(), owner_parameters.begin(), owner_parameters.end());
        substitution_arguments.insert(substitution_arguments.end(), owner_arguments.begin(), owner_arguments.end());
    }
    substitution_parameters.insert(substitution_parameters.end(), template_parameters.begin(), template_parameters.end());
    substitution_arguments.insert(substitution_arguments.end(), queued.key.template_arguments.begin(),
                                  queued.key.template_arguments.end());
    const Function::ID function_id = ensure_function_slot(request);

    FunctionBuild build{};
    build.function.id = function_id;
    build.function.declaration = {expected_kind, queued.key.declaration.index, declaration.span};
    build.function.name = declaration.name;
    build.function.span = declaration.span;
    build.function.exported = declaration.exported;
    build.function.external = declaration.external;
    build.function.native_symbol = declaration.native_symbol;
    build.function.dynamic_import = declaration.dynamic_import;
    build.template_arguments = substitution_arguments;
    build.template_parameters = substitution_parameters;
    build.owner_class = declaration.owner_class;
    if (!declaration.external) {
        build.function.blocks.push_back(Function::BasicBlock{.id = Function::BasicBlock::ID{1}});
        build.current_block = Function::BasicBlock::ID{1};
        build.scopes.emplace_back();
    }
    if (queued.key.template_arguments.size() != template_parameters.size()) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, declaration.span, "incorrect template argument count for function instance"});
    }

    auto result_type = resolve_function_result(declaration,
        TypeSubstitution{build.template_arguments, build.template_parameters, declaration.owner_class}, declaration.span);
    if (!result_type) {
        return std::unexpected(result_type.error());
    }

    build.function.return_type = *result_type;
    build.function.parameters.reserve(parameter_list.types.size());

    usize parameter_offset = 0;
    if (declaration.has_receiver) {
        if (!declaration.owner_class) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, declaration.span,
                                               "an explicit object parameter requires a member function"});
        }

        const auto& class_declarations = context.declarations.pool<frontend::ast::decl::Class>();
        const frontend::ast::decl::Class& owner = class_declarations.at(declaration.owner_class.index());
        InstanceKey owner_key{};
        owner_key.declaration = {context.declarations.kind<frontend::ast::decl::Class>(),
            frontend::ast::Declaration::Index{static_cast<u32>(declaration.owner_class.index() + 1)}};
        owner_key.template_arguments = owner_arguments;
        owner_key.definition_lookup = {owner.span.file, owner.span.offset};
        const auto [owner_request, inserted] = instantiator.request(std::move(owner_key));
        static_cast<void>(inserted);
        const Class::ID owner_type = ensure_class_slot(owner_request);
        const Type receiver_type{owner_type, 1};
        const IdentifierTable::Symbol receiver_name = sources.identifier_table().intern("this");
        build.function.parameters.push_back({receiver_type, receiver_name, declaration.span});

        if (!declaration.external) {
            const Value::ID receiver = make_value(build, receiver_type, declaration.span);
            Function::Instruction parameter{};
            parameter.kind = Function::Instruction::Kind::Parameter;
            parameter.result = receiver;
            parameter.type = receiver_type;
            parameter.span = declaration.span;
            parameter.parameter_index = 0;
            append_instruction(build, std::move(parameter));
            auto local = allocate_local(build, receiver_name, receiver_type, receiver, declaration.span);
            if (!local) {
                return std::unexpected(local.error());
            }
        }

        parameter_offset = 1;
    }

    for (usize index = 0; index < parameter_list.types.size(); ++index) {
        auto parameter_type = resolve_type(parameter_list.types[index],
                                           TypeSubstitution{build.template_arguments, build.template_parameters, declaration.owner_class}, declaration.span);
        if (!parameter_type) {
            return std::unexpected(parameter_type.error());
        }

        const IdentifierTable::Symbol parameter_name = parameter_list.names[index];
        build.function.parameters.push_back({*parameter_type, parameter_name, declaration.span});
        if (!declaration.external) {
            const Value::ID value = make_value(build, *parameter_type, declaration.span);
            Function::Instruction instruction{};
            instruction.kind = Function::Instruction::Kind::Parameter;
            instruction.result = value;
            instruction.type = *parameter_type;
            instruction.span = declaration.span;
            instruction.parameter_index = index + parameter_offset;
            append_instruction(build, std::move(instruction));
            auto local = allocate_local(build, parameter_name, *parameter_type, value, declaration.span);
            if (!local) {
                return std::unexpected(local.error());
            }
        }
    }

    if (declaration.external) {
        program.functions.at(function_id.index()) = std::move(build.function);
        return {};
    }

    auto body = lower_statement(build, declaration.body);
    if (!body) {
        return body;
    }

    auto& exit_block = build.function.blocks.at(build.current_block.index());
    if (exit_block.terminator.kind == Function::BasicBlock::Terminator::Kind::None) {
        if (is_void_type(build.function.return_type)) {
            exit_block.terminator.kind = Function::BasicBlock::Terminator::Kind::Return;
            exit_block.terminator.span = declaration.span;
            build.function.has_return = true;
        } else {
            const ClassDefinition* result_definition = program.find(build.function.return_type.class_type);
            usize void_alternative = 0;
            if (result_definition != nullptr && result_definition->result_type) {
                while (void_alternative < result_definition->result_alternatives.size() &&
                       !is_void_type(result_definition->result_alternatives[void_alternative])) {
                    ++void_alternative;
                }
            }
            if (result_definition == nullptr || !result_definition->result_type ||
                void_alternative == result_definition->result_alternatives.size()) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, declaration.span,
                                                   "non-void function does not return a value"});
            }

            const Value::ID result = make_value(build, build.function.return_type, declaration.span);
            Function::Instruction instruction{};
            instruction.kind = Function::Instruction::Kind::MakeResult;
            instruction.result = result;
            instruction.type = build.function.return_type;
            instruction.result_alternative_index = void_alternative;
            instruction.span = declaration.span;
            append_instruction(build, std::move(instruction));
            exit_block.terminator.kind = Function::BasicBlock::Terminator::Kind::Return;
            exit_block.terminator.value = result;
            exit_block.terminator.span = declaration.span;
            build.function.has_return = true;
        }
    }


    program.functions.at(function_id.index()) = std::move(build.function);
    return {};
}


} // namespace intermediate

