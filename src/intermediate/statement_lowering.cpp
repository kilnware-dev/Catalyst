#include "intermediate/statement_lowering.hpp"
#include "intermediate/ast_lowerer.hpp"

#include "frontend/ast/decl/variable.hpp"
#include "frontend/ast/stmt/block.hpp"
#include "frontend/ast/stmt/declaration.hpp"
#include "frontend/ast/stmt/return.hpp"
#include "frontend/ast/stmt/expression.hpp"
#include "frontend/ast/stmt/conditional.hpp"
#include "frontend/ast/stmt/discard.hpp"
#include "frontend/ast/stmt/for.hpp"
#include "frontend/ast/stmt/loop_control.hpp"

namespace intermediate {

core::Result<void> ast_lowerer::lower_statement(FunctionBuild& build, frontend::ast::Statement::ID statement_id) {
    const auto block_kind = context.statements.kind<frontend::ast::stmt::Block>();
    const auto return_kind = context.statements.kind<frontend::ast::stmt::Return>();
    const auto declaration_kind = context.statements.kind<frontend::ast::stmt::Declaration>();
    const auto expression_kind = context.statements.kind<frontend::ast::stmt::Expression>();
    const auto conditional_kind = context.statements.kind<frontend::ast::stmt::Conditional>();
    const auto discard_kind = context.statements.kind<frontend::ast::stmt::Discard>();
    const auto for_kind = context.statements.kind<frontend::ast::stmt::For>();
    const auto break_kind = context.statements.kind<frontend::ast::stmt::Break>();
    const auto continue_kind = context.statements.kind<frontend::ast::stmt::Continue>();
    const auto while_kind = context.statements.kind<frontend::ast::stmt::While>();
    if (statement_id.kind == for_kind) {
        return lower_for_statement(build, statement_id);
    }
    if (statement_id.kind == while_kind) {
        return lower_while_statement(build, statement_id);
    }
    if (statement_id.kind == break_kind || statement_id.kind == continue_kind) {
        if (build.loop_targets.empty()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, statement_id.span,
                                               "loop control statement is not inside a loop"});
        }

