#include "intermediate/ir/body_verifier.hpp"

#include <functional>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>

namespace intermediate::ir {
    namespace {

        template <typename Range, typename ID>
        const typename Range::value_type* find_owned(const Range& values, ID id) noexcept {
            if (!id) {
                return nullptr;
            }
            try {
                const usize index = id.index();
                if (index >= values.size() || values[index].id != id) {
                    return nullptr;
                }
                return &values[index];
            } catch (...) {
                return nullptr;
            }
        }

        template <typename Range, typename Issue>
        void verify_table(const Range& values, std::string_view name, Issue&& issue) {
            using ID = decltype(values.front().id);
            std::unordered_set<ID, typename ID::Hash> seen;
            for (usize index = 0; index < values.size(); ++index) {
                const auto& value = values[index];
                const core::SourceSpan span = [&] {
                    if constexpr (requires { value.source_span; }) {
                        return value.source_span;
                    } else {
                        return core::SourceSpan{};
                    }
                }();
                if (!value.id) {
                    issue(span, std::string(name) + " contains an invalid zero ID");
                    continue;
                }
                usize id_index = 0;
                try {
                    id_index = value.id.index();
                } catch (...) {
                    issue(span, std::string(name) + " contains an invalid ID");
                    continue;
                }
                if (id_index != index || !seen.insert(value.id).second) {
                    issue(span, std::string(name) + " IDs do not match their unique table positions");
                }
            }
        }

    } // namespace

