#include "intermediate/result_dispatch_lowering.hpp"

#include <utility>

namespace intermediate {

core::Result<Value::ID> ast_lowerer::lower_result_payload(FunctionBuild& build, Value::ID result,
    Type result_type, usize alternative_index, SourceSpan span) {
    const ClassDefinition* definition = program.find(result_type.class_type);
    if (definition == nullptr || !definition->result_type || alternative_index >= definition->result_alternatives.size()) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                           "result value has an invalid alternative"});
    }

    const Type payload_type = definition->result_alternatives[alternative_index];
    if (is_void_type(payload_type)) {
        return Value::ID{};
    }

    const Value::ID payload = make_value(build, payload_type, span);
    Function::Instruction extract{};
    extract.kind = Function::Instruction::Kind::ResultPayload;
    extract.result = payload;
    extract.type = payload_type;
    extract.operand_type = result_type;
    extract.result_alternative_index = alternative_index;
    extract.arguments.push_back(result);
    extract.span = span;
    append_instruction(build, std::move(extract));
    return payload;
}

core::Result<void> ast_lowerer::propagate_result_alternative(FunctionBuild& build, Value::ID result,
    Type result_type, usize alternative_index, SourceSpan span) {
    const ClassDefinition* source_definition = program.find(result_type.class_type);
    const ClassDefinition* function_result = program.find(build.function.return_type.class_type);
    if (source_definition == nullptr || function_result == nullptr || !source_definition->result_type ||
        !function_result->result_type || alternative_index >= source_definition->result_alternatives.size()) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                           "result propagation requires result types"});
    }

    const Type payload_type = source_definition->result_alternatives[alternative_index];
    usize destination_index = function_result->result_alternatives.size();
    for (usize index = 0; index < function_result->result_alternatives.size(); ++index) {
        if (function_result->result_alternatives[index] == payload_type) {
            if (destination_index != function_result->result_alternatives.size()) {
                return std::unexpected(core::Error{core::ErrorCode::AmbiguousSyntax, span,
                                                   "propagated error matches multiple function result alternatives"});
            }
            destination_index = index;
        }
    }

    if (destination_index == function_result->result_alternatives.size()) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                           "function result cannot propagate this error alternative"});
    }

    auto payload = lower_result_payload(build, result, result_type, alternative_index, span);
    if (!payload) {
        return std::unexpected(payload.error());
    }

    const Value::ID wrapped = make_value(build, build.function.return_type, span);
    Function::Instruction construct{};
    construct.kind = Function::Instruction::Kind::MakeResult;
    construct.result = wrapped;
    construct.type = build.function.return_type;
    construct.result_alternative_index = destination_index;
    construct.span = span;
    if (*payload) {
        construct.arguments.push_back(*payload);
    }
    append_instruction(build, std::move(construct));

    Function::BasicBlock::Terminator& terminator = build.function.blocks.at(build.current_block.index()).terminator;
    terminator.kind = Function::BasicBlock::Terminator::Kind::Return;
    terminator.value = wrapped;
    terminator.span = span;
    build.function.has_return = true;
    return {};
}

