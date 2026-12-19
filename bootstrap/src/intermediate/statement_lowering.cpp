#include "intermediate/statement_lowering.hpp"
#include "intermediate/ast_lowerer.hpp"

#include "frontend/ast/decl/variable.hpp"
#include "frontend/ast/expr/binary.hpp"
#include "frontend/ast/expr/unary.hpp"
#include "frontend/ast/stmt/block.hpp"
#include "frontend/ast/stmt/declaration.hpp"
#include "frontend/ast/stmt/return.hpp"
#include "frontend/ast/stmt/expression.hpp"
#include "frontend/ast/stmt/conditional.hpp"
#include "frontend/ast/stmt/discard.hpp"
#include "frontend/ast/stmt/for.hpp"
#include "frontend/ast/stmt/loop_control.hpp"

namespace intermediate {

// Only the outermost expression grants implicit discard permission. The AST
// already removes grouping parentheses; a nested marked call grants nothing.
core::Result<void> ast_lowerer::lower_unused_expression(FunctionBuild& build, frontend::ast::Expression::ID expression) {
    auto value = lower_expression(build, expression);
    if (!value) return std::unexpected(value.error());
    if (!*value || is_void_type(build.value_types.at(*value))) return {};

    using K = frontend::Token::Kind;
    using namespace frontend::ast;
    if (expression.kind == context.expressions.kind<expr::New>()) return {};
    if (expression.kind == context.expressions.kind<expr::Call>() &&
        build.discardable_calls.contains(*value)) return destroy_unused_value(build, *value, expression.span);
    if (expression.kind == context.expressions.kind<expr::Unary>()) {
        const auto op = context.expressions.get<expr::Unary>(expression).operation;
        if (op == K::punc_plusplus || op == K::punc_minusminus) return {};
    }
    if (expression.kind == context.expressions.kind<expr::Binary>()) {
        const auto op = context.expressions.get<expr::Binary>(expression).operation;
        switch (op) {
        case K::punc_equal: case K::punc_plusequal: case K::punc_minusequal:
        case K::punc_starequal: case K::punc_slashequal: case K::punc_percentequal:
        case K::punc_ampersandequal: case K::punc_pipeequal: case K::punc_caretequal:
        case K::punc_lchevron_lchevron_equal: case K::punc_rchevron_rchevron_equal:
            return {};
        default: break;
        }
    }
    return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span,
        "unused non-void result; use 'discard' to explicitly ignore it"});
}

core::Result<void> ast_lowerer::emit_return(FunctionBuild& build, Value::ID value, SourceSpan span, usize failure_index) {
    if (!build.failure_types.empty()) {
        const auto wrapped = make_value(build, build.function.return_type, span);
        Function::Instruction construct{};
        construct.kind = Function::Instruction::Kind::MakeResult;
        construct.result = wrapped;
        construct.type = build.function.return_type;
        construct.result_alternative_index = failure_index;
        construct.span = span;
        if (value) construct.arguments.push_back(value);
        append_instruction(build, std::move(construct));
        value = wrapped;
    }
    auto cleanup = lower_scope_destruction(build, 0, span);
    if (!cleanup) return cleanup;
    if (failure_index) {
        // Only subobjects whose initialization completed are alive on this
        // path. Never invoke the failed complete object's destructor.
        for (auto member = build.constructed_members.rbegin(); member != build.constructed_members.rend(); ++member) {
            auto destroyed = destroy_object(build, member->type, member->address, span);
            if (!destroyed) return destroyed;
        }
    }
    auto& terminator = build.function.blocks.at(build.current_block.index()).terminator;
    terminator.kind = Function::BasicBlock::Terminator::Kind::Return;
    terminator.value = value;
    terminator.span = span;
    build.function.has_return = true;
    return {};
}

core::Result<void> ast_lowerer::lower_raise(FunctionBuild& build, frontend::ast::Expression::ID expression, SourceSpan span) {
    auto value = lower_expression(build, expression);
    if (!value) return std::unexpected(value.error());
    if (!*value) return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "raise requires a payload"});
    const auto type = build.value_types.at(*value);
    const auto it = std::find(build.failure_types.begin(), build.failure_types.end(), type);
    if (it == build.failure_types.end())
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "raised payload is not in the enclosing function failure set"});
    return emit_return(build, *value, span, static_cast<usize>(it - build.failure_types.begin()) + 1);
}