        auto& terminator = build.function.blocks.at(build.current_block.index()).terminator;
        auto cleanup = lower_scope_destruction(build, build.loop_targets.back().scope_depth, statement_id.span);
        if (!cleanup) {
            return cleanup;
        }
        terminator.kind = Function::BasicBlock::Terminator::Kind::Branch;
        terminator.target = statement_id.kind == break_kind
            ? build.loop_targets.back().break_target : build.loop_targets.back().continue_target;
        terminator.span = statement_id.span;
        return {};
    }
    if (statement_id.kind == block_kind) {
        const auto& block = context.statements.get<frontend::ast::stmt::Block>(statement_id);
        const bool root_scope = build.root_block_pending;
        build.root_block_pending = false;
        if (!root_scope) {
            build.scopes.emplace_back();
        }

        for (frontend::ast::Statement::ID child : block.statements) {
            if (build.function.blocks.at(build.current_block.index()).terminator.kind !=
                Function::BasicBlock::Terminator::Kind::None) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, child.span, "unreachable statement after return"});
            }

            auto lowered = lower_statement(build, child);
            if (!lowered) {
                return lowered;
            }
        }

        if (build.function.blocks.at(build.current_block.index()).terminator.kind ==
            Function::BasicBlock::Terminator::Kind::None) {
            const usize scope_index = root_scope ? 0 : build.scopes.size() - 1;
            auto cleanup = lower_scope_destruction(build, scope_index, statement_id.span);
            if (!cleanup) {
                return cleanup;
            }
        }

        if (!root_scope) {
            build.scopes.pop_back();
        }

        return {};
    }
    if (statement_id.kind == return_kind) {
        const auto& returned = context.statements.get<frontend::ast::stmt::Return>(statement_id);
        const ClassDefinition* result_definition = program.find(build.function.return_type.class_type);
        if (result_definition != nullptr && result_definition->result_type) {
            const std::vector<Type> result_alternatives = result_definition->result_alternatives;
            usize alternative_index = result_alternatives.size();
            Value::ID operand{};

            if (returned.expression.kind && returned.expression.index) {
                auto value = lower_expression(build, returned.expression);
                if (!value) {
                    return std::unexpected(value.error());
                }

                const Type value_type = build.value_types.at(*value);
                for (usize index = 0; index < result_alternatives.size(); ++index) {
                    if (result_alternatives[index] == value_type) {
                        if (alternative_index != result_alternatives.size()) {
                            return std::unexpected(core::Error{core::ErrorCode::AmbiguousSyntax,
                                returned.expression.span, "returned value matches multiple result alternatives"});
                        }
                        alternative_index = index;
                    }
                }
                operand = *value;
            } else {
                for (usize index = 0; index < result_alternatives.size(); ++index) {
                    if (is_void_type(result_alternatives[index])) {
                        if (alternative_index != result_alternatives.size()) {
                            return std::unexpected(core::Error{core::ErrorCode::AmbiguousSyntax, statement_id.span,
                                                               "void matches multiple result alternatives"});
                        }
                        alternative_index = index;
                    }
                }
            }

            if (alternative_index == result_alternatives.size()) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, statement_id.span,
                    "returned value does not select an alternative of the function result type"});
            }

            const Value::ID result = make_value(build, build.function.return_type, statement_id.span);
            Function::Instruction construct{};
            construct.kind = Function::Instruction::Kind::MakeResult;
            construct.result = result;
            construct.type = build.function.return_type;
            construct.span = statement_id.span;
            construct.result_alternative_index = alternative_index;
            if (operand) {
                construct.arguments.push_back(operand);
            }
            append_instruction(build, std::move(construct));

            auto cleanup = lower_scope_destruction(build, 0, statement_id.span);
            if (!cleanup) {
                return cleanup;
            }

            build.function.has_return = true;
            auto& terminator = build.function.blocks.at(build.current_block.index()).terminator;
            terminator.kind = Function::BasicBlock::Terminator::Kind::Return;
            terminator.value = result;
            terminator.span = statement_id.span;
            return {};
        }

        if (!returned.expression.kind || !returned.expression.index) {
            if (!is_void_type(build.function.return_type)) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, statement_id.span, "return value required here"});
            }

            auto cleanup = lower_scope_destruction(build, 0, statement_id.span);
            if (!cleanup) {
                return cleanup;
            }
            build.function.has_return = true;
            auto& terminator = build.function.blocks.at(build.current_block.index()).terminator;
            terminator.kind = Function::BasicBlock::Terminator::Kind::Return;
            terminator.span = statement_id.span;
            return {};
        }
        if (is_void_type(build.function.return_type)) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, statement_id.span, "void function cannot return a value"});
        }

        auto value = lower_expression(build, returned.expression, build.function.return_type);
        if (!value) {
            return std::unexpected(value.error());
        }

        const Type returned_type = build.value_types.at(*value);
        if (returned_type != build.function.return_type) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, returned.expression.span, "returned value has the wrong type"});
        }

        auto cleanup = lower_scope_destruction(build, 0, statement_id.span);
        if (!cleanup) {
            return cleanup;
        }

        build.function.has_return = true;
        auto& terminator = build.function.blocks.at(build.current_block.index()).terminator;
        terminator.kind = Function::BasicBlock::Terminator::Kind::Return;
        terminator.value = *value;
        terminator.span = statement_id.span;
        return {};
    }
    if (statement_id.kind == declaration_kind) {
        const auto& statement = context.statements.get<frontend::ast::stmt::Declaration>(statement_id);
        if (statement.declaration.kind != context.declarations.kind<frontend::ast::decl::Variable>()) {
            return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, statement_id.span, "this declaration statement is not lowerable yet"});
        }

        const auto& variable = context.declarations.get<frontend::ast::decl::Variable>(statement.declaration);
        Type expected_type{};
        if (variable.type) {
            auto resolved = resolve_type(variable.type, TypeSubstitution{build.template_arguments, build.template_parameters, build.owner_class},
                                         statement_id.span);
            if (!resolved) {
                return std::unexpected(resolved.error());
            }

            expected_type = *resolved;
        }
        if (variable.has_constructor_initializer || !variable.initializer.kind || !variable.initializer.index) {
            if (expected_type == Type{}) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, statement_id.span,
                                                   "construction requires an explicit type"});
            }
            return lower_object_construction(build, variable, expected_type, statement_id.span);
        }

        if (expected_type != Type{}) {
            const ClassDefinition* definition = program.find(expected_type.class_type);
            if (definition != nullptr && definition->builtin_type == frontend::Token::Kind::none) {
                return lower_object_construction(build, variable, expected_type, statement_id.span);
            }
        }

        auto value = lower_expression(build, variable.initializer, expected_type);
        if (!value) {
            return std::unexpected(value.error());
        }

        const Type value_type = build.value_types.at(*value);

        if (expected_type != Type{} && value_type != expected_type) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, variable.initializer.span, "initializer has the wrong type"});
        }

        auto local = allocate_local(build, variable.name, value_type, *value, statement_id.span);
        if (!local) {
            return std::unexpected(local.error());
        }
        return {};
    }
    if (statement_id.kind == expression_kind) {
        const auto& statement = context.statements.get<frontend::ast::stmt::Expression>(statement_id);
        auto value = lower_expression(build, statement.expression);
        if (!value) {
            return std::unexpected(value.error());
        }

        return {};
    }
    if (statement_id.kind == discard_kind) {
        const auto& statement = context.statements.get<frontend::ast::stmt::Discard>(statement_id);
        auto value = lower_expression(build, statement.expression);
        if (!value) {
            return std::unexpected(value.error());
        }

        return {};
    }
    if (statement_id.kind == conditional_kind) {
        const auto& conditional = context.statements.get<frontend::ast::stmt::Conditional>(statement_id);
        auto condition = lower_expression(build, conditional.condition, builtin_type(frontend::Token::Kind::kw_bool));
        if (!condition) {
            return std::unexpected(condition.error());
        }
        if (build.value_types.at(*condition) != builtin_type(frontend::Token::Kind::kw_bool)) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, conditional.condition.span,
                                               "if condition must have type bool"});
        }

        const Function::BasicBlock::ID origin = build.current_block;
        const Function::BasicBlock::ID then_block = add_block(build);
        const Function::BasicBlock::ID else_block = conditional.else_branch.kind ? add_block(build) : Function::BasicBlock::ID{};
        const Function::BasicBlock::ID merge_block = add_block(build);
        auto& branch = build.function.blocks.at(origin.index()).terminator;
        branch.kind = Function::BasicBlock::Terminator::Kind::ConditionalBranch;
        branch.condition = *condition;
        branch.target = then_block;
        branch.alternate_target = conditional.else_branch.kind ? else_block : merge_block;
        branch.span = statement_id.span;

        build.function.has_return = false;
        build.current_block = then_block;
        auto then_result = lower_statement(build, conditional.then_branch);
        if (!then_result) {
            return then_result;
        }
        const bool then_returns = build.function.has_return;
        if (build.function.blocks.at(build.current_block.index()).terminator.kind ==
            Function::BasicBlock::Terminator::Kind::None) {
            build.function.blocks.at(build.current_block.index()).terminator = Function::BasicBlock::Terminator{
                .kind = Function::BasicBlock::Terminator::Kind::Branch,
                .target = merge_block,
                .span = statement_id.span};
        }

        bool else_returns = false;
        if (conditional.else_branch.kind) {
            build.function.has_return = false;
            build.current_block = else_block;
            auto else_result = lower_statement(build, conditional.else_branch);
            if (!else_result) {
                return else_result;
            }
            else_returns = build.function.has_return;
            if (build.function.blocks.at(build.current_block.index()).terminator.kind ==
                Function::BasicBlock::Terminator::Kind::None) {
                build.function.blocks.at(build.current_block.index()).terminator = Function::BasicBlock::Terminator{
                    .kind = Function::BasicBlock::Terminator::Kind::Branch,
                    .target = merge_block,
                    .span = statement_id.span};
            }
        }

        build.current_block = merge_block;
        build.function.has_return = conditional.else_branch.kind && then_returns && else_returns;
        if (build.function.has_return) {
            build.function.blocks.at(merge_block.index()).terminator.kind = Function::BasicBlock::Terminator::Kind::Unreachable;
        }
        return {};
    }
    return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, statement_id.span, "statement kind is not lowerable yet"});
}


} // namespace intermediate

