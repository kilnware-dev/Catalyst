#include "intermediate/ir/source_lowering.hpp"
#include "frontend/string_literal.hpp"

#include "core/integer_type.hpp"
#include "intermediate/expr/assignment.hpp"
#include "intermediate/expr/binary.hpp"
#include "intermediate/expr/cast.hpp"
#include "intermediate/expr/call.hpp"
#include "intermediate/expr/conditional.hpp"
#include "intermediate/expr/function_decl.hpp"
#include "intermediate/expr/integer.hpp"
#include "intermediate/expr/member.hpp"
#include "intermediate/expr/name.hpp"
#include "intermediate/expr/new.hpp"
#include "intermediate/expr/return.hpp"
#include "intermediate/expr/string.hpp"
#include "intermediate/expr/statement.hpp"
#include "intermediate/expr/unary.hpp"
#include "intermediate/expr/variable.hpp"

#include <algorithm>
#include <functional>
#include <iterator>
#include <deque>
#include <array>
#include <unordered_map>
#include <unordered_set>

namespace intermediate::ir {
    namespace {

        struct FieldPath {
            std::vector<usize> bases;
            usize field_index = 0;
            Type::ID type;
        };

        std::vector<FieldPath> find_member_paths(const Program& program, const StringInterner& interner,
                                                 Class::ID class_id, frontend::Token::Symbol member) {
            std::vector<FieldPath> matches;
            std::vector<usize> path;
            std::unordered_set<Class::ID, Class::ID::Hash> active;
            std::function<void(Class::ID)> visit = [&](Class::ID current_id) {
                if (!active.insert(current_id).second) return;
                const Class* current = program.find_class(current_id);
                if (current != nullptr) {
                    bool direct_member_found = false;
                    for (usize index = 0; index < current->fields.size(); ++index) {
                        if (!current->fields[index].is_static && current->fields[index].name == interner.find(member)) {
                            matches.push_back(FieldPath{path, index, current->fields[index].type});
                            direct_member_found = true;
                        }
                    }
                    if (!direct_member_found) {
                        for (usize index = 0; index < current->bases.size(); ++index) {
                            path.push_back(index);
                            visit(current->bases[index].class_type);
                            path.pop_back();
                        }
                    }
                }
                active.erase(current_id);
            };
            visit(class_id);
            return matches;
        }

        bool is_scalar_tagged_result_payload(const Type& type) {
            if (!type.array_extents.empty() || type.reference_kind != ReferenceKind::none || type.qualifiers.is_slice()) {
                return false;
            }
            if (type.pointer_depth != 0) {
                return true;
            }
            if (type.kind != TypeKind::builtin || type.builtin == core::BuiltinType::void_type) {
                return false;
            }
            return core::find_integer_type(type.builtin).has_value() || type.builtin == core::BuiltinType::bool_type ||
                   type.builtin == core::BuiltinType::f32 || type.builtin == core::BuiltinType::f64;
        }

        std::optional<Type> indexed_element_type(Type base) {
            if (base.qualifiers.is_slice()) {
                base.qualifiers.shape = TypeShape::scalar_or_array;
            } else if (base.pointer_depth != 0) {
                --base.pointer_depth;
            } else if (base.reference_kind != ReferenceKind::none) {
                base.reference_kind = ReferenceKind::none;
            } else if (!base.array_extents.empty()) {
                base.array_extents.erase(base.array_extents.begin());
            } else {
                return std::nullopt;
            }
            base.id = {};
            return base;
        }

    } // namespace

