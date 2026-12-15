#include "intermediate/lifetime_lowering.hpp"

#include "frontend/ast/decl/class.hpp"
#include "frontend/ast/decl/function.hpp"
#include "intermediate/ast_lowerer.hpp"

#include <utility>

namespace intermediate {

core::Result<void> lifetime_lowering::lower_scope_destruction(ast_lowerer& lowerer, FunctionBuild& build,
                                                               usize first_scope, SourceSpan span) {
    if (first_scope > build.scopes.size()) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                           "invalid lifetime scope range"});
    }

    for (usize scope_index = build.scopes.size(); scope_index > first_scope; --scope_index) {
        const auto& scope = build.scopes[scope_index - 1];
        for (auto binding = scope.rbegin(); binding != scope.rend(); ++binding) {
            if (!binding->address || binding->type.pointer_depth != 0 || binding->relocated) {
                continue;
            }

            const ClassDefinition* definition = lowerer.program.find(binding->type.class_type);
            if (definition == nullptr || definition->builtin_type != frontend::Token::Kind::none ||
                definition->result_type) {
                continue;
            }

            const auto& functions = lowerer.context.declarations.pool<frontend::ast::decl::Function>();
            frontend::ast::decl::Function::ID destructor_id{};
            for (frontend::ast::decl::Function::ID method_id : definition->methods) {
                const auto& method = functions.at(method_id.index());
                if (method.kind == frontend::ast::decl::Function::Kind::Destructor) {
                    destructor_id = method_id;
                    break;
                }
            }
            if (!destructor_id) {
                continue;
            }

            const auto& destructor = functions.at(destructor_id.index());
            InstanceKey key{};
            key.declaration = {lowerer.context.declarations.kind<frontend::ast::decl::Function>(),
                frontend::ast::Declaration::Index{static_cast<u32>(destructor_id.index() + 1)}};
            key.owner_arguments = definition->template_arguments;
            key.definition_lookup = {destructor.span.file, destructor.span.offset};
            const auto [request, inserted] = lowerer.instantiator.request(std::move(key));
            static_cast<void>(inserted);

            Function::Instruction call{};
            call.kind = Function::Instruction::Kind::Call;
            call.type = lowerer.builtin_type(frontend::Token::Kind::kw_void);
            call.span = span;
            call.callee = lowerer.ensure_function_slot(request);
            call.arguments.push_back(binding->address);
            lowerer.append_instruction(build, std::move(call));
        }
    }

    return {};
}

core::Result<void> ast_lowerer::lower_scope_destruction(FunctionBuild& build, usize first_scope, SourceSpan span) {
    return lifetime_lowering::lower_scope_destruction(*this, build, first_scope, span);
}

} // namespace intermediate