core::Result<Value::ID> ast_lowerer::lower_result_dispatch(FunctionBuild& build,
    const frontend::ast::expr::ResultDispatch& dispatch, SourceSpan span) {
    auto result = lower_expression(build, dispatch.operand);
    if (!result) {
        return std::unexpected(result.error());
    }

    const Type source_type = build.value_types.at(*result);
    const ClassDefinition* source_definition = program.find(source_type.class_type);
    if (source_type.pointer_depth != 0 || source_definition == nullptr || !source_definition->result_type) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                           "result dispatch requires a result value"});
    }

    const std::vector<Type> alternatives = source_definition->result_alternatives;
    if (alternatives.empty()) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                           "result type has no alternatives"});
    }

    const Function::BasicBlock::ID origin = build.current_block;
    const Function::BasicBlock::ID continuation = add_block(build);
    build.current_block = origin;

    if (dispatch.kind == frontend::ast::expr::ResultDispatch::Alternative) {
        auto target = resolve_type(dispatch.target,
            TypeSubstitution{build.template_arguments, build.template_parameters, build.owner_class}, span);
        if (!target) {
            return std::unexpected(target.error());
        }

        usize target_index = alternatives.size();
        for (usize index = 0; index < alternatives.size(); ++index) {
            if (alternatives[index] == *target) {
                if (target_index != alternatives.size()) {
                    return std::unexpected(core::Error{core::ErrorCode::AmbiguousSyntax, span,
                                                       "result dispatch target matches multiple alternatives"});
                }
                target_index = index;
            }
        }
        if (target_index == alternatives.size()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                               "result dispatch target is not an alternative"});
        }

        for (usize index = 0; index < alternatives.size(); ++index) {
            if (index + 1 == alternatives.size()) {
                if (index == target_index) {
                    break;
                }
                auto propagated = propagate_result_alternative(build, *result, source_type, index, span);
                if (!propagated) {
                    return std::unexpected(propagated.error());
                }
                break;
            }

            const Function::BasicBlock::ID matched = add_block(build);
            const Function::BasicBlock::ID next = add_block(build);
            const Function::BasicBlock::ID test = build.current_block;
            build.current_block = test;
            const Value::ID condition = make_value(build, builtin_type(frontend::Token::Kind::kw_bool), span);
            Function::Instruction check{};
            check.kind = Function::Instruction::Kind::ResultAlternativeCheck;
            check.result = condition;
            check.type = builtin_type(frontend::Token::Kind::kw_bool);
            check.operand_type = source_type;
            check.result_alternative_index = index;
            check.arguments.push_back(*result);
            check.span = span;
            append_instruction(build, std::move(check));
            Function::BasicBlock::Terminator& branch = build.function.blocks.at(test.index()).terminator;
            branch.kind = Function::BasicBlock::Terminator::Kind::ConditionalBranch;
            branch.condition = condition;
            branch.target = matched;
            branch.alternate_target = next;
            branch.span = span;

            build.current_block = matched;
            if (index == target_index) {
                auto payload = lower_result_payload(build, *result, source_type, index, span);
                if (!payload) {
                    return std::unexpected(payload.error());
                }
                build.function.blocks.at(matched.index()).terminator.kind = Function::BasicBlock::Terminator::Kind::Branch;
                build.function.blocks.at(matched.index()).terminator.target = continuation;
                build.function.blocks.at(matched.index()).terminator.span = span;
            } else {
                auto propagated = propagate_result_alternative(build, *result, source_type, index, span);
                if (!propagated) {
                    return std::unexpected(propagated.error());
                }
            }
            build.current_block = next;
        }

        if (target_index == alternatives.size() - 1) {
            auto payload = lower_result_payload(build, *result, source_type, target_index, span);
            if (!payload) {
                return std::unexpected(payload.error());
            }
            build.function.blocks.at(build.current_block.index()).terminator.kind = Function::BasicBlock::Terminator::Kind::Branch;
            build.function.blocks.at(build.current_block.index()).terminator.target = continuation;
            build.function.blocks.at(build.current_block.index()).terminator.span = span;
            build.current_block = continuation;
            return *payload;
        }

        build.current_block = continuation;
        if (is_void_type(*target)) {
            return Value::ID{};
        }
        return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, span,
                                           "non-void result dispatch values need a merge value"});
    }

    if (dispatch.branches.size() != alternatives.size()) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                           "result dispatch must handle every alternative exactly once"});
    }

    std::vector<usize> branch_for_alternative(alternatives.size(), dispatch.branches.size());
    for (usize branch_index = 0; branch_index < dispatch.branches.size(); ++branch_index) {
        auto branch_type = resolve_type(dispatch.branches[branch_index].type,
            TypeSubstitution{build.template_arguments, build.template_parameters, build.owner_class},
            dispatch.branches[branch_index].span);
        if (!branch_type) {
            return std::unexpected(branch_type.error());
        }

        usize alternative_index = alternatives.size();
        for (usize index = 0; index < alternatives.size(); ++index) {
            if (alternatives[index] == *branch_type) {
                alternative_index = index;
                break;
            }
        }
        if (alternative_index == alternatives.size() || branch_for_alternative[alternative_index] != dispatch.branches.size()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, dispatch.branches[branch_index].span,
                                               "result dispatch branch is unknown or duplicated"});
        }
        branch_for_alternative[alternative_index] = branch_index;
    }

    for (usize alternative_index = 0; alternative_index < alternatives.size(); ++alternative_index) {
        const usize branch_index = branch_for_alternative[alternative_index];
        if (branch_index == dispatch.branches.size()) {
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
                                               "result dispatch is missing an alternative"});
        }

        const Function::BasicBlock::ID test = build.current_block;
        const bool has_following_alternative = alternative_index + 1 < alternatives.size();
        const Function::BasicBlock::ID matched = has_following_alternative ? add_block(build) : test;
        const Function::BasicBlock::ID next = has_following_alternative ? add_block(build) : Function::BasicBlock::ID{};
        if (alternative_index + 1 < alternatives.size()) {
            const Value::ID condition = make_value(build, builtin_type(frontend::Token::Kind::kw_bool), span);
            Function::Instruction check{};
            check.kind = Function::Instruction::Kind::ResultAlternativeCheck;
            check.result = condition;
            check.type = builtin_type(frontend::Token::Kind::kw_bool);
            check.operand_type = source_type;
            check.result_alternative_index = alternative_index;
            check.arguments.push_back(*result);
            check.span = span;
            append_instruction(build, std::move(check));
            Function::BasicBlock::Terminator& branch = build.function.blocks.at(test.index()).terminator;
            branch.kind = Function::BasicBlock::Terminator::Kind::ConditionalBranch;
            branch.condition = condition;
            branch.target = matched;
            branch.alternate_target = next;
            branch.span = span;
        }

        build.current_block = matched;
        const auto& branch_syntax = dispatch.branches[branch_index];
        auto payload = lower_result_payload(build, *result, source_type, alternative_index, branch_syntax.span);
        if (!payload) {
            return std::unexpected(payload.error());
        }
        build.scopes.emplace_back();
        if (branch_syntax.name && *payload) {
            build.scopes.back().push_back(LocalBinding{branch_syntax.name, *payload, {}, alternatives[alternative_index]});
        }

        if (branch_syntax.action == frontend::ast::expr::ResultDispatch::Raise) {
            auto raised = lower_expression(build, branch_syntax.expression);
            if (!raised) {
                return std::unexpected(raised.error());
            }

            const Type raised_type = build.value_types.at(*raised);
            const ClassDefinition* destination = program.find(build.function.return_type.class_type);
            usize destination_index = destination == nullptr ? 0 : destination->result_alternatives.size();
            if (destination != nullptr && destination->result_type) {
                for (usize index = 0; index < destination->result_alternatives.size(); ++index) {
                    if (destination->result_alternatives[index] == raised_type) {
                        destination_index = index;
                        break;
                    }
                }
            }
            if (destination == nullptr || !destination->result_type ||
                destination_index >= destination->result_alternatives.size()) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, branch_syntax.span,
                                                   "raised value is not an alternative of the function result"});
            }

            const Value::ID wrapped = make_value(build, build.function.return_type, branch_syntax.span);
            Function::Instruction construct{};
            construct.kind = Function::Instruction::Kind::MakeResult;
            construct.result = wrapped;
            construct.type = build.function.return_type;
            construct.result_alternative_index = destination_index;
            construct.arguments.push_back(*raised);
            construct.span = branch_syntax.span;
            append_instruction(build, std::move(construct));
            Function::BasicBlock::Terminator& terminator = build.function.blocks.at(matched.index()).terminator;
            terminator.kind = Function::BasicBlock::Terminator::Kind::Return;
            terminator.value = wrapped;
            terminator.span = branch_syntax.span;
            build.function.has_return = true;
        } else {
            if (branch_syntax.expression.kind || !is_void_type(alternatives[alternative_index])) {
                return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, branch_syntax.span,
                    "dispatch yield values require a merge value; only yield of void is supported"});
            }
            Function::BasicBlock::Terminator& terminator = build.function.blocks.at(matched.index()).terminator;
            terminator.kind = Function::BasicBlock::Terminator::Kind::Branch;
            terminator.target = continuation;
            terminator.span = branch_syntax.span;
        }
        build.scopes.pop_back();
        if (has_following_alternative) {
            build.current_block = next;
        }
    }

    build.current_block = continuation;
    return Value::ID{};
}

} // namespace intermediate
