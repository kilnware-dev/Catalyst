#include "intermediate/ir/body_verifier.hpp"

#include <iostream>
#include <string_view>

namespace {

    bool has_issue(const intermediate::ir::FunctionBodyVerificationReport& report, std::string_view expected) {
        for (const auto& issue : report.issues) {
            if (issue.message.find(expected) != std::string::npos) {
                return true;
            }
        }
        return false;
    }

    intermediate::ir::Program make_program() {
        using namespace intermediate::ir;
        Program program;
        Type type;
        type.kind = TypeKind::builtin;
        type.builtin = core::BuiltinType::i32;
        program.intern_type(std::move(type));
        FunctionInstance instance;
        instance.id = FunctionInstance::ID{1};
        program.function_instances.push_back(std::move(instance));
        return program;
    }

    intermediate::ir::Value::ID add_value(intermediate::ir::FunctionBody& body, intermediate::ir::Type::ID type) {
        using namespace intermediate::ir;
        const Value::ID id{static_cast<u32>(body.values.size() + 1)};
        body.values.push_back(Value{.id = id, .type = type});
        return id;
    }

} // namespace

int main() {
    using namespace intermediate;
    using namespace intermediate::ir;

    Program program = make_program();
    Type second_type_record;
    second_type_record.kind = TypeKind::builtin;
    second_type_record.builtin = core::BuiltinType::i64;
    const Type::ID second_type = program.intern_type(std::move(second_type_record));
    const Type::ID first_type = program.types.front().id;
    const Expr::ID shared_occurrence{Expr::Kind{1}, Expr::Index{1}};
    SemanticFactContext first_context;
    first_context.owner_declaration = FunctionDecl::ID{1};
    first_context.function_arguments = {first_type};
    SemanticFactContext second_context = first_context;
    second_context.function_arguments = {second_type};
    program.set_expression_type(shared_occurrence, first_context, first_type, ExpressionDiscardability::may_be_discarded);
    program.set_expression_type(shared_occurrence, second_context, second_type, ExpressionDiscardability::requires_explicit_discard);
    if (program.find_typed_expression(shared_occurrence, first_context) == nullptr ||
        program.find_typed_expression(shared_occurrence, first_context)->type != first_type ||
        program.find_typed_expression(shared_occurrence, second_context) == nullptr ||
        program.find_typed_expression(shared_occurrence, second_context)->type != second_type) {
        std::cerr << "typed semantic facts must remain distinct across specialization contexts\n";
        return 1;
    }

    FunctionBody body;
    body.function = FunctionInstance::ID{1};
    body.entry = BasicBlock::ID{1};
    body.stage = FunctionBody::Stage::cleanup_elaborated;
    const Type::ID cleanup_type = program.types.front().id;
    body.values.push_back(Value{.id = Value::ID{1}, .type = cleanup_type});
    BasicBlock cleanup_entry;
    cleanup_entry.id = BasicBlock::ID{1};
    cleanup_entry.instructions.push_back({{}, BasicBlock::Instruction::Constant{Value::ID{1}, {}}});
    cleanup_entry.terminator.control = BasicBlock::Terminator::Unreachable{};
    body.blocks.push_back(std::move(cleanup_entry));
    body.cleanup_boundaries.push_back(CleanupBoundary{
        .id = CleanupBoundary::ID{1},
        .kind = CleanupBoundary::Kind::full_expression_completion,
        .entry = CleanupProgramPoint{BasicBlock::ID{1}, 0},
        .exits = {CleanupProgramPoint{BasicBlock::ID{1}, 1}},
    });
    body.cleanup_obligations.push_back(CleanupObligation{
        .id = CleanupObligation::ID{1},
        .boundary = CleanupBoundary::ID{1},
        .due_condition = CleanupObligation::ActiveAtBoundaryExit{},
        .action = CleanupObligation::ExpireTemporaryReference{Value::ID{1}},
        .ordering = CleanupOrderingEvent{CleanupOrderingGroup::temporary_reference_creation, CleanupProgramPoint{BasicBlock::ID{1}, 1}},
    });

    const FunctionBodyVerificationReport report = verify_function_body_structure(program, body);
    if (report.verified_stage != FunctionBody::Stage::cleanup_elaborated ||
        !has_issue(report, "still contains pending cleanup obligations")) {
        std::cerr << "cleanup-elaborated IR must not retain pending cleanup obligations\n";
        return 1;
    }

    FunctionBody mismatched_cleanup = body;
    mismatched_cleanup.stage = FunctionBody::Stage::source_lowered;
    mismatched_cleanup.cleanup_obligations.front().ordering.group = CleanupOrderingGroup::temporary_reference_parameter_binding;
    const FunctionBodyVerificationReport mismatched_cleanup_report = verify_function_body_structure(program, mismatched_cleanup);
    if (!has_issue(mismatched_cleanup_report, "not defined for its boundary kind")) {
        std::cerr << "cleanup ordering groups must match their semantic boundary\n";
        return 1;
    }

    {
        Program invalid_program = make_program();
        FunctionBody invalid;
        invalid.function = FunctionInstance::ID{1};
        invalid.entry = BasicBlock::ID{1};
        const Type::ID type = invalid_program.types.front().id;
        const Value::ID used_before_definition = add_value(invalid, type);
        const Value::ID result = add_value(invalid, type);
        BasicBlock block;
        block.id = BasicBlock::ID{1};
        block.instructions.push_back({{}, BasicBlock::Instruction::Unary{result, frontend::Token::Kind::punc_minus, used_before_definition}});
        block.instructions.push_back({{}, BasicBlock::Instruction::Constant{used_before_definition, {}}});
        block.terminator.control = BasicBlock::Terminator::Return{result};
        invalid.blocks.push_back(std::move(block));

        const auto invalid_report = verify_function_body_structure(invalid_program, invalid);
        if (!has_issue(invalid_report, "does not precede its use in the same basic block")) {
            std::cerr << "SSA definitions must precede same-block uses\n";
            return 1;
        }
    }

    {
        Program invalid_program = make_program();
        FunctionBody invalid;
        invalid.function = FunctionInstance::ID{1};
        invalid.entry = BasicBlock::ID{1};
        const Type::ID type = invalid_program.types.front().id;
        const Value::ID condition = add_value(invalid, type);
        const Value::ID branch_value = add_value(invalid, type);
        const Value::ID merged_value = add_value(invalid, type);

        BasicBlock entry;
        entry.id = BasicBlock::ID{1};
        entry.instructions.push_back({{}, BasicBlock::Instruction::Constant{condition, {}}});
        entry.terminator.control = BasicBlock::Terminator::ConditionalBranch{condition, BasicBlock::ID{2}, {}, BasicBlock::ID{3}, {}};

        BasicBlock left;
        left.id = BasicBlock::ID{2};
        left.instructions.push_back({{}, BasicBlock::Instruction::Constant{branch_value, {}}});
        left.terminator.control = BasicBlock::Terminator::Branch{BasicBlock::ID{4}, {}};

        BasicBlock right;
        right.id = BasicBlock::ID{3};
        right.terminator.control = BasicBlock::Terminator::Branch{BasicBlock::ID{4}, {}};

        BasicBlock merge;
        merge.id = BasicBlock::ID{4};
        merge.instructions.push_back({{}, BasicBlock::Instruction::Unary{merged_value, frontend::Token::Kind::punc_minus, branch_value}});
        merge.terminator.control = BasicBlock::Terminator::Return{merged_value};

        invalid.blocks = {std::move(entry), std::move(left), std::move(right), std::move(merge)};
        const auto invalid_report = verify_function_body_structure(invalid_program, invalid);
        if (!has_issue(invalid_report, "does not dominate its use")) {
            std::cerr << "SSA definitions from one branch must not be used after a non-dominated join\n";
            return 1;
        }
    }

    {
        Program invalid_program = make_program();
        Type wide_type;
        wide_type.kind = TypeKind::builtin;
        wide_type.builtin = core::BuiltinType::i64;
        const Type::ID wide = invalid_program.intern_type(std::move(wide_type));
        const Type::ID narrow = invalid_program.types.front().id;

        FunctionBody invalid;
        invalid.function = FunctionInstance::ID{1};
        invalid.entry = BasicBlock::ID{1};
        const Value::ID loaded = add_value(invalid, wide);
        invalid.storages.push_back(Storage{.id = Storage::ID{1}, .type = narrow});
        invalid.places.push_back(Place{.id = Place::ID{1}, .storage = Storage::ID{1}, .type = narrow});
        BasicBlock block;
        block.id = BasicBlock::ID{1};
        block.instructions.push_back({{}, BasicBlock::Instruction::Load{loaded, Place::ID{1}}});
        block.terminator.control = BasicBlock::Terminator::Return{loaded};
        invalid.blocks.push_back(std::move(block));

        const auto invalid_report = verify_function_body_structure(invalid_program, invalid);
        if (!has_issue(invalid_report, "Load result type does not match")) {
            std::cerr << "typed loads must preserve the place type\n";
            return 1;
        }
    }
    return 0;
}
