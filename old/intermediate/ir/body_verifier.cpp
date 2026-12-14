#include "intermediate/ir/body_verifier.hpp"

#include "core/integer_type.hpp"

#include <algorithm>
#include <functional>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace intermediate::ir {
    namespace {

        bool points_to(const Type& pointer, const Type& pointee) {
            Type projected = pointer;
            if (projected.pointer_depth != 0) {
                --projected.pointer_depth;
            } else if (projected.reference_kind != ReferenceKind::none) {
                projected.reference_kind = ReferenceKind::none;
            } else {
                return false;
            }
            projected.id = {};
            Type expected = pointee;
            expected.id = {};
            projected.qualifiers = expected.qualifiers;
            return TypeEqual{}(projected, expected);
        }

        bool same_place_parameter_type(const Program& program, Type::ID actual_id, Type::ID formal_id) {
            const Type* actual = program.find_type(actual_id);
            const Type* formal = program.find_type(formal_id);
            if (actual == nullptr || formal == nullptr) {
                return false;
            }
            Type actual_identity = *actual;
            Type formal_identity = *formal;
            actual_identity.id = {};
            formal_identity.id = {};
            actual_identity.qualifiers.access = AccessQualification::read_only;
            formal_identity.qualifiers.access = AccessQualification::read_only;
            actual_identity.qualifiers.object_constness = ObjectConstness::mutable_object;
            formal_identity.qualifiers.object_constness = ObjectConstness::mutable_object;
            return TypeEqual{}(actual_identity, formal_identity) &&
                   (!actual->qualifiers.object_is_const() || formal->qualifiers.object_is_const());
        }

        bool is_const_object_place(const Program& program, Type::ID type_id) {
            const Type* type = program.find_type(type_id);
            return type != nullptr && type->pointer_depth == 0 && type->reference_kind == ReferenceKind::none &&
                   type->qualifiers.object_is_const();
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

        bool is_valid_tagged_result_payload(const Type& type) {
            if (is_scalar_tagged_result_payload(type)) {
                return true;
            }
            return type.kind == TypeKind::class_type && type.pointer_depth == 0 &&
                   type.reference_kind == ReferenceKind::none && type.array_extents.empty() && !type.qualifiers.is_slice();
        }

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

    FunctionBodyVerificationReport verify_function_body_structure(const Program& program, const FunctionBody& body,
                                                                   const LifetimeEffectTable* lifetime_effects) {
        FunctionBodyVerificationReport report;
        report.verified_stage = body.stage;
        const auto issue = [&](core::SourceSpan span, std::string message) { report.issues.push_back(VerificationIssue{span, std::move(message)}); };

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
            const bool has_storage_root = static_cast<bool>(found->storage);
            const bool has_slice_value_root = found->slice_value_root.has_value();
            if (has_storage_root == has_slice_value_root) {
                issue(found->source_span, "A place must have exactly one storage or slice-value root");
            } else if (has_storage_root) {
                const Storage* root = storage(found->storage, found->source_span, "A place");
                if (root != nullptr && root->type != found->type && found->projections.empty()) {
                    issue(found->source_span, "An unprojected storage place must have the storage's type");
                }
            } else {
                const Value* root = value(*found->slice_value_root, found->source_span, "A slice-value place");
                const Type* root_type = root == nullptr ? nullptr : program.find_type(root->type);
                if (root_type == nullptr || !root_type->qualifiers.is_slice() || root_type->pointer_depth != 0 ||
                    root_type->reference_kind != ReferenceKind::none || found->projections.empty() ||
                    !std::holds_alternative<Place::IndexProjection>(found->projections.front())) {
                    issue(found->source_span, "A value-rooted place must project from a slice descriptor through an index");
                }
            }
            valid_type(found->type, found->source_span, "A place");
            return found;
        };
        const auto verify_place_projection = [&](const Place& current) {
            const Type* root_type = nullptr;
            if (current.slice_value_root) {
                const Value* root = find_owned(body.values, *current.slice_value_root);
                root_type = root == nullptr ? nullptr : program.find_type(root->type);
            } else if (const Storage* root = find_owned(body.storages, current.storage)) {
                root_type = program.find_type(root->type);
            }
            if (root_type == nullptr) {
                return;
            }
            Type projected_type = *root_type;
            for (const Place::Projection& projection : current.projections) {
                if (const auto* field_projection = std::get_if<Place::FieldProjection>(&projection)) {
                    if (projected_type.kind != TypeKind::class_type || !projected_type.class_type) {
                        issue(current.source_span, "Field projection requires a class place");
                        return;
                    }
                    const Class* owner = program.find_class(*projected_type.class_type);
                    if (owner == nullptr || field_projection->field_index >= owner->fields.size() ||
                        owner->fields[field_projection->field_index].is_static) {
                        issue(current.source_span, "Field projection does not identify an instance field");
                        return;
                    }
                    const Type* field_type = program.find_type(owner->fields[field_projection->field_index].type);
                    if (field_type == nullptr) {
                        issue(current.source_span, "Field projection references a field with an invalid type");
                        return;
                    }
                    projected_type = *field_type;
                } else if (const auto* base_projection = std::get_if<Place::BaseProjection>(&projection)) {
                    if (projected_type.kind != TypeKind::class_type || !projected_type.class_type) {
                        issue(current.source_span, "Base projection requires a class place");
                        return;
                    }
                    const Class* owner = program.find_class(*projected_type.class_type);
                    if (owner == nullptr || base_projection->base_index >= owner->bases.size() ||
                        program.find_class(owner->bases[base_projection->base_index].class_type) == nullptr) {
                        issue(current.source_span, "Base projection does not identify a declared base subobject");
                        return;
                    }
                    projected_type.class_type = owner->bases[base_projection->base_index].class_type;
                } else if (std::holds_alternative<Place::DereferenceProjection>(projection)) {
                    if (projected_type.pointer_depth != 0) {
                        --projected_type.pointer_depth;
                    } else if (projected_type.reference_kind != ReferenceKind::none) {
                        projected_type.reference_kind = ReferenceKind::none;
                    } else {
                        issue(current.source_span, "Dereference projection requires a pointer or reference place");
                        return;
                    }
                } else if (const auto* payload_projection = std::get_if<Place::TaggedPayloadProjection>(&projection)) {
                    if (projected_type.kind != TypeKind::tagged_result ||
                        payload_projection->alternative_index >= projected_type.result_alternatives.size()) {
                        issue(current.source_span, "Tagged-payload projection must identify an alternative of a tagged result");
                        return;
                    }
                    const Type* payload_type = program.find_type(projected_type.result_alternatives[payload_projection->alternative_index]);
                    if (payload_type == nullptr) {
                        issue(current.source_span, "Tagged-payload projection identifies an invalid alternative type");
                        return;
                    }
                    projected_type = *payload_type;
                } else if (const auto* index_projection = std::get_if<Place::IndexProjection>(&projection)) {
                    const Value* index_value = value(index_projection->index, current.source_span, "An indexed place");
                    const Type* index_type = index_value == nullptr ? nullptr : program.find_type(index_value->type);
                    if (index_type == nullptr || index_type->kind != TypeKind::builtin || !core::find_integer_type(index_type->builtin)) {
                        issue(current.source_span, "Index projection requires an integer index value");
                        return;
                    }
                    if (projected_type.pointer_depth != 0) {
                        --projected_type.pointer_depth;
                    } else if (projected_type.reference_kind != ReferenceKind::none) {
                        projected_type.reference_kind = ReferenceKind::none;
                    } else if (projected_type.qualifiers.is_slice()) {
                        projected_type.qualifiers.shape = TypeShape::scalar_or_array;
                    } else if (!projected_type.array_extents.empty()) {
                        projected_type.array_extents.erase(projected_type.array_extents.begin());
                    } else {
                        issue(current.source_span, "Index projection requires an array, pointer, or reference place");
                        return;
                    }
                }
            }
            const Type* expected_type = program.find_type(current.type);
            if (expected_type == nullptr) {
                issue(current.source_span, "Projected place has an invalid final type");
                return;
            }
            Type expected = *expected_type;
            projected_type.id = {};
            expected.id = {};
            const TypeQualifiers projected_qualifiers = projected_type.qualifiers;
            const TypeQualifiers expected_qualifiers = expected.qualifiers;
            projected_type.qualifiers = {};
            expected.qualifiers = {};
            if (!TypeEqual{}(projected_type, expected) ||
                (projected_qualifiers.object_is_const() && !expected_qualifiers.object_is_const()) ||
                (!projected_qualifiers.has_mutable_access() && expected_qualifiers.has_mutable_access())) {
                issue(current.source_span, "Projected place type does not match its projection path");
            }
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
                place(std::get<PlaceArgument>(argument).place, span, owner);
            }
        };
        const auto temporary_reference_to = [&](Type::ID reference_id, Type::ID object_id) {
            const Type* reference = program.find_type(reference_id);
            const Type* object = program.find_type(object_id);
            return reference != nullptr && object != nullptr && reference->reference_kind == ReferenceKind::temporary &&
                   points_to(*reference, *object);
        };
        const auto same_temporary_reference_target = [&](const Type& left, const Type& right) {
            if (left.reference_kind != ReferenceKind::temporary || right.reference_kind != ReferenceKind::temporary) {
                return false;
            }
            Type left_target = left;
            Type right_target = right;
            left_target.id = {};
            right_target.id = {};
            left_target.reference_kind = ReferenceKind::none;
            right_target.reference_kind = ReferenceKind::none;
            left_target.qualifiers = {};
            right_target.qualifiers = {};
            return TypeEqual{}(left_target, right_target);
        };
        const auto failure_payload_type = [&](Type::ID payload_id) -> const Type* {
            const Type* payload = program.find_type(payload_id);
            if (payload == nullptr || payload->reference_kind == ReferenceKind::none) {
                return payload;
            }
            Type designated = *payload;
            designated.id = {};
            designated.reference_kind = ReferenceKind::none;
            for (const Type& candidate : program.types) {
                Type normalized = candidate;
                normalized.id = {};
                if (TypeEqual{}(designated, normalized)) {
                    return &candidate;
                }
            }
            return nullptr;
        };

        const FunctionInstance* owner_instance = program.find_function_instance(body.function);
        if (owner_instance == nullptr) {
            issue({}, "Function body references a function instance not owned by this program");
        } else if (!owner_instance->signature) {
            issue({}, "Function body belongs to an instance without a resolved signature");
        } else {
            const auto& parameters = owner_instance->signature->parameters;
            const auto* ordinary = std::get_if<OrdinaryResultContract>(&owner_instance->signature->contract);
            const Type* return_type = ordinary == nullptr ? nullptr : program.find_type(ordinary->type);
            const bool has_tagged_result = return_type != nullptr && return_type->kind == TypeKind::tagged_result;
            if (has_tagged_result != body.result_storage.has_value()) {
                issue({},
                      "Tagged-result function body must declare exactly one hidden result-storage place");
            }
            usize result_storage_count = 0;
            for (const Storage& current : body.storages) {
                if (!current.is_result_storage) {
                    continue;
                }
                ++result_storage_count;
                if (current.parameter_index || !has_tagged_result || current.type != ordinary->type) {
                    issue(current.source_span, "Hidden result storage must match an internal tagged-result function signature");
                }
            }
            if (result_storage_count != (has_tagged_result ? 1u : 0u)) {
                issue({},
                      "Function body has an invalid number of hidden result-storage roots");
            }
            if (body.result_storage) {
                const Place* result_place = place(*body.result_storage, {}, "A function's hidden result destination");
                const Storage* result_root = result_place == nullptr ? nullptr : find_owned(body.storages, result_place->storage);
                if (result_place == nullptr || result_root == nullptr || !result_root->is_result_storage ||
                    ordinary == nullptr || result_place->type != ordinary->type || !result_place->projections.empty()) {
                    issue(result_place == nullptr ? core::SourceSpan{} : result_place->source_span,
                          "Hidden result destination must be the root place of its tagged-result storage");
                }
            }
            if (body.parameter_bindings.size() != parameters.size()) {
                issue({}, "Function parameter binding count does not match the canonical signature");
            }
            std::unordered_set<usize> bound_parameter_storages;
            const usize checked_parameters = std::min(body.parameter_bindings.size(), parameters.size());
            for (usize index = 0; index < checked_parameters; ++index) {
                const Parameter& parameter = parameters[index];
                const bool requires_place = parameter.is_object_parameter || parameter.requires_mutable_access;
                if (const auto* value_id = std::get_if<Value::ID>(&body.parameter_bindings[index])) {
                    const Value* incoming = value(*value_id, {}, "A by-value parameter binding");
                    if (requires_place) {
                        issue(incoming == nullptr ? core::SourceSpan{} : incoming->source_span,
                              "Address-passed parameter is bound as an SSA value");
                    }
                    if (incoming != nullptr && incoming->type != parameter.type) {
                        issue(incoming->source_span, "By-value parameter binding type does not match the canonical signature");
                    }
                } else {
                    const Place::ID place_id = std::get<Place::ID>(body.parameter_bindings[index]);
                    const Place* parameter_place = place(place_id, {}, "An address-passed parameter binding");
                    if (!requires_place) {
                        issue(parameter_place == nullptr ? core::SourceSpan{} : parameter_place->source_span,
                              "By-value parameter is bound as an address-passed place");
                    }
                    if (parameter_place != nullptr) {
                        const Storage* root = find_owned(body.storages, parameter_place->storage);
                        if (parameter_place->type != parameter.type || root == nullptr ||
                            root->parameter_index != std::optional<usize>{index} || !parameter_place->projections.empty()) {
                            issue(parameter_place->source_span,
                                  "Parameter place must be a root alias with the exact canonical parameter type");
                        }
                        if (!bound_parameter_storages.insert(parameter_place->storage.index()).second) {
                            issue(parameter_place->source_span, "Multiple parameters bind the same incoming storage root");
                        }
                    }
                }
            }
            for (const Storage& current : body.storages) {
                if (!current.parameter_index) {
                    continue;
                }
                if (*current.parameter_index >= parameters.size() || !bound_parameter_storages.contains(current.id.index())) {
                    issue(current.source_span, "Incoming parameter storage has no unique canonical place binding");
                    continue;
                }
                const Parameter& parameter = parameters[*current.parameter_index];
                if (!(parameter.is_object_parameter || parameter.requires_mutable_access) || current.type != parameter.type) {
                    issue(current.source_span, "Incoming parameter storage does not match an address-passed signature parameter");
                }
            }
        }
        if (body.blocks.empty()) {
            issue({}, "Function body has no basic blocks");
        }
        if (block(body.entry, {}, "Function entry") == nullptr) {
            issue({}, "Function entry does not identify a block in this body");
        }
        for (const Place& current : body.places) {
            verify_place_projection(current);
        }

        for (const BasicBlock& current : body.blocks) {
            if (current.id == body.entry && owner_instance != nullptr && owner_instance->signature) {
                if (!current.arguments.empty()) {
                    issue(current.source_span, "Function entry parameters must use explicit parameter bindings");
                }
            }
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
                            const Value* result = value(operation.result, span, "A constant");
                            const Type* type = result == nullptr ? nullptr : program.find_type(result->type);
                            const bool is_boolean = type != nullptr && type->kind == TypeKind::builtin &&
                                                    type->builtin == core::BuiltinType::bool_type;
                            const auto integer = type != nullptr && type->kind == TypeKind::builtin ? core::find_integer_type(type->builtin)
                                                                                                    : std::nullopt;
                            if (is_boolean) {
                                if (operation.representation.size() != 1 || operation.representation.front() > 1) {
                                    issue(span, "Boolean constant representation must be one byte containing zero or one");
                                }
                            } else if (!integer || integer->bit_width == 0 || integer->bit_width % 8 != 0 ||
                                       operation.representation.size() * 8 != integer->bit_width) {
                                issue(span, "Integer constant representation does not match its result type width");
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::ZeroValue>) {
                            const Value* result = value(operation.result, span, "A scalar zero value");
                            const Type* type = result == nullptr ? nullptr : program.find_type(result->type);
                            const bool pointer = type != nullptr && type->pointer_depth != 0 &&
                                                 type->reference_kind == ReferenceKind::none && type->array_extents.empty();
                            const bool scalar = type != nullptr && type->kind == TypeKind::builtin && type->pointer_depth == 0 &&
                                                core::is_zero_constructible_scalar(type->builtin);
                            const bool null_pointer = type != nullptr && type->kind == TypeKind::null_pointer && type->pointer_depth == 0 &&
                                                      type->qualifiers == TypeQualifiers{};
                            if (type == nullptr || type->reference_kind != ReferenceKind::none || !type->array_extents.empty() ||
                                type->qualifiers.is_slice() || (!pointer && !scalar && !null_pointer)) {
                                issue(span, "A scalar zero value requires a pointer or a zero-constructible scalar type");
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::NullPointerConstant>) {
                            const Value* result = value(operation.result, span, "A null-pointer constant");
                            const Type* type = result == nullptr ? nullptr : program.find_type(result->type);
                            if (type == nullptr || type->kind != TypeKind::null_pointer || type->pointer_depth != 0 ||
                                type->reference_kind != ReferenceKind::none || !type->array_extents.empty() ||
                                type->qualifiers != TypeQualifiers{}) {
                                issue(span, "Null-pointer constant must have the distinct null-pointer type");
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::StringConstant>) {
                            const Value* result = value(operation.result, span, "A string literal constant");
                            const Type* type = result == nullptr ? nullptr : program.find_type(result->type);
                            if (type == nullptr || type->kind != TypeKind::builtin || type->builtin != core::BuiltinType::char_type ||
                                type->pointer_depth != 1 || type->reference_kind != ReferenceKind::none || !type->array_extents.empty() ||
                                type->qualifiers.is_slice()) {
                                issue(span, "String literal constant must have a char* semantic type");
                            }
                            if (operation.bytes.empty() || operation.bytes.back() != 0) {
                                issue(span, "String literal bytes must include a final NUL terminator");
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Unary>) {
                            const Value* result = value(operation.result, span, "A unary operation");
                            const Value* operand = value(operation.operand, span, "A unary operation");
                            if (result != nullptr && operand != nullptr) {
                                const Type* result_type = program.find_type(result->type);
                                const Type* operand_type = program.find_type(operand->type);
                                const bool scalar_operand = operand_type != nullptr && operand_type->kind == TypeKind::builtin &&
                                                            (core::find_integer_type(operand_type->builtin).has_value() ||
                                                             operand_type->builtin == core::BuiltinType::bool_type);
                                if (!scalar_operand) {
                                    issue(span, "Unary operation requires an integer or boolean operand");
                                }
                                if (operation.operation == frontend::Token::Kind::punc_exclamation) {
                                    if (result_type == nullptr || result_type->kind != TypeKind::builtin ||
                                        result_type->builtin != core::BuiltinType::bool_type) {
                                        issue(span, "Logical negation result type must be bool");
                                    }
                                } else if (result->type != operand->type) {
                                    issue(span, "Arithmetic unary result type does not match its operand");
                                }
                                switch (operation.operation) {
                                case frontend::Token::Kind::punc_plus:
                                case frontend::Token::Kind::punc_minus:
                                case frontend::Token::Kind::punc_tilde:
                                case frontend::Token::Kind::punc_exclamation:
                                    break;
                                default:
                                    issue(span, "Unary operation is not supported by the verified IR backend");
                                    break;
                                }
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Cast>) {
                            const Value* result = value(operation.result, span, "A cast");
                            const Value* operand = value(operation.operand, span, "A cast");
                            if (result != nullptr && operand != nullptr) {
                                // Keep verification aligned with the shared representation rule used by source lowering.
                                const Type* result_type = program.find_type(result->type);
                                const Type* operand_type = program.find_type(operand->type);
                                if (result_type == nullptr || operand_type == nullptr ||
                                    !is_ir_cast_representable(*result_type, *operand_type)) {
                                    issue(span, "Cast types are not supported by the verified IR backend");
                                }
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::AddressOf>) {
                            const Value* result = value(operation.result, span, "An address-of operation");
                            const Place* source = place(operation.source, span, "An address-of operation");
                            if (result != nullptr && source != nullptr) {
                                const Type* result_type = program.find_type(result->type);
                                const Type* source_type = program.find_type(source->type);
                                if (result_type == nullptr || source_type == nullptr || !points_to(*result_type, *source_type)) {
                                    issue(span, "Address-of result type does not point to its source place type");
                                }
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::ReferenceFromPointer>) {
                            const Value* result = value(operation.result, span, "A reference binding");
                            const Value* pointer = value(operation.pointer, span, "A reference binding");
                            if (result != nullptr && pointer != nullptr) {
                                const Type* result_type = program.find_type(result->type);
                                const Type* pointer_type = program.find_type(pointer->type);
                                Type referred_type = result_type == nullptr ? Type{} : *result_type;
                                const bool ordinary_reference = result_type != nullptr && result_type->pointer_depth == 0 &&
                                                                result_type->reference_kind == ReferenceKind::ordinary &&
                                                                result_type->array_extents.empty() && !result_type->qualifiers.is_slice();
                                referred_type.reference_kind = ReferenceKind::none;
                                if (!ordinary_reference || pointer_type == nullptr || pointer_type->pointer_depth != 1 ||
                                    pointer_type->reference_kind != ReferenceKind::none || !pointer_type->array_extents.empty() ||
                                    pointer_type->qualifiers.is_slice() || !points_to(*pointer_type, referred_type)) {
                                    issue(span, "Reference binding requires a pointer to the exact referenced object type");
                                }
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::LoadIndirect>) {
                            const Value* result = value(operation.result, span, "An indirect load");
                            const Value* pointer = value(operation.pointer, span, "An indirect load");
                            if (result != nullptr && pointer != nullptr) {
                                const Type* pointer_type = program.find_type(pointer->type);
                                const Type* result_type = program.find_type(result->type);
                                if (pointer_type == nullptr || result_type == nullptr || !points_to(*pointer_type, *result_type)) {
                                    issue(span, "Indirect load pointer type does not point to its result type");
                                }
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::StoreIndirect>) {
                            const Value* pointer = value(operation.pointer, span, "An indirect store");
                            const Value* stored = value(operation.value, span, "An indirect store");
                            if (pointer != nullptr && stored != nullptr) {
                                const Type* pointer_type = program.find_type(pointer->type);
                                const Type* stored_type = program.find_type(stored->type);
                                if (pointer_type == nullptr || stored_type == nullptr || !points_to(*pointer_type, *stored_type) ||
                                    !pointer_type->qualifiers.has_mutable_access()) {
                                    issue(span, "Indirect store pointer type does not point to its value type");
                                }
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Binary>) {
                            const Value* result = value(operation.result, span, "A binary operation");
                            const Value* left = value(operation.left, span, "A binary operation");
                            const Value* right = value(operation.right, span, "A binary operation");
                            if (left != nullptr && right != nullptr && left->type != right->type) {
                                issue(span, "Binary operand types do not match");
                            }
                            const bool comparison = operation.operation == frontend::Token::Kind::punc_equalequal ||
                                                    operation.operation == frontend::Token::Kind::punc_exclamationequal ||
                                                    operation.operation == frontend::Token::Kind::punc_lchevron ||
                                                    operation.operation == frontend::Token::Kind::punc_rchevron ||
                                                    operation.operation == frontend::Token::Kind::punc_lchevron_equal ||
                                                    operation.operation == frontend::Token::Kind::punc_rchevron_equal;
                            const bool equality = operation.operation == frontend::Token::Kind::punc_equalequal ||
                                                  operation.operation == frontend::Token::Kind::punc_exclamationequal;
                            const Type* left_type = left == nullptr ? nullptr : program.find_type(left->type);
                            const Type* right_type = right == nullptr ? nullptr : program.find_type(right->type);
                            const auto is_pointer = [](const Type* type) {
                                return type != nullptr && type->pointer_depth != 0 && type->reference_kind == ReferenceKind::none &&
                                       type->array_extents.empty() && !type->qualifiers.is_slice();
                            };
                            const auto is_null_pointer = [](const Type* type) {
                                return type != nullptr && type->kind == TypeKind::null_pointer && type->pointer_depth == 0 &&
                                       type->reference_kind == ReferenceKind::none && type->array_extents.empty() &&
                                       type->qualifiers == TypeQualifiers{};
                            };
                            const bool pointer_equality = equality && left != nullptr && right != nullptr && left->type == right->type &&
                                                          (is_pointer(left_type) || is_null_pointer(left_type));
                            const bool same_pointer_base = is_pointer(left_type) && is_pointer(right_type) &&
                                left_type->kind == right_type->kind && left_type->builtin == right_type->builtin &&
                                left_type->class_type == right_type->class_type && left_type->intrinsic_type == right_type->intrinsic_type &&
                                left_type->pointer_depth == right_type->pointer_depth && left_type->array_extents == right_type->array_extents &&
                                left_type->qualifiers.is_slice() == right_type->qualifiers.is_slice() &&
                                left_type->qualifiers.object_is_const() != right_type->qualifiers.object_is_const();
                            const bool qualified_pointer_equality = equality && same_pointer_base && left != nullptr && right != nullptr &&
                                left_type->qualifiers.object_is_const() && left_type->kind == right_type->kind &&
                                left_type->builtin == right_type->builtin && left_type->class_type == right_type->class_type &&
                                left_type->pointer_depth == right_type->pointer_depth && left_type->array_extents == right_type->array_extents;
                            if (left != nullptr && right != nullptr && left->type != right->type && !pointer_equality && !qualified_pointer_equality) {
                                issue(span, "Binary operand types do not match");
                            }
                            switch (operation.operation) {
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
                                issue(span, "Binary operation is not supported by the verified IR backend");
                                break;
                            }
                            if (result != nullptr && left != nullptr && right != nullptr) {
                                if (comparison) {
                                    const Type* result_type = program.find_type(result->type);
                                    if (result_type == nullptr || result_type->kind != TypeKind::builtin ||
                                        result_type->builtin != core::BuiltinType::bool_type) {
                                        issue(span, "Comparison result type must be bool");
                                    }
                                } else if (result->type != left->type || result->type != right->type) {
                                    issue(span, "Binary result type does not match its operand types");
                                }
                            }
                            if (left != nullptr) {
                                const Type* type = left_type;
                                const bool integer_operand = type != nullptr && type->kind == TypeKind::builtin &&
                                                             core::find_integer_type(type->builtin).has_value();
                                const bool boolean_operand = type != nullptr && type->kind == TypeKind::builtin &&
                                                             type->builtin == core::BuiltinType::bool_type;
                                if (!integer_operand && !(comparison && boolean_operand) && !pointer_equality && !qualified_pointer_equality) {
                                    issue(span, "Binary operation requires an integer operand type");
                                }
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::PointerOffset>) {
                            const Value* result = value(operation.result, span, "A pointer offset");
                            const Value* pointer = value(operation.pointer, span, "A pointer offset");
                            const Value* offset = value(operation.offset, span, "A pointer offset");
                            const Type* result_type = result == nullptr ? nullptr : program.find_type(result->type);
                            const Type* pointer_type = pointer == nullptr ? nullptr : program.find_type(pointer->type);
                            const Type* offset_type = offset == nullptr ? nullptr : program.find_type(offset->type);
                            const Type* pointee = nullptr;
                            if (pointer_type != nullptr && pointer_type->pointer_depth != 0) {
                                Type pointee_identity = *pointer_type;
                                pointee_identity.pointer_depth--;
                                pointee_identity.id = {};
                                for (const Type& candidate : program.types) {
                                    Type candidate_identity = candidate;
                                    candidate_identity.id = {};
                                    if (TypeEqual{}(candidate_identity, pointee_identity)) {
                                        pointee = &candidate;
                                        break;
                                    }
                                }
                            }
                            const Class* pointee_class = pointee != nullptr && pointee->class_type ? program.find_class(*pointee->class_type) : nullptr;
                            const bool supported_pointee = pointee != nullptr &&
                                ((pointee->kind == TypeKind::builtin && pointee->builtin != core::BuiltinType::void_type &&
                                  pointee->builtin != core::BuiltinType::none && pointee->pointer_depth == 0) ||
                                 (pointee->kind == TypeKind::class_type && pointee_class != nullptr && pointee_class->is_complete) ||
                                 pointee->pointer_depth != 0);
                            const bool integer_offset = offset_type != nullptr && offset_type->kind == TypeKind::builtin &&
                                                        core::find_integer_type(offset_type->builtin).has_value() &&
                                                        offset_type->pointer_depth == 0 && offset_type->reference_kind == ReferenceKind::none &&
                                                        offset_type->array_extents.empty() && !offset_type->qualifiers.is_slice();
                            if (result_type == nullptr || pointer_type == nullptr || offset_type == nullptr ||
                                result->type != pointer->type || pointer_type->pointer_depth == 0 ||
                                pointer_type->reference_kind != ReferenceKind::none || !pointer_type->array_extents.empty() ||
                                pointer_type->qualifiers.is_slice() || !integer_offset || !supported_pointee) {
                                issue(span, "Pointer offset requires a pointer to a complete object type and an integer offset");
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::StorageLive> ||
                                             std::is_same_v<Op, BasicBlock::Instruction::StorageDead>) {
                            storage(operation.storage, span, "A storage-lifetime operation");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::DefaultInitialize>) {
                            const Place* object = place(operation.object, span, "A trivial memberwise default initialization");
                            const Type* type = object == nullptr ? nullptr : program.find_type(object->type);
                            const Class* class_type = type != nullptr && type->class_type ? program.find_class(*type->class_type) : nullptr;
                            if (object != nullptr && (!object->projections.empty() || type == nullptr || type->kind != TypeKind::class_type ||
                                                      type->pointer_depth != 0 || type->reference_kind != ReferenceKind::none ||
                                                      !type->array_extents.empty() || class_type == nullptr || !class_type->is_complete ||
                                                      !class_type->bases.empty() || class_type->destruction_plan.requires_destruction ||
                                                      !class_type->trivial_memberwise_default_init ||
                                                      class_type->default_initialization_actions != operation.actions)) {
                                issue(span, "DefaultInitialize requires a semantically proven trivial memberwise class plan");
                            }
                            if (class_type != nullptr) {
                                usize action_index = 0;
                                for (usize field_index = 0; field_index < class_type->fields.size(); ++field_index) {
                                    const ClassField& field = class_type->fields[field_index];
                                    if (field.is_static) continue;
                                    if (action_index >= operation.actions.size()) {
                                        issue(span, "DefaultInitialize omits a non-static class field");
                                        break;
                                    }
                                    const DefaultInitializationAction& action = operation.actions[action_index++];
                                    const Type* field_type = program.find_type(field.type);
                                    if (action.field_path != std::vector<usize>{field_index} || action.type != field.type || field_type == nullptr ||
                                        !field_type->array_extents.empty() || field_type->reference_kind != ReferenceKind::none ||
                                        field_type->qualifiers.is_slice()) {
                                        issue(span, "DefaultInitialize action does not match the next non-static field");
                                        continue;
                                    }
                                    DefaultInitializationZeroKind expected_zero;
                                    if (field_type->pointer_depth != 0) {
                                        expected_zero = DefaultInitializationZeroKind::null_pointer;
                                    } else if (field_type->kind == TypeKind::builtin && field_type->builtin == core::BuiltinType::bool_type) {
                                        expected_zero = DefaultInitializationZeroKind::boolean_false;
                                    } else if (field_type->kind == TypeKind::builtin && core::find_integer_type(field_type->builtin)) {
                                        expected_zero = DefaultInitializationZeroKind::integer_zero;
                                    } else if (field_type->kind == TypeKind::builtin &&
                                               (field_type->builtin == core::BuiltinType::f32 || field_type->builtin == core::BuiltinType::f64)) {
                                        expected_zero = DefaultInitializationZeroKind::floating_positive_zero;
                                    } else {
                                        issue(span, "DefaultInitialize has a field without a supported scalar default value");
                                        continue;
                                    }
                                    if (action.zero_kind != expected_zero) {
                                        issue(span, "DefaultInitialize zero kind does not match the field's semantic type");
                                    }
                                }
                                if (action_index != operation.actions.size()) {
                                    issue(span, "DefaultInitialize contains duplicate or out-of-order field actions");
                                }
                            }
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
                            if (destination != nullptr) {
                                if (is_const_object_place(program, destination->type)) {
                                    issue(span, "A store cannot modify a const object place");
                                }
                                const Storage* root = find_owned(body.storages, destination->storage);
                                if (root != nullptr && root->parameter_index && owner_instance != nullptr && owner_instance->signature &&
                                    *root->parameter_index < owner_instance->signature->parameters.size()) {
                                    const Parameter& parameter = owner_instance->signature->parameters[*root->parameter_index];
                                    if (parameter.is_object_parameter && !parameter.requires_mutable_access) {
                                        issue(span, "A store cannot modify an object passed through a read-only receiver");
                                    }
                                }
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Call>) {
                            const Value* result = operation.result ? value(*operation.result, span, "A call") : nullptr;
                            const Place* result_destination = operation.result_destination
                                                                  ? place(*operation.result_destination, span, "A call result destination")
                                                                  : nullptr;
                            const FunctionInstance* callee = program.find_function_instance(operation.callee);
                            if (callee == nullptr || !callee->signature) {
                                issue(span, "Call references an instance without a resolved signature");
                            }
                            if (operation.receiver) {
                                call_argument(*operation.receiver, span, "A call receiver");
                            }
                            for (const CallArgument& argument : operation.arguments) {
                                call_argument(argument, span, "A call argument");
                            }
                            if (callee != nullptr && callee->signature) {
                                std::vector<const CallArgument*> arguments;
                                if (operation.receiver) {
                                    arguments.push_back(&*operation.receiver);
                                }
                                for (const CallArgument& argument : operation.arguments) {
                                    arguments.push_back(&argument);
                                }
                                if ((!callee->signature->is_variadic && arguments.size() != callee->signature->parameters.size()) ||
                                    (callee->signature->is_variadic && arguments.size() < callee->signature->parameters.size())) {
                                    issue(span, "Call argument count does not match the callee signature");
                                }
                                const usize checked_count = std::min(arguments.size(), callee->signature->parameters.size());
                                for (usize index = 0; index < checked_count; ++index) {
                                    const Parameter& parameter = callee->signature->parameters[index];
                                    Type::ID argument_type;
                                    bool argument_is_place = false;
                                    if (const auto* argument_value = std::get_if<Value::ID>(arguments[index])) {
                                        if (const Value* argument = value(*argument_value, span, "A call argument")) {
                                            argument_type = argument->type;
                                        }
                                    } else {
                                        const PlaceArgument& place_argument = std::get<PlaceArgument>(*arguments[index]);
                                        argument_is_place = true;
                                        if ((place_argument.access == PlaceArgumentAccess::mutable_access) != parameter.requires_mutable_access) {
                                            issue(span, "Call place access does not match the callee parameter access contract");
                                        }
                                        if (const Place* argument = place(place_argument.place, span, "A place call argument")) {
                                            argument_type = argument->type;
                                            if (place_argument.access == PlaceArgumentAccess::mutable_access &&
                                                is_const_object_place(program, argument->type)) {
                                                issue(span, "Mutable call access cannot bind to a const object place");
                                            }
                                        }
                                    }
                                    if ((parameter.is_object_parameter || parameter.requires_mutable_access) != argument_is_place) {
                                        issue(span, "Call argument representation does not match the callee parameter passing mode");
                                    }
                                    if (argument_type && argument_type != parameter.type &&
                                        (!argument_is_place || !same_place_parameter_type(program, argument_type, parameter.type))) {
                                        issue(span, "Call argument type does not match the callee parameter type");
                                    }
                                }
                                const bool has_object_parameter = !callee->signature->parameters.empty() &&
                                                                  callee->signature->parameters.front().is_object_parameter;
                                if (operation.receiver.has_value() != has_object_parameter) {
                                    issue(span, "Call receiver presence does not match the callee object parameter");
                                }
                                if (const auto* ordinary = std::get_if<OrdinaryResultContract>(&callee->signature->contract)) {
                                    const Type* result_type = program.find_type(ordinary->type);
                                    const bool is_void = result_type != nullptr && result_type->kind == TypeKind::builtin &&
                                                         result_type->builtin == core::BuiltinType::void_type &&
                                                         result_type->pointer_depth == 0 &&
                                                         result_type->reference_kind == ReferenceKind::none &&
                                                         result_type->array_extents.empty();
                                    const bool is_tagged = result_type != nullptr && result_type->kind == TypeKind::tagged_result;
                                    if (is_tagged &&
                                        (operation.result || !result_destination || result_destination->type != ordinary->type)) {
                                        issue(span, "Tagged-result call must initialize its matching destination place");
                                    } else if (!is_tagged && operation.result_destination) {
                                        issue(span, "Only a tagged-result call may use a destination place");
                                    } else if (is_void && operation.result) {
                                        issue(span, "Void call has an IR result value");
                                    } else if (!is_tagged && !is_void &&
                                               (!operation.result || (result != nullptr && result->type != ordinary->type))) {
                                        issue(span, "Call result does not match the callee result type");
                                    }
                                } else if (operation.result || operation.result_destination) {
                                    issue(span, "Constructor call cannot produce an ordinary value");
                                }
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::MakeResultAlternative>) {
                            const Value* result = value(operation.result, span, "A tagged-result construction");
                            const Value* payload = operation.payload ? value(*operation.payload, span, "A tagged-result payload") : nullptr;
                            const Type* result_type = result == nullptr ? nullptr : program.find_type(result->type);
                            if (result_type == nullptr || result_type->kind != TypeKind::tagged_result ||
                                operation.alternative_index >= result_type->result_alternatives.size()) {
                                issue(span, "Tagged-result construction has an invalid result type or alternative index");
                            } else {
                                const Type::ID alternative_id = result_type->result_alternatives[operation.alternative_index];
                                const Type* alternative_type = program.find_type(alternative_id);
                                const bool void_alternative = alternative_type != nullptr && alternative_type->kind == TypeKind::builtin &&
                                                              alternative_type->builtin == core::BuiltinType::void_type &&
                                                              alternative_type->pointer_depth == 0;
                                if (alternative_type == nullptr || (!void_alternative && !is_scalar_tagged_result_payload(*alternative_type))) {
                                    issue(span, "This tagged-result IR operation supports only scalar alternatives");
                                } else if (void_alternative ? operation.payload.has_value()
                                                            : (!operation.payload || (payload != nullptr && payload->type != alternative_id))) {
                                    issue(span, "Tagged-result payload does not match the selected alternative");
                                }
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::CommitTaggedResultAlternative>) {
                            const Place* result = place(operation.result, span, "A tagged-result tag commit");
                            const Type* result_type = result == nullptr ? nullptr : program.find_type(result->type);
                            if (result_type == nullptr || result_type->kind != TypeKind::tagged_result ||
                                operation.alternative_index >= result_type->result_alternatives.size()) {
                                issue(span, "Tagged-result tag commit has an invalid owner or alternative");
                            } else if (!result->projections.empty()) {
                                issue(span, "Tagged-result tag commit must target the owner place directly");
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::BorrowTemporaryReference>) {
                            const Value* result = value(operation.result, span, "A temporary-reference borrow");
                            const Place* source = place(operation.source, span, "A temporary-reference borrow");
                            if (result != nullptr && source != nullptr && !temporary_reference_to(result->type, source->type)) {
                                issue(span, "Temporary-reference borrow result must reference its source place type");
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::RelocateTemporaryReference>) {
                            const Value* result = value(operation.result, span, "A temporary-reference relocation");
                            const Type* result_type = result == nullptr ? nullptr : program.find_type(result->type);
                            if (result_type == nullptr || result_type->reference_kind != ReferenceKind::temporary) {
                                issue(span, "Temporary-reference relocation must produce a temporary reference");
                            }
                            if (operation.source_kind == RelocationSourceKind::ordinary_indirect_designation &&
                                !std::holds_alternative<Place::ID>(operation.source)) {
                                issue(span, "Ordinary indirect relocation must use its single resolved designation place");
                            }
                            std::visit(
                                [&](const auto& source) {
                                    using Source = std::decay_t<decltype(source)>;
                                    if constexpr (std::is_same_v<Source, Place::ID>) {
                                        const Place* source_place = place(source, span, "A temporary-reference relocation");
                                        if (result != nullptr && source_place != nullptr &&
                                            !temporary_reference_to(result->type, source_place->type)) {
                                            issue(span, "Temporary-reference relocation result must reference its source place type");
                                        }
                                    } else {
                                        const Value* source_value = value(source, span, "A temporary-reference relocation");
                                        const Type* source_type = source_value == nullptr ? nullptr : program.find_type(source_value->type);
                                        if (result_type != nullptr && source_type != nullptr &&
                                            (source_type->reference_kind != ReferenceKind::temporary ||
                                             !points_to(*result_type, *source_type))) {
                                            issue(span, "Temporary-reference relocation source and result must designate the same object type");
                                        }
                                    }
                                },
                                operation.source);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::ExpireTemporaryReference>) {
                            const Value* reference = value(operation.reference, span, "A temporary-reference expiry");
                            const Place* object = place(operation.object, span, "A temporary-reference expiry");
                            if (reference != nullptr && object != nullptr &&
                                !temporary_reference_to(reference->type, object->type)) {
                                issue(span, "Temporary-reference expiry object does not match the reference target type");
                            }
                            if (operation.source_kind != RelocationSourceKind::ordinary_indirect_designation) {
                                issue(span, "This temporary-reference expiry requires ordinary-indirect relocation");
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::TransferResponsibility>) {
                            const Value* source = value(operation.source_reference, span, "A responsibility transfer");
                            const Value* destination = value(operation.destination_reference, span, "A responsibility transfer");
                            if (source != nullptr && destination != nullptr) {
                                const Type* source_type = program.find_type(source->type);
                                const Type* destination_type = program.find_type(destination->type);
                                if (source_type == nullptr || destination_type == nullptr ||
                                    !same_temporary_reference_target(*source_type, *destination_type)) {
                                    issue(span, "Responsibility transfer references must designate the same object type");
                                }
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::MoveConstruct>) {
                            const Place* destination = place(operation.destination, span, "A move construction");
                            const Value* source = value(operation.source_reference, span, "A move construction");
                            const FunctionInstance* constructor = program.find_function_instance(operation.constructor);
                            function_instance(operation.constructor, span, "A move construction");
                            if (destination != nullptr && source != nullptr && !temporary_reference_to(source->type, destination->type)) {
                                issue(span, "Move-construction source reference must designate the destination object type");
                            }
                            if (destination != nullptr) {
                                const Type* destination_type = program.find_type(destination->type);
                                if (destination_type == nullptr || destination_type->kind != TypeKind::class_type ||
                                    destination_type->pointer_depth != 0 || destination_type->reference_kind != ReferenceKind::none) {
                                    issue(span, "Move construction destination must be a class object place");
                                }
                            }
                            if (constructor != nullptr && constructor->signature &&
                                !std::holds_alternative<ConstructorContract>(constructor->signature->contract)) {
                                issue(span, "Move construction target does not have a constructor contract");
                            } else if (constructor != nullptr && constructor->signature) {
                                const auto* move_contract = std::get_if<ConstructorContract>(&constructor->signature->contract);
                                if (move_contract != nullptr && !move_contract->direct_failures.empty()) {
                                    issue(span, "Move-construction constructor must be non-failing");
                                }
                                const std::vector<Parameter>& parameters = constructor->signature->parameters;
                                if (parameters.empty() || !parameters.front().is_object_parameter) {
                                    issue(span, "Move construction target has no destination object parameter");
                                } else if (destination != nullptr && parameters.front().type != destination->type) {
                                    issue(span, "Move-construction constructor object parameter does not match the destination");
                                }
                                if (parameters.size() != 2 || source == nullptr || parameters.back().type != source->type) {
                                    issue(span, "Move-construction constructor must take exactly the destination and matching source reference");
                                }
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Destroy>) {
                            const Place* object = place(operation.object, span, "An object-lifetime operation");
                            const Type* object_type = object == nullptr ? nullptr : program.find_type(object->type);
                            const bool supported_object = object_type != nullptr &&
                                (object_type->kind == TypeKind::class_type ||
                                 (object_type->kind == TypeKind::builtin && object_type->builtin != core::BuiltinType::void_type)) &&
                                object_type->pointer_depth == 0 && object_type->reference_kind == ReferenceKind::none &&
                                object_type->array_extents.empty();
                            if (!supported_object) {
                                issue(span, "Object-lifetime end requires a complete class or scalar object place");
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Abandon>) {
                            const Place* object = place(operation.object, span, "An object-lifetime operation");
                            const Type* object_type = object == nullptr ? nullptr : program.find_type(object->type);
                            if (object_type == nullptr || object_type->kind != TypeKind::class_type ||
                                object_type->pointer_depth != 0 || object_type->reference_kind != ReferenceKind::none) {
                                issue(span, "Abandon requires a class object place");
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::DestroyTaggedResult>) {
                            const Place* result = place(operation.result, span, "A tagged-result destruction");
                            const Type* result_type = result == nullptr ? nullptr : program.find_type(result->type);
                            if (result_type == nullptr || result_type->kind != TypeKind::tagged_result ||
                                result_type->pointer_depth != 0 || result_type->reference_kind != ReferenceKind::none) {
                                issue(span, "Tagged-result destruction requires a tagged-result owner place");
                            }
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
                        if (const Value* condition = value(control.condition, span, "A conditional branch")) {
                            const Type* condition_type = program.find_type(condition->type);
                            if (condition_type == nullptr || condition_type->kind != TypeKind::builtin ||
                                condition_type->builtin != core::BuiltinType::bool_type) {
                                issue(span, "Conditional branch condition must have bool type");
                            }
                        }
                        verify_edge(control.true_target, control.true_arguments);
                        verify_edge(control.false_target, control.false_arguments);
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ResultSwitch>) {
                        const Place* result = place(control.result, span, "A result dispatch");
                        const Type* result_type = result == nullptr ? nullptr : program.find_type(result->type);
                        if (result_type == nullptr || result_type->kind != TypeKind::tagged_result ||
                            control.cases.size() != result_type->result_alternatives.size()) {
                            issue(span, "ResultSwitch must cover every alternative of its tagged-result owner exactly once");
                        } else {
                            std::vector<bool> seen(result_type->result_alternatives.size(), false);
                            std::unordered_set<BasicBlock::ID, BasicBlock::ID::Hash> targets;
                            for (const BasicBlock::Terminator::ResultSwitch::Case& result_case : control.cases) {
                                const BasicBlock* target = block(result_case.target, span, "A ResultSwitch case");
                                if (result_case.alternative_index >= seen.size()) {
                                    issue(span, "ResultSwitch case has an invalid alternative index");
                                    continue;
                                }
                                if (seen[result_case.alternative_index]) {
                                    issue(span, "ResultSwitch contains a duplicate alternative case");
                                }
                                seen[result_case.alternative_index] = true;
                                if (!targets.insert(result_case.target).second) {
                                    issue(span, "Each ResultSwitch case must have its own target block");
                                }
                                const Type::ID alternative_id = result_type->result_alternatives[result_case.alternative_index];
                                const Type* alternative_type = program.find_type(alternative_id);
                                const bool void_alternative = alternative_type != nullptr && alternative_type->kind == TypeKind::builtin &&
                                                              alternative_type->builtin == core::BuiltinType::void_type &&
                                                              alternative_type->pointer_depth == 0;
                                if (alternative_type == nullptr || (!void_alternative && !is_valid_tagged_result_payload(*alternative_type))) {
                                    issue(span, "ResultSwitch alternative has no supported object or scalar representation");
                                }
                                if (target != nullptr) {
                                    if (void_alternative) {
                                        if (result_case.payload_place || !target->arguments.empty()) {
                                            issue(span, "Void ResultSwitch case cannot bind a payload");
                                        }
                                    } else if (!result_case.payload_place || !target->arguments.empty()) {
                                        issue(span, "ResultSwitch case must expose its payload through an owner projection");
                                    } else if (const Place* payload_place = place(*result_case.payload_place, target->source_span,
                                                                                 "A ResultSwitch payload projection");
                                               payload_place != nullptr && payload_place->type != alternative_id) {
                                        issue(span, "ResultSwitch payload projection type does not match its alternative");
                                    } else if (payload_place != nullptr && result != nullptr &&
                                               (payload_place->storage != result->storage ||
                                                payload_place->projections.size() != result->projections.size() + 1 ||
                                                !std::equal(result->projections.begin(), result->projections.end(),
                                                            payload_place->projections.begin()) ||
                                                !std::holds_alternative<Place::TaggedPayloadProjection>(payload_place->projections.back()) ||
                                                std::get<Place::TaggedPayloadProjection>(payload_place->projections.back()).alternative_index !=
                                                    result_case.alternative_index)) {
                                        issue(span, "ResultSwitch payload projection must designate its owner's selected alternative");
                                    }
                                }
                            }
                            if (std::find(seen.begin(), seen.end(), false) != seen.end()) {
                                issue(span, "ResultSwitch omits one or more tagged-result alternatives");
                            }
                        }
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConstructorInvoke>) {
                        const Place* destination = place(control.destination, span, "A constructor invocation");
                        const FunctionInstance* constructor = program.find_function_instance(control.constructor);
                        function_instance(control.constructor, span, "A constructor invocation");
                        for (const CallArgument& argument : control.arguments) {
                            call_argument(argument, span, "A constructor argument");
                        }
                        block(control.completed_target, span, "A constructor success edge");
                        if (control.failure_target) block(*control.failure_target, span, "A constructor failure edge");
                        if (control.failure_payload) value(*control.failure_payload, span, "A constructor failure edge");
                        if (control.failure_target.has_value() != control.failure_payload.has_value()) {
                            issue(span, "Constructor failure edge and payload must be present together");
                        }
                        if (destination != nullptr) {
                            const Type* destination_type = program.find_type(destination->type);
                            if (destination_type == nullptr || destination_type->kind != TypeKind::class_type ||
                                destination_type->pointer_depth != 0 || destination_type->reference_kind != ReferenceKind::none) {
                                issue(span, "Constructor invocation destination must be a class object place");
                            }
                        }
                        if (constructor != nullptr && constructor->signature) {
                            const auto* contract = std::get_if<ConstructorContract>(&constructor->signature->contract);
                            if (contract == nullptr) {
                                issue(span, "Constructor invocation target does not have a constructor contract");
                            } else if (control.failure_payload) {
                                const Value* failure_payload = value(*control.failure_payload, span, "A constructor failure edge");
                                const Type* payload_type = failure_payload == nullptr ? nullptr : failure_payload_type(failure_payload->type);
                                if (payload_type == nullptr || payload_type->kind == TypeKind::builtin &&
                                        payload_type->builtin == core::BuiltinType::void_type) {
                                    issue(span, "Constructor failure edge must carry an object payload");
                                } else if (std::find(contract->direct_failures.begin(), contract->direct_failures.end(), payload_type->id) ==
                                           contract->direct_failures.end()) {
                                    issue(span, "Constructor failure edge payload is not one of the target's direct failures");
                                }
                            } else if (!contract->effective_failures_complete || !contract->effective_failures.empty()) {
                                issue(span, "A constructor without a failure edge must have a proven empty effective failure set");
                            }
                            const std::vector<Parameter>& parameters = constructor->signature->parameters;
                            const bool has_object_parameter = !parameters.empty() && parameters.front().is_object_parameter;
                            if (!has_object_parameter) {
                                issue(span, "Constructor invocation target has no object parameter");
                            } else if (destination != nullptr && parameters.front().type != destination->type) {
                                issue(span, "Constructor destination type does not match its object parameter");
                            }
                            const usize first_argument = has_object_parameter ? 1 : 0;
                            if (control.arguments.size() + first_argument != parameters.size()) {
                                issue(span, "Constructor argument count does not match its instance signature");
                            }
                            const usize checked_count = std::min(control.arguments.size(), parameters.size() - first_argument);
                            for (usize index = 0; index < checked_count; ++index) {
                                const Parameter& parameter = parameters[first_argument + index];
                                Type::ID argument_type;
                                bool argument_is_place = false;
                                if (const auto* argument_value = std::get_if<Value::ID>(&control.arguments[index])) {
                                    if (const Value* argument = value(*argument_value, span, "A constructor argument")) {
                                        argument_type = argument->type;
                                    }
                                } else {
                                    const PlaceArgument& place_argument = std::get<PlaceArgument>(control.arguments[index]);
                                    argument_is_place = true;
                                    if ((place_argument.access == PlaceArgumentAccess::mutable_access) != parameter.requires_mutable_access) {
                                        issue(span, "Constructor place access does not match its parameter access contract");
                                    }
                                    if (const Place* argument = place(place_argument.place, span, "A constructor place argument")) {
                                        argument_type = argument->type;
                                        if (place_argument.access == PlaceArgumentAccess::mutable_access &&
                                            is_const_object_place(program, argument->type)) {
                                            issue(span, "Mutable constructor access cannot bind to a const object place");
                                        }
                                    }
                                }
                                if ((parameter.is_object_parameter || parameter.requires_mutable_access) != argument_is_place) {
                                    issue(span, "Constructor argument representation does not match its parameter passing mode");
                                }
                                if (argument_type && argument_type != parameter.type &&
                                    (!argument_is_place || !same_place_parameter_type(program, argument_type, parameter.type))) {
                                    issue(span, "Constructor argument type does not match its instance signature");
                                }
                            }
                        }
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::Return>) {
                        if (control.value) {
                            const Value* returned = value(*control.value, span, "A return terminator");
                            if (owner_instance != nullptr && owner_instance->signature && returned != nullptr) {
                                const auto* ordinary = std::get_if<OrdinaryResultContract>(&owner_instance->signature->contract);
                                if (ordinary == nullptr || returned->type != ordinary->type) {
                                    issue(span, "Return value type does not match the function-instance result type");
                                }
                            }
                        } else if (owner_instance != nullptr && owner_instance->signature) {
                            const auto* ordinary = std::get_if<OrdinaryResultContract>(&owner_instance->signature->contract);
                            const Type* result_type = ordinary == nullptr ? nullptr : program.find_type(ordinary->type);
                            const bool tagged_result_return = result_type != nullptr && result_type->kind == TypeKind::tagged_result &&
                                                             body.result_storage.has_value();
                            if (ordinary != nullptr && !tagged_result_return &&
                                (result_type == nullptr || result_type->kind != TypeKind::builtin ||
                                 result_type->builtin != core::BuiltinType::void_type || result_type->pointer_depth != 0 ||
                                 result_type->reference_kind != ReferenceKind::none || !result_type->array_extents.empty())) {
                                issue(span, "A value-returning function instance has a void return terminator");
                            }
                        }
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::Raise>) {
                        const Value* payload = value(control.payload, span, "A raise terminator");
                        if (owner_instance != nullptr && owner_instance->signature && payload != nullptr) {
                            const auto* constructor = std::get_if<ConstructorContract>(&owner_instance->signature->contract);
                            if (constructor == nullptr) {
                                issue(span, "Raise terminator is only valid in a constructor instance");
                            } else {
                                const Type* actual_payload_type = failure_payload_type(payload->type);
                                if (actual_payload_type == nullptr ||
                                    std::find(constructor->direct_failures.begin(), constructor->direct_failures.end(), actual_payload_type->id) ==
                                        constructor->direct_failures.end()) {
                                    issue(span, "Raise payload type is not declared as a direct constructor failure");
                                }
                            }
                        }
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
        if (const BasicBlock* entry = find_owned(body.blocks, body.entry)) {
            for (const FunctionBody::ParameterBinding& binding : body.parameter_bindings) {
                if (const auto* incoming = std::get_if<Value::ID>(&binding)) {
                    define(*incoming, entry->id.index(), 0, entry->source_span);
                }
            }
        }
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
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ResultSwitch>) {
                        for (const BasicBlock::Terminator::ResultSwitch::Case& result_case : control.cases) {
                            add_predecessor(result_case.target);
                        }
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConstructorInvoke>) {
                        add_predecessor(control.completed_target);
                        if (control.failure_target) {
                            add_predecessor(*control.failure_target);
                        }
                        if (control.failure_target && control.failure_payload) {
                            if (const BasicBlock* failure = find_owned(body.blocks, *control.failure_target)) {
                                define(*control.failure_payload, failure->id.index(), 0, current.terminator.source_span);
                            }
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
                        } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ResultSwitch>) {
                            for (const BasicBlock::Terminator::ResultSwitch::Case& result_case : control.cases) {
                                add_target(result_case.target);
                            }
                        } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConstructorInvoke>) {
                            add_target(control.completed_target);
                            if (control.failure_target) add_target(*control.failure_target);
                        }
                    },
                    *current.terminator.control);
            }
        }

        const usize entry_index = body.entry ? body.entry.index() : body.blocks.size();
        // Storage has a path-sensitive live/dead state independent of the
        // lifetime of any object stored in it. The two-bit state represents
        // the union of states reaching a block (dead = 1, live = 2).
        std::vector<std::vector<unsigned char>> storage_in(body.blocks.size(),
                                                            std::vector<unsigned char>(body.storages.size(), 0));
        std::vector<std::vector<unsigned char>> storage_out(body.blocks.size(),
                                                             std::vector<unsigned char>(body.storages.size(), 0));
        std::vector<bool> storage_state_known(body.blocks.size(), false);
        std::vector<bool> storage_output_known(body.blocks.size(), false);
        std::vector<usize> storage_worklist;
        if (entry_index < body.blocks.size() && reachable[entry_index]) {
            storage_state_known[entry_index] = true;
            std::fill(storage_in[entry_index].begin(), storage_in[entry_index].end(), 1);
            for (const Storage& storage : body.storages) {
                if (storage.is_result_storage) {
                    storage_in[entry_index][storage.id.index()] = 2;
                }
            }
            storage_worklist.push_back(entry_index);
        }
        for (usize cursor = 0; cursor < storage_worklist.size(); ++cursor) {
            const usize block_index = storage_worklist[cursor];
            std::vector<unsigned char> next = storage_in[block_index];
            const BasicBlock& current = body.blocks[block_index];
            for (const BasicBlock::Instruction& instruction : current.instructions) {
                if (const auto* live = std::get_if<BasicBlock::Instruction::StorageLive>(&instruction.operation)) {
                    if (const Storage* record = find_owned(body.storages, live->storage)) {
                        next[record->id.index()] = 2;
                    }
                } else if (const auto* dead = std::get_if<BasicBlock::Instruction::StorageDead>(&instruction.operation)) {
                    if (const Storage* record = find_owned(body.storages, dead->storage)) {
                        next[record->id.index()] = 1;
                    }
                }
            }
            const bool output_changed = !storage_output_known[block_index] || next != storage_out[block_index];
            storage_output_known[block_index] = true;
            storage_out[block_index] = std::move(next);
            if (!output_changed || !current.terminator.control) {
                continue;
            }
            const auto propagate = [&](BasicBlock::ID target_id) {
                const BasicBlock* target = find_owned(body.blocks, target_id);
                if (target == nullptr || !reachable[target->id.index()]) {
                    return;
                }
                const usize target_index = target->id.index();
                bool changed = false;
                if (!storage_state_known[target_index]) {
                    storage_in[target_index] = storage_out[block_index];
                    storage_state_known[target_index] = true;
                    changed = true;
                } else {
                    for (usize index = 0; index < body.storages.size(); ++index) {
                        const unsigned char merged = static_cast<unsigned char>(storage_in[target_index][index] |
                                                                                storage_out[block_index][index]);
                        if (merged != storage_in[target_index][index]) {
                            storage_in[target_index][index] = merged;
                            changed = true;
                        }
                    }
                }
                if (changed) {
                    storage_worklist.push_back(target_index);
                }
            };
            std::visit(
                [&](const auto& control) {
                    using Control = std::decay_t<decltype(control)>;
                    if constexpr (std::is_same_v<Control, BasicBlock::Terminator::Branch>) {
                        propagate(control.target);
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConditionalBranch>) {
                        propagate(control.true_target);
                        propagate(control.false_target);
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ResultSwitch>) {
                        for (const BasicBlock::Terminator::ResultSwitch::Case& result_case : control.cases) {
                            propagate(result_case.target);
                        }
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConstructorInvoke>) {
                        propagate(control.completed_target);
                        if (control.failure_target) propagate(*control.failure_target);
                    }
                },
                *current.terminator.control);
        }

        for (usize block_index = 0; block_index < body.blocks.size(); ++block_index) {
            if (!reachable[block_index] || !storage_state_known[block_index]) {
                continue;
            }
            const BasicBlock& current = body.blocks[block_index];
            std::vector<unsigned char> state = storage_in[block_index];
            for (usize storage_index = 0; storage_index < state.size(); ++storage_index) {
                if (state[storage_index] == 3) {
                    issue(current.source_span, "Control-flow join has inconsistent storage live/dead state");
                }
            }
            const auto require_live_place = [&](Place::ID place_id, core::SourceSpan span, std::string_view owner) {
                const Place* projected = find_owned(body.places, place_id);
                if (projected == nullptr) {
                    return;
                }
                const Storage* root = find_owned(body.storages, projected->storage);
                if (root != nullptr && state[root->id.index()] != 2) {
                    issue(span, std::string(owner) + " uses storage that is not live on every incoming path");
                }
            };
            for (const BasicBlock::Instruction& instruction : current.instructions) {
                const core::SourceSpan span = instruction.source_span;
                std::visit(
                    [&](const auto& operation) {
                        using Op = std::decay_t<decltype(operation)>;
                        if constexpr (std::is_same_v<Op, BasicBlock::Instruction::StorageLive>) {
                            if (const Storage* record = find_owned(body.storages, operation.storage)) {
                                if (state[record->id.index()] != 1) {
                                    issue(span, "StorageLive requires storage to be dead on every incoming path");
                                }
                                state[record->id.index()] = 2;
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::StorageDead>) {
                            if (const Storage* record = find_owned(body.storages, operation.storage)) {
                                if (state[record->id.index()] != 2) {
                                    issue(span, "StorageDead requires storage to be live on every incoming path");
                                }
                                state[record->id.index()] = 1;
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::AddressOf>) {
                            require_live_place(operation.source, span, "Address-of operation");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::DefaultInitialize>) {
                            require_live_place(operation.object, span, "Memberwise default initialization");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Load>) {
                            require_live_place(operation.source, span, "Load");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Store>) {
                            require_live_place(operation.destination, span, "Store");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Call>) {
                            const auto check_argument = [&](const CallArgument& argument) {
                                if (const auto* place_argument = std::get_if<PlaceArgument>(&argument)) {
                                    require_live_place(place_argument->place, span, "Call argument");
                                }
                            };
                            if (operation.receiver) {
                                check_argument(*operation.receiver);
                            }
                            for (const CallArgument& argument : operation.arguments) {
                                check_argument(argument);
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::BorrowTemporaryReference>) {
                            require_live_place(operation.source, span, "Temporary-reference borrow");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::RelocateTemporaryReference>) {
                            if (const auto* source = std::get_if<Place::ID>(&operation.source)) {
                                require_live_place(*source, span, "Temporary-reference relocation");
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::MoveConstruct>) {
                            require_live_place(operation.destination, span, "Move construction");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Destroy> ||
                                             std::is_same_v<Op, BasicBlock::Instruction::Abandon>) {
                            require_live_place(operation.object, span, "Object-lifetime operation");
                        }
                    },
                    instruction.operation);
            }
            if (current.terminator.control) {
                std::visit(
                    [&](const auto& control) {
                        using Control = std::decay_t<decltype(control)>;
                        const core::SourceSpan span = current.terminator.source_span;
                        if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConstructorInvoke>) {
                            require_live_place(control.destination, span, "Constructor invocation");
                            for (const CallArgument& argument : control.arguments) {
                                if (const auto* place_argument = std::get_if<PlaceArgument>(&argument)) {
                                    require_live_place(place_argument->place, span, "Constructor argument");
                                }
                            }
                        } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::Return> ||
                                             std::is_same_v<Control, BasicBlock::Terminator::Raise>) {
                            for (usize storage_index = 0; storage_index < state.size(); ++storage_index) {
                                const Storage& storage = body.storages[storage_index];
                                if (!storage.is_result_storage && state[storage_index] != 1) {
                                    issue(span, "Function exit leaves local storage live");
                                    break;
                                }
                            }
                        }
                    },
                    *current.terminator.control);
            }
        }

        // Partial occupancy analysis for exact local class-object places. This
        // complements storage liveness: allocated storage may still contain no
        // initialized object. Aliases, projections, and destruction responsibility
        // remain covered by the separate lifetime-verification gate below.
        std::vector<std::optional<usize>> class_object_place(body.places.size());
        std::vector<bool> class_object_requires_destruction(body.places.size(), false);
        const auto has_tagged_payload_projection = [](const Place& place) {
            return std::any_of(place.projections.begin(), place.projections.end(), [](const Place::Projection& projection) {
                return std::holds_alternative<Place::TaggedPayloadProjection>(projection);
            });
        };
        for (usize place_index = 0; place_index < body.places.size(); ++place_index) {
            const Place& current = body.places[place_index];
            const Type* type = program.find_type(current.type);
            if (type == nullptr || type->kind != TypeKind::class_type || type->pointer_depth != 0 ||
                type->reference_kind != ReferenceKind::none ||
                (!current.projections.empty() && !has_tagged_payload_projection(current))) {
                continue;
            }
            class_object_place[place_index] = place_index;
            const Class* class_type = type->class_type ? program.find_class(*type->class_type) : nullptr;
            const Storage* root = find_owned(body.storages, current.storage);
            const bool borrowed_object_parameter = root != nullptr && root->parameter_index && owner_instance != nullptr &&
                owner_instance->signature && *root->parameter_index < owner_instance->signature->parameters.size() &&
                owner_instance->signature->parameters[*root->parameter_index].is_object_parameter;
            class_object_requires_destruction[place_index] = !borrowed_object_parameter && class_type != nullptr &&
                                                            class_type->destruction_plan.requires_destruction;
        }
        struct TaggedOwnerLayout {
            usize offset = 0;
            usize alternative_count = 0;
        };
        std::vector<std::optional<TaggedOwnerLayout>> tagged_owner_layout(body.places.size());
        usize tagged_owner_state_count = 0;
        for (usize place_index = 0; place_index < body.places.size(); ++place_index) {
            const Place& current = body.places[place_index];
            const Type* type = program.find_type(current.type);
            if (type == nullptr || type->kind != TypeKind::tagged_result || type->pointer_depth != 0 ||
                type->reference_kind != ReferenceKind::none || !type->array_extents.empty()) {
                continue;
            }
            tagged_owner_layout[place_index] = TaggedOwnerLayout{tagged_owner_state_count, type->result_alternatives.size()};
            tagged_owner_state_count += type->result_alternatives.size() + 3;
        }
        const usize lifetime_state_count = body.places.size() + tagged_owner_state_count;
        const auto owner_status_index = [&](Place::ID owner, usize status) -> std::optional<usize> {
            if (!owner || owner.index() >= tagged_owner_layout.size() || !tagged_owner_layout[owner.index()]) {
                return std::nullopt;
            }
            const TaggedOwnerLayout& layout = *tagged_owner_layout[owner.index()];
            if (status >= layout.alternative_count + 3) {
                return std::nullopt;
            }
            return body.places.size() + layout.offset + status;
        };
        const auto same_designation = [&](Place::ID left, Place::ID right) {
            if (!left || !right || left.index() >= body.places.size() || right.index() >= body.places.size()) {
                return false;
            }
            const Place& lhs = body.places[left.index()];
            const Place& rhs = body.places[right.index()];
            return lhs.storage == rhs.storage && lhs.projections == rhs.projections;
        };
        const auto set_owner_status = [&](std::vector<unsigned char>& state, Place::ID owner, usize status) {
            if (!owner || owner.index() >= tagged_owner_layout.size() || !tagged_owner_layout[owner.index()]) {
                return;
            }
            const TaggedOwnerLayout& layout = *tagged_owner_layout[owner.index()];
            for (usize candidate = 0; candidate < tagged_owner_layout.size(); ++candidate) {
                if (!tagged_owner_layout[candidate] || !same_designation(owner, Place::ID{static_cast<u32>(candidate + 1)})) {
                    continue;
                }
                const TaggedOwnerLayout& alias = *tagged_owner_layout[candidate];
                for (usize index = 0; index < alias.alternative_count + 3; ++index) {
                    state[body.places.size() + alias.offset + index] = index == status ? 1 : 0;
                }
            }
            static_cast<void>(layout);
        };
        const auto set_owner_active_unknown = [&](std::vector<unsigned char>& state, Place::ID owner) {
            if (!owner || owner.index() >= tagged_owner_layout.size() || !tagged_owner_layout[owner.index()]) {
                return;
            }
            for (usize candidate = 0; candidate < tagged_owner_layout.size(); ++candidate) {
                if (!tagged_owner_layout[candidate] || !same_designation(owner, Place::ID{static_cast<u32>(candidate + 1)})) {
                    continue;
                }
                const TaggedOwnerLayout& layout = *tagged_owner_layout[candidate];
                const usize base = body.places.size() + layout.offset;
                std::fill(state.begin() + static_cast<std::ptrdiff_t>(base),
                          state.begin() + static_cast<std::ptrdiff_t>(base + layout.alternative_count + 3), 0);
                for (usize alternative = 0; alternative < layout.alternative_count; ++alternative) {
                    state[base + 3 + alternative] = 1;
                }
            }
        };
        const auto set_owner_active_alternative = [&](std::vector<unsigned char>& state, Place::ID owner, usize alternative) {
            if (!owner || owner.index() >= tagged_owner_layout.size() || !tagged_owner_layout[owner.index()] ||
                alternative >= tagged_owner_layout[owner.index()]->alternative_count) {
                return;
            }
            set_owner_status(state, owner, 3 + alternative);
        };
        const auto owner_has_status = [&](const std::vector<unsigned char>& state, Place::ID owner, usize status) {
            const auto index = owner_status_index(owner, status);
            return index && state[*index] != 0;
        };
        const auto owner_has_active_alternative = [&](const std::vector<unsigned char>& state, Place::ID owner) {
            if (!owner || owner.index() >= tagged_owner_layout.size() || !tagged_owner_layout[owner.index()]) {
                return false;
            }
            const TaggedOwnerLayout& layout = *tagged_owner_layout[owner.index()];
            for (usize alternative = 0; alternative < layout.alternative_count; ++alternative) {
                if (owner_has_status(state, owner, 3 + alternative)) {
                    return true;
                }
            }
            return false;
        };
        const auto owner_has_nonactive_status = [&](const std::vector<unsigned char>& state, Place::ID owner) {
            return owner_has_status(state, owner, 0) || owner_has_status(state, owner, 1) || owner_has_status(state, owner, 2);
        };
        const auto class_object_is_within_payload = [&](usize candidate_index, Place::ID owner, usize alternative) {
            if (!owner || owner.index() >= body.places.size() || candidate_index >= body.places.size()) {
                return false;
            }
            const Place& owner_place = body.places[owner.index()];
            const Place& candidate = body.places[candidate_index];
            if (candidate.storage != owner_place.storage ||
                candidate.projections.size() <= owner_place.projections.size()) {
                return false;
            }
            if (!std::equal(owner_place.projections.begin(), owner_place.projections.end(), candidate.projections.begin())) {
                return false;
            }
            const usize payload_projection_index = owner_place.projections.size();
            const auto* payload = std::get_if<Place::TaggedPayloadProjection>(&candidate.projections[payload_projection_index]);
            if (payload == nullptr || payload->alternative_index != alternative) {
                return false;
            }
            return std::none_of(candidate.projections.begin() + static_cast<std::ptrdiff_t>(payload_projection_index + 1),
                                candidate.projections.end(), [](const Place::Projection& projection) {
                                    return std::holds_alternative<Place::TaggedPayloadProjection>(projection);
                                });
        };
        const auto set_class_objects_in_payload = [&](std::vector<unsigned char>& state, Place::ID owner, usize alternative,
                                                      unsigned char occupancy) {
            for (usize place_index = 0; place_index < class_object_place.size(); ++place_index) {
                if (class_object_place[place_index] && class_object_is_within_payload(place_index, owner, alternative)) {
                    state[place_index] = occupancy;
                }
            }
        };
        const auto set_tagged_payload_owners_uninitialized = [&](std::vector<unsigned char>& state, Storage::ID storage) {
            for (usize place_index = 0; place_index < tagged_owner_layout.size(); ++place_index) {
                if (!tagged_owner_layout[place_index] || body.places[place_index].storage != storage) {
                    continue;
                }
                set_owner_status(state, Place::ID{static_cast<u32>(place_index + 1)}, 0);
            }
        };
        std::vector<std::vector<unsigned char>> occupancy_in(body.blocks.size(),
                                                              std::vector<unsigned char>(lifetime_state_count, 0));
        std::vector<std::vector<unsigned char>> occupancy_out(body.blocks.size(),
                                                               std::vector<unsigned char>(lifetime_state_count, 0));
        std::vector<bool> occupancy_input_known(body.blocks.size(), false);
        std::vector<bool> occupancy_output_known(body.blocks.size(), false);
        std::vector<usize> occupancy_worklist;
        if (entry_index < body.blocks.size() && reachable[entry_index]) {
            occupancy_input_known[entry_index] = true;
            for (usize place_index = 0; place_index < body.places.size(); ++place_index) {
                if (class_object_place[place_index]) {
                    occupancy_in[entry_index][place_index] = 1; // uninitialized
                }
                if (tagged_owner_layout[place_index]) {
                    const auto uninitialized = owner_status_index(Place::ID{static_cast<u32>(place_index + 1)}, 0);
                    if (uninitialized) occupancy_in[entry_index][*uninitialized] = 1;
                }
            }
            if (owner_instance != nullptr && owner_instance->signature) {
                for (usize parameter_index = 0; parameter_index < body.parameter_bindings.size(); ++parameter_index) {
                    const auto* parameter_place = std::get_if<Place::ID>(&body.parameter_bindings[parameter_index]);
                    if (parameter_place != nullptr && parameter_index < owner_instance->signature->parameters.size() &&
                        owner_instance->signature->parameters[parameter_index].is_object_parameter && *parameter_place &&
                        parameter_place->index() < class_object_place.size() && class_object_place[parameter_place->index()]) {
                        occupancy_in[entry_index][parameter_place->index()] = 2; // borrowed receiver is already alive
                    }
                }
            }
            occupancy_worklist.push_back(entry_index);
        }
        const auto update_object_storage = [&](std::vector<unsigned char>& state, Storage::ID storage_id, unsigned char occupancy) {
            const Storage* storage_record = find_owned(body.storages, storage_id);
            if (storage_record != nullptr && storage_record->parameter_index) {
                return; // the storage lifetime is a borrowed binding, not object construction
            }
            for (usize place_index = 0; place_index < body.places.size(); ++place_index) {
                if (class_object_place[place_index] && body.places[place_index].storage == storage_id) {
                    state[place_index] = occupancy;
                }
            }
        };
        const auto update_class_object_state = [&](std::vector<unsigned char>& state, Place::ID object, unsigned char occupancy) {
            if (!object || object.index() >= body.places.size() || !class_object_place[object.index()]) {
                return;
            }
            for (usize place_index = 0; place_index < class_object_place.size(); ++place_index) {
                if (class_object_place[place_index] && same_designation(object, Place::ID{static_cast<u32>(place_index + 1)})) {
                    state[place_index] = occupancy;
                }
            }
        };
        for (usize cursor = 0; cursor < occupancy_worklist.size(); ++cursor) {
            const usize block_index = occupancy_worklist[cursor];
            std::vector<unsigned char> next = occupancy_in[block_index];
            const BasicBlock& current = body.blocks[block_index];
            for (const BasicBlock::Instruction& instruction : current.instructions) {
                if (const auto* live = std::get_if<BasicBlock::Instruction::StorageLive>(&instruction.operation)) {
                    update_object_storage(next, live->storage, 1);
                    set_tagged_payload_owners_uninitialized(next, live->storage);
                } else if (const auto* dead = std::get_if<BasicBlock::Instruction::StorageDead>(&instruction.operation)) {
                    update_object_storage(next, dead->storage, 1);
                    for (usize place_index = 0; place_index < tagged_owner_layout.size(); ++place_index) {
                        if (tagged_owner_layout[place_index] && body.places[place_index].storage == dead->storage) {
                            set_owner_status(next, Place::ID{static_cast<u32>(place_index + 1)}, 2);
                        }
                    }
                } else if (const auto* initialize = std::get_if<BasicBlock::Instruction::DefaultInitialize>(&instruction.operation)) {
                    update_class_object_state(next, initialize->object, 2);
                } else if (const auto* destroy = std::get_if<BasicBlock::Instruction::Destroy>(&instruction.operation)) {
                    update_class_object_state(next, destroy->object, 1);
                } else if (const auto* abandon = std::get_if<BasicBlock::Instruction::Abandon>(&instruction.operation)) {
                    update_class_object_state(next, abandon->object, 1);
                } else if (const auto* move = std::get_if<BasicBlock::Instruction::MoveConstruct>(&instruction.operation)) {
                    update_class_object_state(next, move->destination, 2);
                } else if (const auto* call = std::get_if<BasicBlock::Instruction::Call>(&instruction.operation)) {
                    if (call->result_destination) {
                        set_owner_active_unknown(next, *call->result_destination);
                    }
                } else if (const auto* make_result =
                               std::get_if<BasicBlock::Instruction::MakeResultAlternative>(&instruction.operation)) {
                    if (body.result_storage && make_result->result && make_result->result.index() < body.values.size() &&
                        body.values[make_result->result.index()].type == body.places[body.result_storage->index()].type) {
                        set_owner_active_alternative(next, *body.result_storage, make_result->alternative_index);
                    }
                } else if (const auto* commit = std::get_if<BasicBlock::Instruction::CommitTaggedResultAlternative>(&instruction.operation)) {
                    set_owner_active_alternative(next, commit->result, commit->alternative_index);
                } else if (const auto* destroy_result =
                               std::get_if<BasicBlock::Instruction::DestroyTaggedResult>(&instruction.operation)) {
                    if (destroy_result->result && destroy_result->result.index() < tagged_owner_layout.size() &&
                        tagged_owner_layout[destroy_result->result.index()]) {
                        for (usize alternative = 0;
                             alternative < tagged_owner_layout[destroy_result->result.index()]->alternative_count; ++alternative) {
                            set_class_objects_in_payload(next, destroy_result->result, alternative, 1);
                        }
                        set_owner_status(next, destroy_result->result, 1);
                    }
                }
            }
            const auto propagate = [&](BasicBlock::ID target_id, const std::vector<unsigned char>& edge_state) {
                const BasicBlock* target = find_owned(body.blocks, target_id);
                if (target == nullptr || !reachable[target->id.index()]) {
                    return;
                }
                const usize target_index = target->id.index();
                bool changed = false;
                if (!occupancy_input_known[target_index]) {
                    occupancy_in[target_index] = edge_state;
                    occupancy_input_known[target_index] = true;
                    changed = true;
                } else {
                    for (usize place_index = 0; place_index < lifetime_state_count; ++place_index) {
                        const unsigned char merged = static_cast<unsigned char>(occupancy_in[target_index][place_index] |
                                                                                edge_state[place_index]);
                        if (merged != occupancy_in[target_index][place_index]) {
                            occupancy_in[target_index][place_index] = merged;
                            changed = true;
                        }
                    }
                }
                if (changed) {
                    occupancy_worklist.push_back(target_index);
                }
            };
            if (!current.terminator.control) {
                continue;
            }
            const bool output_changed = !occupancy_output_known[block_index] || next != occupancy_out[block_index];
            occupancy_output_known[block_index] = true;
            occupancy_out[block_index] = next;
            if (!output_changed) {
                continue;
            }
            std::visit(
                [&](const auto& control) {
                    using Control = std::decay_t<decltype(control)>;
                    if constexpr (std::is_same_v<Control, BasicBlock::Terminator::Branch>) {
                        propagate(control.target, next);
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConditionalBranch>) {
                        propagate(control.true_target, next);
                        propagate(control.false_target, next);
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ResultSwitch>) {
                        for (const auto& result_case : control.cases) {
                            std::vector<unsigned char> case_state = next;
                            if (!control.result || control.result.index() >= tagged_owner_layout.size() ||
                                !tagged_owner_layout[control.result.index()]) {
                                propagate(result_case.target, case_state);
                                continue;
                            }
                            const TaggedOwnerLayout& layout = *tagged_owner_layout[control.result.index()];
                            const usize base = body.places.size() + layout.offset;
                            bool active_case_possible = result_case.alternative_index < layout.alternative_count &&
                                                        next[base + 3 + result_case.alternative_index] != 0;
                            bool invalid_state_possible = next[base] != 0 || next[base + 1] != 0 || next[base + 2] != 0;
                            if (!active_case_possible && !invalid_state_possible) {
                                continue;
                            }
                            for (usize alternative = 0; alternative < layout.alternative_count; ++alternative) {
                                case_state[base + 3 + alternative] = alternative == result_case.alternative_index && active_case_possible
                                                                         ? 1
                                                                         : 0;
                            }
                            if (active_case_possible && result_case.payload_place) {
                                set_class_objects_in_payload(case_state, control.result, result_case.alternative_index, 2);
                                if (result_case.payload_place->index() < tagged_owner_layout.size() &&
                                    tagged_owner_layout[result_case.payload_place->index()]) {
                                    set_owner_active_unknown(case_state, *result_case.payload_place);
                                }
                            }
                            propagate(result_case.target, case_state);
                        }
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConstructorInvoke>) {
                        std::vector<unsigned char> completed = next;
                        update_class_object_state(completed, control.destination, 2);
                        propagate(control.completed_target, completed);
                        if (control.failure_target) propagate(*control.failure_target, next);
                    }
                },
                *current.terminator.control);
        }
        for (usize block_index = 0; block_index < body.blocks.size(); ++block_index) {
            if (!reachable[block_index] || !occupancy_input_known[block_index]) {
                continue;
            }
            const BasicBlock& current = body.blocks[block_index];
            std::vector<unsigned char> state = occupancy_in[block_index];
            const auto require_object_state = [&](Place::ID object, unsigned char expected, core::SourceSpan span, std::string_view action) {
                if (!object || object.index() >= class_object_place.size() || !class_object_place[object.index()]) {
                    return;
                }
                if (state[object.index()] != expected) {
                    issue(span, std::string(action) + (expected == 1 ? " requires an uninitialized class object" :
                                                                                " requires a definitely initialized class object"));
                }
            };
            const auto require_no_live_destructor = [&](Storage::ID storage_id, core::SourceSpan span) {
                for (usize place_index = 0; place_index < body.places.size(); ++place_index) {
                    if (class_object_place[place_index] && body.places[place_index].storage == storage_id &&
                        class_object_requires_destruction[place_index] && state[place_index] != 1) {
                        issue(span, "Storage lifetime ends while a destructible class object may still be live");
                    }
                }
            };
            const auto require_active_result_owner = [&](Place::ID owner, core::SourceSpan span, std::string_view action) {
                if (!owner || owner.index() >= tagged_owner_layout.size() || !tagged_owner_layout[owner.index()]) {
                    return;
                }
                if (!owner_has_active_alternative(state, owner) || owner_has_nonactive_status(state, owner)) {
                    issue(span, std::string(action) + " requires a definitely active tagged-result owner");
                }
            };
            const auto set_result_owner_dead = [&](Storage::ID storage_id) {
                for (usize place_index = 0; place_index < tagged_owner_layout.size(); ++place_index) {
                    if (tagged_owner_layout[place_index] && body.places[place_index].storage == storage_id) {
                        set_owner_status(state, Place::ID{static_cast<u32>(place_index + 1)}, 2);
                    }
                }
            };
            for (const BasicBlock::Instruction& instruction : current.instructions) {
                const core::SourceSpan span = instruction.source_span;
                std::visit(
                    [&](const auto& operation) {
                        using Op = std::decay_t<decltype(operation)>;
                        if constexpr (std::is_same_v<Op, BasicBlock::Instruction::StorageLive>) {
                            update_object_storage(state, operation.storage, 1);
                            set_tagged_payload_owners_uninitialized(state, operation.storage);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::StorageDead>) {
                            require_no_live_destructor(operation.storage, span);
                            for (usize place_index = 0; place_index < tagged_owner_layout.size(); ++place_index) {
                                if (tagged_owner_layout[place_index] && body.places[place_index].storage == operation.storage) {
                                    const Place::ID owner{static_cast<u32>(place_index + 1)};
                                    if (owner_has_active_alternative(state, owner)) {
                                        issue(span, "Storage lifetime ends while a tagged-result owner may still be active");
                                    }
                                }
                            }
                            update_object_storage(state, operation.storage, 1);
                            set_result_owner_dead(operation.storage);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::DefaultInitialize>) {
                            require_object_state(operation.object, 1, span, "Memberwise default initialization");
                            update_class_object_state(state, operation.object, 2);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Load>) {
                            require_object_state(operation.source, 2, span, "Class-object load");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Store>) {
                            require_object_state(operation.destination, 2, span, "Class-object store");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Call>) {
                            const auto check_call_argument = [&](const CallArgument& argument) {
                                if (const auto* place_argument = std::get_if<PlaceArgument>(&argument)) {
                                    require_object_state(place_argument->place, 2, span, "Class-object call argument");
                                }
                            };
                            if (operation.receiver) {
                                check_call_argument(*operation.receiver);
                            }
                            for (const CallArgument& argument : operation.arguments) {
                                check_call_argument(argument);
                            }
                            if (operation.result_destination) {
                                const Place::ID destination = *operation.result_destination;
                                if (owner_has_active_alternative(state, destination) || owner_has_status(state, destination, 2)) {
                                    issue(span, "Tagged-result call destination is already initialized or its storage is dead");
                                }
                                set_owner_active_unknown(state, destination);
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::MakeResultAlternative>) {
                            if (body.result_storage && operation.result && operation.result.index() < body.values.size() &&
                                body.result_storage->index() < body.places.size() &&
                                body.values[operation.result.index()].type == body.places[body.result_storage->index()].type) {
                                set_owner_active_alternative(state, *body.result_storage, operation.alternative_index);
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::CommitTaggedResultAlternative>) {
                            const Place* result = find_owned(body.places, operation.result);
                            const Type* result_type = result == nullptr ? nullptr : program.find_type(result->type);
                            if (result != nullptr && result_type != nullptr && result_type->kind == TypeKind::tagged_result &&
                                operation.alternative_index < result_type->result_alternatives.size()) {
                                const Type* payload_type = program.find_type(result_type->result_alternatives[operation.alternative_index]);
                                if (payload_type != nullptr && payload_type->kind == TypeKind::class_type &&
                                    payload_type->pointer_depth == 0 && payload_type->reference_kind == ReferenceKind::none &&
                                    payload_type->array_extents.empty()) {
                                    const Place* payload = nullptr;
                                    for (const Place& candidate : body.places) {
                                        if (candidate.storage != result->storage || candidate.projections.size() != result->projections.size() + 1 ||
                                            !std::equal(result->projections.begin(), result->projections.end(), candidate.projections.begin())) {
                                            continue;
                                        }
                                        const auto* projection = std::get_if<Place::TaggedPayloadProjection>(&candidate.projections.back());
                                        if (projection != nullptr && projection->alternative_index == operation.alternative_index &&
                                            candidate.type == result_type->result_alternatives[operation.alternative_index]) {
                                            payload = &candidate;
                                            break;
                                        }
                                    }
                                    if (payload == nullptr) {
                                        issue(span, "Tagged-result class payload commit has no typed payload place");
                                    } else {
                                        require_object_state(payload->id, 2, span, "Tagged-result payload commit");
                                    }
                                }
                                if (owner_has_active_alternative(state, operation.result) || owner_has_status(state, operation.result, 2)) {
                                    issue(span, "Tagged-result tag commit targets an already initialized or dead owner");
                                }
                                set_owner_active_alternative(state, operation.result, operation.alternative_index);
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::BorrowTemporaryReference>) {
                            require_object_state(operation.source, 2, span, "Class-object borrow");
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::RelocateTemporaryReference>) {
                            if (const auto* source = std::get_if<Place::ID>(&operation.source)) {
                                require_object_state(*source, 2, span, "Class-object relocation");
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::MoveConstruct>) {
                            require_object_state(operation.destination, 1, span, "Move-construction destination");
                            update_class_object_state(state, operation.destination, 2);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Destroy>) {
                            require_object_state(operation.object, 2, span, "Destroy");
                            update_class_object_state(state, operation.object, 1);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Abandon>) {
                            require_object_state(operation.object, 2, span, "Abandon");
                            update_class_object_state(state, operation.object, 1);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::DestroyTaggedResult>) {
                            require_active_result_owner(operation.result, span, "DestroyTaggedResult");
                            if (operation.result && operation.result.index() < tagged_owner_layout.size() &&
                                tagged_owner_layout[operation.result.index()]) {
                                const TaggedOwnerLayout& layout = *tagged_owner_layout[operation.result.index()];
                                for (usize alternative = 0; alternative < layout.alternative_count; ++alternative) {
                                    for (usize place_index = 0; place_index < class_object_place.size(); ++place_index) {
                                        if (class_object_place[place_index] &&
                                            class_object_is_within_payload(place_index, operation.result, alternative) &&
                                            state[place_index] != 1) {
                                            issue(span, "Tagged-result destruction must end each selected class payload lifetime first");
                                        }
                                    }
                                    set_class_objects_in_payload(state, operation.result, alternative, 1);
                                }
                                set_owner_status(state, operation.result, 1);
                            }
                        }
                    },
                    instruction.operation);
            }
            if (current.terminator.control) {
                std::visit(
                    [&](const auto& control) {
                        using Control = std::decay_t<decltype(control)>;
                        const core::SourceSpan span = current.terminator.source_span;
                        if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConstructorInvoke>) {
                            require_object_state(control.destination, 1, span, "Constructor invocation");
                            for (const CallArgument& argument : control.arguments) {
                                if (const auto* place_argument = std::get_if<PlaceArgument>(&argument)) {
                                    require_object_state(place_argument->place, 2, span, "Class-object constructor argument");
                                }
                            }
                        } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ResultSwitch>) {
                            require_active_result_owner(control.result, span, "ResultSwitch");
                        } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::Return> ||
                                             std::is_same_v<Control, BasicBlock::Terminator::Raise>) {
                            for (usize place_index = 0; place_index < body.places.size(); ++place_index) {
                                if (class_object_place[place_index] && class_object_requires_destruction[place_index] && state[place_index] != 1) {
                                    issue(span, "Function exit leaves a destructible class object live");
                                }
                            }
                            if constexpr (std::is_same_v<Control, BasicBlock::Terminator::Return>) {
                                if (body.result_storage && !owner_has_active_alternative(state, *body.result_storage)) {
                                    issue(span, "Tagged-result function return does not establish an active result alternative");
                                }
                                if (body.result_storage && owner_has_nonactive_status(state, *body.result_storage)) {
                                    issue(span, "Tagged-result function return result is not active on every incoming path");
                                }
                            }
                        }
                    },
                    *current.terminator.control);
            }
        }

        // Track whether each source-stage cleanup obligation is registered on
        // every path. Conditional states are joined instead of guessed; a later
        // register/cancel is accepted only when its required prior state holds.
        if (!body.cleanup_obligations.empty()) {
            std::vector<std::vector<unsigned char>> cleanup_in(body.blocks.size(),
                                                                std::vector<unsigned char>(body.cleanup_obligations.size(), 0));
            std::vector<bool> cleanup_input_known(body.blocks.size(), false);
            std::vector<bool> cleanup_output_known(body.blocks.size(), false);
            std::vector<std::vector<unsigned char>> cleanup_out(body.blocks.size(),
                                                                 std::vector<unsigned char>(body.cleanup_obligations.size(), 0));
            std::vector<usize> cleanup_worklist;
            if (entry_index < body.blocks.size() && reachable[entry_index]) {
                cleanup_input_known[entry_index] = true;
                std::fill(cleanup_in[entry_index].begin(), cleanup_in[entry_index].end(), 1); // unregistered
                cleanup_worklist.push_back(entry_index);
            }
            const auto cleanup_index = [&](CleanupObligation::ID id) -> std::optional<usize> {
                const CleanupObligation* found = find_owned(body.cleanup_obligations, id);
                return found == nullptr ? std::nullopt : std::optional<usize>{found->id.index()};
            };
            for (usize cursor = 0; cursor < cleanup_worklist.size(); ++cursor) {
                const usize block_index = cleanup_worklist[cursor];
                std::vector<unsigned char> next = cleanup_in[block_index];
                const BasicBlock& current = body.blocks[block_index];
                for (const BasicBlock::Instruction& instruction : current.instructions) {
                    std::visit(
                        [&](const auto& operation) {
                            using Op = std::decay_t<decltype(operation)>;
                            if constexpr (std::is_same_v<Op, BasicBlock::Instruction::RegisterCleanup>) {
                                if (const auto index = cleanup_index(operation.obligation)) next[*index] = 2; // registered
                            } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::CancelCleanup>) {
                                if (const auto index = cleanup_index(operation.obligation)) next[*index] = 1; // unregistered
                            }
                        },
                        instruction.operation);
                }
                const bool output_changed = !cleanup_output_known[block_index] || next != cleanup_out[block_index];
                cleanup_output_known[block_index] = true;
                cleanup_out[block_index] = next;
                if (!output_changed || !current.terminator.control) {
                    continue;
                }
                const auto propagate = [&](BasicBlock::ID target_id) {
                    const BasicBlock* target = find_owned(body.blocks, target_id);
                    if (target == nullptr || !reachable[target->id.index()]) {
                        return;
                    }
                    const usize target_index = target->id.index();
                    bool changed = false;
                    if (!cleanup_input_known[target_index]) {
                        cleanup_in[target_index] = cleanup_out[block_index];
                        cleanup_input_known[target_index] = true;
                        changed = true;
                    } else {
                        for (usize obligation_index = 0; obligation_index < body.cleanup_obligations.size(); ++obligation_index) {
                            const unsigned char merged = static_cast<unsigned char>(cleanup_in[target_index][obligation_index] |
                                                                                    cleanup_out[block_index][obligation_index]);
                            if (merged != cleanup_in[target_index][obligation_index]) {
                                cleanup_in[target_index][obligation_index] = merged;
                                changed = true;
                            }
                        }
                    }
                    if (changed) cleanup_worklist.push_back(target_index);
                };
                std::visit(
                    [&](const auto& control) {
                        using Control = std::decay_t<decltype(control)>;
                        if constexpr (std::is_same_v<Control, BasicBlock::Terminator::Branch>) {
                            propagate(control.target);
                        } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConditionalBranch>) {
                            propagate(control.true_target);
                            propagate(control.false_target);
                        } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ResultSwitch>) {
                            for (const auto& result_case : control.cases) propagate(result_case.target);
                        } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConstructorInvoke>) {
                            propagate(control.completed_target);
                            if (control.failure_target) propagate(*control.failure_target);
                        }
                    },
                    *current.terminator.control);
            }
            for (usize block_index = 0; block_index < body.blocks.size(); ++block_index) {
                if (!reachable[block_index] || !cleanup_input_known[block_index]) continue;
                const BasicBlock& current = body.blocks[block_index];
                std::vector<unsigned char> state = cleanup_in[block_index];
                for (const BasicBlock::Instruction& instruction : current.instructions) {
                    std::visit(
                        [&](const auto& operation) {
                            using Op = std::decay_t<decltype(operation)>;
                            const auto index = [&]() -> std::optional<usize> {
                                if constexpr (std::is_same_v<Op, BasicBlock::Instruction::RegisterCleanup> ||
                                              std::is_same_v<Op, BasicBlock::Instruction::CancelCleanup>) {
                                    return cleanup_index(operation.obligation);
                                } else {
                                    return std::nullopt;
                                }
                            }();
                            if (!index) return;
                            if constexpr (std::is_same_v<Op, BasicBlock::Instruction::RegisterCleanup>) {
                                if (state[*index] != 1) issue(instruction.source_span, "Cleanup registration requires an inactive obligation on every path");
                                state[*index] = 2;
                            } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::CancelCleanup>) {
                                if (state[*index] != 2) issue(instruction.source_span, "Cleanup cancellation requires an active obligation on every path");
                                state[*index] = 1;
                            }
                        },
                        instruction.operation);
                }
            }
            for (const CleanupBoundary& boundary_record : body.cleanup_boundaries) {
                for (const CleanupProgramPoint& exit : boundary_record.exits) {
                    const BasicBlock* target = block(exit.block, boundary_record.source_span, "A cleanup-boundary exit");
                    if (target == nullptr) continue;
                    if (exit.instruction_position > target->instructions.size()) {
                        issue(boundary_record.source_span, "Cleanup-boundary exit is beyond its basic block instruction list");
                    } else if (!reachable[target->id.index()]) {
                        issue(boundary_record.source_span, "Cleanup-boundary exit is unreachable");
                    }
                }
            }
        }

        std::vector<std::unordered_set<usize>> dominators(body.blocks.size());
        std::vector<usize> reachable_blocks;
        for (usize index = 0; index < body.blocks.size(); ++index) {
            if (reachable[index]) {
                reachable_blocks.push_back(index);
            }
        }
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

        std::vector<usize> value_use_count(body.values.size());
        const auto check_use = [&](Value::ID id, usize block_index, usize position, core::SourceSpan span) {
            if (id && id.index() < value_use_count.size()) {
                ++value_use_count[id.index()];
            }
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
            if (found->slice_value_root) {
                check_use(*found->slice_value_root, block_index, position, span);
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
                check_place_indices(std::get<PlaceArgument>(argument).place, block_index, position, span);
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
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::ReferenceFromPointer>) {
                            check_use(operation.pointer, block_index, position, span);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Binary>) {
                            check_use(operation.left, block_index, position, span);
                            check_use(operation.right, block_index, position, span);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::PointerOffset>) {
                            check_use(operation.pointer, block_index, position, span);
                            check_use(operation.offset, block_index, position, span);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Load>) {
                            check_place_indices(operation.source, block_index, position, span);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Store>) {
                            check_place_indices(operation.destination, block_index, position, span);
                            check_use(operation.value, block_index, position, span);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Call>) {
                            if (operation.result_destination) {
                                check_place_indices(*operation.result_destination, block_index, position, span);
                            }
                            if (operation.receiver) {
                                check_argument_use(*operation.receiver, block_index, position, span);
                            }
                            for (const CallArgument& argument : operation.arguments) {
                                check_argument_use(argument, block_index, position, span);
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::MakeResultAlternative>) {
                            if (operation.payload) {
                                check_use(*operation.payload, block_index, position, span);
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::CommitTaggedResultAlternative>) {
                            check_place_indices(operation.result, block_index, position, span);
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
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::ExpireTemporaryReference>) {
                            check_use(operation.reference, block_index, position, span);
                            check_place_indices(operation.object, block_index, position, span);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::TransferResponsibility>) {
                            check_use(operation.source_reference, block_index, position, span);
                            check_use(operation.destination_reference, block_index, position, span);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::MoveConstruct>) {
                            check_place_indices(operation.destination, block_index, position, span);
                            check_use(operation.source_reference, block_index, position, span);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Destroy> ||
                                             std::is_same_v<Op, BasicBlock::Instruction::Abandon>) {
                            check_place_indices(operation.object, block_index, position, span);
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::DestroyTaggedResult>) {
                            check_place_indices(operation.result, block_index, position, span);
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
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ResultSwitch>) {
                        check_place_indices(control.result, block_index, position, span);
                        for (const BasicBlock::Terminator::ResultSwitch::Case& result_case : control.cases) {
                            if (result_case.payload_place) {
                                check_place_indices(*result_case.payload_place, block_index, position, span);
                            }
                        }
                    } else if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConstructorInvoke>) {
                        check_place_indices(control.destination, block_index, position, span);
                        if (control.failure_payload) check_use(*control.failure_payload, block_index, position, span);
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

        bool needs_lifetime_verification = false;
        bool needs_cleanup_verification = !body.cleanup_scopes.empty() || !body.cleanup_boundaries.empty() ||
                                          !body.cleanup_obligations.empty();
        bool contains_unknown_lifetime_call = false;
        std::optional<core::SourceSpan> unknown_lifetime_source;
        bool contains_unmodeled_lifetime_operation = false;
        const auto is_temporary_reference = [&](Type::ID type_id) {
            const Type* type = program.find_type(type_id);
            return type != nullptr && type->reference_kind == ReferenceKind::temporary;
        };
        const auto call_has_unmodeled_lifetime_effect = [&](const FunctionInstance* callee,
                                                            const std::optional<CallArgument>& receiver,
                                                            const std::vector<CallArgument>& arguments,
                                                            std::optional<Value::ID> result) {
            if (callee == nullptr || !callee->signature ||
                (lifetime_effects != nullptr && !lifetime_effects->converged())) return true;
            const FunctionInstance::Signature& signature = *callee->signature;
            if (result && result->index() < body.values.size() && is_temporary_reference(body.values[result->index()].type)) {
                return true;
            }
            if (const auto* ordinary = std::get_if<OrdinaryResultContract>(&signature.contract)) {
                if (is_temporary_reference(ordinary->type)) return true;
                const Type* result_type = program.find_type(ordinary->type);
                if (result_type != nullptr && result_type->kind == TypeKind::class_type && result_type->pointer_depth == 0 &&
                    result_type->reference_kind == ReferenceKind::none) {
                    return true;
                }
                if (result_type != nullptr && result_type->kind == TypeKind::tagged_result) {
                    for (const Type::ID alternative : result_type->result_alternatives) {
                        if (is_temporary_reference(alternative)) return true;
                    }
                }
            }
            std::vector<const CallArgument*> actuals;
            if (receiver) actuals.push_back(&*receiver);
            for (const CallArgument& argument : arguments) actuals.push_back(&argument);
            if (signature.parameters.size() != actuals.size()) return true;
            for (usize index = 0; index < actuals.size(); ++index) {
                const Parameter& parameter = signature.parameters[index];
                if (is_temporary_reference(parameter.type)) return true;
                if (const auto* value_argument = std::get_if<Value::ID>(actuals[index])) {
                    if (*value_argument && value_argument->index() < body.values.size() &&
                        is_temporary_reference(body.values[value_argument->index()].type)) {
                        return true;
                    }
                } else {
                    const PlaceArgument& place_argument = std::get<PlaceArgument>(*actuals[index]);
                    const Place* actual_place = find_owned(body.places, place_argument.place);
                    const Type* actual_type = actual_place == nullptr ? nullptr : program.find_type(actual_place->type);
                    if (actual_type == nullptr) return true;
                    if (actual_type->kind == TypeKind::class_type && actual_type->pointer_depth == 0 &&
                        place_argument.access == PlaceArgumentAccess::mutable_access) {
                        const FunctionLifetimeEffects* summary = lifetime_effects == nullptr ? nullptr : lifetime_effects->find(callee->id);
                        if (summary == nullptr || !summary->body_available || index >= summary->parameters.size() ||
                            !summary->parameters[index].preserves_all()) return true;
                    }
                }
            }
            return false;
        };
        const auto has_direct_scalar_relocation_expiry = [&](const BasicBlock& block, usize instruction_index) {
            if (instruction_index + 2 >= block.instructions.size()) return false;
            const auto* relocation = std::get_if<BasicBlock::Instruction::RelocateTemporaryReference>(
                &block.instructions[instruction_index].operation);
            const auto* end_lifetime = std::get_if<BasicBlock::Instruction::Destroy>(
                &block.instructions[instruction_index + 1].operation);
            const auto* expiry = std::get_if<BasicBlock::Instruction::ExpireTemporaryReference>(
                &block.instructions[instruction_index + 2].operation);
            if (relocation == nullptr || end_lifetime == nullptr || expiry == nullptr ||
                relocation->source_kind != RelocationSourceKind::ordinary_indirect_designation ||
                !std::holds_alternative<Place::ID>(relocation->source)) {
                return false;
            }
            const Place::ID source = std::get<Place::ID>(relocation->source);
            const Place* object = find_owned(body.places, source);
            const Type* object_type = object == nullptr ? nullptr : program.find_type(object->type);
            return object_type != nullptr && object_type->kind == TypeKind::builtin &&
                   object_type->builtin != core::BuiltinType::void_type && object_type->pointer_depth == 0 &&
                   object_type->reference_kind == ReferenceKind::none && object_type->array_extents.empty() &&
                   end_lifetime->object == source && end_lifetime->relocation_source_kind == relocation->source_kind &&
                   expiry->reference == relocation->result && expiry->object == source &&
                   expiry->source_kind == relocation->source_kind && relocation->result &&
                   relocation->result.index() < value_use_count.size() && value_use_count[relocation->result.index()] == 1;
        };
        for (const BasicBlock& current : body.blocks) {
            for (usize instruction_index = 0; instruction_index < current.instructions.size(); ++instruction_index) {
                const BasicBlock::Instruction& instruction = current.instructions[instruction_index];
                std::visit(
                    [&](const auto& operation) {
                        using Op = std::decay_t<decltype(operation)>;
                        if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Call>) {
                            const bool unmodeled = call_has_unmodeled_lifetime_effect(
                                program.find_function_instance(operation.callee), operation.receiver, operation.arguments,
                                operation.result);
                            if (unmodeled && !unknown_lifetime_source && instruction.source_span.file) {
                                unknown_lifetime_source = instruction.source_span;
                            }
                            contains_unknown_lifetime_call = contains_unknown_lifetime_call || unmodeled;
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::RelocateTemporaryReference>) {
                            needs_lifetime_verification = true;
                            if (!has_direct_scalar_relocation_expiry(current, instruction_index)) {
                                contains_unmodeled_lifetime_operation = true;
                                if (!unknown_lifetime_source && instruction.source_span.file) {
                                    unknown_lifetime_source = instruction.source_span;
                                }
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::ExpireTemporaryReference>) {
                            needs_lifetime_verification = true;
                            const bool paired = instruction_index >= 2 &&
                                has_direct_scalar_relocation_expiry(current, instruction_index - 2) &&
                                std::get_if<BasicBlock::Instruction::ExpireTemporaryReference>(
                                    &current.instructions[instruction_index].operation) == &operation;
                            if (!paired) {
                                contains_unmodeled_lifetime_operation = true;
                                if (!unknown_lifetime_source && instruction.source_span.file) {
                                    unknown_lifetime_source = instruction.source_span;
                                }
                            }
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::BorrowTemporaryReference> ||
                                      std::is_same_v<Op, BasicBlock::Instruction::TransferResponsibility> ||
                                      std::is_same_v<Op, BasicBlock::Instruction::MoveConstruct>) {
                            needs_lifetime_verification = true;
                            contains_unmodeled_lifetime_operation = true;
                            if (!unknown_lifetime_source && instruction.source_span.file) {
                                unknown_lifetime_source = instruction.source_span;
                            }
                        } else if constexpr (
                                      std::is_same_v<Op, BasicBlock::Instruction::Destroy> ||
                                      std::is_same_v<Op, BasicBlock::Instruction::DestroyTaggedResult> ||
                                      std::is_same_v<Op, BasicBlock::Instruction::Abandon>) {
                            needs_lifetime_verification = true;
                        } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::RegisterCleanup> ||
                                             std::is_same_v<Op, BasicBlock::Instruction::CancelCleanup>) {
                            needs_cleanup_verification = true;
                        }
                    },
                    instruction.operation);
            }
            if (current.terminator.control) {
                std::visit(
                    [&](const auto& control) {
                        using Control = std::decay_t<decltype(control)>;
                        if constexpr (std::is_same_v<Control, BasicBlock::Terminator::ConstructorInvoke>) {
                            needs_lifetime_verification = true;
                            const bool had_unknown_lifetime_call = contains_unknown_lifetime_call;
                            const FunctionInstance* constructor = program.find_function_instance(control.constructor);
                            if (constructor == nullptr || !constructor->signature) {
                                contains_unknown_lifetime_call = true;
                            } else {
                                std::vector<const CallArgument*> actuals;
                                for (const CallArgument& argument : control.arguments) actuals.push_back(&argument);
                                const std::vector<Parameter>& parameters = constructor->signature->parameters;
                                if (parameters.size() != actuals.size() + 1) {
                                    contains_unknown_lifetime_call = true;
                                } else {
                                    for (usize index = 0; index < actuals.size(); ++index) {
                                        if (is_temporary_reference(parameters[index + 1].type)) {
                                            contains_unknown_lifetime_call = true;
                                        }
                                        if (const auto* value_argument = std::get_if<Value::ID>(actuals[index])) {
                                            if (*value_argument && value_argument->index() < body.values.size() &&
                                                is_temporary_reference(body.values[value_argument->index()].type)) {
                                                contains_unknown_lifetime_call = true;
                                            }
                                        } else {
                                            const PlaceArgument& place_argument = std::get<PlaceArgument>(*actuals[index]);
                                            const Place* actual_place = find_owned(body.places, place_argument.place);
                                            const Type* actual_type = actual_place == nullptr ? nullptr : program.find_type(actual_place->type);
                                            if (actual_type == nullptr ||
                                                (actual_type->kind == TypeKind::class_type && actual_type->pointer_depth == 0 &&
                                                 place_argument.access == PlaceArgumentAccess::mutable_access)) {
                                                const FunctionLifetimeEffects* summary = lifetime_effects == nullptr
                                                                                             ? nullptr
                                                                                             : lifetime_effects->find(constructor->id);
                                                const usize parameter_index = index + 1;
                                                if (actual_type == nullptr || summary == nullptr || !summary->body_available ||
                                                    parameter_index >= summary->parameters.size() ||
                                                    !summary->parameters[parameter_index].preserves_all()) {
                                                    contains_unknown_lifetime_call = true;
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                            if (!had_unknown_lifetime_call && contains_unknown_lifetime_call &&
                                !unknown_lifetime_source && current.terminator.source_span.file) {
                                unknown_lifetime_source = current.terminator.source_span;
                            }
                        }
                    },
                    *current.terminator.control);
            }
        }
        for (const Storage& current : body.storages) {
            const Type* type = program.find_type(current.type);
            if (type != nullptr && ((type->kind == TypeKind::class_type && type->pointer_depth == 0 && type->array_extents.empty()) ||
                                    (type->reference_kind != ReferenceKind::none && type->pointer_depth == 0))) {
                if (current.parameter_index && owner_instance != nullptr && owner_instance->signature &&
                    *current.parameter_index < owner_instance->signature->parameters.size() &&
                    owner_instance->signature->parameters[*current.parameter_index].is_object_parameter &&
                    type->kind == TypeKind::class_type && type->class_type) {
                    const Class* object_class = program.find_class(*type->class_type);
                    if (object_class != nullptr && !object_class->destruction_plan.requires_destruction) {
                        continue;
                    }
                }
                const bool local_trivial_object = type->kind == TypeKind::class_type && type->pointer_depth == 0 &&
                                                  type->reference_kind == ReferenceKind::none && type->array_extents.empty() &&
                                                  !current.parameter_index && !contains_unknown_lifetime_call && !needs_cleanup_verification;
                bool trivial_lifetime_proved = false;
                if (local_trivial_object && type->class_type) {
                    const Class* class_type = program.find_class(*type->class_type);
                    const Place* root = nullptr;
                    for (const Place& candidate : body.places) {
                        if (candidate.storage == current.id && candidate.projections.empty() && candidate.type == current.type) {
                            root = &candidate;
                            break;
                        }
                    }
                    const bool initialized = root != nullptr && std::any_of(body.blocks.begin(), body.blocks.end(), [&](const BasicBlock& block) {
                        return std::any_of(block.instructions.begin(), block.instructions.end(), [&](const BasicBlock::Instruction& instruction) {
                            const auto* initialize = std::get_if<BasicBlock::Instruction::DefaultInitialize>(&instruction.operation);
                            return initialize != nullptr && initialize->object == root->id && class_type != nullptr &&
                                   initialize->actions == class_type->default_initialization_actions;
                        });
                    });
                    trivial_lifetime_proved = class_type != nullptr && class_type->is_complete &&
                                              class_type->trivial_memberwise_default_init && class_type->bases.empty() &&
                                              !class_type->destruction_plan.requires_destruction && initialized;
                }
                if (!trivial_lifetime_proved) needs_lifetime_verification = true;
            }
        }
        if (needs_lifetime_verification && (contains_unknown_lifetime_call || contains_unmodeled_lifetime_operation)) {
            report.unsupported_checks.push_back("object lifetime and destruction-responsibility dataflow");
            report.unsupported_check_spans.push_back(unknown_lifetime_source && unknown_lifetime_source->file
                                                         ? *unknown_lifetime_source
                                                         : body.source_span);
        }
        if (lifetime_effects != nullptr && !lifetime_effects->converged()) {
            report.unsupported_checks.push_back("interprocedural lifetime-effect summaries did not converge");
            report.unsupported_check_spans.push_back(body.source_span);
        }
        if (needs_cleanup_verification) {
            report.unsupported_checks.push_back("path-sensitive cleanup registration and cancellation balance");
            report.unsupported_check_spans.push_back(body.source_span);
        }
        return report;
    }

} // namespace intermediate::ir