core::Result<void> ast_lowerer::lower_return(FunctionBuild& build, frontend::ast::Expression::ID expression, SourceSpan span) {
    const ClassDefinition* result_definition = program.find(build.ordinary_return_type.class_type);
    if (result_definition != nullptr && result_definition->result_type) {
        const std::vector<Type> result_alternatives = result_definition->result_alternatives;
        usize alternative_index = result_alternatives.size();
        Value::ID operand{};

        if (expression.kind && expression.index) {
            // Prefer a reference alternative only for a matching designation. The
            // ordinary value alternative is still selected by its semantic type.
            Type reference_target{};
            LValue designation{};
            const bool has_reference_alternative = std::any_of(result_alternatives.begin(), result_alternatives.end(), [](Type type) { return type.reference_access != 0; });
            if (has_reference_alternative && expression.kind == context.expressions.kind<frontend::ast::expr::Reference>()) {
                auto info = inspect_argument(build, expression);
                if (!info) return std::unexpected(info.error());
                designation = info->location;
            } else if (has_reference_alternative && (expression.kind == context.expressions.kind<frontend::ast::expr::Subscript>() ||
                       expression.kind == context.expressions.kind<frontend::ast::expr::MemberAccess>())) {
                auto location = lower_lvalue(build, expression);
                if (!location) return std::unexpected(location.error());
                designation = *location;
            }
            if (designation.address) {
                for (Type candidate : result_alternatives) {
                    if (!candidate.reference_access) continue;
                    Type designated = candidate;
                    --designated.pointer_depth;
                    designated.reference_access = 0;
                    if (designated != designation.type || (designation.readonly && candidate.reference_access == 2)) continue;
                    if (reference_target.reference_access)
                        return std::unexpected(core::Error{core::ErrorCode::AmbiguousSyntax, expression.span, "designation matches multiple reference result alternatives"});
                    reference_target = candidate;
                }
            }
            core::Result<Value::ID> value;
            if (reference_target.reference_access) {
                value = qualify_reference(build, designation.address, reference_target, expression.span);
            } else if (designation.address) {
                // A designation already evaluated above must not be evaluated again.
                const auto loaded = make_value(build, designation.type, expression.span);
                Function::Instruction load{};
                load.kind = Function::Instruction::Kind::Load;
                load.type = designation.type; load.result = loaded;
                load.arguments = {designation.address}; load.span = expression.span;
                append_instruction(build, std::move(load));
                value = loaded;
            } else {
                value = lower_expression(build, expression);
            }
            if (!value) {
                return std::unexpected(value.error());
            }

            const Type value_type = build.value_types.at(*value);
            for (usize index = 0; index < result_alternatives.size(); ++index) {
                if (result_alternatives[index] == value_type) {
                    if (alternative_index != result_alternatives.size()) {
                        return std::unexpected(core::Error{core::ErrorCode::AmbiguousSyntax,
                            expression.span, "returned value matches multiple result alternatives"});
                    }
                    alternative_index = index;
                }
            }
            operand = *value;
        } else {
            for (usize index = 0; index < result_alternatives.size(); ++index) {
                if (is_void_type(result_alternatives[index])) {
                    if (alternative_index != result_alternatives.size()) {
                        return std::unexpected(core::Error{core::ErrorCode::AmbiguousSyntax, span,
                                                           "void matches multiple result alternatives"});
                    }
                    alternative_index = index;
                }
            }
        }

        if (alternative_index == result_alternatives.size()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                "returned value does not select an alternative of the function result type"});
        }

        const Value::ID result = make_value(build, build.ordinary_return_type, span);
        Function::Instruction construct{};
        construct.kind = Function::Instruction::Kind::MakeResult;
        construct.result = result;
        construct.type = build.ordinary_return_type;
        construct.span = span;
        construct.result_alternative_index = alternative_index;
        if (operand) {
            construct.arguments.push_back(operand);
        }
        append_instruction(build, std::move(construct));

        return emit_return(build, result, span);
    }

    if (!expression.kind || !expression.index) {
        if (!is_void_type(build.ordinary_return_type)) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "return value required here"});
        }

        return emit_return(build, {}, span);
    }
    if (is_void_type(build.ordinary_return_type)) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "void function cannot return a value"});
    }

    auto value = lower_expression(build, expression, build.ordinary_return_type);
    if (!value) {
        return std::unexpected(value.error());
    }

    const Type returned_type = build.value_types.at(*value);
    if (returned_type != build.ordinary_return_type) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, expression.span, "returned value has the wrong type: expected " + diagnostic_type(build.ordinary_return_type) + ", got " + diagnostic_type(returned_type)});
    }

    return emit_return(build, *value, span);
}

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

        auto cleanup = lower_scope_destruction(build, build.loop_targets.back().scope_depth, statement_id.span);
        if (!cleanup) {
            return cleanup;
        }
        auto& terminator = build.function.blocks.at(build.current_block.index()).terminator;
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
        return returned.raised ? lower_raise(build, returned.expression, statement_id.span) : lower_return(build, returned.expression, statement_id.span);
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
        if (expected_type.reference_access) {
            if (!variable.initializer.kind || !variable.initializer.index || variable.has_constructor_initializer)
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, statement_id.span, "reference requires an initializer"});
            auto address = bind_reference(build, variable.initializer, expected_type);
            if (!address) return std::unexpected(address.error());
            Type designated = expected_type;
            designated.reference_access = 0;
            --designated.pointer_depth;
            build.scopes.back().push_back(LocalBinding{variable.name, {}, *address, designated, false, true, expected_type.reference_access == 1});
            describe_local(build.scopes.back().back(), statement_id.span, core::SemanticKind::variable);
            return {};
        }
        if (variable.has_constructor_initializer || !variable.initializer.kind || !variable.initializer.index) {
            if (expected_type == Type{}) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, statement_id.span,
                                                   "construction requires an explicit type"});
            }
            auto constructed = lower_object_construction(build, variable, expected_type, statement_id.span);
            if (constructed && variable.type) {
                if (const auto* syntax = type_syntax(variable.type); syntax && syntax->qualifier == frontend::Token::Kind::kw_const)
                    build.scopes.back().back().readonly = true;
            }
            return constructed;
        }

        if (expected_type != Type{}) {
            const ClassDefinition* definition = program.find(expected_type.class_type);
            if (expected_type.pointer_depth == 0 && definition != nullptr && definition->builtin_type == frontend::Token::Kind::none) {
                auto constructed = lower_object_construction(build, variable, expected_type, statement_id.span);
            if (constructed && variable.type) {
                if (const auto* syntax = type_syntax(variable.type); syntax && syntax->qualifier == frontend::Token::Kind::kw_const)
                    build.scopes.back().back().readonly = true;
            }
            return constructed;
            }
        }

        auto value = lower_expression(build, variable.initializer, expected_type);
        if (!value) {
            return std::unexpected(value.error());
        }

        const Type value_type = build.value_types.at(*value);

        if (expected_type != Type{} && value_type != expected_type) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, variable.initializer.span, "initializer has the wrong type: expected " + diagnostic_type(expected_type) + ", got " + diagnostic_type(value_type)});
        }

        auto local = allocate_local(build, variable.name, value_type, *value, statement_id.span);
        if (!local) {
            return std::unexpected(local.error());
        }
        if (const auto* syntax = type_syntax(variable.type); syntax && syntax->qualifier == frontend::Token::Kind::kw_const)
            build.scopes.back().back().readonly = true;
        return {};
    }
    if (statement_id.kind == expression_kind) {
        const auto& statement = context.statements.get<frontend::ast::stmt::Expression>(statement_id);
        return lower_unused_expression(build, statement.expression);
    }
    if (statement_id.kind == discard_kind) {
        const auto& statement = context.statements.get<frontend::ast::stmt::Discard>(statement_id);
        if (statement.expression.kind == context.expressions.kind<frontend::ast::expr::Unary>()) {
            const auto& unary = context.expressions.get<frontend::ast::expr::Unary>(statement.expression);
            if (unary.operation == frontend::Token::Kind::punc_dollar) {
                auto source = relocate_location(build, unary.operand);
                if (!source) return std::unexpected(source.error());
                if (statement.abandon) return {};
                return destroy_object(build, source->type, source->address, statement.expression.span);
            }
        }
        if (statement.abandon)
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, statement.expression.span,
                "abandon requires a responsibility-bearing temporary reference"});
        auto value = lower_expression(build, statement.expression);
        if (!value) {
            return std::unexpected(value.error());
        }
        if (statement.expression.kind == context.expressions.kind<frontend::ast::expr::Call>() ||
            statement.expression.kind == context.expressions.kind<frontend::ast::expr::ResultDispatch>())
            return destroy_unused_value(build, *value, statement.expression.span);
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