    std::optional<FunctionBody> lower_function_body(const CinnabarAST& ast, const StringInterner& interner, Program& program,
                                                    const FunctionInstance& instance, FunctionBodyLoweringFailure* failure) {
        if (!instance.signature || !instance.source_declaration ||
            instance.source_declaration.index() >= ast.pool<FunctionDecl>().size()) {
            if (failure != nullptr) failure->message = !instance.signature ? "Function instance has no resolved signature"
                                                                            : "Function instance has no valid source declaration";
            return std::nullopt;
        }
        const auto* result = std::get_if<OrdinaryResultContract>(&instance.signature->contract);
        const auto* constructor = std::get_if<ConstructorContract>(&instance.signature->contract);
        Type boolean_type;
        boolean_type.kind = TypeKind::builtin;
        boolean_type.builtin = core::BuiltinType::bool_type;
        program.intern_type(std::move(boolean_type));
        const Type* result_type = result == nullptr ? nullptr : program.find_type(result->type);
        const bool tagged_result = result_type != nullptr && result_type->kind == TypeKind::tagged_result;
        const auto integer_type = result_type != nullptr && result_type->kind == TypeKind::builtin &&
                                          result_type->pointer_depth == 0 && result_type->reference_kind == ReferenceKind::none &&
                                          result_type->array_extents.empty()
                                      ? core::find_integer_type(result_type->builtin)
                                      : std::nullopt;
        const bool boolean_result = result_type != nullptr && result_type->kind == TypeKind::builtin &&
                                    result_type->builtin == core::BuiltinType::bool_type && result_type->pointer_depth == 0 &&
                                    result_type->reference_kind == ReferenceKind::none && result_type->array_extents.empty();
        const bool void_result = constructor != nullptr ||
                                 (result_type != nullptr && result_type->kind == TypeKind::builtin &&
                                  result_type->builtin == core::BuiltinType::void_type && result_type->pointer_depth == 0 &&
                                  result_type->reference_kind == ReferenceKind::none && result_type->array_extents.empty());
        const bool pointer_result = result_type != nullptr &&
                                    (result_type->pointer_depth != 0 || result_type->reference_kind != ReferenceKind::none) &&
                                    result_type->array_extents.empty();
        if ((!integer_type || integer_type->bit_width == 0 || integer_type->bit_width % 8 != 0) && !boolean_result && !void_result &&
            !pointer_result && !tagged_result) {
            if (failure != nullptr) failure->message = "Function result type has no monomorphic ABI lowering";
            return std::nullopt;
        }

        const FunctionDecl& function = ast.pool<FunctionDecl>().at(instance.source_declaration.index());
        if (!function.is_definition() || instance.signature->parameters.size() != function.parameters.size()) {
            if (failure != nullptr) failure->message = !function.is_definition() ? "Function instance source is not a definition"
                                                                                  : "Function instance parameter count disagrees with its source";
            return std::nullopt;
        }

        FunctionBody body;
        body.function = instance.id;
        body.entry = BasicBlock::ID{1};
        body.source_span = function.name_span;
        BasicBlock entry;
        entry.id = body.entry;
        entry.source_span = function.name_span;
        BasicBlock* current_block = &entry;
        std::deque<BasicBlock> additional_blocks;
        body.parameter_bindings.reserve(instance.signature->parameters.size());
        if (tagged_result) {
            const Storage::ID storage_id{static_cast<u32>(body.storages.size() + 1)};
            Storage storage{storage_id, result->type, function.name_span};
            storage.is_result_storage = true;
            body.storages.push_back(std::move(storage));
            const Place::ID place_id{static_cast<u32>(body.places.size() + 1)};
            body.places.push_back(Place{place_id, storage_id, result->type, {}, function.name_span});
            body.result_storage = place_id;
        }

        SemanticFactContext semantic_context;
        semantic_context.instance = instance.id;
        semantic_context.owner_declaration = instance.source_declaration;
        std::unordered_map<frontend::Token::Symbol, Place::ID, frontend::Token::Symbol::Hash> locals;
        std::unordered_map<Value::ID, Place::ID, Value::ID::Hash> ordinary_relocation_sources;
        struct ScopeFrame {
            struct Binding {
                frontend::Token::Symbol name;
                std::optional<Place::ID> previous;
            };
            std::vector<Binding> bindings;
            std::vector<Storage::ID> storages;
            std::vector<Place::ID> constructed_objects;
            std::vector<Place::ID> tagged_results;
            bool exited = false;
        };
        std::vector<ScopeFrame> scopes(1);
        std::function<bool(Place::ID, bool, std::optional<RelocationSourceKind>)> emit_object_destruction;
        std::function<bool(Place::ID)> emit_tagged_result_destruction;
        const auto snapshot_scope_exit_states = [&] {
            std::vector<bool> states;
            states.reserve(scopes.size());
            for (const ScopeFrame& scope : scopes) {
                states.push_back(scope.exited);
            }
            return states;
        };
        const auto restore_scope_exit_states = [&](const std::vector<bool>& states) {
            if (states.size() != scopes.size()) {
                return false;
            }
            for (usize index = 0; index < scopes.size(); ++index) {
                scopes[index].exited = states[index];
            }
            return true;
        };
        const auto enter_scope = [&] { scopes.emplace_back(); };
        const auto restore_scope = [&] {
            ScopeFrame& scope = scopes.back();
            for (auto binding = scope.bindings.rbegin(); binding != scope.bindings.rend(); ++binding) {
                if (binding->previous) {
                    locals.insert_or_assign(binding->name, *binding->previous);
                } else {
                    locals.erase(binding->name);
                }
            }
            scopes.pop_back();
        };
        const auto emit_scope_exit = [&](usize retained_depth) {
            if (retained_depth > scopes.size()) {
                return false;
            }
            for (usize index = scopes.size(); index > retained_depth; --index) {
                ScopeFrame& scope = scopes[index - 1];
                if (scope.exited) {
                    continue;
                }
                if (current_block == nullptr || current_block->terminator.control) {
                    return false;
                }
                for (auto storage = scope.storages.rbegin(); storage != scope.storages.rend(); ++storage) {
                    const auto tagged_result = std::find_if(scope.tagged_results.rbegin(), scope.tagged_results.rend(),
                                                            [&](Place::ID place) {
                                                                return place && place.index() < body.places.size() &&
                                                                       body.places[place.index()].storage == *storage;
                                                            });
                    if (tagged_result != scope.tagged_results.rend() &&
                        (!emit_tagged_result_destruction || !emit_tagged_result_destruction(*tagged_result))) {
                        return false;
                    }
                    const auto object = std::find_if(scope.constructed_objects.rbegin(), scope.constructed_objects.rend(),
                                                     [&](Place::ID place) {
                                                         return place && place.index() < body.places.size() &&
                                                                body.places[place.index()].storage == *storage;
                                                     });
                    if (object != scope.constructed_objects.rend() &&
                        (!emit_object_destruction || !emit_object_destruction(*object, true, std::nullopt))) {
                        return false;
                    }
                    BasicBlock::Instruction instruction;
                    instruction.source_span = body.storages.at(storage->index()).source_span;
                    instruction.operation = BasicBlock::Instruction::StorageDead{*storage};
                    current_block->instructions.push_back(std::move(instruction));
                }
                scope.exited = true;
            }
            return true;
        };
        const auto leave_scope = [&] {
            if (scopes.empty()) {
                return false;
            }
            if (!scopes.back().exited && !emit_scope_exit(scopes.size() - 1)) {
                return false;
            }
            restore_scope();
            return true;
        };
        struct DispatchYieldTarget {
            BasicBlock::ID target;
            Type::ID result_type;
            std::optional<Value::ID> result_value;
            usize retained_scope_depth = 0;
        };
        std::vector<DispatchYieldTarget> dispatch_yield_targets;
        for (usize index = 0; index < instance.signature->parameters.size(); ++index) {
            const Parameter& parameter = instance.signature->parameters[index];
            const FunctionParameter& source_parameter = function.parameters[index];
            const Type* semantic_type = program.find_type(parameter.type);
            if (semantic_type == nullptr) {
                return std::nullopt;
            }
            const bool address_bound = parameter.is_object_parameter || parameter.requires_mutable_access;
            const Value::ID incoming_value{static_cast<u32>(body.values.size() + 1)};
            if (!address_bound) {
                body.values.push_back(Value{incoming_value, parameter.type, source_parameter.span});
                body.parameter_bindings.emplace_back(incoming_value);
            }
            if (!address_bound && semantic_type->kind == TypeKind::class_type && semantic_type->pointer_depth == 0 &&
                semantic_type->reference_kind == ReferenceKind::none) {
                continue;
            }
            const bool pointer_or_reference = semantic_type->pointer_depth != 0 ||
                                              semantic_type->reference_kind != ReferenceKind::none;
            if (!address_bound && semantic_type->qualifiers.is_slice()) {
                continue;
            }
            if (!address_bound && !semantic_type->array_extents.empty()) {
                const Storage::ID storage_id{static_cast<u32>(body.storages.size() + 1)};
                body.storages.push_back(Storage{storage_id, parameter.type, source_parameter.span});
                const Place::ID place_id{static_cast<u32>(body.places.size() + 1)};
                body.places.push_back(Place{place_id, storage_id, parameter.type, {}, source_parameter.span});
                scopes.front().bindings.push_back(ScopeFrame::Binding{source_parameter.name, std::nullopt});
                scopes.front().storages.push_back(storage_id);
                locals.insert_or_assign(source_parameter.name, place_id);
                BasicBlock::Instruction live;
                live.source_span = source_parameter.span;
                live.operation = BasicBlock::Instruction::StorageLive{storage_id};
                entry.instructions.push_back(std::move(live));
                BasicBlock::Instruction copy;
                copy.source_span = source_parameter.span;
                copy.operation = BasicBlock::Instruction::Store{place_id, incoming_value};
                entry.instructions.push_back(std::move(copy));
                continue;
            }
            if (!address_bound && !pointer_or_reference) {
                continue;
            }
            const Storage::ID storage_id{static_cast<u32>(body.storages.size() + 1)};
            body.storages.push_back(Storage{storage_id, parameter.type, source_parameter.span,
                                            address_bound ? std::optional<usize>{index} : std::nullopt});
            const Place::ID place_id{static_cast<u32>(body.places.size() + 1)};
            body.places.push_back(Place{place_id, storage_id, parameter.type, {}, source_parameter.span});
            if (address_bound) {
                body.parameter_bindings.emplace_back(place_id);
            }
            scopes.front().bindings.push_back(ScopeFrame::Binding{source_parameter.name, std::nullopt});
            scopes.front().storages.push_back(storage_id);
            locals.insert_or_assign(source_parameter.name, place_id);
            BasicBlock::Instruction live;
            live.source_span = source_parameter.span;
            live.operation = BasicBlock::Instruction::StorageLive{storage_id};
            entry.instructions.push_back(std::move(live));
            if (!address_bound) {
                BasicBlock::Instruction store;
                store.source_span = source_parameter.span;
                store.operation = BasicBlock::Instruction::Store{place_id, incoming_value};
                entry.instructions.push_back(std::move(store));
            }
        }
        const auto find_syntax_type = [&](const TypeSyntax& syntax) -> std::optional<Type::ID> {
            for (const Type& candidate : program.types) {
                if (syntax.builtin != core::BuiltinType::none && candidate.kind == TypeKind::builtin &&
                    candidate.builtin == syntax.builtin && candidate.pointer_depth == syntax.pointer_depth &&
                    candidate.reference_kind == syntax.reference_kind && candidate.qualifiers == syntax.qualifiers &&
                    candidate.array_extents == syntax.array_extents) {
                    return candidate.id;
                }
            }
            return std::nullopt;
        };
        const auto append_value = [&](Type::ID type, core::SourceSpan span) {
            const Value::ID id{static_cast<u32>(body.values.size() + 1)};
            body.values.push_back(Value{id, type, span});
            return id;
        };
        const auto coerce_value = [&](Value::ID source_id, Type::ID target_id, core::SourceSpan span) -> std::optional<Value::ID> {
            if (!source_id || source_id.index() >= body.values.size() || !target_id || program.find_type(target_id) == nullptr) {
                return std::nullopt;
            }
            const Type::ID source_id_type = body.values.at(source_id.index()).type;
            if (source_id_type == target_id) {
                return source_id;
            }
            const Type* source = program.find_type(source_id_type);
            const Type* target = program.find_type(target_id);
            if (source == nullptr || target == nullptr) {
                return std::nullopt;
            }
            if (!is_ir_cast_representable(*target, *source)) {
                return std::nullopt;
            }
            const Value::ID result_id = append_value(target_id, span);
            BasicBlock::Instruction instruction;
            instruction.source_span = span;
            instruction.operation = BasicBlock::Instruction::Cast{result_id, source_id};
            current_block->instructions.push_back(std::move(instruction));
            return result_id;
        };
        const auto integer_constant = [&](u64 literal, Type::ID type_id, core::SourceSpan span) -> std::optional<Value::ID> {
            const Type* type = program.find_type(type_id);
            const auto width = type != nullptr && type->kind == TypeKind::builtin && type->pointer_depth == 0 &&
                                       type->reference_kind == ReferenceKind::none && type->array_extents.empty()
                                   ? core::find_integer_type(type->builtin)
                                   : std::nullopt;
            if (!width || width->bit_width == 0 || width->bit_width % 8 != 0 || !width->can_represent(literal)) {
                return std::nullopt;
            }
            std::vector<u08> representation;
            representation.reserve(width->bit_width / 8);
            u64 remaining = literal;
            for (unsigned byte = 0; byte < width->bit_width / 8; ++byte) {
                representation.push_back(static_cast<u08>(remaining & 0xff));
                remaining >>= 8;
            }
            if (remaining != 0) {
                return std::nullopt;
            }
            const Value::ID id = append_value(type_id, span);
            BasicBlock::Instruction instruction;
            instruction.source_span = span;
            instruction.operation = BasicBlock::Instruction::Constant{id, std::move(representation)};
            current_block->instructions.push_back(std::move(instruction));
            return id;
        };
        const auto integer_boundary_constant = [&](const IntegerMetaValueExpr& meta, Type::ID type_id,
                                                   core::SourceSpan span) -> std::optional<Value::ID> {
            const Type* type = program.find_type(type_id);
            const auto integer = type != nullptr && type->kind == TypeKind::builtin && type->pointer_depth == 0 &&
                                         type->reference_kind == ReferenceKind::none && type->array_extents.empty() &&
                                         type->builtin == meta.type
                                     ? core::find_integer_type(type->builtin)
                                     : std::nullopt;
            if (!integer || integer->bit_width == 0 || integer->bit_width % 8 != 0) {
                return std::nullopt;
            }
            std::vector<u08> representation(integer->bit_width / 8, 0);
            if (meta.is_max) {
                std::fill(representation.begin(), representation.end(), 0xff);
                if (integer->is_signed) representation.back() = 0x7f;
            } else if (integer->is_signed) {
                representation.back() = 0x80;
            }
            const Value::ID id = append_value(type_id, span);
            BasicBlock::Instruction instruction;
            instruction.source_span = span;
            instruction.operation = BasicBlock::Instruction::Constant{id, std::move(representation)};
            current_block->instructions.push_back(std::move(instruction));
            return id;
        };
        const auto boolean_constant = [&](bool literal, Type::ID type_id, core::SourceSpan span) -> std::optional<Value::ID> {
            const Type* type = program.find_type(type_id);
            if (type == nullptr || type->kind != TypeKind::builtin || type->builtin != core::BuiltinType::bool_type) {
                return std::nullopt;
            }
            const Value::ID id = append_value(type_id, span);
            BasicBlock::Instruction instruction;
            instruction.source_span = span;
            instruction.operation = BasicBlock::Instruction::Constant{id, {static_cast<u08>(literal ? 1 : 0)}};
            current_block->instructions.push_back(std::move(instruction));
            return id;
        };

        std::function<std::optional<Place::ID>(Expr::ID)> lower_place;
        std::function<std::optional<Type::ID>(Expr::ID)> infer_simple_type;
        infer_simple_type = [&](Expr::ID expression_id) -> std::optional<Type::ID> {
            if (const TypedExpression* typed = program.find_typed_expression(expression_id, semantic_context)) {
                return typed->type;
            }
            if (ast.is<NameExpr>(expression_id)) {
                const frontend::Token::Symbol name = ast.get<NameExpr>(expression_id).name;
                for (usize index = 0; index < function.parameters.size(); ++index) {
                    if (function.parameters[index].name == name) {
                        return instance.signature->parameters[index].type;
                    }
                }
                if (const auto local = locals.find(name); local != locals.end()) {
                    return body.places.at(local->second.index()).type;
                }
            }
            if (ast.is<MemberExpr>(expression_id)) {
                const MemberExpr& member = ast.get<MemberExpr>(expression_id);
                const auto object_id = infer_simple_type(member.object);
                const Type* object_type = object_id ? program.find_type(*object_id) : nullptr;
                if (object_type == nullptr) return std::nullopt;
                Type object = *object_type;
                if (member.through_pointer) {
                    if (object.pointer_depth != 0) {
                        --object.pointer_depth;
                    } else if (object.reference_kind != ReferenceKind::none) {
                        object.reference_kind = ReferenceKind::none;
                    } else {
                        return std::nullopt;
                    }
                }
                if (object.kind != TypeKind::class_type || !object.class_type) return std::nullopt;
                const std::vector<FieldPath> matches = find_member_paths(program, interner, *object.class_type, member.member);
                return matches.size() == 1 ? std::optional<Type::ID>{matches.front().type} : std::nullopt;
            }
            if (ast.is<SubscriptExpr>(expression_id)) {
                const auto object_id = infer_simple_type(ast.get<SubscriptExpr>(expression_id).object);
                const Type* object_type = object_id ? program.find_type(*object_id) : nullptr;
                const auto element_type = object_type == nullptr ? std::nullopt : indexed_element_type(*object_type);
                return element_type ? std::optional<Type::ID>{program.intern_type(*element_type)} : std::nullopt;
            }
            if (ast.is<UnaryExpr>(expression_id) && ast.get<UnaryExpr>(expression_id).operation == frontend::Token::Kind::punc_dollar) {
                const auto operand_id = infer_simple_type(ast.get<UnaryExpr>(expression_id).operand);
                const Type* operand_type = operand_id ? program.find_type(*operand_id) : nullptr;
                if (operand_type == nullptr) return std::nullopt;
                Type temporary_reference = *operand_type;
                temporary_reference.reference_kind = ReferenceKind::temporary;
                return program.intern_type(std::move(temporary_reference));
            }
            if (ast.is<CallExpr>(expression_id) || ast.is<MemberCallExpr>(expression_id) || ast.is<OperatorCallExpr>(expression_id)) {
                if (const ConstructionPlan* construction = program.find_construction_plan(expression_id, instance.id)) {
                    return construction->object_type;
                }
                const SelectedFunctionFact* selected = program.find_selected_function_fact(expression_id, instance.id);
                const FunctionInstance* target = selected != nullptr && selected->target_key
                                                     ? program.find_function_instance(*selected->target_key)
                                                     : nullptr;
                const auto* ordinary = target == nullptr || !target->signature
                                           ? nullptr
                                           : std::get_if<OrdinaryResultContract>(&target->signature->contract);
                return ordinary == nullptr ? std::nullopt : std::optional<Type::ID>{ordinary->type};
            }
            return std::nullopt;
        };

        std::function<std::optional<Value::ID>(Expr::ID, std::optional<Type::ID>)> lower_expression;
        std::function<bool(Expr::ID, FunctionDecl::ID, std::span<const Argument>, std::optional<CallArgument>,
                           std::optional<Value::ID>&, std::optional<Place::ID>&)> lower_selected_call;
        std::function<bool(Expr::ID, std::optional<Value::ID>&, std::optional<Place::ID>&)> lower_call;
        std::function<bool(Expr::ID, std::optional<Value::ID>&, std::optional<Place::ID>&)> lower_member_call;
        std::function<bool(Expr::ID, std::optional<Value::ID>&, std::optional<Place::ID>&)> lower_operator_call;
        std::function<std::optional<Place::ID>(Expr::ID)> lower_tagged_result_operand;
        std::function<bool(Expr::ID, std::optional<Value::ID>&)> lower_abbreviated_dispatch;
        std::function<bool(Expr::ID, std::optional<Value::ID>&)> lower_compound_dispatch;
        std::function<std::optional<bool>(Expr::ID)> lower_statement;
        const auto append_projection = [&](Place::ID parent_id, Type::ID projected_type, Place::Projection projection,
                                           core::SourceSpan span) -> std::optional<Place::ID> {
            if (!parent_id || parent_id.index() >= body.places.size() || program.find_type(projected_type) == nullptr) {
                return std::nullopt;
            }
            const Place& parent = body.places[parent_id.index()];
            Place projected = parent;
            projected.id = Place::ID{static_cast<u32>(body.places.size() + 1)};
            projected.type = projected_type;
            projected.projections.push_back(std::move(projection));
            projected.source_span = span;
            body.places.push_back(std::move(projected));
            return body.places.back().id;
        };
        emit_object_destruction = [&](Place::ID object, bool end_lifetime,
                                      std::optional<RelocationSourceKind> relocation_source_kind) {
            if (!object || object.index() >= body.places.size()) {
                return false;
            }
            const Place current_place = body.places[object.index()];
            const Type* object_type = program.find_type(current_place.type);
            const Class* object_class = object_type != nullptr && object_type->class_type ? program.find_class(*object_type->class_type) : nullptr;
            if (object_class == nullptr || object_type->pointer_depth != 0 || object_type->reference_kind != ReferenceKind::none ||
                !object_type->array_extents.empty()) {
                return false;
            }
            if (object_class->destruction_plan.destructor) {
                if (!object_class->destruction_plan.destructor_instance) {
                    return false;
                }
                const FunctionInstance* destructor = program.find_function_instance(*object_class->destruction_plan.destructor_instance);
                if (destructor == nullptr || !destructor->signature || destructor->signature->parameters.empty() ||
                    !destructor->signature->parameters.front().is_object_parameter) {
                    return false;
                }
                BasicBlock::Instruction call;
                call.source_span = current_place.source_span;
                call.operation = BasicBlock::Instruction::Call{
                    std::nullopt, std::nullopt, destructor->id,
                    CallArgument{PlaceArgument{object, destructor->signature->parameters.front().requires_mutable_access
                                                               ? PlaceArgumentAccess::mutable_access
                                                               : PlaceArgumentAccess::read_only}},
                    {}};
                current_block->instructions.push_back(std::move(call));
            }
            for (const DestructionSubobject& subobject : object_class->destruction_plan.subobjects) {
                std::optional<Place::ID> projected;
                if (subobject.layout_index < object_class->bases.size()) {
                    const Class::ID base_id = object_class->bases[subobject.layout_index].class_type;
                    Type base_type;
                    base_type.kind = TypeKind::class_type;
                    base_type.class_type = base_id;
                    projected = append_projection(object, program.intern_type(std::move(base_type)),
                                                  Place::BaseProjection{subobject.layout_index}, current_place.source_span);
                } else {
                    const usize field_layout_index = subobject.layout_index - object_class->bases.size();
                    usize nonstatic_index = 0;
                    std::optional<usize> field_index;
                    for (usize index = 0; index < object_class->fields.size(); ++index) {
                        if (object_class->fields[index].is_static) continue;
                        if (nonstatic_index++ == field_layout_index) {
                            field_index = index;
                            break;
                        }
                    }
                    if (!field_index || object_class->fields[*field_index].type != subobject.type) {
                        return false;
                    }
                    projected = append_projection(object, subobject.type, Place::FieldProjection{*field_index}, current_place.source_span);
                }
                if (!projected || !emit_object_destruction(*projected, true, relocation_source_kind)) {
                    return false;
                }
            }
            if (end_lifetime) {
                BasicBlock::Instruction end_lifetime_instruction;
                end_lifetime_instruction.source_span = current_place.source_span;
                end_lifetime_instruction.operation = BasicBlock::Instruction::Destroy{object, relocation_source_kind};
                current_block->instructions.push_back(std::move(end_lifetime_instruction));
            }
            return true;
        };
        const auto emit_relocation_expiration = [&](Value::ID reference, Place::ID object,
                                                    RelocationSourceKind source_kind) {
            if (source_kind != RelocationSourceKind::ordinary_indirect_designation || !reference ||
                reference.index() >= body.values.size() || !object || object.index() >= body.places.size()) {
                return false;
            }
            const Type* object_type = program.find_type(body.places[object.index()].type);
            if (object_type == nullptr || object_type->kind == TypeKind::tagged_result ||
                object_type->reference_kind != ReferenceKind::none || object_type->pointer_depth != 0 ||
                !object_type->array_extents.empty() ||
                (object_type->kind == TypeKind::builtin && object_type->builtin == core::BuiltinType::void_type)) {
                return false;
            }
            if (object_type->kind == TypeKind::class_type) {
                if (!emit_object_destruction || !emit_object_destruction(object, true, source_kind)) {
                    return false;
                }
            } else {
                BasicBlock::Instruction end_lifetime;
                end_lifetime.source_span = body.places[object.index()].source_span;
                end_lifetime.operation = BasicBlock::Instruction::Destroy{object, source_kind};
                current_block->instructions.push_back(std::move(end_lifetime));
            }
            BasicBlock::Instruction expire;
            expire.source_span = body.values[reference.index()].source_span;
            expire.operation = BasicBlock::Instruction::ExpireTemporaryReference{reference, object, source_kind};
            current_block->instructions.push_back(std::move(expire));
            ordinary_relocation_sources.erase(reference);
            return true;
        };
        emit_tagged_result_destruction = [&](Place::ID result) {
            if (!result || result.index() >= body.places.size()) return false;
            const Place result_place = body.places[result.index()];
            const Type* result_type = program.find_type(result_place.type);
            if (result_type == nullptr || result_type->kind != TypeKind::tagged_result ||
                result_type->result_alternatives.empty()) {
                return false;
            }
            const u32 first_block = static_cast<u32>(additional_blocks.size() + 2);
            const BasicBlock::ID merge_id{first_block + static_cast<u32>(result_type->result_alternatives.size())};
            const usize branch_base = additional_blocks.size();
            BasicBlock::Terminator::ResultSwitch switch_control;
            switch_control.result = result;
            for (usize index = 0; index < result_type->result_alternatives.size(); ++index) {
                const Type::ID alternative_id = result_type->result_alternatives[index];
                const Type* alternative_type = program.find_type(alternative_id);
                if (alternative_type == nullptr) return false;
                const bool void_alternative = alternative_type->kind == TypeKind::builtin &&
                                              alternative_type->builtin == core::BuiltinType::void_type &&
                                              alternative_type->pointer_depth == 0 &&
                                              alternative_type->reference_kind == ReferenceKind::none &&
                                              alternative_type->array_extents.empty();
                const BasicBlock::ID branch_id{first_block + static_cast<u32>(index)};
                BasicBlock branch;
                branch.id = branch_id;
                branch.source_span = result_place.source_span;
                std::optional<Place::ID> payload;
                if (!void_alternative) {
                    payload = append_projection(result, alternative_id, Place::TaggedPayloadProjection{index}, result_place.source_span);
                    if (!payload) return false;
                }
                switch_control.cases.push_back({index, branch_id, payload});
                additional_blocks.push_back(std::move(branch));
            }
            BasicBlock merge;
            merge.id = merge_id;
            merge.source_span = result_place.source_span;
            const usize merge_index = additional_blocks.size();
            additional_blocks.push_back(std::move(merge));
            current_block->terminator.source_span = result_place.source_span;
            current_block->terminator.control = std::move(switch_control);
            for (usize index = 0; index < result_type->result_alternatives.size(); ++index) {
                current_block = &additional_blocks.at(branch_base + index);
                const Type* alternative_type = program.find_type(result_type->result_alternatives[index]);
                if (alternative_type != nullptr && alternative_type->kind == TypeKind::class_type) {
                    const auto payload = append_projection(result, alternative_type->id,
                                                           Place::TaggedPayloadProjection{index}, result_place.source_span);
                    if (!payload || !emit_object_destruction(*payload, true, std::nullopt)) return false;
                }
                current_block->terminator.source_span = result_place.source_span;
                current_block->terminator.control = BasicBlock::Terminator::Branch{merge_id, {}};
            }
            current_block = &additional_blocks.at(merge_index);
            BasicBlock::Instruction destroy;
            destroy.source_span = result_place.source_span;
            destroy.operation = BasicBlock::Instruction::DestroyTaggedResult{result};
            current_block->instructions.push_back(std::move(destroy));
            return true;
        };
        lower_place = [&](Expr::ID expression_id) -> std::optional<Place::ID> {
            if (ast.is<NameExpr>(expression_id)) {
                const frontend::Token::Symbol name = ast.get<NameExpr>(expression_id).name;
                if (const auto found = locals.find(name); found != locals.end()) {
                    return found->second;
                }
                for (usize index = 0; index < function.parameters.size(); ++index) {
                    if (function.parameters[index].name != name) {
                        continue;
                    }
                    const auto* incoming = std::get_if<Value::ID>(&body.parameter_bindings.at(index));
                    const Type* type = incoming == nullptr ? nullptr : program.find_type(body.values.at(incoming->index()).type);
                    if (type == nullptr || !type->qualifiers.is_slice()) {
                        return std::nullopt;
                    }
                    const Place::ID place_id{static_cast<u32>(body.places.size() + 1)};
                    Place place{place_id, {}, type->id, {}, expression_id.span};
                    place.slice_value_root = *incoming;
                    body.places.push_back(std::move(place));
                    return place_id;
                }
                return std::nullopt;
            }
            if (ast.is<UnaryExpr>(expression_id) && ast.get<UnaryExpr>(expression_id).operation == frontend::Token::Kind::punc_star) {
                const UnaryExpr& unary = ast.get<UnaryExpr>(expression_id);
                const auto parent = lower_place(unary.operand);
                const Type::ID source_type_id = parent ? body.places.at(parent->index()).type : Type::ID{};
                const Type* source_type = program.find_type(source_type_id);
                const TypedExpression* result_fact = program.find_typed_expression(expression_id, semantic_context);
                if (!parent || source_type == nullptr || result_fact == nullptr) {
                    return std::nullopt;
                }
                if (source_type->pointer_depth == 0 && source_type->reference_kind == ReferenceKind::none) {
                    return std::nullopt;
                }
                return append_projection(*parent, result_fact->type, Place::DereferenceProjection{}, expression_id.span);
            }
            if (ast.is<MemberExpr>(expression_id)) {
                const MemberExpr& member = ast.get<MemberExpr>(expression_id);
                auto parent = lower_place(member.object);
                if (!parent) {
                    return std::nullopt;
                }
                Type::ID object_type_id = body.places.at(parent->index()).type;
                const Type* object_type = program.find_type(object_type_id);
                if (object_type == nullptr) {
                    return std::nullopt;
                }
                if (member.through_pointer) {
                    if (object_type->pointer_depth == 0 && object_type->reference_kind == ReferenceKind::none) {
                        return std::nullopt;
                    }
                    Type pointee = *object_type;
                    if (pointee.pointer_depth != 0) {
                        --pointee.pointer_depth;
                    } else {
                        pointee.reference_kind = ReferenceKind::none;
                    }
                    object_type_id = program.intern_type(std::move(pointee));
                    parent = append_projection(*parent, object_type_id, Place::DereferenceProjection{}, member.span);
                    if (!parent) {
                        return std::nullopt;
                    }
                }
                const Type* class_type = program.find_type(object_type_id);
                if (class_type == nullptr || class_type->kind != TypeKind::class_type || !class_type->class_type) {
                    return std::nullopt;
                }
                const std::vector<FieldPath> matches = find_member_paths(program, interner, *class_type->class_type, member.member);
                if (matches.size() != 1) {
                    return std::nullopt;
                }
                for (const usize base_index : matches.front().bases) {
                    const Type* current = program.find_type(body.places.at(parent->index()).type);
                    const Class* current_class = current != nullptr && current->class_type ? program.find_class(*current->class_type) : nullptr;
                    if (current_class == nullptr || base_index >= current_class->bases.size()) {
                        return std::nullopt;
                    }
                    Type base_type = *current;
                    base_type.class_type = current_class->bases[base_index].class_type;
                    const Type::ID base_type_id = program.intern_type(std::move(base_type));
                    parent = append_projection(*parent, base_type_id, Place::BaseProjection{base_index}, member.span);
                    if (!parent) {
                        return std::nullopt;
                    }
                }
                Type::ID field_view_type = matches.front().type;
                if (const TypedExpression* typed = program.find_typed_expression(expression_id, semantic_context)) {
                    const Type* declared_field_type = program.find_type(matches.front().type);
                    const Type* contextual_field_type = program.find_type(typed->type);
                    if (declared_field_type == nullptr || contextual_field_type == nullptr) {
                        return std::nullopt;
                    }
                    Type declared_identity = *declared_field_type;
                    Type contextual_identity = *contextual_field_type;
                    declared_identity.id = {};
                    contextual_identity.id = {};
                    const bool declared_const = declared_identity.qualifiers.object_is_const();
                    const bool contextual_const = contextual_identity.qualifiers.object_is_const();
                    declared_identity.qualifiers.object_constness = ObjectConstness::mutable_object;
                    contextual_identity.qualifiers.object_constness = ObjectConstness::mutable_object;
                    if (!TypeEqual{}(declared_identity, contextual_identity) || (declared_const && !contextual_const)) {
                        return std::nullopt;
                    }
                    field_view_type = typed->type;
                }
                return append_projection(*parent, field_view_type, Place::FieldProjection{matches.front().field_index}, member.span);
            }
            if (ast.is<SubscriptExpr>(expression_id)) {
                const SubscriptExpr& subscript = ast.get<SubscriptExpr>(expression_id);
                const auto parent = lower_place(subscript.object);
                const Type* parent_type = parent ? program.find_type(body.places.at(parent->index()).type) : nullptr;
                const TypedExpression* result_fact = program.find_typed_expression(expression_id, semantic_context);
                const std::optional<Type> derived_element = parent_type == nullptr ? std::nullopt : indexed_element_type(*parent_type);
                const Type* semantic_element = result_fact == nullptr ? nullptr : program.find_type(result_fact->type);
                if (!parent || parent_type == nullptr || !derived_element) {
                    if (failure != nullptr) {
                        failure->source_span = expression_id.span;
                        failure->message = "Subscript base is not a resolved array, pointer, reference, or slice place";
                    }
                    return std::nullopt;
                }
                if (result_fact != nullptr && (semantic_element == nullptr || !TypeEqual{}(*derived_element, *semantic_element))) {
                    if (failure != nullptr) {
                        failure->source_span = expression_id.span;
                        failure->message = "Subscript element type disagrees with semantic analysis";
                    }
                    return std::nullopt;
                }
                auto index_type_id = infer_simple_type(subscript.index);
                if (!index_type_id && ast.is<IntegerExpr>(subscript.index)) {
                    Type index_type;
                    index_type.kind = TypeKind::builtin;
                    index_type.builtin = core::BuiltinType::usize;
                    index_type_id = program.intern_type(std::move(index_type));
                }
                const Type* index_type = index_type_id ? program.find_type(*index_type_id) : nullptr;
                const auto index_value = index_type == nullptr ? std::nullopt : lower_expression(subscript.index, index_type->id);
                if (!index_value) {
                    if (failure != nullptr) {
                        failure->source_span = subscript.index.span;
                        failure->message = "Subscript index cannot be lowered to an integer value";
                    }
                    return std::nullopt;
                }
                Type::ID element_type = result_fact != nullptr ? result_fact->type : program.intern_type(*derived_element);
                return append_projection(*parent, element_type, Place::IndexProjection{*index_value}, expression_id.span);
            }
            return std::nullopt;
        };
        const auto lower_receiver_place = [&](Expr::ID object_expression, bool through_pointer, const std::vector<usize>& base_path,
                                              Type::ID formal_type, bool mutable_access, core::SourceSpan span)
            -> std::optional<PlaceArgument> {
            auto place = lower_place(object_expression);
            if (!place) {
                return std::nullopt;
            }
            const Type* receiver_type = program.find_type(body.places.at(place->index()).type);
            if (receiver_type == nullptr) {
                return std::nullopt;
            }
            if (through_pointer) {
                if (receiver_type->pointer_depth == 0 && receiver_type->reference_kind == ReferenceKind::none) {
                    return std::nullopt;
                }
                Type object_type = *receiver_type;
                if (object_type.pointer_depth != 0) {
                    --object_type.pointer_depth;
                } else {
                    object_type.reference_kind = ReferenceKind::none;
                }
                const Type::ID object_type_id = program.intern_type(std::move(object_type));
                place = append_projection(*place, object_type_id, Place::DereferenceProjection{}, span);
                if (!place) {
                    return std::nullopt;
                }
            }
            for (const usize base_index : base_path) {
                const Type* current_type = program.find_type(body.places.at(place->index()).type);
                const Class* current_class = current_type != nullptr && current_type->class_type
                                                 ? program.find_class(*current_type->class_type)
                                                 : nullptr;
                if (current_class == nullptr || base_index >= current_class->bases.size()) {
                    return std::nullopt;
                }
                Type base_type = *current_type;
                base_type.class_type = current_class->bases[base_index].class_type;
                const Type::ID base_type_id = program.intern_type(std::move(base_type));
                place = append_projection(*place, base_type_id, Place::BaseProjection{base_index}, span);
                if (!place) {
                    return std::nullopt;
                }
            }
            const Type* projected = program.find_type(body.places.at(place->index()).type);
            const Type* formal = program.find_type(formal_type);
            if (projected == nullptr || formal == nullptr) {
                return std::nullopt;
            }
            Type projected_identity = *projected;
            Type formal_identity = *formal;
            projected_identity.id = {};
            formal_identity.id = {};
            projected_identity.qualifiers = {};
            formal_identity.qualifiers = {};
            if (!TypeEqual{}(projected_identity, formal_identity) ||
                (projected->qualifiers.object_is_const() && !formal->qualifiers.object_is_const())) {
                return std::nullopt;
            }
            return PlaceArgument{*place, mutable_access ? PlaceArgumentAccess::mutable_access : PlaceArgumentAccess::read_only};
        };
        lower_selected_call = [&](Expr::ID expression_id, FunctionDecl::ID selected, std::span<const Argument> arguments,
                                  std::optional<CallArgument> receiver, std::optional<Value::ID>& result,
                                  std::optional<Place::ID>& result_place) {
            if (!selected || program.find_function(selected) == nullptr) {
                return false;
            }
            const SelectedFunctionFact* selected_fact = program.find_selected_function_fact(expression_id, instance.id);
            const FunctionInstance* target_instance = selected_fact != nullptr && selected_fact->target_key
                                                           ? program.find_function_instance(*selected_fact->target_key)
                                                           : nullptr;
            if (target_instance == nullptr || !target_instance->signature) {
                return false;
            }
            const bool has_object_parameter = !target_instance->signature->parameters.empty() &&
                                              target_instance->signature->parameters.front().is_object_parameter;
            const usize first_argument = has_object_parameter ? 1 : 0;
            if (receiver.has_value() != has_object_parameter || target_instance->signature->parameters.size() != arguments.size() + first_argument) {
                return false;
            }
            BasicBlock::Instruction::Call operation;
            operation.callee = target_instance->id;
            operation.receiver = std::move(receiver);
            for (usize index = 0; index < arguments.size(); ++index) {
                const Argument& argument = arguments[index];
                const Parameter& parameter = target_instance->signature->parameters[index + first_argument];
                if (parameter.requires_mutable_access) {
                    if (argument.access != AccessRequest::mutable_access) {
                        return false;
                    }
                    const auto place = lower_place(argument.expression);
                    const Type* actual_type = place ? program.find_type(body.places.at(place->index()).type) : nullptr;
                    const Type* formal_type = program.find_type(parameter.type);
                    if (actual_type == nullptr || formal_type == nullptr) {
                        return false;
                    }
                    Type actual_identity = *actual_type;
                    Type formal_identity = *formal_type;
                    actual_identity.id = {};
                    formal_identity.id = {};
                    actual_identity.qualifiers.access = AccessQualification::read_only;
                    formal_identity.qualifiers.access = AccessQualification::read_only;
                    if (!TypeEqual{}(actual_identity, formal_identity) ||
                        (actual_type->qualifiers.object_is_const() && !formal_type->qualifiers.object_is_const())) {
                        return false;
                    }
                    operation.arguments.emplace_back(PlaceArgument{*place, PlaceArgumentAccess::mutable_access});
                    continue;
                }
                const auto value = lower_expression(argument.expression, parameter.type);
                if (!value) {
                    return false;
                }
                const auto coerced = coerce_value(*value, parameter.type, argument.expression.span);
                if (!coerced) {
                    return false;
                }
                operation.arguments.emplace_back(*coerced);
            }
            std::optional<Type::ID> result_type;
            bool void_result = false;
            bool tagged_result = false;
            if (const auto* ordinary = std::get_if<OrdinaryResultContract>(&target_instance->signature->contract)) {
                const Type* type = program.find_type(ordinary->type);
                if (type == nullptr) {
                    return false;
                }
                tagged_result = type->kind == TypeKind::tagged_result;
                void_result = type->kind == TypeKind::builtin && type->builtin == core::BuiltinType::void_type &&
                              type->pointer_depth == 0 && type->reference_kind == ReferenceKind::none &&
                              type->array_extents.empty();
                if (!void_result) {
                    result_type = ordinary->type;
                }
            } else {
                return false;
            }
            if (tagged_result) {
                const Storage::ID storage_id{static_cast<u32>(body.storages.size() + 1)};
                body.storages.push_back(Storage{storage_id, *result_type, expression_id.span});
                const Place::ID place_id{static_cast<u32>(body.places.size() + 1)};
                body.places.push_back(Place{place_id, storage_id, *result_type, {}, expression_id.span});
                operation.result_destination = place_id;
                result_place = place_id;
                scopes.back().storages.push_back(storage_id);
                scopes.back().tagged_results.push_back(place_id);
                BasicBlock::Instruction live;
                live.source_span = expression_id.span;
                live.operation = BasicBlock::Instruction::StorageLive{storage_id};
                current_block->instructions.push_back(std::move(live));
            } else if (result_type) {
                operation.result = append_value(*result_type, expression_id.span);
            }
            BasicBlock::Instruction instruction;
            instruction.source_span = expression_id.span;
            instruction.operation = std::move(operation);
            current_block->instructions.push_back(std::move(instruction));
            result = std::get<BasicBlock::Instruction::Call>(current_block->instructions.back().operation).result;
            return true;
        };
        lower_call = [&](Expr::ID expression_id, std::optional<Value::ID>& result, std::optional<Place::ID>& result_place) {
            if (!ast.is<CallExpr>(expression_id)) {
                return false;
            }
            const std::optional<FunctionDecl::ID> selected = program.find_selected_function(expression_id, instance.id);
            return selected && lower_selected_call(expression_id, *selected, ast.get<CallExpr>(expression_id).arguments,
                                                   std::nullopt, result, result_place);
        };
        lower_member_call = [&](Expr::ID expression_id, std::optional<Value::ID>& result,
                                std::optional<Place::ID>& result_place) {
            if (!ast.is<MemberCallExpr>(expression_id)) return false;
            const MemberCallExpr& call = ast.get<MemberCallExpr>(expression_id);
            const auto selected = program.find_selected_function(expression_id, instance.id);
            const SelectedFunctionFact* fact = program.find_selected_function_fact(expression_id, instance.id);
            const FunctionInstance* target = fact != nullptr && fact->target_key
                                                 ? program.find_function_instance(*fact->target_key) : nullptr;
            if (!selected || target == nullptr || !target->signature || target->signature->parameters.empty() ||
                !target->signature->parameters.front().is_object_parameter) return false;
            const Parameter& parameter = target->signature->parameters.front();
            const auto receiver = lower_receiver_place(call.object, call.through_pointer, fact->receiver_base_path,
                                                       parameter.type, parameter.requires_mutable_access, call.span);
            return receiver && lower_selected_call(expression_id, *selected, call.arguments, CallArgument{*receiver}, result,
                                                   result_place);
        };
        lower_operator_call = [&](Expr::ID expression_id, std::optional<Value::ID>& result,
                                  std::optional<Place::ID>& result_place) {
            if (!ast.is<OperatorCallExpr>(expression_id)) return false;
            const OperatorCallExpr& call = ast.get<OperatorCallExpr>(expression_id);
            const auto selected = program.find_selected_function(expression_id, instance.id);
            const Function* declaration = selected ? program.find_function(*selected) : nullptr;
            const SelectedFunctionFact* fact = program.find_selected_function_fact(expression_id, instance.id);
            const FunctionInstance* target = fact != nullptr && fact->target_key
                                                 ? program.find_function_instance(*fact->target_key) : nullptr;
            if (!selected || declaration == nullptr || call.receiver.has_value() != declaration->has_object_parameter)
                return false;
            std::optional<CallArgument> receiver;
            if (call.receiver) {
                if (target == nullptr || !target->signature || target->signature->parameters.empty() ||
                    !target->signature->parameters.front().is_object_parameter) return false;
                const Parameter& parameter = target->signature->parameters.front();
                const auto place = lower_receiver_place(*call.receiver, call.receiver_through_pointer, fact->receiver_base_path,
                                                         parameter.type, parameter.requires_mutable_access, expression_id.span);
                if (!place) return false;
                receiver = CallArgument{*place};
            }
            return lower_selected_call(expression_id, *selected, call.arguments, std::move(receiver), result, result_place);
        };
        lower_tagged_result_operand = [&](Expr::ID expression_id) -> std::optional<Place::ID> {
            std::optional<Value::ID> ignored_value;
            std::optional<Place::ID> result_place;
            bool lowered = false;
            if (ast.is<CallExpr>(expression_id)) {
                lowered = lower_call(expression_id, ignored_value, result_place);
            } else if (ast.is<MemberCallExpr>(expression_id)) {
                lowered = lower_member_call(expression_id, ignored_value, result_place);
            } else if (ast.is<OperatorCallExpr>(expression_id)) {
                lowered = lower_operator_call(expression_id, ignored_value, result_place);
            }
            return lowered ? result_place : std::nullopt;
        };
        lower_expression = [&](Expr::ID expression_id, std::optional<Type::ID> expected_type) -> std::optional<Value::ID> {
            if (ast.is<NullptrExpr>(expression_id)) {
                const TypedExpression* typed = program.find_typed_expression(expression_id, semantic_context);
                if (typed == nullptr) {
                    return std::nullopt;
                }
                const Type* type = program.find_type(typed->type);
                if (type == nullptr || type->kind != TypeKind::null_pointer || type->pointer_depth != 0 ||
                    type->reference_kind != ReferenceKind::none || !type->array_extents.empty() ||
                    type->qualifiers != TypeQualifiers{}) {
                    return std::nullopt;
                }
                const Value::ID result = append_value(typed->type, expression_id.span);
                BasicBlock::Instruction instruction;
                instruction.source_span = expression_id.span;
                instruction.operation = BasicBlock::Instruction::NullPointerConstant{result};
                current_block->instructions.push_back(std::move(instruction));
                return result;
            }
            if (ast.is<StringExpr>(expression_id)) {
                const TypedExpression* typed = program.find_typed_expression(expression_id, semantic_context);
                const std::optional<Type::ID> type_id = typed != nullptr ? std::optional<Type::ID>{typed->type} : expected_type;
                const Type* type = type_id ? program.find_type(*type_id) : nullptr;
                if (type == nullptr || type->kind != TypeKind::builtin || type->builtin != core::BuiltinType::char_type ||
                    type->pointer_depth != 1 || type->reference_kind != ReferenceKind::none || !type->array_extents.empty() ||
                    type->qualifiers.is_slice()) {
                    return std::nullopt;
                }
                const auto bytes = frontend::decode_string_literal(interner.find(ast.get<StringExpr>(expression_id).value));
                if (!bytes) {
                    return std::nullopt;
                }
                const Value::ID result = append_value(*type_id, expression_id.span);
                BasicBlock::Instruction instruction;
                instruction.source_span = expression_id.span;
                instruction.operation = BasicBlock::Instruction::StringConstant{result, *bytes};
                current_block->instructions.push_back(std::move(instruction));
                return result;
            }
            if (ast.is<BooleanExpr>(expression_id)) {
                const TypedExpression* typed = program.find_typed_expression(expression_id, semantic_context);
                std::optional<Type::ID> type_id = typed != nullptr ? std::optional<Type::ID>{typed->type} : expected_type;
                if (!type_id) {
                    const auto boolean = std::find_if(program.types.begin(), program.types.end(), [](const Type& type) {
                        return type.kind == TypeKind::builtin && type.builtin == core::BuiltinType::bool_type && type.pointer_depth == 0 &&
                               type.reference_kind == ReferenceKind::none && type.array_extents.empty();
                    });
                    if (boolean != program.types.end()) {
                        type_id = boolean->id;
                    }
                }
                const Type* type = type_id ? program.find_type(*type_id) : nullptr;
                if (type == nullptr || type->kind != TypeKind::builtin || type->builtin != core::BuiltinType::bool_type) {
                    return std::nullopt;
                }
                return boolean_constant(ast.get<BooleanExpr>(expression_id).value, *type_id, expression_id.span);
            }
            if (ast.is<IntegerExpr>(expression_id)) {
                const TypedExpression* typed = program.find_typed_expression(expression_id, semantic_context);
                const std::optional<Type::ID> type = typed != nullptr ? std::optional<Type::ID>{typed->type} : expected_type;
                return type ? integer_constant(ast.get<IntegerExpr>(expression_id).value, *type, expression_id.span) : std::nullopt;
            }
            if (ast.is<IntegerMetaValueExpr>(expression_id)) {
                const TypedExpression* typed = program.find_typed_expression(expression_id, semantic_context);
                return typed != nullptr ? integer_boundary_constant(ast.get<IntegerMetaValueExpr>(expression_id), typed->type,
                                                                     expression_id.span)
                                        : std::nullopt;
            }
            if (ast.is<NameExpr>(expression_id)) {
                const NameExpr& name = ast.get<NameExpr>(expression_id);
                for (usize index = 0; index < function.parameters.size(); ++index) {
                    if (function.parameters[index].name == name.name) {
                        if (const auto* incoming = std::get_if<Value::ID>(&body.parameter_bindings.at(index))) {
                            return *incoming;
                        }
                        const auto local = locals.find(name.name);
                        if (local == locals.end()) return std::nullopt;
                        const Place& source = body.places.at(local->second.index());
                        const Value::ID loaded = append_value(source.type, expression_id.span);
                        BasicBlock::Instruction instruction;
                        instruction.source_span = expression_id.span;
                        instruction.operation = BasicBlock::Instruction::Load{loaded, local->second};
                        current_block->instructions.push_back(std::move(instruction));
                        return loaded;
                    }
                }
                const auto local = locals.find(name.name);
                if (local == locals.end()) {
                    return std::nullopt;
                }
                const Place* source = local->second ? &body.places.at(local->second.index()) : nullptr;
                if (source == nullptr) {
                    return std::nullopt;
                }
                const Value::ID id = append_value(source->type, expression_id.span);
                BasicBlock::Instruction instruction;
                instruction.source_span = expression_id.span;
                instruction.operation = BasicBlock::Instruction::Load{id, local->second};
                current_block->instructions.push_back(std::move(instruction));
                return id;
            }
            if (ast.is<CallExpr>(expression_id)) {
                if (const ConstructionPlan* construction = program.find_construction_plan(expression_id, instance.id)) {
                    const Type* type = program.find_type(construction->object_type);
                    const bool scalar_value = type != nullptr && type->kind == TypeKind::builtin &&
                                              core::is_zero_constructible_scalar(type->builtin) &&
                                              type->pointer_depth == 0;
                    const bool null_pointer_value = type != nullptr && type->kind == TypeKind::null_pointer && type->pointer_depth == 0;
                    const bool scalar_pointer = type != nullptr && type->pointer_depth != 0 &&
                                                type->reference_kind == ReferenceKind::none && type->array_extents.empty();
                    if (construction->kind != ConstructionPlan::Kind::implicit_default || type == nullptr ||
                        (!scalar_value && !scalar_pointer && !null_pointer_value) || !ast.get<CallExpr>(expression_id).arguments.empty()) {
                        if (failure != nullptr) {
                            failure->source_span = expression_id.span;
                            failure->message = "Default construction call is not a supported scalar, pointer, or null-pointer initialization";
                        }
                        return std::nullopt;
                    }
                    const Value::ID value = append_value(construction->object_type, expression_id.span);
                    BasicBlock::Instruction zero;
                    zero.source_span = expression_id.span;
                    zero.operation = BasicBlock::Instruction::ZeroValue{value};
                    current_block->instructions.push_back(std::move(zero));
                    return value;
                }
                std::optional<Value::ID> result;
                std::optional<Place::ID> result_place;
                if (!lower_call(expression_id, result, result_place)) {
                    if (failure != nullptr) {
                        usize other_construction_plans = 0;
                        for (const ConstructionPlan& candidate : program.construction_plans) {
                            if (candidate.syntax_site.kind == expression_id.kind && candidate.syntax_site.index == expression_id.index) {
                                ++other_construction_plans;
                            }
                        }
                        failure->source_span = expression_id.span;
                        failure->message = "Selected call " + std::string(interner.find(ast.get<CallExpr>(expression_id).callee)) +
                                           " has no supported CFG lowering (current construction plan: " +
                                           (program.find_construction_plan(expression_id, instance.id) != nullptr ? "yes" : "no") +
                                           ", plans for syntax node: " + std::to_string(other_construction_plans) +
                                           ", selected function fact: " +
                                           (program.find_selected_function_fact(expression_id, instance.id) != nullptr ? "yes" : "no") + ")";
                    }
                    return std::nullopt;
                }
                return result;
            }
            if (ast.is<NewExpr>(expression_id)) {
                const ConstructionPlan* construction = program.find_construction_plan(expression_id, instance.id);
                const NewExpr& creation = ast.get<NewExpr>(expression_id);
                if (construction == nullptr || !construction->storage_expression || !construction->storage_pointer_type) {
                    return std::nullopt;
                }
                const auto storage = lower_expression(*construction->storage_expression, *construction->storage_pointer_type);
                if (!storage) {
                    return std::nullopt;
                }
                const Type* object_type = program.find_type(construction->object_type);
                if (object_type == nullptr) {
                    return std::nullopt;
                }
                Value::ID initialized_value;
                if (construction->kind == ConstructionPlan::Kind::implicit_default) {
                    initialized_value = append_value(construction->object_type, expression_id.span);
                    BasicBlock::Instruction zero;
                    zero.source_span = expression_id.span;
                    zero.operation = BasicBlock::Instruction::ZeroValue{initialized_value};
                    current_block->instructions.push_back(std::move(zero));
                } else if (construction->kind == ConstructionPlan::Kind::direct_scalar_initialization && construction->arguments.size() == 1) {
                    const auto initializer = lower_expression(construction->arguments.front(), construction->object_type);
                    const auto converted = initializer ? coerce_value(*initializer, construction->object_type,
                                                                      construction->arguments.front().span) : std::nullopt;
                    if (!converted) {
                        return std::nullopt;
                    }
                    initialized_value = *converted;
                } else {
                    return std::nullopt;
                }
                BasicBlock::Instruction store;
                store.source_span = expression_id.span;
                store.operation = BasicBlock::Instruction::StoreIndirect{*storage, initialized_value};
                current_block->instructions.push_back(std::move(store));
                const TypedExpression* typed = program.find_typed_expression(expression_id, semantic_context);
                if (typed == nullptr) {
                    return std::nullopt;
                }
                const Value::ID reference = append_value(typed->type, expression_id.span);
                BasicBlock::Instruction bind;
                bind.source_span = expression_id.span;
                bind.operation = BasicBlock::Instruction::ReferenceFromPointer{reference, *storage};
                current_block->instructions.push_back(std::move(bind));
                return reference;
            }
            if (ast.is<ResultDispatchExpr>(expression_id)) {
                const ResultDispatchFact* dispatch_fact = program.find_result_dispatch_fact(expression_id, instance.id);
                if (dispatch_fact != nullptr && dispatch_fact->form == ResultDispatchFact::Form::abbreviated) {
                    std::optional<Value::ID> value;
                    return lower_abbreviated_dispatch(expression_id, value) ? value : std::nullopt;
                }
                std::optional<Value::ID> value;
                return lower_compound_dispatch(expression_id, value) ? value : std::nullopt;
            }
            if (ast.is<MemberCallExpr>(expression_id)) {
                std::optional<Value::ID> result;
                std::optional<Place::ID> result_place;
                if (!lower_member_call(expression_id, result, result_place)) return std::nullopt;
                return result;
            }
            if (ast.is<OperatorCallExpr>(expression_id)) {
                std::optional<Value::ID> result;
                std::optional<Place::ID> result_place;
                if (!lower_operator_call(expression_id, result, result_place)) return std::nullopt;
                return result;
            }
            if (ast.is<MemberExpr>(expression_id) || ast.is<SubscriptExpr>(expression_id)) {
                const TypedExpression* typed = program.find_typed_expression(expression_id, semantic_context);
                const auto place = lower_place(expression_id);
                if (!place) {
                    return std::nullopt;
                }
                const Type::ID place_type = body.places.at(place->index()).type;
                const Type* semantic_type = typed == nullptr ? nullptr : program.find_type(typed->type);
                const Type* resolved_place_type = program.find_type(place_type);
                if (resolved_place_type == nullptr ||
                    (typed != nullptr && (semantic_type == nullptr || !TypeEqual{}(*semantic_type, *resolved_place_type)))) {
                    if (failure != nullptr) {
                        failure->source_span = expression_id.span;
                        failure->message = "Place-based expression type disagrees with semantic analysis";
                    }
                    return std::nullopt;
                }
                const Value::ID result = append_value(place_type, expression_id.span);
                BasicBlock::Instruction instruction;
                instruction.source_span = expression_id.span;
                instruction.operation = BasicBlock::Instruction::Load{result, *place};
                current_block->instructions.push_back(std::move(instruction));
                return result;
            }
            if (ast.is<AssignmentExpr>(expression_id)) {
                const AssignmentExpr& assignment = ast.get<AssignmentExpr>(expression_id);
                if (assignment.operation != frontend::Token::Kind::punc_equal ||
                    program.find_selected_function(expression_id, instance.id)) {
                    return std::nullopt;
                }
                const auto destination = lower_place(assignment.target);
                if (!destination) {
                    return std::nullopt;
                }
                const Type::ID target_type = body.places.at(destination->index()).type;
                const auto lowered = lower_expression(assignment.value, target_type);
                const auto value = lowered ? coerce_value(*lowered, target_type, assignment.value.span) : std::nullopt;
                if (!value) {
                    return std::nullopt;
                }
                BasicBlock::Instruction instruction;
                instruction.source_span = expression_id.span;
                instruction.operation = BasicBlock::Instruction::Store{*destination, *value};
                current_block->instructions.push_back(std::move(instruction));
                return value;
            }
            if (ast.is<UnaryExpr>(expression_id)) {
                const UnaryExpr& unary = ast.get<UnaryExpr>(expression_id);
                if (unary.operation == frontend::Token::Kind::punc_dollar) {
                    const RelocationFact* relocation = program.find_relocation_fact(expression_id, instance.id);
                    if (ast.is<SubscriptExpr>(unary.operand) && relocation == nullptr) {
                        if (failure != nullptr) {
                            failure->source_span = expression_id.span;
                            failure->message = "Indirect pointer relocation has no semantic source-category fact";
                        }
                        return std::nullopt;
                    }
                    if (relocation != nullptr && relocation->source_kind == RelocationSourceKind::ordinary_indirect_designation) {
                        const auto source = lower_place(unary.operand);
                        const TypedExpression* typed = program.find_typed_expression(expression_id, semantic_context);
                        if (!source || typed == nullptr) {
                            if (failure != nullptr) {
                                failure->source_span = expression_id.span;
                                failure->message = !source ? "Indirect pointer relocation operand has no resolved place"
                                                           : "Indirect pointer relocation has no resolved result type";
                            }
                            return std::nullopt;
                        }
                        const Value::ID result = append_value(typed->type, expression_id.span);
                        BasicBlock::Instruction instruction;
                        instruction.source_span = expression_id.span;
                        instruction.operation = BasicBlock::Instruction::RelocateTemporaryReference{
                            result, *source, relocation->source_kind};
                        current_block->instructions.push_back(std::move(instruction));
                        ordinary_relocation_sources.insert_or_assign(result, *source);
                        return result;
                    }
                }
                if (const std::optional<FunctionDecl::ID> selected = program.find_selected_function(expression_id, instance.id)) {
                    const SelectedFunctionFact* fact = program.find_selected_function_fact(expression_id, instance.id);
                    const FunctionInstance* target = fact != nullptr && fact->target_key
                                                         ? program.find_function_instance(*fact->target_key)
                                                         : nullptr;
                    if (target == nullptr || !target->signature) {
                        return std::nullopt;
                    }
                    const bool has_object_parameter = !target->signature->parameters.empty() &&
                                                      target->signature->parameters.front().is_object_parameter;
                    std::optional<CallArgument> receiver;
                    std::array<Argument, 1> arguments{Argument{unary.operand}};
                    usize argument_count = 1;
                    if (has_object_parameter) {
                        const Parameter& receiver_parameter = target->signature->parameters.front();
                        const auto lowered_receiver = lower_receiver_place(unary.operand, false, fact->receiver_base_path,
                                                                           receiver_parameter.type,
                                                                           receiver_parameter.requires_mutable_access,
                                                                           expression_id.span);
                        if (!lowered_receiver) {
                            return std::nullopt;
                        }
                        receiver = CallArgument{*lowered_receiver};
                        argument_count = 0;
                    }
                    std::optional<Value::ID> result;
                    std::optional<Place::ID> result_place;
                    if (!lower_selected_call(expression_id, *selected, std::span<const Argument>(arguments.data(), argument_count),
                                             std::move(receiver), result, result_place)) {
                        return std::nullopt;
                    }
                    return result;
                }
                if (unary.is_postfix) {
                    if (unary.operation != frontend::Token::Kind::punc_plusplus &&
                        unary.operation != frontend::Token::Kind::punc_minusminus) {
                        return std::nullopt;
                    }
                }
                const TypedExpression* typed = program.find_typed_expression(expression_id, semantic_context);
                const std::optional<Type::ID> result_type = typed != nullptr ? std::optional<Type::ID>{typed->type} : expected_type;
                const std::optional<Type::ID> operand_type = infer_simple_type(unary.operand);
                if (!result_type || !operand_type) {
                    return std::nullopt;
                }
                if (unary.operation == frontend::Token::Kind::punc_plusplus ||
                    unary.operation == frontend::Token::Kind::punc_minusminus) {
                    const Type* integer_type = program.find_type(*operand_type);
                    const auto width = integer_type != nullptr && integer_type->kind == TypeKind::builtin &&
                                               integer_type->pointer_depth == 0 &&
                                               integer_type->reference_kind == ReferenceKind::none &&
                                               integer_type->array_extents.empty()
                                           ? core::find_integer_type(integer_type->builtin)
                                           : std::nullopt;
                    const auto destination = lower_place(unary.operand);
                    if (!width || !destination || body.places.at(destination->index()).type != *operand_type ||
                        *result_type != *operand_type) {
                        return std::nullopt;
                    }
                    const Value::ID previous = append_value(*operand_type, unary.operand.span);
                    BasicBlock::Instruction load;
                    load.source_span = unary.operand.span;
                    load.operation = BasicBlock::Instruction::Load{previous, *destination};
                    current_block->instructions.push_back(std::move(load));
                    const auto one = integer_constant(1, *operand_type, expression_id.span);
                    if (!one) {
                        return std::nullopt;
                    }
                    const Value::ID updated = append_value(*operand_type, expression_id.span);
                    BasicBlock::Instruction arithmetic;
                    arithmetic.source_span = expression_id.span;
                    arithmetic.operation = BasicBlock::Instruction::Binary{
                        updated,
                        unary.operation == frontend::Token::Kind::punc_plusplus ? frontend::Token::Kind::punc_plus
                                                                                : frontend::Token::Kind::punc_minus,
                        previous,
                        *one};
                    current_block->instructions.push_back(std::move(arithmetic));
                    BasicBlock::Instruction store;
                    store.source_span = expression_id.span;
                    store.operation = BasicBlock::Instruction::Store{*destination, updated};
                    current_block->instructions.push_back(std::move(store));
                    return unary.is_postfix ? std::optional<Value::ID>{previous} : std::optional<Value::ID>{updated};
                }
                if (unary.operation == frontend::Token::Kind::punc_star) {
                    const Type* pointer_type = program.find_type(*operand_type);
                    if (pointer_type == nullptr || (pointer_type->pointer_depth == 0 && pointer_type->reference_kind == ReferenceKind::none)) {
                        return std::nullopt;
                    }
                    const auto pointer = lower_expression(unary.operand, *operand_type);
                    if (!pointer) {
                        return std::nullopt;
                    }
                    const Value::ID id = append_value(*result_type, expression_id.span);
                    BasicBlock::Instruction instruction;
                    instruction.source_span = expression_id.span;
                    instruction.operation = BasicBlock::Instruction::LoadIndirect{id, *pointer};
                    current_block->instructions.push_back(std::move(instruction));
                    return id;
                }
                if (unary.operation == frontend::Token::Kind::punc_ampersand && ast.is<NameExpr>(unary.operand)) {
                    const auto local = locals.find(ast.get<NameExpr>(unary.operand).name);
                    if (local == locals.end()) {
                        return std::nullopt;
                    }
                    const Value::ID id = append_value(*result_type, expression_id.span);
                    BasicBlock::Instruction instruction;
                    instruction.source_span = expression_id.span;
                    instruction.operation = BasicBlock::Instruction::AddressOf{id, local->second};
                    current_block->instructions.push_back(std::move(instruction));
                    return id;
                }
                const auto operand = lower_expression(unary.operand, operand_type);
                if (!operand || body.values.at(operand->index()).type != *operand_type) {
                    return std::nullopt;
                }
                switch (unary.operation) {
                case frontend::Token::Kind::punc_plus:
                case frontend::Token::Kind::punc_minus:
                case frontend::Token::Kind::punc_tilde:
                case frontend::Token::Kind::punc_exclamation:
                    break;
                default:
                    return std::nullopt;
                }
                const Value::ID id = append_value(*result_type, expression_id.span);
                BasicBlock::Instruction instruction;
                instruction.source_span = expression_id.span;
                instruction.operation = BasicBlock::Instruction::Unary{id, unary.operation, *operand};
                current_block->instructions.push_back(std::move(instruction));
                return id;
            }
            if (ast.is<CastExpr>(expression_id)) {
                const TypedExpression* typed = program.find_typed_expression(expression_id, semantic_context);
                const std::optional<Type::ID> target_type = typed != nullptr ? std::optional<Type::ID>{typed->type} : expected_type;
                const std::optional<Type::ID> operand_type = infer_simple_type(ast.get<CastExpr>(expression_id).operand);
                if (!target_type || !operand_type) {
                    return std::nullopt;
                }
                const Type* target = program.find_type(*target_type);
                const Type* operand = program.find_type(*operand_type);
                if (target == nullptr || operand == nullptr || !is_ir_cast_representable(*target, *operand)) {
                    return std::nullopt;
                }
                const auto source_value = lower_expression(ast.get<CastExpr>(expression_id).operand, *operand_type);
                if (!source_value || body.values.at(source_value->index()).type != *operand_type) {
                    return std::nullopt;
                }
                const Value::ID result = append_value(*target_type, expression_id.span);
                BasicBlock::Instruction instruction;
                instruction.source_span = expression_id.span;
                instruction.operation = BasicBlock::Instruction::Cast{result, *source_value};
                current_block->instructions.push_back(std::move(instruction));
                return result;
            }
            if (ast.is<BinaryExpr>(expression_id)) {
                const BinaryExpr& binary = ast.get<BinaryExpr>(expression_id);
                if (const std::optional<FunctionDecl::ID> selected = program.find_selected_function(expression_id, instance.id)) {
                    const SelectedFunctionFact* fact = program.find_selected_function_fact(expression_id, instance.id);
                    const FunctionInstance* target = fact != nullptr && fact->target_key
                                                         ? program.find_function_instance(*fact->target_key)
                                                         : nullptr;
                    if (target == nullptr || !target->signature) {
                        return std::nullopt;
                    }
                    const bool has_object_parameter = !target->signature->parameters.empty() &&
                                                      target->signature->parameters.front().is_object_parameter;
                    const std::array<Argument, 2> arguments{Argument{binary.left}, Argument{binary.right}};
                    std::optional<CallArgument> receiver;
                    usize first_argument = 0;
                    if (has_object_parameter) {
                        const Parameter& receiver_parameter = target->signature->parameters.front();
                        const auto lowered_receiver = lower_receiver_place(binary.left, false, fact->receiver_base_path,
                                                                           receiver_parameter.type,
                                                                           receiver_parameter.requires_mutable_access,
                                                                           expression_id.span);
                        if (!lowered_receiver) {
                            return std::nullopt;
                        }
                        receiver = CallArgument{*lowered_receiver};
                        first_argument = 1;
                    }
                    std::optional<Value::ID> result;
                    std::optional<Place::ID> result_place;
                    if (!lower_selected_call(expression_id, *selected,
                                             std::span<const Argument>(arguments.data() + first_argument, arguments.size() - first_argument),
                                             std::move(receiver), result, result_place)) {
                        return std::nullopt;
                    }
                    return result;
                }
                const TypedExpression* typed = program.find_typed_expression(expression_id, semantic_context);
                const std::optional<Type::ID> result_type = typed != nullptr ? std::optional<Type::ID>{typed->type} : expected_type;
                if (!result_type) {
                    if (failure != nullptr) {
                        failure->source_span = expression_id.span;
                        failure->message = "Binary expression has no resolved result type";
                    }
                    return std::nullopt;
                }
                if (binary.operation == frontend::Token::Kind::punc_plus) {
                    const auto left_semantic_id = infer_simple_type(binary.left);
                    const auto right_semantic_id = infer_simple_type(binary.right);
                    const Type* left_semantic = left_semantic_id ? program.find_type(*left_semantic_id) : nullptr;
                    const Type* right_semantic = right_semantic_id ? program.find_type(*right_semantic_id) : nullptr;
                    const bool pointer_left = left_semantic != nullptr && left_semantic->pointer_depth != 0 &&
                        left_semantic->reference_kind == ReferenceKind::none && left_semantic->array_extents.empty() &&
                        !left_semantic->qualifiers.is_slice();
                    const bool integer_right = right_semantic != nullptr && right_semantic->kind == TypeKind::builtin &&
                        core::find_integer_type(right_semantic->builtin).has_value() && right_semantic->pointer_depth == 0 &&
                        right_semantic->reference_kind == ReferenceKind::none && right_semantic->array_extents.empty() &&
                        !right_semantic->qualifiers.is_slice();
                    if (pointer_left && integer_right) {
                        const auto pointer_value = lower_expression(binary.left, *left_semantic_id);
                        const auto offset_value = lower_expression(binary.right, *right_semantic_id);
                        if (!pointer_value || !offset_value || *result_type != *left_semantic_id) {
                            return std::nullopt;
                        }
                        const Value::ID result = append_value(*result_type, expression_id.span);
                        BasicBlock::Instruction instruction;
                        instruction.source_span = expression_id.span;
                        instruction.operation = BasicBlock::Instruction::PointerOffset{result, *pointer_value, *offset_value};
                        current_block->instructions.push_back(std::move(instruction));
                        return result;
                    }
                }
                if (binary.operation == frontend::Token::Kind::punc_ampersandampersand ||
                    binary.operation == frontend::Token::Kind::punc_pipepipe) {
                    const Type* boolean_type = program.find_type(*result_type);
                    if (boolean_type == nullptr || boolean_type->kind != TypeKind::builtin ||
                        boolean_type->builtin != core::BuiltinType::bool_type) {
                        return std::nullopt;
                    }
                    const auto left = lower_expression(binary.left, *result_type);
                    if (!left || body.values.at(left->index()).type != *result_type) {
                        return std::nullopt;
                    }
                    const bool conjunction = binary.operation == frontend::Token::Kind::punc_ampersandampersand;
                    const u32 first_block = static_cast<u32>(additional_blocks.size() + 2);
                    const BasicBlock::ID right_id{first_block};
                    const BasicBlock::ID merge_id{first_block + 1};
                    const usize right_index = additional_blocks.size();
                    const usize merge_index = right_index + 1;
                    const Value::ID result_id = append_value(*result_type, expression_id.span);
                    const auto short_circuit_value = boolean_constant(!conjunction, *result_type, expression_id.span);
                    if (!short_circuit_value) {
                        return std::nullopt;
                    }
                    current_block->terminator.source_span = expression_id.span;
                    current_block->terminator.control = conjunction
                        ? BasicBlock::Terminator::ConditionalBranch{*left, right_id, {}, merge_id, {*short_circuit_value}}
                        : BasicBlock::Terminator::ConditionalBranch{*left, merge_id, {*short_circuit_value}, right_id, {}};

                    BasicBlock right;
                    right.id = right_id;
                    right.source_span = binary.right.span;
                    additional_blocks.push_back(std::move(right));
                    BasicBlock merge;
                    merge.id = merge_id;
                    merge.source_span = expression_id.span;
                    merge.arguments.push_back(result_id);
                    additional_blocks.push_back(std::move(merge));

                    current_block = &additional_blocks.at(right_index);
                    const auto right_value = lower_expression(binary.right, *result_type);
                    if (!right_value || body.values.at(right_value->index()).type != *result_type) {
                        return std::nullopt;
                    }
                    current_block->terminator.source_span = binary.right.span;
                    current_block->terminator.control = BasicBlock::Terminator::Branch{merge_id, {*right_value}};
                    current_block = &additional_blocks.at(merge_index);
                    return result_id;
                }
                const bool comparison = binary.operation == frontend::Token::Kind::punc_equalequal ||
                                        binary.operation == frontend::Token::Kind::punc_exclamationequal ||
                                        binary.operation == frontend::Token::Kind::punc_lchevron ||
                                        binary.operation == frontend::Token::Kind::punc_rchevron ||
                                        binary.operation == frontend::Token::Kind::punc_lchevron_equal ||
                                        binary.operation == frontend::Token::Kind::punc_rchevron_equal;
                std::optional<Type::ID> operand_type = result_type;
                if (comparison) {
                    const std::optional<Type::ID> left_type = infer_simple_type(binary.left);
                    const std::optional<Type::ID> right_type = infer_simple_type(binary.right);
                    if (!left_type) {
                        if (failure != nullptr) {
                            failure->source_span = binary.left.span;
                            failure->message = "Binary comparison left operand has no resolved type";
                        }
                        return std::nullopt;
                    }
                    operand_type = left_type;
                    const bool equality = binary.operation == frontend::Token::Kind::punc_equalequal ||
                                          binary.operation == frontend::Token::Kind::punc_exclamationequal;
                    const Type* left_semantic_type = program.find_type(*left_type);
                    const Type* right_semantic_type = right_type ? program.find_type(*right_type) : nullptr;
                    const auto is_pointer = [](const Type* type) {
                        return type != nullptr && type->pointer_depth != 0 && type->reference_kind == ReferenceKind::none &&
                               type->array_extents.empty() && !type->qualifiers.is_slice();
                    };
                    if (equality && left_semantic_type != nullptr && right_semantic_type != nullptr && right_type &&
                        left_semantic_type->kind == TypeKind::null_pointer && is_pointer(right_semantic_type)) {
                        operand_type = *right_type;
                    }
                    if (equality && left_semantic_type != nullptr && right_semantic_type != nullptr && right_type && is_pointer(left_semantic_type) &&
                        is_pointer(right_semantic_type) && left_semantic_type->kind == right_semantic_type->kind &&
                        left_semantic_type->builtin == right_semantic_type->builtin && left_semantic_type->class_type == right_semantic_type->class_type &&
                        left_semantic_type->intrinsic_type == right_semantic_type->intrinsic_type &&
                        left_semantic_type->pointer_depth == right_semantic_type->pointer_depth &&
                        left_semantic_type->array_extents == right_semantic_type->array_extents &&
                        left_semantic_type->qualifiers.is_slice() == right_semantic_type->qualifiers.is_slice() &&
                        left_semantic_type->qualifiers.object_is_const() != right_semantic_type->qualifiers.object_is_const()) {
                        operand_type = left_semantic_type->qualifiers.object_is_const() ? *left_type : *right_type;
                    }
                }
                if (!operand_type) {
                    return std::nullopt;
                }
                const auto left = lower_expression(binary.left, operand_type);
                if (!left) {
                    if (failure != nullptr && failure->message == "This function instance has no monomorphic CFG lowering yet") {
                        failure->source_span = binary.left.span;
                        failure->message = "Binary expression left operand could not be lowered";
                    }
                    return std::nullopt;
                }
                const auto right = lower_expression(binary.right, operand_type);
                if (!right) {
                    if (failure != nullptr && failure->message == "This function instance has no monomorphic CFG lowering yet") {
                        failure->source_span = binary.right.span;
                        failure->message = "Binary expression right operand could not be lowered";
                    }
                    return std::nullopt;
                }
                const auto coerced_left = left ? coerce_value(*left, *operand_type, binary.left.span) : std::nullopt;
                const auto coerced_right = right ? coerce_value(*right, *operand_type, binary.right.span) : std::nullopt;
                if (!coerced_left || !coerced_right) {
                    if (failure != nullptr) {
                        failure->source_span = !coerced_left ? binary.left.span : binary.right.span;
                        const Type* source_type = program.find_type(body.values.at((!coerced_left ? left : right)->index()).type);
                        const Type* destination_type = program.find_type(*operand_type);
                        failure->message = std::format("Binary operand representability {} gates {}/{}/{}/{}/{}/{}/{}/{}/{}/{} (kind/builtin/pointer/ref/shape/arrays/const/access {}/{}/{}/{}/{}/{}/{}/{} -> {}/{}/{}/{}/{}/{}/{}/{})",
                            source_type != nullptr && destination_type != nullptr &&
                                is_ir_cast_representable(*destination_type, *source_type),
                            destination_type != nullptr && destination_type->kind == TypeKind::builtin,
                            source_type != nullptr && source_type->kind == TypeKind::builtin,
                            destination_type != nullptr && destination_type->pointer_depth == 0,
                            source_type != nullptr && source_type->pointer_depth == 0,
                            destination_type != nullptr && destination_type->reference_kind == ReferenceKind::none,
                            source_type != nullptr && source_type->reference_kind == ReferenceKind::none,
                            destination_type != nullptr && source_type != nullptr && destination_type->builtin == source_type->builtin,
                            destination_type != nullptr && destination_type->builtin != core::BuiltinType::void_type,
                            destination_type != nullptr && source_type != nullptr && destination_type->qualifiers.shape == source_type->qualifiers.shape,
                            source_type != nullptr && destination_type != nullptr &&
                                (!source_type->qualifiers.object_is_const() || destination_type->qualifiers.object_is_const()) &&
                                (source_type->qualifiers.has_mutable_access() || !destination_type->qualifiers.has_mutable_access()),
                            source_type == nullptr ? 0 : static_cast<unsigned>(source_type->kind),
                            source_type == nullptr ? 0 : static_cast<unsigned>(source_type->builtin),
                            source_type == nullptr ? 0 : source_type->pointer_depth,
                            source_type == nullptr ? 0 : static_cast<unsigned>(source_type->reference_kind),
                            source_type == nullptr ? 0 : static_cast<unsigned>(source_type->qualifiers.shape),
                            source_type == nullptr ? 0 : source_type->array_extents.size(),
                            source_type != nullptr && source_type->qualifiers.object_is_const(),
                            source_type != nullptr && source_type->qualifiers.has_mutable_access(),
                            destination_type == nullptr ? 0 : static_cast<unsigned>(destination_type->kind),
                            destination_type == nullptr ? 0 : static_cast<unsigned>(destination_type->builtin),
                            destination_type == nullptr ? 0 : destination_type->pointer_depth,
                            destination_type == nullptr ? 0 : static_cast<unsigned>(destination_type->reference_kind),
                            destination_type == nullptr ? 0 : static_cast<unsigned>(destination_type->qualifiers.shape),
                            destination_type == nullptr ? 0 : destination_type->array_extents.size(),
                            destination_type != nullptr && destination_type->qualifiers.object_is_const(),
                            destination_type != nullptr && destination_type->qualifiers.has_mutable_access());
                    }
                    return std::nullopt;
                }
                switch (binary.operation) {
                case frontend::Token::Kind::punc_plus:
                case frontend::Token::Kind::punc_minus:
                case frontend::Token::Kind::punc_star:
                case frontend::Token::Kind::punc_slash:
                case frontend::Token::Kind::punc_percent:
                case frontend::Token::Kind::punc_ampersand:
                case frontend::Token::Kind::punc_pipe:
                case frontend::Token::Kind::punc_caret:
                case frontend::Token::Kind::punc_lchevron_lchevron:
                case frontend::Token::Kind::punc_rchevron_rchevron:
                case frontend::Token::Kind::punc_equalequal:
                case frontend::Token::Kind::punc_exclamationequal:
                case frontend::Token::Kind::punc_lchevron:
                case frontend::Token::Kind::punc_rchevron:
                case frontend::Token::Kind::punc_lchevron_equal:
                case frontend::Token::Kind::punc_rchevron_equal:
                    break;
                default:
                    return std::nullopt;
                }
                const Value::ID id = append_value(*result_type, expression_id.span);
                BasicBlock::Instruction instruction;
                instruction.source_span = expression_id.span;
                instruction.operation = BasicBlock::Instruction::Binary{id, binary.operation, *coerced_left, *coerced_right};
                current_block->instructions.push_back(std::move(instruction));
                return id;
            }
            if (ast.is<ConditionalExpr>(expression_id)) {
                const ConditionalExpr& conditional = ast.get<ConditionalExpr>(expression_id);
                const TypedExpression* typed = program.find_typed_expression(expression_id, semantic_context);
                const std::optional<Type::ID> result_type = typed != nullptr ? std::optional<Type::ID>{typed->type} : expected_type;
                if (!result_type) {
                    return std::nullopt;
                }
                const auto boolean = std::find_if(program.types.begin(), program.types.end(), [](const Type& type) {
                    return type.kind == TypeKind::builtin && type.builtin == core::BuiltinType::bool_type && type.pointer_depth == 0 &&
                           type.reference_kind == ReferenceKind::none && type.array_extents.empty();
                });
                if (boolean == program.types.end()) {
                    return std::nullopt;
                }
                const auto condition = lower_expression(conditional.condition, boolean->id);
                if (!condition || body.values.at(condition->index()).type != boolean->id) {
                    return std::nullopt;
                }
                const u32 first_block = static_cast<u32>(additional_blocks.size() + 2);
                const BasicBlock::ID true_id{first_block};
                const BasicBlock::ID false_id{first_block + 1};
                const BasicBlock::ID merge_id{first_block + 2};
                const usize true_index = additional_blocks.size();
                const usize false_index = true_index + 1;
                const usize merge_index = false_index + 1;
                const Value::ID result_id = append_value(*result_type, expression_id.span);
                current_block->terminator.source_span = expression_id.span;
                current_block->terminator.control = BasicBlock::Terminator::ConditionalBranch{*condition, true_id, {}, false_id, {}};
                BasicBlock true_block;
                true_block.id = true_id;
                true_block.source_span = conditional.when_true.span;
                additional_blocks.push_back(std::move(true_block));
                BasicBlock false_block;
                false_block.id = false_id;
                false_block.source_span = conditional.when_false.span;
                additional_blocks.push_back(std::move(false_block));
                BasicBlock merge;
                merge.id = merge_id;
                merge.source_span = expression_id.span;
                merge.arguments.push_back(result_id);
                additional_blocks.push_back(std::move(merge));

                current_block = &additional_blocks.at(true_index);
                const auto true_value = lower_expression(conditional.when_true, *result_type);
                const auto coerced_true = true_value ? coerce_value(*true_value, *result_type, conditional.when_true.span) : std::nullopt;
                if (!coerced_true) {
                    return std::nullopt;
                }
                current_block->terminator.source_span = conditional.when_true.span;
                current_block->terminator.control = BasicBlock::Terminator::Branch{merge_id, {*coerced_true}};
                current_block = &additional_blocks.at(false_index);
                const auto false_value = lower_expression(conditional.when_false, *result_type);
                const auto coerced_false = false_value ? coerce_value(*false_value, *result_type, conditional.when_false.span) : std::nullopt;
                if (!coerced_false) {
                    return std::nullopt;
                }
                current_block->terminator.source_span = conditional.when_false.span;
                current_block->terminator.control = BasicBlock::Terminator::Branch{merge_id, {*coerced_false}};
                current_block = &additional_blocks.at(merge_index);
                return result_id;
            }
            return std::nullopt;
        };
        const auto lower_expression_impl = std::move(lower_expression);
        lower_expression = [&](Expr::ID expression_id, std::optional<Type::ID> expected_type) -> std::optional<Value::ID> {
            const std::optional<Value::ID> lowered = lower_expression_impl(expression_id, expected_type);
            if (!lowered && failure != nullptr &&
                failure->message == "This function instance has no monomorphic CFG lowering yet") {
                const TypedExpression* typed = program.find_typed_expression(expression_id, semantic_context);
                const Type::ID type_id = typed != nullptr ? typed->type : expected_type.value_or(Type::ID{});
                const Type* type = program.find_type(type_id);
                const bool void_expression = type != nullptr && type->kind == TypeKind::builtin &&
                                             type->builtin == core::BuiltinType::void_type && type->pointer_depth == 0 &&
                                             type->reference_kind == ReferenceKind::none && type->array_extents.empty();
                if (!void_expression) {
                    failure->source_span = expression_id.span;
                    failure->message = "CFG lowering rejected expression node kind " +
                                       std::to_string(expression_id.kind.index()) + " at AST node " +
                                       std::to_string(expression_id.index.index());
                }
            }
            return lowered;
        };

        lower_abbreviated_dispatch = [&](Expr::ID expression_id, std::optional<Value::ID>& output) {
            const ResultDispatchFact* fact = program.find_result_dispatch_fact(expression_id, instance.id);
            if (fact == nullptr || fact->form != ResultDispatchFact::Form::abbreviated ||
                fact->alternatives.empty() || fact->selected_alternative >= fact->alternatives.size()) {
                return false;
            }
            const Type* source_type = program.find_type(fact->source_result_type);
            const Type* function_result = result == nullptr ? nullptr : program.find_type(result->type);
            if (source_type == nullptr || source_type->kind != TypeKind::tagged_result ||
                function_result == nullptr || function_result->kind != TypeKind::tagged_result ||
                source_type->result_alternatives.size() != fact->alternatives.size()) {
                return false;
            }
            const usize retained_scope_depth = scopes.size();
            enter_scope();
            const std::vector<bool> result_scope_state = snapshot_scope_exit_states();
            const auto operand = lower_tagged_result_operand(ast.get<ResultDispatchExpr>(expression_id).operand);
            if (!operand) return false;

            const u32 first_block = static_cast<u32>(additional_blocks.size() + 2);
            const BasicBlock::ID continuation_id{first_block + static_cast<u32>(fact->alternatives.size())};
            const usize branch_base = additional_blocks.size();
            std::vector<BasicBlock::Terminator::ResultSwitch::Case> cases;
            std::vector<std::optional<Place::ID>> payloads;
            cases.reserve(fact->alternatives.size());
            payloads.reserve(fact->alternatives.size());
            for (usize index = 0; index < fact->alternatives.size(); ++index) {
                const auto& alternative = fact->alternatives[index];
                if (source_type->result_alternatives[index] != alternative.payload_type) return false;
                const Type* payload_type = program.find_type(alternative.payload_type);
                if (payload_type == nullptr) return false;
                const bool is_void = payload_type->kind == TypeKind::builtin && payload_type->builtin == core::BuiltinType::void_type &&
                                     payload_type->pointer_depth == 0 && payload_type->reference_kind == ReferenceKind::none &&
                                     payload_type->array_extents.empty();
                const BasicBlock::ID target_id{first_block + static_cast<u32>(index)};
                BasicBlock block;
                block.id = target_id;
                block.source_span = expression_id.span;
                std::optional<Place::ID> payload;
                if (!is_void) {
                    payload = append_projection(*operand, alternative.payload_type,
                                                Place::TaggedPayloadProjection{index}, expression_id.span);
                    if (!payload) return false;
                }
                payloads.push_back(payload);
                cases.push_back({index, target_id, payload});
                additional_blocks.push_back(std::move(block));
            }
            BasicBlock continuation;
            continuation.id = continuation_id;
            continuation.source_span = expression_id.span;
            const auto& selected = fact->alternatives[fact->selected_alternative];
            const Type* selected_type = program.find_type(selected.payload_type);
            const bool selected_void = selected_type != nullptr && selected_type->kind == TypeKind::builtin &&
                                       selected_type->builtin == core::BuiltinType::void_type && selected_type->pointer_depth == 0 &&
                                       selected_type->reference_kind == ReferenceKind::none && selected_type->array_extents.empty();
            if (selected_type == nullptr) return false;
            if (!selected_void) {
                if (!is_scalar_tagged_result_payload(*selected_type)) return false;
                output = append_value(selected.payload_type, expression_id.span);
                continuation.arguments.push_back(*output);
            } else {
                output.reset();
            }
            additional_blocks.push_back(std::move(continuation));
            current_block->terminator.source_span = expression_id.span;
            current_block->terminator.control = BasicBlock::Terminator::ResultSwitch{*operand, std::move(cases)};

            for (usize index = 0; index < fact->alternatives.size(); ++index) {
                if (!restore_scope_exit_states(result_scope_state)) return false;
                current_block = &additional_blocks.at(branch_base + index);
                const auto& alternative = fact->alternatives[index];
                if (alternative.outcome == ResultDispatchFact::Outcome::select) {
                    std::vector<Value::ID> arguments;
                    if (payloads[index]) {
                        const Type* payload_type = program.find_type(alternative.payload_type);
                        if (payload_type == nullptr || !is_scalar_tagged_result_payload(*payload_type)) return false;
                        const Value::ID payload_value = append_value(alternative.payload_type, expression_id.span);
                        BasicBlock::Instruction load;
                        load.source_span = expression_id.span;
                        load.operation = BasicBlock::Instruction::Load{payload_value, *payloads[index]};
                        current_block->instructions.push_back(std::move(load));
                        arguments.push_back(payload_value);
                    }
                    if (!emit_scope_exit(retained_scope_depth)) return false;
                    current_block->terminator.source_span = expression_id.span;
                    current_block->terminator.control = BasicBlock::Terminator::Branch{continuation_id, std::move(arguments)};
                    continue;
                }
                if (alternative.outcome != ResultDispatchFact::Outcome::propagate || !alternative.target_alternative ||
                    *alternative.target_alternative >= function_result->result_alternatives.size()) return false;
                const Type::ID target_type = function_result->result_alternatives[*alternative.target_alternative];
                if (target_type != alternative.payload_type) return false;
                std::optional<Value::ID> payload_value;
                if (payloads[index]) {
                    const Type* payload_type = program.find_type(alternative.payload_type);
                    if (payload_type == nullptr || !is_scalar_tagged_result_payload(*payload_type)) {
                        if (failure != nullptr) {
                            failure->source_span = expression_id.span;
                            failure->message = "Propagating a class-valued result alternative requires the tagged-payload storage model";
                        }
                        return false;
                    }
                    payload_value = append_value(alternative.payload_type, expression_id.span);
                    BasicBlock::Instruction load;
                    load.source_span = expression_id.span;
                    load.operation = BasicBlock::Instruction::Load{*payload_value, *payloads[index]};
                    current_block->instructions.push_back(std::move(load));
                }
                const Value::ID propagated = append_value(result->type, expression_id.span);
                BasicBlock::Instruction make_result;
                make_result.source_span = expression_id.span;
                make_result.operation = BasicBlock::Instruction::MakeResultAlternative{
                    propagated, *alternative.target_alternative, payload_value};
                current_block->instructions.push_back(std::move(make_result));
                if (!emit_scope_exit(0)) return false;
                current_block->terminator.source_span = expression_id.span;
                current_block->terminator.control = BasicBlock::Terminator::Return{propagated};
            }
            current_block = &additional_blocks.back();
            if (!restore_scope_exit_states(result_scope_state)) return false;
            restore_scope();
            return true;
        };

        lower_compound_dispatch = [&](Expr::ID expression_id, std::optional<Value::ID>& output) {
            const ResultDispatchExpr& dispatch = ast.get<ResultDispatchExpr>(expression_id);
            const ResultDispatchFact* fact = program.find_result_dispatch_fact(expression_id, instance.id);
            const TypedExpression* typed = program.find_typed_expression(expression_id, semantic_context);
            if (fact == nullptr || fact->form != ResultDispatchFact::Form::compound || typed == nullptr ||
                !fact->expression_result_type || typed->type != *fact->expression_result_type) {
                if (failure != nullptr) {
                    failure->source_span = expression_id.span;
                    failure->message = fact == nullptr ? "Compound result dispatch has no semantic dispatch fact"
                                                       : typed == nullptr ? "Compound result dispatch has no resolved expression type"
                                                                          : "Compound result dispatch type disagrees with semantic analysis";
                }
                return false;
            }
            const Type* result_type = program.find_type(*fact->expression_result_type);
            const Type* source_type = program.find_type(fact->source_result_type);
            if (result_type == nullptr || source_type == nullptr || source_type->kind != TypeKind::tagged_result ||
                fact->alternatives.size() != source_type->result_alternatives.size() ||
                fact->alternatives.size() != dispatch.branches.size() ||
                std::none_of(fact->alternatives.begin(), fact->alternatives.end(), [](const ResultDispatchFact::Alternative& alternative) {
                    return alternative.outcome == ResultDispatchFact::Outcome::yield;
                })) {
                return false;
            }
            const bool void_result = result_type->kind == TypeKind::builtin && result_type->builtin == core::BuiltinType::void_type &&
                                     result_type->pointer_depth == 0 && result_type->reference_kind == ReferenceKind::none &&
                                     result_type->array_extents.empty();
            const usize retained_scope_depth = scopes.size();
            enter_scope();
            const std::vector<bool> result_scope_state = snapshot_scope_exit_states();
            const auto operand = lower_tagged_result_operand(dispatch.operand);
            if (!operand) {
                if (failure != nullptr) {
                    failure->source_span = dispatch.operand.span;
                    failure->message = "Compound result dispatch operand has no supported tagged-result lowering";
                }
                return false;
            }

            const u32 first_block = static_cast<u32>(additional_blocks.size() + 2);
            const BasicBlock::ID merge_id{first_block + static_cast<u32>(fact->alternatives.size())};
            const usize branch_base = additional_blocks.size();
            std::vector<std::optional<Place::ID>> payloads;
            payloads.reserve(fact->alternatives.size());
            BasicBlock::Terminator::ResultSwitch switch_control;
            switch_control.result = *operand;
            for (usize index = 0; index < fact->alternatives.size(); ++index) {
                const ResultDispatchFact::Alternative& alternative = fact->alternatives[index];
                if (alternative.payload_type != source_type->result_alternatives[index] || !alternative.source_branch ||
                    *alternative.source_branch >= dispatch.branches.size()) {
                    return false;
                }
                const Type* payload_type = program.find_type(alternative.payload_type);
                if (payload_type == nullptr || (alternative.outcome != ResultDispatchFact::Outcome::yield &&
                                                alternative.outcome != ResultDispatchFact::Outcome::transfer)) {
                    return false;
                }
                const bool void_payload = payload_type->kind == TypeKind::builtin &&
                                          payload_type->builtin == core::BuiltinType::void_type && payload_type->pointer_depth == 0 &&
                                          payload_type->reference_kind == ReferenceKind::none && payload_type->array_extents.empty();
                const BasicBlock::ID branch_id{first_block + static_cast<u32>(index)};
                BasicBlock branch_block;
                branch_block.id = branch_id;
                branch_block.source_span = dispatch.branches[*alternative.source_branch].statement.span;
                std::optional<Place::ID> payload;
                if (!void_payload) {
                    payload = append_projection(*operand, alternative.payload_type,
                                                Place::TaggedPayloadProjection{index}, branch_block.source_span);
                    if (!payload) return false;
                }
                payloads.push_back(payload);
                switch_control.cases.push_back({index, branch_id, payload});
                additional_blocks.push_back(std::move(branch_block));
            }

            output.reset();
            if (!void_result) {
                output = append_value(*fact->expression_result_type, expression_id.span);
            }
            BasicBlock merge;
            merge.id = merge_id;
            merge.source_span = expression_id.span;
            if (output) {
                merge.arguments.push_back(*output);
            }
            const usize merge_index = additional_blocks.size();
            additional_blocks.push_back(std::move(merge));
            current_block->terminator.source_span = expression_id.span;
            current_block->terminator.control = std::move(switch_control);

            for (usize index = 0; index < fact->alternatives.size(); ++index) {
                if (!restore_scope_exit_states(result_scope_state)) return false;
                const ResultDispatchFact::Alternative& alternative = fact->alternatives[index];
                const ResultDispatchExpr::Branch& branch = dispatch.branches[*alternative.source_branch];
                const Type* payload_type = program.find_type(alternative.payload_type);
                current_block = &additional_blocks.at(branch_base + index);
                enter_scope();
                if (branch.binding) {
                    if (!payloads[index]) {
                        return false;
                    }
                    const auto previous = locals.find(*branch.binding);
                    scopes.back().bindings.push_back({*branch.binding, previous == locals.end() ? std::nullopt
                                                                                                  : std::optional<Place::ID>{previous->second}});
                    locals.insert_or_assign(*branch.binding, *payloads[index]);
                }
                if (alternative.outcome == ResultDispatchFact::Outcome::yield) {
                    dispatch_yield_targets.push_back(
                        DispatchYieldTarget{merge_id, *fact->expression_result_type, output, retained_scope_depth});
                }
                const std::optional<bool> branch_flow = lower_statement(branch.statement);
                if (alternative.outcome == ResultDispatchFact::Outcome::yield) {
                    dispatch_yield_targets.pop_back();
                }
                if (!branch_flow || *branch_flow) {
                    return false;
                }
                restore_scope();
            }
            current_block = &additional_blocks.at(merge_index);
            if (!restore_scope_exit_states(result_scope_state)) return false;
            restore_scope();
            return true;
        };

        const auto lower_variable = [&](Expr::ID declaration_id) {
            if (!ast.is<VariableDecl>(declaration_id)) {
                return false;
            }
            const VariableDecl& declaration = ast.get<VariableDecl>(declaration_id);
            if (std::any_of(scopes.back().bindings.begin(), scopes.back().bindings.end(), [&](const ScopeFrame::Binding& binding) {
                    return binding.name == declaration.name;
                })) {
                return false;
            }
            const TypedExpression* typed_declaration = program.find_typed_expression(declaration_id, semantic_context);
            const std::optional<Type::ID> declared_type = typed_declaration != nullptr
                                                              ? std::optional<Type::ID>{typed_declaration->type}
                                                              : declaration.is_inferred ? std::nullopt : find_syntax_type(declaration.type);
            if (declared_type) {
                const Type* array_type = program.find_type(*declared_type);
                if (array_type != nullptr && !array_type->array_extents.empty()) {
                    if (declaration.is_inferred || std::any_of(array_type->array_extents.begin(), array_type->array_extents.end(),
                                                               [](usize extent) { return extent == 0; })) {
                        return false;
                    }
                    for (usize index = 0; index < array_type->array_extents.size(); ++index) {
                        Type element = *array_type;
                        element.array_extents.erase(element.array_extents.begin(),
                                                    element.array_extents.begin() + static_cast<std::ptrdiff_t>(index + 1));
                        if (element.kind != TypeKind::builtin ||
                            (element.pointer_depth == 0 && element.reference_kind == ReferenceKind::none &&
                             !core::find_integer_type(element.builtin) && element.builtin != core::BuiltinType::bool_type)) {
                            return false;
                        }
                    }
                    if (declaration.initializer && !ast.is<InitializerListExpr>(*declaration.initializer)) {
                        return false;
                    }
                    const Storage::ID storage_id{static_cast<u32>(body.storages.size() + 1)};
                    body.storages.push_back(Storage{storage_id, *declared_type, declaration.name_span});
                    const Place::ID place_id{static_cast<u32>(body.places.size() + 1)};
                    body.places.push_back(Place{place_id, storage_id, *declared_type, {}, declaration.name_span});
                    const auto previous = locals.find(declaration.name);
                    scopes.back().bindings.push_back(
                        ScopeFrame::Binding{declaration.name, previous == locals.end() ? std::nullopt : std::optional<Place::ID>{previous->second}});
                    scopes.back().storages.push_back(storage_id);
                    locals.insert_or_assign(declaration.name, place_id);
                    BasicBlock::Instruction live;
                    live.source_span = declaration.name_span;
                    live.operation = BasicBlock::Instruction::StorageLive{storage_id};
                    current_block->instructions.push_back(std::move(live));

                    Type index_type;
                    index_type.kind = TypeKind::builtin;
                    index_type.builtin = core::BuiltinType::usize;
                    const Type::ID index_type_id = program.intern_type(std::move(index_type));
                    Type null_type;
                    null_type.kind = TypeKind::builtin;
                    null_type.builtin = core::BuiltinType::void_type;
                    null_type.pointer_depth = 1;
                    const Type::ID null_type_id = program.intern_type(std::move(null_type));
                    const auto default_value = [&](Type::ID type_id, core::SourceSpan span) -> std::optional<Value::ID> {
                        const Type* type = program.find_type(type_id);
                        if (type == nullptr || type->kind != TypeKind::builtin || type->reference_kind != ReferenceKind::none ||
                            !type->array_extents.empty()) {
                            return std::nullopt;
                        }
                        if (type->pointer_depth != 0) {
                            const Value::ID null_value = append_value(null_type_id, span);
                            BasicBlock::Instruction constant;
                            constant.source_span = span;
                            constant.operation = BasicBlock::Instruction::NullPointerConstant{null_value};
                            current_block->instructions.push_back(std::move(constant));
                            return coerce_value(null_value, type_id, span);
                        }
                        if (type->builtin == core::BuiltinType::bool_type) {
                            return boolean_constant(false, type_id, span);
                        }
                        if (core::find_integer_type(type->builtin)) {
                            return integer_constant(0, type_id, span);
                        }
                        return std::nullopt;
                    };
                    std::function<bool(Place::ID, Type::ID, std::optional<Expr::ID>, bool)> lower_array_level;
                    lower_array_level = [&](Place::ID array_place, Type::ID level_type_id, std::optional<Expr::ID> initializer,
                                            bool initialize_missing) {
                        const Type* level_type_pointer = program.find_type(level_type_id);
                        if (level_type_pointer == nullptr || level_type_pointer->array_extents.empty()) {
                            return false;
                        }
                        const Type level_type = *level_type_pointer;
                        const InitializerListExpr* list = nullptr;
                        if (initializer) {
                            if (!ast.is<InitializerListExpr>(*initializer)) {
                                return false;
                            }
                            list = &ast.get<InitializerListExpr>(*initializer);
                            if (list->elements.size() > level_type.array_extents.front()) {
                                return false;
                            }
                        }
                        Type element_type = level_type;
                        element_type.array_extents.erase(element_type.array_extents.begin());
                        const Type::ID element_type_id = program.intern_type(std::move(element_type));
                        for (usize element_index = 0; element_index < level_type.array_extents.front(); ++element_index) {
                            const auto index_value = integer_constant(element_index, index_type_id, declaration.name_span);
                            if (!index_value) {
                                return false;
                            }
                            const auto element_place = append_projection(array_place, element_type_id,
                                                                         Place::IndexProjection{*index_value}, declaration.name_span);
                            if (!element_place) {
                                return false;
                            }
                            const std::optional<Expr::ID> element_initializer =
                                list != nullptr && element_index < list->elements.size()
                                    ? std::optional<Expr::ID>{list->elements[element_index]}
                                    : std::nullopt;
                            const Type* element_semantic_type = program.find_type(element_type_id);
                            if (element_semantic_type == nullptr) {
                                return false;
                            }
                            if (!element_semantic_type->array_extents.empty()) {
                                if (element_initializer && !ast.is<InitializerListExpr>(*element_initializer)) {
                                    return false;
                                }
                                if (!lower_array_level(*element_place, element_type_id, element_initializer,
                                                       initialize_missing || element_initializer.has_value())) {
                                    return false;
                                }
                                continue;
                            }
                            std::optional<Expr::ID> scalar_initializer = element_initializer;
                            if (scalar_initializer && ast.is<InitializerListExpr>(*scalar_initializer)) {
                                const auto& scalar_list = ast.get<InitializerListExpr>(*scalar_initializer).elements;
                                if (scalar_list.size() > 1) {
                                    return false;
                                }
                                scalar_initializer = scalar_list.empty() ? std::nullopt : std::optional<Expr::ID>{scalar_list.front()};
                            }
                            if (!scalar_initializer && !initialize_missing && !element_initializer) {
                                continue;
                            }
                            const auto value = scalar_initializer ? lower_expression(*scalar_initializer, element_type_id)
                                                                 : default_value(element_type_id, declaration.name_span);
                            const auto stored = value ? coerce_value(*value, element_type_id,
                                                                     scalar_initializer ? scalar_initializer->span : declaration.name_span)
                                                      : std::nullopt;
                            if (!stored) {
                                return false;
                            }
                            BasicBlock::Instruction store;
                            store.source_span = scalar_initializer ? scalar_initializer->span : declaration.name_span;
                            store.operation = BasicBlock::Instruction::Store{*element_place, *stored};
                            current_block->instructions.push_back(std::move(store));
                        }
                        return true;
                    };
                    if (declaration.initializer &&
                        !lower_array_level(place_id, *declared_type, declaration.initializer, true)) {
                        return false;
                    }
                    return true;
                }
            }
            std::optional<Value::ID> initial_value;
            if (declaration.initializer) {
                initial_value = lower_expression(*declaration.initializer, declared_type);
                if (initial_value && declared_type) {
                    initial_value = coerce_value(*initial_value, *declared_type, declaration.initializer->span);
                }
            }
            if (declaration.initializer && !initial_value) {
                return false;
            }
            const std::optional<Type::ID> local_type = initial_value ? std::optional<Type::ID>{body.values.at(initial_value->index()).type} : declared_type;
            if (!local_type) {
                return false;
            }
            if (declared_type && *declared_type != *local_type) {
                return false;
            }
            const Type::ID type = *local_type;
            const Type* semantic_type = program.find_type(type);
            const auto integer = semantic_type != nullptr && semantic_type->kind == TypeKind::builtin &&
                                         semantic_type->pointer_depth == 0 && semantic_type->reference_kind == ReferenceKind::none &&
                                         semantic_type->array_extents.empty()
                                     ? core::find_integer_type(semantic_type->builtin)
                                     : std::nullopt;
            const bool boolean = semantic_type != nullptr && semantic_type->kind == TypeKind::builtin &&
                                 semantic_type->builtin == core::BuiltinType::bool_type && semantic_type->pointer_depth == 0 &&
                                 semantic_type->reference_kind == ReferenceKind::none && semantic_type->array_extents.empty();
            const bool pointer = semantic_type != nullptr && (semantic_type->pointer_depth != 0 ||
                                                               semantic_type->reference_kind != ReferenceKind::none);
            const ConstructionPlan* construction = program.find_construction_plan(declaration_id, instance.id);
            const bool trivial_default_class = semantic_type != nullptr && semantic_type->kind == TypeKind::class_type &&
                                             semantic_type->pointer_depth == 0 && semantic_type->reference_kind == ReferenceKind::none &&
                                             semantic_type->array_extents.empty() && construction != nullptr &&
                                             construction->instance == instance.id && construction->object_type == type &&
                                             construction->kind == ConstructionPlan::Kind::implicit_default &&
                                             construction->trivial_memberwise_default_init && !construction->requires_destruction &&
                                             construction->arguments.empty();
            const bool selected_nofail_class = semantic_type != nullptr && semantic_type->kind == TypeKind::class_type &&
                                                semantic_type->pointer_depth == 0 && semantic_type->reference_kind == ReferenceKind::none &&
                                                semantic_type->array_extents.empty() && construction != nullptr &&
                                                construction->instance == instance.id && construction->object_type == type &&
                                                construction->kind == ConstructionPlan::Kind::selected_constructor &&
                                                construction->constructor_key.has_value() && construction->effective_failures_complete &&
                                                construction->effective_failures.empty() && construction->arguments.empty() && !initial_value;
            if ((!integer || integer->bit_width == 0 || integer->bit_width % 8 != 0) && !boolean && !pointer &&
                !trivial_default_class && !selected_nofail_class) {
                return false;
            }
            const Storage::ID storage_id{static_cast<u32>(body.storages.size() + 1)};
            body.storages.push_back(Storage{storage_id, type, declaration.name_span});
            const Place::ID place_id{static_cast<u32>(body.places.size() + 1)};
            body.places.push_back(Place{place_id, storage_id, type, {}, declaration.name_span});
            const auto previous = locals.find(declaration.name);
            scopes.back().bindings.push_back(
                ScopeFrame::Binding{declaration.name, previous == locals.end() ? std::nullopt : std::optional<Place::ID>{previous->second}});
            scopes.back().storages.push_back(storage_id);
            locals.insert_or_assign(declaration.name, place_id);
            BasicBlock::Instruction live;
            live.source_span = declaration.name_span;
            live.operation = BasicBlock::Instruction::StorageLive{storage_id};
            current_block->instructions.push_back(std::move(live));
            if (trivial_default_class) {
                BasicBlock::Instruction initialize;
                initialize.source_span = declaration.name_span;
                initialize.operation = BasicBlock::Instruction::DefaultInitialize{place_id, construction->default_initialization_actions};
                current_block->instructions.push_back(std::move(initialize));
            }
            if (selected_nofail_class) {
                const FunctionInstance* constructor = program.find_function_instance(*construction->constructor_key);
                if (constructor == nullptr || !constructor->signature || constructor->signature->parameters.size() != 1 ||
                    !constructor->signature->parameters.front().is_object_parameter) {
                    return false;
                }
                const usize completed_index = additional_blocks.size();
                BasicBlock completed;
                completed.id = BasicBlock::ID{static_cast<u32>(additional_blocks.size() + 2)};
                completed.source_span = declaration.name_span;
                additional_blocks.push_back(std::move(completed));
                current_block->terminator.source_span = declaration.name_span;
                current_block->terminator.control = BasicBlock::Terminator::ConstructorInvoke{
                    place_id, constructor->id, {}, additional_blocks.at(completed_index).id, std::nullopt, std::nullopt};
                current_block = &additional_blocks.at(completed_index);
                scopes.back().constructed_objects.push_back(place_id);
            }
            if (initial_value) {
                BasicBlock::Instruction store;
                store.source_span = declaration.name_span;
                store.operation = BasicBlock::Instruction::Store{place_id, *initial_value};
                current_block->instructions.push_back(std::move(store));
            }
            return true;
        };

        const auto lower_discarded_expression = [&](Expr::ID expression_id) {
            std::optional<Value::ID> ignored_result;
            if (ast.is<ResultDispatchExpr>(expression_id)) {
                const ResultDispatchFact* fact = program.find_result_dispatch_fact(expression_id, instance.id);
                if (fact != nullptr && fact->form == ResultDispatchFact::Form::abbreviated) {
                    return lower_abbreviated_dispatch(expression_id, ignored_result);
                }
                if (fact != nullptr && fact->form == ResultDispatchFact::Form::compound) {
                    return lower_compound_dispatch(expression_id, ignored_result);
                }
            }
            std::optional<Place::ID> ignored_place;
            if (ast.is<CallExpr>(expression_id)) return lower_call(expression_id, ignored_result, ignored_place);
            if (ast.is<MemberCallExpr>(expression_id)) return lower_member_call(expression_id, ignored_result, ignored_place);
            if (ast.is<OperatorCallExpr>(expression_id)) return lower_operator_call(expression_id, ignored_result, ignored_place);
            const auto lowered = lower_expression(expression_id, std::nullopt);
            if (!lowered) return false;
            if (const auto relocation = ordinary_relocation_sources.find(*lowered);
                relocation != ordinary_relocation_sources.end()) {
                return emit_relocation_expiration(*lowered, relocation->second,
                                                  RelocationSourceKind::ordinary_indirect_designation);
            }
            return true;
        };

        const auto lower_return = [&](std::optional<Expr::ID> expression, core::SourceSpan span) -> bool {
            if (void_result) {
                if (expression) {
                    return false;
                }
                if (!emit_scope_exit(0)) {
                    return false;
                }
                current_block->terminator.source_span = span;
                current_block->terminator.control = BasicBlock::Terminator::Return{std::nullopt};
                return true;
            }
            if (tagged_result) {
                const Type* tagged = program.find_type(result->type);
                if (tagged == nullptr || tagged->kind != TypeKind::tagged_result) {
                    return false;
                }
                std::optional<usize> alternative_index;
                if (!expression) {
                    for (usize index = 0; index < tagged->result_alternatives.size(); ++index) {
                        const Type* candidate = program.find_type(tagged->result_alternatives[index]);
                        if (candidate != nullptr && candidate->kind == TypeKind::builtin &&
                            candidate->builtin == core::BuiltinType::void_type && candidate->pointer_depth == 0 &&
                            candidate->reference_kind == ReferenceKind::none && candidate->array_extents.empty()) {
                            alternative_index = index;
                            break;
                        }
                    }
                } else {
                    const TypedExpression* typed_return = program.find_typed_expression(*expression, semantic_context);
                    std::optional<Type::ID> returned_type = typed_return != nullptr
                                                                ? std::optional<Type::ID>{typed_return->type}
                                                                : infer_simple_type(*expression);
                    if (!returned_type) {
                        if (const ConstructionPlan* construction = program.find_construction_plan(*expression, instance.id)) {
                            returned_type = construction->object_type;
                        }
                    }
                    if (returned_type) {
                        for (usize index = 0; index < tagged->result_alternatives.size(); ++index) {
                            if (tagged->result_alternatives[index] == *returned_type) {
                                alternative_index = index;
                                break;
                            }
                        }
                    } else if (ast.is<IntegerExpr>(*expression)) {
                        const u64 literal = ast.get<IntegerExpr>(*expression).value;
                        for (usize index = 0; index < tagged->result_alternatives.size(); ++index) {
                            const Type* candidate = program.find_type(tagged->result_alternatives[index]);
                            const auto integer = candidate != nullptr && candidate->kind == TypeKind::builtin
                                                     ? core::find_integer_type(candidate->builtin)
                                                     : std::nullopt;
                            if (integer && integer->can_represent(literal)) {
                                alternative_index = index;
                                break;
                            }
                        }
                    } else if (ast.is<BooleanExpr>(*expression)) {
                        for (usize index = 0; index < tagged->result_alternatives.size(); ++index) {
                            const Type* candidate = program.find_type(tagged->result_alternatives[index]);
                            if (candidate != nullptr && candidate->kind == TypeKind::builtin &&
                                candidate->builtin == core::BuiltinType::bool_type) {
                                alternative_index = index;
                                break;
                            }
                        }
                    }
                }
                if (!alternative_index) {
                    if (failure != nullptr) {
                        failure->source_span = expression ? expression->span : span;
                        failure->message = "Return expression does not select an alternative of the tagged result";
                    }
                    return false;
                }
                if (!body.result_storage) {
                    if (failure != nullptr) failure->message = "Tagged-result return has no result destination";
                    return false;
                }
                const Type::ID alternative_id = tagged->result_alternatives[*alternative_index];
                const Type* alternative_type = program.find_type(alternative_id);
                if (alternative_type == nullptr) {
                    if (failure != nullptr) failure->message = "Tagged-result alternative has no resolved type";
                    return false;
                }
                const bool void_alternative = alternative_type->kind == TypeKind::builtin &&
                                              alternative_type->builtin == core::BuiltinType::void_type &&
                                              alternative_type->pointer_depth == 0 &&
                                              alternative_type->reference_kind == ReferenceKind::none &&
                                              alternative_type->array_extents.empty();
                std::optional<Place::ID> payload_place;
                if (!void_alternative) {
                    payload_place = append_projection(*body.result_storage, alternative_id,
                                                      Place::TaggedPayloadProjection{*alternative_index}, span);
                    if (!payload_place) {
                        if (failure != nullptr) failure->message = "Could not project the selected tagged-result payload destination";
                        return false;
                    }
                }
                if (alternative_type->kind == TypeKind::class_type && alternative_type->pointer_depth == 0 &&
                    alternative_type->reference_kind == ReferenceKind::none && alternative_type->array_extents.empty()) {
                    const ConstructionPlan* construction = expression ? program.find_construction_plan(*expression, instance.id) : nullptr;
                    const Class* object_class = alternative_type->class_type ? program.find_class(*alternative_type->class_type) : nullptr;
                    const bool trivial_implicit_default = construction != nullptr &&
                        construction->kind == ConstructionPlan::Kind::implicit_default && construction->trivial_memberwise_default_init &&
                        construction->effective_failures_complete && construction->effective_failures.empty() &&
                        construction->arguments.empty() && object_class != nullptr && object_class->is_complete &&
                        object_class->trivial_memberwise_default_init && !object_class->destruction_plan.requires_destruction &&
                        construction->default_initialization_actions == object_class->default_initialization_actions;
                    if (trivial_implicit_default) {
                        BasicBlock::Instruction initialize;
                        initialize.source_span = expression->span;
                        initialize.operation = BasicBlock::Instruction::DefaultInitialize{
                            *payload_place, construction->default_initialization_actions};
                        current_block->instructions.push_back(std::move(initialize));
                    } else if (construction == nullptr || construction->kind != ConstructionPlan::Kind::selected_constructor ||
                               !construction->constructor_key || !construction->effective_failures_complete ||
                               !construction->effective_failures.empty()) {
                        if (failure != nullptr) {
                            failure->source_span = expression ? expression->span : span;
                            failure->message = construction == nullptr
                                                   ? "Class-valued tagged-result payload has no construction plan"
                                                   : construction->kind != ConstructionPlan::Kind::selected_constructor
                                                         ? "Class-valued tagged-result payload has no supported default-construction plan"
                                                         : !construction->constructor_key
                                                               ? "Class-valued tagged-result payload has no resolved constructor"
                                                               : !construction->effective_failures_complete
                                                                     ? "Class-valued tagged-result constructor has incomplete failure effects"
                                                                     : "Class-valued tagged-result constructor may fail";
                        }
                        return false;
                    } else {
                    const FunctionInstance* constructor = program.find_function_instance(*construction->constructor_key);
                    if (constructor == nullptr || !constructor->signature || constructor->signature->parameters.empty() ||
                        !constructor->signature->parameters.front().is_object_parameter ||
                        constructor->signature->parameters.size() != construction->arguments.size() + 1) {
                        if (failure != nullptr) {
                            failure->source_span = expression->span;
                            failure->message = "Class-valued tagged-result payload has an invalid constructor plan";
                        }
                        return false;
                    }
                    std::vector<CallArgument> arguments;
                    arguments.reserve(construction->arguments.size());
                    for (usize index = 0; index < construction->arguments.size(); ++index) {
                        const Expr::ID argument_expression = construction->arguments[index];
                        const Parameter& parameter = constructor->signature->parameters[index + 1];
                        if (parameter.is_object_parameter || parameter.requires_mutable_access) {
                            const auto argument_place = lower_place(argument_expression);
                            if (!argument_place) {
                                if (failure != nullptr) {
                                    failure->source_span = argument_expression.span;
                                    failure->message = "Constructor argument requires a place that CFG lowering cannot form";
                                }
                                return false;
                            }
                            arguments.emplace_back(PlaceArgument{
                                *argument_place,
                                parameter.requires_mutable_access ? PlaceArgumentAccess::mutable_access
                                                                  : PlaceArgumentAccess::read_only});
                        } else {
                            const auto argument_value = lower_expression(argument_expression, parameter.type);
                            const auto converted = argument_value
                                                       ? coerce_value(*argument_value, parameter.type, argument_expression.span)
                                                       : std::nullopt;
                            if (!converted) {
                                if (failure != nullptr) {
                                    failure->source_span = argument_expression.span;
                                    failure->message = "Constructor argument cannot be lowered to its selected parameter type";
                                }
                                return false;
                            }
                            arguments.emplace_back(*converted);
                        }
                    }
                    const BasicBlock::ID completed_id{static_cast<u32>(additional_blocks.size() + 2)};
                    BasicBlock completed;
                    completed.id = completed_id;
                    completed.source_span = span;
                    additional_blocks.push_back(std::move(completed));
                    current_block->terminator.source_span = span;
                    current_block->terminator.control = BasicBlock::Terminator::ConstructorInvoke{
                        *payload_place, constructor->id, std::move(arguments), completed_id, std::nullopt, std::nullopt};
                    current_block = &additional_blocks.back();
                    }
                } else if (!void_alternative) {
                    if (!expression) return false;
                    const auto value = lower_expression(*expression, alternative_id);
                    const auto converted = value ? coerce_value(*value, alternative_id, expression->span) : std::nullopt;
                    if (!converted) return false;
                    BasicBlock::Instruction store;
                    store.source_span = span;
                    store.operation = BasicBlock::Instruction::Store{*payload_place, *converted};
                    current_block->instructions.push_back(std::move(store));
                }
                BasicBlock::Instruction commit;
                commit.source_span = span;
                commit.operation = BasicBlock::Instruction::CommitTaggedResultAlternative{*body.result_storage, *alternative_index};
                current_block->instructions.push_back(std::move(commit));
                if (!emit_scope_exit(0)) {
                    if (failure != nullptr) failure->message = "Could not emit scope cleanup for tagged-result return";
                    return false;
                }
                current_block->terminator.source_span = span;
                current_block->terminator.control = BasicBlock::Terminator::Return{std::nullopt};
                return true;
            }
            if (!expression) {
                return false;
            }
            const auto returned = lower_expression(*expression, result->type);
            if (!returned) {
                return false;
            }
            const auto coerced = coerce_value(*returned, result->type, expression->span);
            if (!coerced) {
                return false;
            }
            if (!emit_scope_exit(0)) {
                return false;
            }
            current_block->terminator.source_span = span;
            current_block->terminator.control = BasicBlock::Terminator::Return{*coerced};
            return true;
        };

        if (std::holds_alternative<ConstructorContract>(instance.signature->contract)) {
            if (!function.base_initialization_plan.empty()) {
                if (failure != nullptr) {
                    failure->source_span = function.base_initialization_plan.front().source_span;
                    failure->message = "Base-subobject initialization is not supported by CFG lowering yet";
                }
                return std::nullopt;
            }
            if (body.parameter_bindings.empty()) return std::nullopt;
            const auto* object_parameter = std::get_if<Place::ID>(&body.parameter_bindings.front());
            const Place* object = object_parameter == nullptr || !*object_parameter || object_parameter->index() >= body.places.size()
                                      ? nullptr
                                      : &body.places[object_parameter->index()];
            const Type* object_type = object == nullptr ? nullptr : program.find_type(object->type);
            const Class* object_class = object_type == nullptr || !object_type->class_type
                                            ? nullptr
                                            : program.find_class(*object_type->class_type);
            if (object == nullptr || object_class == nullptr) return std::nullopt;
            for (const MemberInitializationPlan& plan : function.member_initialization_plan) {
                if (plan.selected_constructor_id) {
                    if (failure != nullptr) {
                        failure->source_span = plan.source_span;
                        failure->message = "Class-valued member construction is not supported by CFG lowering yet";
                    }
                    return std::nullopt;
                }
                const std::string_view member_name = interner.find(plan.member);
                const auto field = std::find_if(object_class->fields.begin(), object_class->fields.end(), [&](const ClassField& candidate) {
                    return !candidate.is_static && candidate.name == member_name;
                });
                if (field == object_class->fields.end()) {
                    if (failure != nullptr) {
                        failure->source_span = plan.source_span;
                        failure->message = "Constructor initialization plan has no matching resolved data member";
                    }
                    return std::nullopt;
                }
                const Type* field_type = program.find_type(field->type);
                if (field_type == nullptr || field_type->kind == TypeKind::class_type ||
                    field_type->reference_kind != ReferenceKind::none || !field_type->array_extents.empty()) {
                    if (failure != nullptr) {
                        failure->source_span = plan.source_span;
                        failure->message = "Only scalar and pointer member initializers are supported by this CFG lowering stage";
                    }
                    return std::nullopt;
                }
                if (!plan.value) continue;
                const auto value = lower_expression(*plan.value, field->type);
                const auto converted = value ? coerce_value(*value, field->type, plan.source_span) : std::nullopt;
                const auto destination = append_projection(*object_parameter, field->type,
                                                           Place::FieldProjection{static_cast<usize>(field - object_class->fields.begin())},
                                                           plan.source_span);
                if (!converted || !destination) {
                    if (failure != nullptr) {
                        failure->source_span = plan.source_span;
                        failure->message = "Constructor member initializer is not supported by CFG lowering";
                    }
                    return std::nullopt;
                }
                BasicBlock::Instruction store;
                store.source_span = plan.source_span;
                store.operation = BasicBlock::Instruction::Store{*destination, *converted};
                current_block->instructions.push_back(std::move(store));
            }
        }

        struct ControlTarget {
            BasicBlock::ID break_target;
            std::optional<BasicBlock::ID> continue_target;
            usize break_scope_depth = 0;
            usize continue_scope_depth = 0;
            bool* break_was_used = nullptr;
        };
        std::vector<ControlTarget> control_targets;
        lower_statement = [&](Expr::ID statement_id) -> std::optional<bool> {
            if (ast.is<YieldStmt>(statement_id)) {
                if (dispatch_yield_targets.empty()) {
                    return std::nullopt;
                }
                const YieldStmt& yield = ast.get<YieldStmt>(statement_id);
                const DispatchYieldTarget& target = dispatch_yield_targets.back();
                const Type* result_type = program.find_type(target.result_type);
                if (result_type == nullptr) {
                    return std::nullopt;
                }
                const bool void_result = result_type->kind == TypeKind::builtin &&
                                         result_type->builtin == core::BuiltinType::void_type && result_type->pointer_depth == 0 &&
                                         result_type->reference_kind == ReferenceKind::none && result_type->array_extents.empty();
                std::vector<Value::ID> arguments;
                if (yield.value) {
                    if (void_result || !target.result_value) {
                        return std::nullopt;
                    }
                    const auto value = lower_expression(*yield.value, target.result_type);
                    const auto converted = value ? coerce_value(*value, target.result_type, yield.value->span) : std::nullopt;
                    if (!converted) {
                        return std::nullopt;
                    }
                    arguments.push_back(*converted);
                } else if (!void_result || target.result_value) {
                    return std::nullopt;
                }
                if (!emit_scope_exit(target.retained_scope_depth)) {
                    return std::nullopt;
                }
                current_block->terminator.source_span = statement_id.span;
                current_block->terminator.control = BasicBlock::Terminator::Branch{target.target, std::move(arguments)};
                return false;
            }
            if (ast.is<VariableDecl>(statement_id)) {
                return lower_variable(statement_id) ? std::optional<bool>{true} : std::nullopt;
            }
            if (ast.is<VariableDeclGroup>(statement_id)) {
                for (const Expr::ID declaration : ast.get<VariableDeclGroup>(statement_id).declarations) {
                    if (!lower_variable(declaration)) {
                        return std::nullopt;
                    }
                }
                return true;
            }
            if (ast.is<BlockStmt>(statement_id)) {
                enter_scope();
                std::optional<bool> result{true};
                for (const Expr::ID nested : ast.get<BlockStmt>(statement_id).statements) {
                    const std::optional<bool> nested_result = lower_statement(nested);
                    if (!nested_result || !*nested_result) {
                        result = nested_result;
                        break;
                    }
                }
                if (!result) {
                    restore_scope();
                    return std::nullopt;
                }
                if (*result && !leave_scope()) {
                    return std::nullopt;
                }
                if (!*result) {
                    restore_scope();
                }
                return result;
            }
            if (ast.is<AssignmentExpr>(statement_id)) {
                return lower_expression(statement_id, std::nullopt).has_value() ? std::optional<bool>{true} : std::nullopt;
            }
            if (ast.is<DiscardStmt>(statement_id)) {
                return lower_discarded_expression(ast.get<DiscardStmt>(statement_id).value) ? std::optional<bool>{true} : std::nullopt;
            }
            // Expression roots use the same lowering path regardless of syntax
            // (including overloaded operator calls and result dispatch).
            if (ast.is_expression(statement_id)) {
                return lower_discarded_expression(statement_id) ? std::optional<bool>{true} : std::nullopt;
            }
            if (ast.is<ReturnStmt>(statement_id)) {
                if (!lower_return(ast.get<ReturnStmt>(statement_id).value, statement_id.span)) {
                    return std::nullopt;
                }
                return false;
            }
            if (ast.is<IfStmt>(statement_id)) {
                const IfStmt& conditional = ast.get<IfStmt>(statement_id);
                const auto boolean = std::find_if(program.types.begin(), program.types.end(), [](const Type& type) {
                    return type.kind == TypeKind::builtin && type.builtin == core::BuiltinType::bool_type && type.pointer_depth == 0 &&
                           type.reference_kind == ReferenceKind::none && type.array_extents.empty();
                });
                if (boolean == program.types.end()) {
                    return std::nullopt;
                }
                const auto condition = lower_expression(conditional.condition, boolean->id);
                if (!condition || body.values.at(condition->index()).type != boolean->id) {
                    return std::nullopt;
                }
                const u32 first_block = static_cast<u32>(additional_blocks.size() + 2);
                const BasicBlock::ID then_id{first_block};
                const BasicBlock::ID else_id{first_block + 1};
                const BasicBlock::ID merge_id{first_block + 2};
                const usize then_index = additional_blocks.size();
                const usize else_index = then_index + 1;
                const usize merge_index = else_index + 1;
                BasicBlock then_block;
                then_block.id = then_id;
                then_block.source_span = conditional.then_branch.span;
                additional_blocks.push_back(std::move(then_block));
                BasicBlock else_block;
                else_block.id = else_id;
                else_block.source_span = conditional.else_branch ? conditional.else_branch->span : statement_id.span;
                additional_blocks.push_back(std::move(else_block));
                BasicBlock merge;
                merge.id = merge_id;
                merge.source_span = statement_id.span;
                additional_blocks.push_back(std::move(merge));
                current_block->terminator.source_span = statement_id.span;
                current_block->terminator.control = BasicBlock::Terminator::ConditionalBranch{*condition, then_id, {}, else_id, {}};

                current_block = &additional_blocks.at(then_index);
                const std::unordered_map<frontend::Token::Symbol, Place::ID, frontend::Token::Symbol::Hash> outer_locals = locals;
                const std::vector<ScopeFrame> outer_scopes = scopes;
                enter_scope();
                const std::optional<bool> then_result = lower_statement(conditional.then_branch);
                if (!then_result) {
                    return std::nullopt;
                }
                const bool then_continues = *then_result;
                if (then_continues && !leave_scope()) {
                    return std::nullopt;
                }
                if (!then_continues) {
                    restore_scope();
                }
                if (then_continues) {
                    current_block->terminator.source_span = conditional.then_branch.span;
                    current_block->terminator.control = BasicBlock::Terminator::Branch{merge_id, {}};
                }
                locals = outer_locals;
                scopes = outer_scopes;
                current_block = &additional_blocks.at(else_index);
                enter_scope();
                const std::optional<bool> else_result = conditional.else_branch ? lower_statement(*conditional.else_branch) : std::optional<bool>{true};
                if (!else_result) {
                    return std::nullopt;
                }
                const bool else_continues = *else_result;
                if (else_continues && !leave_scope()) {
                    return std::nullopt;
                }
                if (!else_continues) {
                    restore_scope();
                }
                if (else_continues) {
                    current_block->terminator.source_span = conditional.else_branch ? conditional.else_branch->span : statement_id.span;
                    current_block->terminator.control = BasicBlock::Terminator::Branch{merge_id, {}};
                }
                locals = outer_locals;
                scopes = outer_scopes;
                current_block = &additional_blocks.at(merge_index);
                if (!then_continues && !else_continues) {
                    current_block->terminator.source_span = statement_id.span;
                    current_block->terminator.control = BasicBlock::Terminator::Unreachable{};
                    return false;
                }
                return true;
            }
            if (ast.is<WhileStmt>(statement_id)) {
                const WhileStmt& loop = ast.get<WhileStmt>(statement_id);
                const auto boolean = std::find_if(program.types.begin(), program.types.end(), [](const Type& type) {
                    return type.kind == TypeKind::builtin && type.builtin == core::BuiltinType::bool_type && type.pointer_depth == 0 &&
                           type.reference_kind == ReferenceKind::none && type.array_extents.empty();
                });
                if (boolean == program.types.end()) {
                    return std::nullopt;
                }
                const u32 first_block = static_cast<u32>(additional_blocks.size() + 2);
                const BasicBlock::ID header_id{first_block};
                const BasicBlock::ID body_id{first_block + 1};
                const BasicBlock::ID exit_id{first_block + 2};
                const usize header_index = additional_blocks.size();
                const usize body_index = header_index + 1;
                const usize exit_index = body_index + 1;
                BasicBlock header;
                header.id = header_id;
                header.source_span = statement_id.span;
                additional_blocks.push_back(std::move(header));
                BasicBlock loop_body;
                loop_body.id = body_id;
                loop_body.source_span = loop.body.span;
                additional_blocks.push_back(std::move(loop_body));
                BasicBlock exit;
                exit.id = exit_id;
                exit.source_span = statement_id.span;
                additional_blocks.push_back(std::move(exit));
                current_block->terminator.source_span = statement_id.span;
                current_block->terminator.control = BasicBlock::Terminator::Branch{header_id, {}};

                current_block = &additional_blocks.at(header_index);
                const auto condition = lower_expression(loop.condition, boolean->id);
                if (!condition || body.values.at(condition->index()).type != boolean->id) {
                    return std::nullopt;
                }
                current_block->terminator.source_span = statement_id.span;
                current_block->terminator.control = BasicBlock::Terminator::ConditionalBranch{*condition, body_id, {}, exit_id, {}};
                const usize loop_scope_depth = scopes.size();
                const auto outer_locals = locals;
                const auto outer_scopes = scopes;
                control_targets.push_back(ControlTarget{exit_id, header_id, loop_scope_depth, loop_scope_depth});
                current_block = &additional_blocks.at(body_index);
                enter_scope();
                const std::optional<bool> body_result = lower_statement(loop.body);
                if (body_result && *body_result) {
                    if (!leave_scope()) {
                        control_targets.pop_back();
                        return std::nullopt;
                    }
                } else if (body_result) {
                    restore_scope();
                }
                control_targets.pop_back();
                if (!body_result) {
                    return std::nullopt;
                }
                const bool body_continues = *body_result;
                locals = outer_locals;
                scopes = outer_scopes;
                if (body_continues) {
                    current_block->terminator.source_span = loop.body.span;
                    current_block->terminator.control = BasicBlock::Terminator::Branch{header_id, {}};
                }
                current_block = &additional_blocks.at(exit_index);
                return true;
            }
            if (ast.is<DoWhileStmt>(statement_id)) {
                const DoWhileStmt& loop = ast.get<DoWhileStmt>(statement_id);
                const auto boolean = std::find_if(program.types.begin(), program.types.end(), [](const Type& type) {
                    return type.kind == TypeKind::builtin && type.builtin == core::BuiltinType::bool_type && type.pointer_depth == 0 &&
                           type.reference_kind == ReferenceKind::none && type.array_extents.empty();
                });
                if (boolean == program.types.end()) {
                    return std::nullopt;
                }
                const u32 first_block = static_cast<u32>(additional_blocks.size() + 2);
                const BasicBlock::ID body_id{first_block};
                const BasicBlock::ID condition_id{first_block + 1};
                const BasicBlock::ID exit_id{first_block + 2};
                const usize body_index = additional_blocks.size();
                const usize condition_index = body_index + 1;
                const usize exit_index = condition_index + 1;
                BasicBlock body_block;
                body_block.id = body_id;
                body_block.source_span = loop.body.span;
                additional_blocks.push_back(std::move(body_block));
                BasicBlock condition_block;
                condition_block.id = condition_id;
                condition_block.source_span = loop.condition.span;
                additional_blocks.push_back(std::move(condition_block));
                BasicBlock exit;
                exit.id = exit_id;
                exit.source_span = statement_id.span;
                additional_blocks.push_back(std::move(exit));
                current_block->terminator.source_span = statement_id.span;
                current_block->terminator.control = BasicBlock::Terminator::Branch{body_id, {}};

                const usize loop_scope_depth = scopes.size();
                const auto outer_locals = locals;
                const auto outer_scopes = scopes;
                control_targets.push_back(ControlTarget{exit_id, condition_id, loop_scope_depth, loop_scope_depth});
                current_block = &additional_blocks.at(body_index);
                enter_scope();
                const std::optional<bool> body_result = lower_statement(loop.body);
                if (body_result && *body_result) {
                    if (!leave_scope()) {
                        control_targets.pop_back();
                        return std::nullopt;
                    }
                } else if (body_result) {
                    restore_scope();
                }
                control_targets.pop_back();
                if (!body_result) {
                    return std::nullopt;
                }
                const bool body_continues = *body_result;
                locals = outer_locals;
                scopes = outer_scopes;
                if (body_continues) {
                    current_block->terminator.source_span = loop.body.span;
                    current_block->terminator.control = BasicBlock::Terminator::Branch{condition_id, {}};
                }
                current_block = &additional_blocks.at(condition_index);
                const auto condition = lower_expression(loop.condition, boolean->id);
                if (!condition || body.values.at(condition->index()).type != boolean->id) {
                    return std::nullopt;
                }
                current_block->terminator.source_span = loop.condition.span;
                current_block->terminator.control = BasicBlock::Terminator::ConditionalBranch{*condition, body_id, {}, exit_id, {}};
                current_block = &additional_blocks.at(exit_index);
                return true;
            }
            if (ast.is<ForStmt>(statement_id)) {
                const ForStmt& loop = ast.get<ForStmt>(statement_id);
                const usize outer_scope_depth = scopes.size();
                enter_scope();
                if (loop.initializer) {
                    const std::optional<bool> initializer_result = lower_statement(*loop.initializer);
                    if (!initializer_result || !*initializer_result) {
                        restore_scope();
                        return std::nullopt;
                    }
                }
                const auto boolean = std::find_if(program.types.begin(), program.types.end(), [](const Type& type) {
                    return type.kind == TypeKind::builtin && type.builtin == core::BuiltinType::bool_type && type.pointer_depth == 0 &&
                           type.reference_kind == ReferenceKind::none && type.array_extents.empty();
                });
                if (boolean == program.types.end()) {
                    return std::nullopt;
                }
                const u32 first_block = static_cast<u32>(additional_blocks.size() + 2);
                const BasicBlock::ID header_id{first_block};
                const BasicBlock::ID body_id{first_block + 1};
                const BasicBlock::ID latch_id{first_block + 2};
                const BasicBlock::ID cleanup_id{first_block + 3};
                const BasicBlock::ID exit_id{first_block + 4};
                const usize header_index = additional_blocks.size();
                const usize body_index = header_index + 1;
                const usize latch_index = body_index + 1;
                const usize cleanup_index = latch_index + 1;
                const usize exit_index = cleanup_index + 1;
                BasicBlock header;
                header.id = header_id;
                header.source_span = statement_id.span;
                additional_blocks.push_back(std::move(header));
                BasicBlock body_block;
                body_block.id = body_id;
                body_block.source_span = loop.body.span;
                additional_blocks.push_back(std::move(body_block));
                BasicBlock latch;
                latch.id = latch_id;
                latch.source_span = loop.iteration ? loop.iteration->span : statement_id.span;
                additional_blocks.push_back(std::move(latch));
                BasicBlock cleanup;
                cleanup.id = cleanup_id;
                cleanup.source_span = statement_id.span;
                additional_blocks.push_back(std::move(cleanup));
                BasicBlock exit;
                exit.id = exit_id;
                exit.source_span = statement_id.span;
                additional_blocks.push_back(std::move(exit));
                current_block->terminator.source_span = statement_id.span;
                current_block->terminator.control = BasicBlock::Terminator::Branch{header_id, {}};

                current_block = &additional_blocks.at(header_index);
                if (loop.condition) {
                    const auto condition = lower_expression(*loop.condition, boolean->id);
                    if (!condition || body.values.at(condition->index()).type != boolean->id) {
                        return std::nullopt;
                    }
                    current_block->terminator.source_span = loop.condition->span;
                    current_block->terminator.control = BasicBlock::Terminator::ConditionalBranch{*condition, body_id, {}, cleanup_id, {}};
                } else {
                    current_block->terminator.source_span = statement_id.span;
                    current_block->terminator.control = BasicBlock::Terminator::Branch{body_id, {}};
                }
                const usize loop_scope_depth = scopes.size();
                const auto loop_locals = locals;
                const auto loop_scopes = scopes;
                control_targets.push_back(ControlTarget{exit_id, latch_id, outer_scope_depth, loop_scope_depth});
                current_block = &additional_blocks.at(body_index);
                enter_scope();
                const std::optional<bool> body_result = lower_statement(loop.body);
                if (body_result && *body_result) {
                    if (!leave_scope()) {
                        control_targets.pop_back();
                        return std::nullopt;
                    }
                } else if (body_result) {
                    restore_scope();
                }
                control_targets.pop_back();
                if (!body_result) {
                    return std::nullopt;
                }
                const bool body_continues = *body_result;
                locals = loop_locals;
                scopes = loop_scopes;
                if (body_continues) {
                    current_block->terminator.source_span = loop.body.span;
                    current_block->terminator.control = BasicBlock::Terminator::Branch{latch_id, {}};
                }
                current_block = &additional_blocks.at(latch_index);
                if (loop.iteration && !lower_expression(*loop.iteration, std::nullopt)) {
                    return std::nullopt;
                }
                current_block->terminator.source_span = statement_id.span;
                current_block->terminator.control = BasicBlock::Terminator::Branch{header_id, {}};
                current_block = &additional_blocks.at(cleanup_index);
                for (auto storage = scopes.back().storages.rbegin(); storage != scopes.back().storages.rend(); ++storage) {
                    BasicBlock::Instruction dead;
                    dead.source_span = body.storages.at(storage->index()).source_span;
                    dead.operation = BasicBlock::Instruction::StorageDead{*storage};
                    current_block->instructions.push_back(std::move(dead));
                }
                current_block->terminator.source_span = statement_id.span;
                current_block->terminator.control = BasicBlock::Terminator::Branch{exit_id, {}};
                scopes.back().exited = true;
                current_block = &additional_blocks.at(exit_index);
                restore_scope();
                return true;
            }
            if (ast.is<SwitchStmt>(statement_id)) {
                const SwitchStmt& switch_statement = ast.get<SwitchStmt>(statement_id);
                const std::optional<Type::ID> switch_type = infer_simple_type(switch_statement.condition);
                const Type* switch_semantic_type = switch_type ? program.find_type(*switch_type) : nullptr;
                if (switch_semantic_type == nullptr || switch_semantic_type->kind != TypeKind::builtin ||
                    (!core::find_integer_type(switch_semantic_type->builtin) &&
                     switch_semantic_type->builtin != core::BuiltinType::bool_type)) {
                    return std::nullopt;
                }
                const auto switch_value = lower_expression(switch_statement.condition, *switch_type);
                const auto boolean = std::find_if(program.types.begin(), program.types.end(), [](const Type& type) {
                    return type.kind == TypeKind::builtin && type.builtin == core::BuiltinType::bool_type && type.pointer_depth == 0 &&
                           type.reference_kind == ReferenceKind::none && type.array_extents.empty();
                });
                if (!switch_value || boolean == program.types.end()) {
                    return std::nullopt;
                }
                const u32 first_block = static_cast<u32>(additional_blocks.size() + 2);
                const usize clause_count = switch_statement.clauses.size();
                std::vector<BasicBlock::ID> clause_ids;
                std::vector<std::optional<BasicBlock::ID>> check_ids(clause_count);
                std::optional<BasicBlock::ID> default_clause;
                clause_ids.reserve(clause_count);
                for (usize index = 0; index < clause_count; ++index) {
                    clause_ids.emplace_back(static_cast<u32>(first_block + index));
                }
                u32 next_id = static_cast<u32>(first_block + clause_count);
                for (usize index = 0; index < clause_count; ++index) {
                    const SwitchStmt::Clause& clause = switch_statement.clauses[index];
                    if (!clause.value) {
                        if (default_clause) {
                            return std::nullopt;
                        }
                        default_clause = clause_ids[index];
                        continue;
                    }
                    check_ids[index] = BasicBlock::ID{next_id++};
                }
                const BasicBlock::ID exit_id{next_id++};
                const usize clause_base_index = additional_blocks.size();
                for (usize index = 0; index < clause_count; ++index) {
                    BasicBlock block;
                    block.id = clause_ids[index];
                    block.source_span = switch_statement.clauses[index].value ? switch_statement.clauses[index].value->span : statement_id.span;
                    additional_blocks.push_back(std::move(block));
                }
                const usize check_base_index = additional_blocks.size();
                for (usize index = 0; index < clause_count; ++index) {
                    if (!check_ids[index]) {
                        continue;
                    }
                    BasicBlock block;
                    block.id = *check_ids[index];
                    block.source_span = switch_statement.clauses[index].value->span;
                    additional_blocks.push_back(std::move(block));
                }
                const usize exit_index = additional_blocks.size();
                BasicBlock exit;
                exit.id = exit_id;
                exit.source_span = statement_id.span;
                additional_blocks.push_back(std::move(exit));
                BasicBlock::ID first_check;
                for (const auto& check : check_ids) {
                    if (check) {
                        first_check = *check;
                        break;
                    }
                }
                current_block->terminator.source_span = statement_id.span;
                current_block->terminator.control = BasicBlock::Terminator::Branch{
                    first_check ? first_check : default_clause.value_or(exit_id), {}};

                for (usize index = 0; index < clause_count; ++index) {
                    if (!check_ids[index]) {
                        continue;
                    }
                    usize check_storage_index = check_base_index;
                    for (usize before = 0; before < index; ++before) {
                        if (check_ids[before]) {
                            ++check_storage_index;
                        }
                    }
                    current_block = &additional_blocks.at(check_storage_index);
                    const auto clause_value = lower_expression(*switch_statement.clauses[index].value, *switch_type);
                    const auto coerced_clause = clause_value
                                                    ? coerce_value(*clause_value, *switch_type,
                                                                   switch_statement.clauses[index].value->span)
                                                    : std::nullopt;
                    if (!coerced_clause) {
                        return std::nullopt;
                    }
                    const Value::ID comparison = append_value(boolean->id, switch_statement.clauses[index].value->span);
                    BasicBlock::Instruction instruction;
                    instruction.source_span = switch_statement.clauses[index].value->span;
                    instruction.operation = BasicBlock::Instruction::Binary{
                        comparison, frontend::Token::Kind::punc_equalequal, *switch_value, *coerced_clause};
                    current_block->instructions.push_back(std::move(instruction));
                    BasicBlock::ID next_check = default_clause.value_or(exit_id);
                    for (usize next_clause = index + 1; next_clause < clause_count; ++next_clause) {
                        if (check_ids[next_clause]) {
                            next_check = *check_ids[next_clause];
                            break;
                        }
                    }
                    current_block->terminator.source_span = statement_id.span;
                    current_block->terminator.control = BasicBlock::Terminator::ConditionalBranch{
                        comparison, clause_ids[index], {}, next_check, {}};
                }
                bool switch_exit_reachable = !default_clause.has_value();
                const usize switch_scope_depth = scopes.size();
                control_targets.push_back(ControlTarget{exit_id, std::nullopt, switch_scope_depth, switch_scope_depth,
                                                        &switch_exit_reachable});
                for (usize index = 0; index < clause_count; ++index) {
                    current_block = &additional_blocks.at(clause_base_index + index);
                    bool clause_continues = true;
                    for (const Expr::ID nested : switch_statement.clauses[index].statements) {
                        const std::optional<bool> result = lower_statement(nested);
                        if (!result) {
                            control_targets.pop_back();
                            return std::nullopt;
                        }
                        if (!*result) {
                            clause_continues = false;
                            break;
                        }
                    }
                    if (clause_continues) {
                        const BasicBlock::ID next_clause = index + 1 < clause_count ? clause_ids[index + 1] : exit_id;
                        if (next_clause == exit_id) {
                            switch_exit_reachable = true;
                        }
                        current_block->terminator.source_span = statement_id.span;
                        current_block->terminator.control = BasicBlock::Terminator::Branch{next_clause, {}};
                    }
                }
                control_targets.pop_back();
                current_block = &additional_blocks.at(exit_index);
                if (!switch_exit_reachable) {
                    current_block->terminator.source_span = statement_id.span;
                    current_block->terminator.control = BasicBlock::Terminator::Unreachable{};
                    return false;
                }
                return true;
            }
            if (ast.is<JumpStmt>(statement_id)) {
                if (control_targets.empty()) {
                    return std::nullopt;
                }
                const JumpStmt& jump = ast.get<JumpStmt>(statement_id);
                const ControlTarget* target = nullptr;
                if (jump.is_continue) {
                    const auto found = std::find_if(control_targets.rbegin(), control_targets.rend(),
                                                    [](const ControlTarget& value) { return value.continue_target.has_value(); });
                    if (found != control_targets.rend()) {
                        target = &*found;
                    }
                } else {
                    target = &control_targets.back();
                }
                if (target == nullptr) {
                    return std::nullopt;
                }
                const usize retained_depth = jump.is_continue ? target->continue_scope_depth : target->break_scope_depth;
                if (!emit_scope_exit(retained_depth)) {
                    return std::nullopt;
                }
                current_block->terminator.source_span = statement_id.span;
                current_block->terminator.control = BasicBlock::Terminator::Branch{
                    jump.is_continue ? *target->continue_target : target->break_target, {}};
                if (!jump.is_continue && target->break_was_used != nullptr) {
                    *target->break_was_used = true;
                }
                return false;
            }
            return std::nullopt;
        };
        const auto lower_statement_impl = std::move(lower_statement);
        lower_statement = [&](Expr::ID statement_id) -> std::optional<bool> {
            const std::optional<bool> lowered = lower_statement_impl(statement_id);
            if (!lowered && failure != nullptr &&
                failure->message == "This function instance has no monomorphic CFG lowering yet") {
                failure->source_span = statement_id.span;
                failure->message = "CFG lowering rejected statement node kind " +
                                   std::to_string(statement_id.kind.index()) + " at AST node " +
                                   std::to_string(statement_id.index.index());
            }
            return lowered;
        };

        std::optional<bool> body_continues{true};
        for (const Expr::ID statement_id : function.body) {
            if (!body_continues || !*body_continues) {
                break;
            }
            body_continues = lower_statement(statement_id);
        }
        if (!body_continues) {
            return std::nullopt;
        }
        if (*body_continues && void_result) {
            if (!emit_scope_exit(0)) {
                return std::nullopt;
            }
            current_block->terminator.source_span = function.name_span;
            current_block->terminator.control = BasicBlock::Terminator::Return{std::nullopt};
            body_continues = false;
        }
        if (*body_continues) {
            return std::nullopt;
        }
        body.blocks.push_back(std::move(entry));
        body.blocks.insert(body.blocks.end(), std::make_move_iterator(additional_blocks.begin()),
                           std::make_move_iterator(additional_blocks.end()));
        return body;
    }

} // namespace intermediate::ir
