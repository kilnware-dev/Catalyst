#include "intermediate/ir/body_verifier.hpp"

#include <algorithm>
#include <functional>
#include <string_view>
#include <type_traits>
#include <unordered_map>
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
        report.verified_stage = body.stage;
        const auto issue = [&](core::SourceSpan span, std::string message) { report.issues.push_back(VerificationIssue{span, std::move(message)}); };
        report.unsupported_checks = {"per-operation type and ABI compatibility",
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
        verify_table(body.cleanup_boundaries, "cleanup-boundary table", issue);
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
        const auto cleanup_boundary = [&](CleanupBoundary::ID id, core::SourceSpan span, std::string_view owner) -> const CleanupBoundary* {
            const CleanupBoundary* found = find_owned(body.cleanup_boundaries, id);
            if (found == nullptr) {
                issue(span, std::string(owner) + " references a cleanup boundary not owned by this body");
            }
            return found;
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
                            const Value* result = value(operation.result, span, "A load");
                            const Place* source = place(operation.source, span, "A load");
                            if (result != nullptr && source != nullptr && result->type != source->type) {
                                issue(span, "Load result type does not match its source place type");
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Store>) {
                            const Place* destination = place(operation.destination, span, "A store");
                            const Value* stored = value(operation.value, span, "A store");
                            if (destination != nullptr && stored != nullptr && destination->type != stored->type) {
                                issue(span, "Stored value type does not match its destination place type");
                            }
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

        struct DefinitionSite {
            usize block_index = 0;
            usize position = 0;
        };
        std::unordered_map<Value::ID, DefinitionSite, Value::ID::Hash> definitions;
        const auto define = [&](Value::ID id, usize block_index, usize position, core::SourceSpan span) {
            if (!definitions.emplace(id, DefinitionSite{block_index, position}).second) {
                issue(span, "SSA value has more than one definition");
            }
        };
        std::vector<std::vector<usize>> predecessors(body.blocks.size());
        for (usize block_index = 0; block_index < body.blocks.size(); ++block_index) {
            const BasicBlock& current = body.blocks[block_index];
            for (const Value::ID argument : current.arguments) {
                define(argument, block_index, 0, current.source_span);
            }
            for (usize instruction_index = 0; instruction_index < current.instructions.size(); ++instruction_index) {
                const BasicBlock::Instruction& instruction = current.instructions[instruction_index];
                const usize position = instruction_index + 1;
                std::visit(
                    [&](const auto& operation) {
                        if constexpr (requires { operation.result; }) {
                            if constexpr (std::is_same_v<decltype(operation.result), Value::ID>) {
                                define(operation.result, block_index, position, instruction.source_span);
                            } else if constexpr (std::is_same_v<decltype(operation.result), std::optional<Value::ID>>) {
                                if (operation.result) {
                                    define(*operation.result, block_index, position, instruction.source_span);
                                }
                            }
                        }
                    },
                    instruction.operation);
            }
            if (!current.terminator.control) {
                continue;
            }
            std::visit(
                [&](const auto& control) {
                    using Control = std::decay_t<decltype(control)>;
                    const auto add_predecessor = [&](BasicBlock::ID target_id) {
                        if (const BasicBlock* target = find_owned(body.blocks, target_id)) {
                            predecessors[target->id.index()].push_back(block_index);
                        }
                    };
                    if constexpr (std::is_same_v<Control, BasicBlock::Terminator::Branch>) {
                        add_predecessor(control.target);
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConditionalBranch>) {
                        add_predecessor(control.true_target);
                        add_predecessor(control.false_target);
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConstructorInvoke>) {
                        add_predecessor(control.completed_target);
                        add_predecessor(control.failure_target);
                        if (const BasicBlock* failure = find_owned(body.blocks, control.failure_target)) {
                            define(control.failure_payload, failure->id.index(), 0, current.terminator.source_span);
                        }
                    }
                },
                *current.terminator.control);
        }

        std::vector<bool> reachable(body.blocks.size(), false);
        if (const BasicBlock* entry = find_owned(body.blocks, body.entry)) {
            std::vector<usize> pending{entry->id.index()};
            while (!pending.empty()) {
                const usize current_index = pending.back();
                pending.pop_back();
                if (reachable[current_index]) {
                    continue;
                }
                reachable[current_index] = true;
                const BasicBlock& current = body.blocks[current_index];
                if (!current.terminator.control) {
                    continue;
                }
                std::visit(
                    [&](const auto& control) {
                        using Control = std::decay_t<decltype(control)>;
                        const auto add_target = [&](BasicBlock::ID target_id) {
                            if (const BasicBlock* target = find_owned(body.blocks, target_id)) {
                                pending.push_back(target->id.index());
                            }
                        };
                        if constexpr (std::is_same_v<Control, BasicBlock::Terminator::Branch>) {
                            add_target(control.target);
                        } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConditionalBranch>) {
                            add_target(control.true_target);
                            add_target(control.false_target);
                        } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConstructorInvoke>) {
                            add_target(control.completed_target);
                            add_target(control.failure_target);
                        }
                    },
                    *current.terminator.control);
            }
        }

        std::vector<std::unordered_set<usize>> dominators(body.blocks.size());
        std::vector<usize> reachable_blocks;
        for (usize index = 0; index < body.blocks.size(); ++index) {
            if (reachable[index]) {
                reachable_blocks.push_back(index);
            }
        }
        const usize entry_index = body.entry ? body.entry.index() : body.blocks.size();
        for (const usize index : reachable_blocks) {
            if (index == entry_index) {
                dominators[index].insert(index);
            } else {
                dominators[index].insert(reachable_blocks.begin(), reachable_blocks.end());
            }
        }
        bool dominators_changed = true;
        while (dominators_changed) {
            dominators_changed = false;
            for (const usize index : reachable_blocks) {
                if (index == entry_index) {
                    continue;
                }
                std::unordered_set<usize> next;
                bool has_reachable_predecessor = false;
                for (const usize predecessor : predecessors[index]) {
                    if (!reachable[predecessor]) {
                        continue;
                    }
                    if (!has_reachable_predecessor) {
                        next = dominators[predecessor];
                        has_reachable_predecessor = true;
                    } else {
                        for (auto item = next.begin(); item != next.end();) {
                            if (!dominators[predecessor].contains(*item)) {
                                item = next.erase(item);
                            } else {
                                ++item;
                            }
                        }
                    }
                }
                next.insert(index);
                if (next != dominators[index]) {
                    dominators[index] = std::move(next);
                    dominators_changed = true;
                }
            }
        }

        const auto check_use = [&](Value::ID id, usize block_index, usize position, core::SourceSpan span) {
            const auto definition = definitions.find(id);
            if (definition == definitions.end()) {
                issue(span, "SSA use has no definition in this function body");
                return;
            }
            const DefinitionSite& site = definition->second;
            if (site.block_index == block_index) {
                if (site.position >= position) {
                    issue(span, "SSA definition does not precede its use in the same basic block");
                }
            } else if (reachable[block_index] && reachable[site.block_index] && !dominators[block_index].contains(site.block_index)) {
                issue(span, "SSA definition does not dominate its use");
            }
        };
        const auto check_place_indices = [&](Place::ID place_id, usize block_index, usize position, core::SourceSpan span) {
            const Place* found = find_owned(body.places, place_id);
            if (found == nullptr) {
                return;
            }
            for (const Place::Projection& projection : found->projections) {
                if (const auto* index = std::get_if<Place::IndexProjection>(&projection)) {
                    check_use(index->index, block_index, position, span);
                }
            }
        };
        const auto check_argument_use = [&](const CallArgument& argument, usize block_index, usize position, core::SourceSpan span) {
            if (const auto* item = std::get_if<Value::ID>(&argument)) {
                check_use(*item, block_index, position, span);
            } else {
                check_place_indices(std::get<MutablePlaceArgument>(argument).place, block_index, position, span);
            }
        };
        for (usize block_index = 0; block_index < body.blocks.size(); ++block_index) {
            const BasicBlock& current = body.blocks[block_index];
            for (usize instruction_index = 0; instruction_index < current.instructions.size(); ++instruction_index) {
                const BasicBlock::Instruction& instruction = current.instructions[instruction_index];
                const usize position = instruction_index + 1;
                std::visit(
                    [&](const auto& operation) {
                        using Op = std::decay_t<decltype(operation)>;
                        const core::SourceSpan span = instruction.source_span;
                        if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Unary>) {
                            check_use(operation.operand, block_index, position, span);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Binary>) {
                            check_use(operation.left, block_index, position, span);
                            check_use(operation.right, block_index, position, span);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Load>) {
                            check_place_indices(operation.source, block_index, position, span);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Store>) {
                            check_place_indices(operation.destination, block_index, position, span);
                            check_use(operation.value, block_index, position, span);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Call>) {
                            if (operation.receiver) {
                                check_argument_use(*operation.receiver, block_index, position, span);
                            }
                            for (const CallArgument& argument : operation.arguments) {
                                check_argument_use(argument, block_index, position, span);
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::BorrowTemporaryReference>) {
                            check_place_indices(operation.source, block_index, position, span);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::RelocateTemporaryReference>) {
                            std::visit(
                                [&](const auto& source) {
                                    using Source = std::decay_t<decltype(source)>;
                                    if constexpr (std::is_same_v<Source, Place::ID>) {
                                        check_place_indices(source, block_index, position, span);
                                    } else {
                                        check_use(source, block_index, position, span);
                                    }
                                },
                                operation.source);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::TransferResponsibility>) {
                            check_use(operation.source_reference, block_index, position, span);
                            check_use(operation.destination_reference, block_index, position, span);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::MoveConstruct>) {
                            check_place_indices(operation.destination, block_index, position, span);
                            check_use(operation.source_reference, block_index, position, span);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Destroy> ||
                                             std::is_same_v<Op, BasicBlock::Instruction::Abandon>) {
                            check_place_indices(operation.object, block_index, position, span);
                        }
                    },
                    instruction.operation);
            }
            if (!current.terminator.control) {
                continue;
            }
            const usize position = current.instructions.size() + 1;
            const core::SourceSpan span = current.terminator.source_span;
            std::visit(
                [&](const auto& control) {
                    using Control = std::decay_t<decltype(control)>;
                    if constexpr (std::is_same_v<Control, BasicBlock::Terminator::Branch>) {
                        for (const Value::ID argument : control.arguments) {
                            check_use(argument, block_index, position, span);
                        }
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConditionalBranch>) {
                        check_use(control.condition, block_index, position, span);
                        for (const Value::ID argument : control.true_arguments) {
                            check_use(argument, block_index, position, span);
                        }
                        for (const Value::ID argument : control.false_arguments) {
                            check_use(argument, block_index, position, span);
                        }
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConstructorInvoke>) {
                        check_place_indices(control.destination, block_index, position, span);
                        for (const CallArgument& argument : control.arguments) {
                            check_argument_use(argument, block_index, position, span);
                        }
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::Return>) {
                        if (control.value) {
                            check_use(*control.value, block_index, position, span);
                        }
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::Raise>) {
                        check_use(control.payload, block_index, position, span);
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

        const auto verify_cleanup_point = [&](CleanupProgramPoint point, core::SourceSpan span, std::string_view owner, bool require_event) {
            const BasicBlock* block_record = find_owned(body.blocks, point.block);
            if (block_record == nullptr) {
                issue(span, std::string(owner) + " references a basic block not owned by this body");
                return;
            }
            if (point.instruction_position > block_record->instructions.size() ||
                (require_event && point.instruction_position == 0)) {
                issue(span, std::string(owner) + " has an invalid instruction position");
            }
        };
        for (const CleanupBoundary& current : body.cleanup_boundaries) {
            if (current.kind == CleanupBoundary::Kind::scope_exit && !current.scope) {
                issue(current.source_span, "A scope-exit cleanup boundary has no lexical scope");
            }
            if (current.scope && find_owned(body.cleanup_scopes, *current.scope) == nullptr) {
                issue(current.source_span, "Cleanup boundary references a scope not owned by this body");
            }
            verify_cleanup_point(current.entry, current.source_span, "Cleanup boundary entry", false);
            if (current.exits.empty()) {
                issue(current.source_span, "Cleanup boundary has no exit points");
            }
            for (const CleanupProgramPoint exit : current.exits) {
                verify_cleanup_point(exit, current.source_span, "Cleanup boundary exit", false);
            }
        }

        for (const CleanupObligation& current : body.cleanup_obligations) {
            const CleanupBoundary* boundary_record = cleanup_boundary(current.boundary, current.source_span, "Cleanup obligation");
            verify_cleanup_point(current.ordering.successful_event, current.source_span, "Cleanup ordering event", true);
            if (boundary_record != nullptr) {
                const CleanupOrderingGroup group = current.ordering.group;
                const bool valid_group = [&] {
                    switch (boundary_record->kind) {
                    case CleanupBoundary::Kind::scope_exit:
                        return group == CleanupOrderingGroup::scope_initialization ||
                               group == CleanupOrderingGroup::temporary_reference_creation ||
                               group == CleanupOrderingGroup::temporary_object_responsibility_lifetime;
                    case CleanupBoundary::Kind::full_expression_completion:
                        return group == CleanupOrderingGroup::temporary_reference_creation ||
                               group == CleanupOrderingGroup::temporary_object_responsibility_lifetime;
                    case CleanupBoundary::Kind::call_completion:
                        return group == CleanupOrderingGroup::temporary_reference_parameter_binding;
                    case CleanupBoundary::Kind::constructor_failure:
                        return group == CleanupOrderingGroup::constructor_subobject_construction;
                    }
                    return false;
                }();
                if (!valid_group) {
                    issue(current.source_span, "Cleanup ordering group is not defined for its boundary kind");
                }
                if (std::holds_alternative<CleanupObligation::SuccessfulSubobjectStillLive>(current.due_condition) &&
                    boundary_record->kind != CleanupBoundary::Kind::constructor_failure) {
                    issue(current.source_span, "A successful-subobject cleanup condition requires a constructor-failure boundary");
                }
            }
            if (std::holds_alternative<CleanupObligation::ExpireTemporaryReference>(current.action) &&
                !std::holds_alternative<CleanupObligation::ActiveAtBoundaryExit>(current.due_condition)) {
                issue(current.source_span, "Temporary-reference expiration must be activated by its boundary registration");
            }
            if (std::holds_alternative<CleanupObligation::DestroyObject>(current.action) &&
                std::holds_alternative<CleanupObligation::ActiveAtBoundaryExit>(current.due_condition)) {
                issue(current.source_span, "Object destruction requires a responsibility or successful-construction condition");
            }
            if (std::holds_alternative<CleanupObligation::SuccessfulSubobjectStillLive>(current.due_condition) &&
                !std::holds_alternative<CleanupObligation::DestroyObject>(current.action)) {
                issue(current.source_span, "Successful-subobject cleanup must destroy the still-live subobject");
            }
            std::visit(
                [&](const auto& action) {
                    using Action = std::decay_t<decltype(action)>;
                    if constexpr (std::is_same_v<Action, CleanupObligation::DestroyObject>) {
                        place(action.object, current.source_span, "A destruction cleanup obligation");
                        if (const auto* due = std::get_if<CleanupObligation::SuccessfulSubobjectStillLive>(&current.due_condition)) {
                            cleanup_boundary(due->construction_attempt, current.source_span, "A constructor cleanup condition");
                            if (due->object != action.object) {
                                issue(current.source_span, "Constructor cleanup action does not match its live subobject condition");
                            }
                        }
                    } else {
                        value(action.reference, current.source_span, "A temporary-reference cleanup obligation");
                    }
                },
                current.action);
            if (const auto* due = std::get_if<CleanupObligation::ResponsibilityStillBorne>(&current.due_condition)) {
                std::visit(
                    [&](const auto& bearer) {
                        using Bearer = std::decay_t<decltype(bearer)>;
                        if constexpr (std::is_same_v<Bearer, CleanupObligation::IdentityResponsibilityBearer>) {
                            place(bearer.object, current.source_span, "A destruction-responsibility bearer");
                            if (const auto* action = std::get_if<CleanupObligation::DestroyObject>(&current.action);
                                action != nullptr && action->object != bearer.object) {
                                issue(current.source_span, "Destruction action does not match its identity responsibility bearer");
                            }
                        } else {
                            value(bearer.reference, current.source_span, "A destruction-responsibility bearer");
                        }
                    },
                    due->bearer);
            } else if (const auto* due = std::get_if<CleanupObligation::SuccessfulSubobjectStillLive>(&current.due_condition)) {
                place(due->object, current.source_span, "A successfully constructed subobject condition");
            }
        }

        return report;
    }

} // namespace intermediate::ir