    FunctionBodyVerificationReport verify_function_body_structure(const Program& program, const FunctionBody& body) {
        FunctionBodyVerificationReport report;
        const auto issue = [&](core::SourceSpan span, std::string message) { report.issues.push_back(VerificationIssue{span, std::move(message)}); };
        report.unsupported_checks = {"SSA definition uniqueness and dominance",
                                     "edge-sensitive constructor failure payload definitions",
                                     "per-operation type and ABI compatibility",
                                     "object lifetime and destruction-responsibility dataflow",
                                     "path-sensitive cleanup registration and cancellation balance",
                                     "backend readiness"};

        if (body.stage == FunctionBody::Stage::cleanup_elaborated && !body.cleanup_obligations.empty()) {
            issue({}, "Cleanup-elaborated function body still contains pending cleanup obligations");
        }

        verify_table(program.types, "type table", issue);
        verify_table(program.classes, "class table", issue);
        verify_table(program.concepts, "concept table", issue);
        verify_table(program.functions, "function table", issue);
        verify_table(program.function_instances, "function-instance table", issue);
        verify_table(body.values, "value table", issue);
        verify_table(body.storages, "storage table", issue);
        verify_table(body.places, "place table", issue);
        verify_table(body.cleanup_scopes, "cleanup-scope table", issue);
        verify_table(body.cleanup_obligations, "cleanup-obligation table", issue);
        verify_table(body.blocks, "basic-block table", issue);

        const auto valid_type = [&](Type::ID id, core::SourceSpan span, std::string_view owner) {
            if (program.find_type(id) == nullptr) {
                issue(span, std::string(owner) + " references a type ID not owned by this program");
                return false;
            }
            return true;
        };
        const auto value = [&](Value::ID id, core::SourceSpan span, std::string_view owner) -> const Value* {
            const Value* found = find_owned(body.values, id);
            if (found == nullptr) {
                issue(span, std::string(owner) + " references a value ID not owned by this body");
                return nullptr;
            }
            valid_type(found->type, found->source_span, "A value");
            return found;
        };
        const auto storage = [&](Storage::ID id, core::SourceSpan span, std::string_view owner) -> const Storage* {
            const Storage* found = find_owned(body.storages, id);
            if (found == nullptr) {
                issue(span, std::string(owner) + " references a storage ID not owned by this body");
                return nullptr;
            }
            valid_type(found->type, found->source_span, "A storage");
            return found;
        };
        const auto place = [&](Place::ID id, core::SourceSpan span, std::string_view owner) -> const Place* {
            const Place* found = find_owned(body.places, id);
            if (found == nullptr) {
                issue(span, std::string(owner) + " references a place ID not owned by this body");
                return nullptr;
            }
            storage(found->storage, found->source_span, "A place");
            valid_type(found->type, found->source_span, "A place");
            return found;
        };
        const auto block = [&](BasicBlock::ID id, core::SourceSpan span, std::string_view owner) -> const BasicBlock* {
            const BasicBlock* found = find_owned(body.blocks, id);
            if (found == nullptr) {
                issue(span, std::string(owner) + " references a block ID not owned by this body");
            }
            return found;
        };
        const auto function_instance = [&](FunctionInstance::ID id, core::SourceSpan span, std::string_view owner) {
            if (program.find_function_instance(id) == nullptr) {
                issue(span, std::string(owner) + " references a function-instance ID not owned by this program");
            }
        };
        const auto obligation = [&](CleanupObligation::ID id, core::SourceSpan span, std::string_view owner) {
            if (find_owned(body.cleanup_obligations, id) == nullptr) {
                issue(span, std::string(owner) + " references a cleanup obligation not owned by this body");
            }
        };
        const auto call_argument = [&](const CallArgument& argument, core::SourceSpan span, std::string_view owner) {
            if (const auto* item = std::get_if<Value::ID>(&argument)) {
                value(*item, span, owner);
            } else {
                place(std::get<MutablePlaceArgument>(argument).place, span, owner);
            }
        };

        if (program.find_function_instance(body.function) == nullptr) {
            issue({}, "Function body references a function instance not owned by this program");
        }
        if (body.blocks.empty()) {
            issue({}, "Function body has no basic blocks");
        }
        if (block(body.entry, {}, "Function entry") == nullptr) {
            issue({}, "Function entry does not identify a block in this body");
        }

        for (const BasicBlock& current : body.blocks) {
            if (current.cleanup_scope && find_owned(body.cleanup_scopes, *current.cleanup_scope) == nullptr) {
                issue(current.source_span, "Basic block references a cleanup scope not owned by this body");
            }
            for (const Value::ID argument : current.arguments) {
                value(argument, current.source_span, "A block argument");
            }

            for (const BasicBlock::Instruction& instruction : current.instructions) {
                std::visit(
                    [&](const auto& operation) {
                        using Op = std::decay_t<decltype(operation)>;
                        const core::SourceSpan span = instruction.source_span;
                        if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Constant>) {
                            value(operation.result, span, "A constant");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Unary>) {
                            value(operation.result, span, "A unary operation");
                            value(operation.operand, span, "A unary operation");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Binary>) {
                            value(operation.result, span, "A binary operation");
                            value(operation.left, span, "A binary operation");
                            value(operation.right, span, "A binary operation");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::StorageLive> ||
                                             std::is_same_v<Op, BasicBlock::Instruction::StorageDead>) {
                            storage(operation.storage, span, "A storage-lifetime operation");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Load>) {
                            value(operation.result, span, "A load");
                            place(operation.source, span, "A load");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Store>) {
                            place(operation.destination, span, "A store");
                            value(operation.value, span, "A store");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Call>) {
                            if (operation.result) {
                                value(*operation.result, span, "A call");
                            }
                            function_instance(operation.callee, span, "A call");
                            if (operation.receiver) {
                                call_argument(*operation.receiver, span, "A call receiver");
                            }
                            for (const CallArgument& argument : operation.arguments) {
                                call_argument(argument, span, "A call argument");
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::BorrowTemporaryReference>) {
                            value(operation.result, span, "A temporary-reference borrow");
                            place(operation.source, span, "A temporary-reference borrow");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::RelocateTemporaryReference>) {
                            value(operation.result, span, "A temporary-reference relocation");
                            std::visit(
                                [&](const auto& source) {
                                    using Source = std::decay_t<decltype(source)>;
                                    if constexpr (std::is_same_v<Source, Place::ID>) {
                                        place(source, span, "A temporary-reference relocation");
                                    } else {
                                        value(source, span, "A temporary-reference relocation");
                                    }
                                },
                                operation.source);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::TransferResponsibility>) {
                            value(operation.source_reference, span, "A responsibility transfer");
                            value(operation.destination_reference, span, "A responsibility transfer");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::MoveConstruct>) {
                            place(operation.destination, span, "A move construction");
                            value(operation.source_reference, span, "A move construction");
                            function_instance(operation.constructor, span, "A move construction");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Destroy> ||
                                             std::is_same_v<Op, BasicBlock::Instruction::Abandon>) {
                            place(operation.object, span, "An object-lifetime operation");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::RegisterCleanup> ||
                                             std::is_same_v<Op, BasicBlock::Instruction::CancelCleanup>) {
                            obligation(operation.obligation, span, "A cleanup operation");
                            if (body.stage == FunctionBody::Stage::cleanup_elaborated) {
                                issue(span, "Cleanup-elaborated function body still contains a cleanup registration operation");
                            }
                        }
                    },
                    instruction.operation);
            }

            if (!current.terminator.control) {
                issue(current.terminator.source_span, "Basic block has no explicit terminator");
                continue;
            }
            std::visit(
                [&](const auto& control) {
                    using Control = std::decay_t<decltype(control)>;
                    const core::SourceSpan span = current.terminator.source_span;
                    const auto verify_edge = [&](BasicBlock::ID target_id, const std::vector<Value::ID>& arguments) {
                        const BasicBlock* target = block(target_id, span, "A control-flow edge");
                        if (target == nullptr) {
                            return;
                        }
                        if (arguments.size() != target->arguments.size()) {
                            issue(span, "Control-flow edge argument count does not match the destination block");
                            return;
                        }
                        for (usize index = 0; index < arguments.size(); ++index) {
                            const Value* actual = value(arguments[index], span, "A control-flow edge");
                            const Value* expected = value(target->arguments[index], target->source_span, "A destination block argument");
                            if (actual != nullptr && expected != nullptr && actual->type != expected->type) {
                                issue(span, "Control-flow edge argument type does not match its destination block argument");
                            }
                        }
                    };
                    if constexpr (std::is_same_v<Control, BasicBlock::Terminator::Branch>) {
                        verify_edge(control.target, control.arguments);
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConditionalBranch>) {
                        value(control.condition, span, "A conditional branch");
                        verify_edge(control.true_target, control.true_arguments);
                        verify_edge(control.false_target, control.false_arguments);
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConstructorInvoke>) {
                        place(control.destination, span, "A constructor invocation");
                        function_instance(control.constructor, span, "A constructor invocation");
                        for (const CallArgument& argument : control.arguments) {
                            call_argument(argument, span, "A constructor argument");
                        }
                        block(control.completed_target, span, "A constructor success edge");
                        block(control.failure_target, span, "A constructor failure edge");
                        value(control.failure_payload, span, "A constructor failure edge");
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::Return>) {
                        if (control.value) {
                            value(*control.value, span, "A return terminator");
                        }
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::Raise>) {
                        value(control.payload, span, "A raise terminator");
                    }
                },
                *current.terminator.control);
        }

        std::vector<unsigned char> scope_visit(body.cleanup_scopes.size());
        std::function<void(usize)> visit_scope = [&](usize index) {
            if (scope_visit[index] == 2) {
                return;
            }
            if (scope_visit[index] == 1) {
                issue(body.cleanup_scopes[index].source_span, "Cleanup-scope parent relationships contain a cycle");
                return;
            }
            scope_visit[index] = 1;
            const CleanupScope& current = body.cleanup_scopes[index];
            if (current.parent) {
                const CleanupScope* parent = find_owned(body.cleanup_scopes, *current.parent);
                if (parent == nullptr) {
                    issue(current.source_span, "Cleanup scope references a parent not owned by this body");
                } else {
                    visit_scope(parent->id.index());
                }
            }
            scope_visit[index] = 2;
        };
        for (usize index = 0; index < body.cleanup_scopes.size(); ++index) {
            visit_scope(index);
        }

        for (const CleanupObligation& current : body.cleanup_obligations) {
            if (find_owned(body.cleanup_scopes, current.scope) == nullptr) {
                issue(current.source_span, "Cleanup obligation references a scope not owned by this body");
            }
            std::visit(
                [&](const auto& action) {
                    using Action = std::decay_t<decltype(action)>;
                    if constexpr (std::is_same_v<Action, CleanupObligation::DestroyObject>) {
                        place(action.object, current.source_span, "A destruction cleanup obligation");
                    } else {
                        value(action.reference, current.source_span, "A temporary-reference cleanup obligation");
                    }
                },
                current.action);
        }

        return report;
    }

} // namespace intermediate::ir
