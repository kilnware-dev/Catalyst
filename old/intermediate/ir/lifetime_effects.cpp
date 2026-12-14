#include "intermediate/ir/lifetime_effects.hpp"

#include <algorithm>
#include <optional>
#include <type_traits>

namespace intermediate::ir {
    namespace {
        template <typename Range, typename ID>
        const typename Range::value_type* find_owned(const Range& values, ID id) {
            if (!id || id.index() >= values.size()) return nullptr;
            const auto& value = values[id.index()];
            return value.id == id ? &value : nullptr;
        }

        bool same_designation(Place::ID left, Place::ID right) { return left == right; }

        bool is_pointer_or_reference(const Type& type) {
            return type.pointer_depth != 0 || type.reference_kind != ReferenceKind::none;
        }

        bool is_class_object(const Type& type) {
            return type.kind == TypeKind::class_type && type.pointer_depth == 0 &&
                   type.reference_kind == ReferenceKind::none && type.array_extents.empty();
        }

        bool has_prefix(std::span<const Place::Projection> prefix, std::span<const Place::Projection> path) {
            return prefix.size() <= path.size() && std::equal(prefix.begin(), prefix.end(), path.begin());
        }

        bool merge_pointer_origins(PointerOriginSet& destination, const PointerOriginSet& source) {
            if (!source.known) return false;
            if (!destination.known) {
                destination = source;
                return true;
            }
            if (destination.contains_unknown) return false;
            if (source.contains_unknown) {
                destination.contains_unknown = true;
                destination.origins.clear();
                return true;
            }
            bool changed = false;
            for (const PointerOrigin& origin : source.origins) {
                if (std::find(destination.origins.begin(), destination.origins.end(), origin) == destination.origins.end()) {
                    destination.origins.push_back(origin);
                    changed = true;
                }
            }
            return changed;
        }

        PointerOriginSet known_origin(PointerOrigin::Kind kind) {
            PointerOriginSet result;
            result.known = true;
            result.origins.push_back(PointerOrigin{.kind = kind});
            return result;
        }

        PointerOriginSet known_no_origin() {
            PointerOriginSet result;
            result.known = true;
            result.origins.push_back(PointerOrigin{.kind = PointerOrigin::Kind::no_object});
            return result;
        }

        PointerOriginSet unknown_origin() {
            PointerOriginSet result;
            result.known = true;
            result.contains_unknown = true;
            return result;
        }

        bool origin_may_designate_class(const PointerOriginSet& origins) {
            if (!origins.known || origins.contains_unknown) return true;
            return std::any_of(origins.origins.begin(), origins.origins.end(), [](const PointerOrigin& origin) {
                return origin.kind == PointerOrigin::Kind::class_object || origin.kind == PointerOrigin::Kind::formal_pointer ||
                       origin.kind == PointerOrigin::Kind::unknown;
            });
        }

        struct PointerSlotKey {
            FunctionInstance::ID function;
            Storage::ID storage;
            Class::ID class_owner;
            std::vector<Place::Projection> path;

            bool operator==(const PointerSlotKey&) const = default;
        };

        struct PointerSlot {
            PointerSlotKey key;
            PointerOriginSet origins;
        };

        std::optional<PointerSlotKey> pointer_slot_key(const Program& program, const FunctionBody& body, Place::ID place_id) {
            if (!place_id || place_id.index() >= body.places.size()) return std::nullopt;
            const Place& place = body.places[place_id.index()];
            const Storage* storage = find_owned(body.storages, place.storage);
            if (storage == nullptr) return std::nullopt;
            const Type* root_type = program.find_type(storage->type);
            if (storage->parameter_index && root_type != nullptr && is_class_object(*root_type)) {
                return PointerSlotKey{{}, {}, *root_type->class_type, place.projections};
            }
            return PointerSlotKey{body.function, place.storage, {}, place.projections};
        }

        PointerOriginSet find_slot_origin(const std::vector<PointerSlot>& slots, const PointerSlotKey& key) {
            PointerOriginSet result;
            for (const PointerSlot& slot : slots) {
                if (slot.key == key) merge_pointer_origins(result, slot.origins);
            }
            if (!result.known) return unknown_origin();
            return result;
        }

        bool merge_effect_state(LifetimeEffectState& target, LifetimeEffectState source) {
            if (target == source) return false;
            const LifetimeEffectState previous = target;
            if (target == LifetimeEffectState::unknown || source == LifetimeEffectState::unknown) {
                target = LifetimeEffectState::unknown;
            } else if (target == LifetimeEffectState::preserved) {
                target = source;
            } else if (source != LifetimeEffectState::preserved && target != source) {
                target = LifetimeEffectState::unknown;
            }
            return target != previous;
        }

        bool same_storage_and_prefix(const FunctionBody& body, const Place& root, const Place& candidate) {
            return root.storage == candidate.storage && has_prefix(root.projections, candidate.projections);
        }

        std::optional<usize> parameter_index_for_storage(const FunctionBody& body, Storage::ID storage) {
            const Storage* found = find_owned(body.storages, storage);
            return found == nullptr ? std::nullopt : found->parameter_index;
        }

        const CallArgument* actual_argument(const BasicBlock::Instruction::Call& call, usize parameter_index) {
            if (call.receiver) {
                if (parameter_index == 0) return &*call.receiver;
                --parameter_index;
            }
            return parameter_index < call.arguments.size() ? &call.arguments[parameter_index] : nullptr;
        }

        const CallArgument* actual_argument(const BasicBlock::Terminator::ConstructorInvoke& call, usize parameter_index) {
            if (parameter_index == 0) return nullptr; // The destination is the constructor's object parameter.
            --parameter_index;
            return parameter_index < call.arguments.size() ? &call.arguments[parameter_index] : nullptr;
        }
    } // namespace

    bool ParameterLifetimeEffects::preserves_all() const noexcept {
        return complete && std::all_of(subobjects.begin(), subobjects.end(), [](const ObjectSubobjectLifetimeEffect& effect) {
            return effect.lifetime == LifetimeEffectState::preserved &&
                   effect.responsibility == LifetimeEffectState::preserved;
        });
    }

    const FunctionLifetimeEffects* LifetimeEffectTable::find(FunctionInstance::ID function) const noexcept {
        if (!function || function.index() >= summaries_.size()) return nullptr;
        const FunctionLifetimeEffects& summary = summaries_[function.index()];
        return summary.function == function ? &summary : nullptr;
    }

    LifetimeEffectTable derive_lifetime_effects(const Program& program) {
        LifetimeEffectTable table;
        table.summaries_.resize(program.function_instances.size());
        for (const FunctionInstance& instance : program.function_instances) {
            if (!instance.id || instance.id.index() >= table.summaries_.size()) continue;
            FunctionLifetimeEffects& summary = table.summaries_[instance.id.index()];
            summary.function = instance.id;
            summary.body_available = instance.body() != nullptr;
            if (!instance.signature) continue;
            summary.parameters.resize(instance.signature->parameters.size());
            summary.pointer_parameter_preserved.resize(instance.signature->parameters.size(), false);
            summary.pointer_parameter_complete.resize(instance.signature->parameters.size(), false);
            for (usize index = 0; index < instance.signature->parameters.size(); ++index) {
                const Type* type = program.find_type(instance.signature->parameters[index].type);
                summary.pointer_parameter_preserved[index] = summary.body_available && type != nullptr && is_pointer_or_reference(*type);
                summary.pointer_parameter_complete[index] = summary.pointer_parameter_preserved[index];
            }
            const FunctionBody* body = instance.body();
            if (body == nullptr) continue;
            summary.value_pointer_origins.resize(body->values.size());
            summary.tagged_value_payload_origins.resize(body->values.size());
            for (usize value_index = 0; value_index < body->values.size(); ++value_index) {
                const Type* type = program.find_type(body->values[value_index].type);
                if (type != nullptr && !is_pointer_or_reference(*type)) summary.value_pointer_origins[value_index].known = true;
                if (type != nullptr && type->kind == TypeKind::tagged_result) {
                    summary.tagged_value_payload_origins[value_index].resize(type->result_alternatives.size());
                }
            }
            summary.owner_payload_origins.resize(body->places.size());
            for (usize place_index = 0; place_index < body->places.size(); ++place_index) {
                const Type* type = program.find_type(body->places[place_index].type);
                if (type == nullptr || type->kind != TypeKind::tagged_result) continue;
                summary.owner_payload_origins[place_index].resize(type->result_alternatives.size());
                for (usize alternative = 0; alternative < type->result_alternatives.size(); ++alternative) {
                    const Type* payload = program.find_type(type->result_alternatives[alternative]);
                    if (payload != nullptr && !is_pointer_or_reference(*payload)) {
                        summary.owner_payload_origins[place_index][alternative].known = true;
                    }
                }
            }
            const auto* ordinary = std::get_if<OrdinaryResultContract>(&instance.signature->contract);
            const Type* return_type = ordinary == nullptr ? nullptr : program.find_type(ordinary->type);
            if (return_type != nullptr && return_type->kind == TypeKind::tagged_result) {
                summary.tagged_result_payload_origins.resize(return_type->result_alternatives.size());
                for (usize alternative = 0; alternative < return_type->result_alternatives.size(); ++alternative) {
                    const Type* payload = program.find_type(return_type->result_alternatives[alternative]);
                    if (payload != nullptr && !is_pointer_or_reference(*payload)) {
                        summary.tagged_result_payload_origins[alternative].known = true;
                    }
                }
            } else if (return_type == nullptr || !is_pointer_or_reference(*return_type)) {
                summary.pointer_result_origins.known = true;
            }

            const bool constructor = std::holds_alternative<ConstructorContract>(instance.signature->contract);
            for (usize parameter_index = 0; parameter_index < instance.signature->parameters.size(); ++parameter_index) {
                if (constructor && parameter_index == 0) {
                    summary.parameters[parameter_index].complete = false;
                    continue;
                }
                if (!instance.signature->parameters[parameter_index].is_object_parameter ||
                    parameter_index >= body->parameter_bindings.size()) {
                    summary.parameters[parameter_index].complete = true;
                    continue;
                }
                const auto* root_id = std::get_if<Place::ID>(&body->parameter_bindings[parameter_index]);
                const Place* root = root_id == nullptr ? nullptr : find_owned(body->places, *root_id);
                const Type* root_type = root == nullptr ? nullptr : program.find_type(root->type);
                if (root == nullptr || root_type == nullptr || !is_class_object(*root_type)) {
                    summary.parameters[parameter_index].complete = false;
                    continue;
                }
                ParameterLifetimeEffects& effects = summary.parameters[parameter_index];
                effects.complete = true;
                for (const Place& candidate : body->places) {
                    const Type* candidate_type = program.find_type(candidate.type);
                    if (candidate_type == nullptr || !is_class_object(*candidate_type) ||
                        !same_storage_and_prefix(*body, *root, candidate)) {
                        continue;
                    }
                    std::vector<Place::Projection> relative(candidate.projections.begin() +
                                                               static_cast<std::ptrdiff_t>(root->projections.size()),
                                                           candidate.projections.end());
                    const auto duplicate = std::find_if(effects.subobjects.begin(), effects.subobjects.end(),
                                                        [&](const ObjectSubobjectLifetimeEffect& item) { return item.path == relative; });
                    if (duplicate == effects.subobjects.end()) {
                        effects.subobjects.push_back(ObjectSubobjectLifetimeEffect{std::move(relative),
                                                                                   LifetimeEffectState::preserved,
                                                                                   LifetimeEffectState::preserved});
                    }
                }
            }
        }

        // Pointer provenance and call effects are solved together: function
        // calls can forward an origin, and stores into class fields can feed a
        // later load in another method instance.
        std::vector<PointerSlot> class_field_slots;
        std::vector<PointerSlot> function_local_slots;
        bool pointer_state_changed = true;
        for (usize iteration = 0; pointer_state_changed && iteration < 256; ++iteration) {
            pointer_state_changed = false;
            for (const FunctionInstance& instance : program.function_instances) {
                const FunctionBody* body = instance.body();
                FunctionLifetimeEffects* summary = instance.id && instance.id.index() < table.summaries_.size()
                                                       ? &table.summaries_[instance.id.index()]
                                                       : nullptr;
                if (body == nullptr || summary == nullptr || !instance.signature) continue;
                const auto get_origin = [&](Value::ID value) -> PointerOriginSet {
                    if (!value || value.index() >= summary->value_pointer_origins.size()) return unknown_origin();
                    const Type* type = program.find_type(body->values[value.index()].type);
                    if (type == nullptr || !is_pointer_or_reference(*type)) {
                        PointerOriginSet none;
                        none.known = true;
                        return none;
                    }
                    const PointerOriginSet& origin = summary->value_pointer_origins[value.index()];
                    return origin.known ? origin : unknown_origin();
                };
                const auto find_place_origin = [&](Place::ID place_id) -> PointerOriginSet {
                    const Place* place = find_owned(body->places, place_id);
                    const Type* type = place == nullptr ? nullptr : program.find_type(place->type);
                    if (place == nullptr || type == nullptr || !is_pointer_or_reference(*type)) return known_no_origin();
                    if (!place->projections.empty() &&
                        std::holds_alternative<Place::TaggedPayloadProjection>(place->projections.back())) {
                        for (usize owner_index = 0; owner_index < body->places.size(); ++owner_index) {
                            const Place& owner = body->places[owner_index];
                            if (owner.storage != place->storage || place->projections.size() != owner.projections.size() + 1 ||
                                !has_prefix(owner.projections, place->projections)) continue;
                            const auto* projection = std::get_if<Place::TaggedPayloadProjection>(&place->projections.back());
                            if (projection != nullptr && owner_index < summary->owner_payload_origins.size() &&
                                projection->alternative_index < summary->owner_payload_origins[owner_index].size()) {
                                const PointerOriginSet& origin = summary->owner_payload_origins[owner_index][projection->alternative_index];
                                if (origin.known) return origin;
                            }
                        }
                    }
                    const auto key = pointer_slot_key(program, *body, place_id);
                    if (!key) return unknown_origin();
                    if (key->function == body->function) return find_slot_origin(function_local_slots, *key);
                    return find_slot_origin(class_field_slots, *key);
                };
                const auto find_callee = [&](FunctionInstance::ID id) -> const FunctionLifetimeEffects* {
                    return table.find(id);
                };
                const auto actual_origin = [&](const CallArgument* argument) -> PointerOriginSet {
                    if (argument == nullptr) return unknown_origin();
                    if (const auto* value = std::get_if<Value::ID>(argument)) return get_origin(*value);
                    const PlaceArgument& place_argument = std::get<PlaceArgument>(*argument);
                    const Place* place = find_owned(body->places, place_argument.place);
                    const Type* type = place == nullptr ? nullptr : program.find_type(place->type);
                    if (type != nullptr && is_class_object(*type)) {
                        PointerOrigin origin{.kind = PointerOrigin::Kind::class_object, .place = place_argument.place};
                        const Storage* storage = find_owned(body->storages, place->storage);
                        if (storage != nullptr && storage->parameter_index) {
                            origin.parameter_index = *storage->parameter_index;
                            if (origin.parameter_index.value() < body->parameter_bindings.size()) {
                                if (const auto* root_id = std::get_if<Place::ID>(&body->parameter_bindings[*origin.parameter_index])) {
                                    const Place* root = find_owned(body->places, *root_id);
                                    if (root != nullptr && root->storage == place->storage &&
                                        has_prefix(root->projections, place->projections)) {
                                        origin.path.assign(place->projections.begin() +
                                                               static_cast<std::ptrdiff_t>(root->projections.size()),
                                                           place->projections.end());
                                    }
                                }
                            }
                        }
                        PointerOriginSet set;
                        set.known = true;
                        set.origins.push_back(std::move(origin));
                        return set;
                    }
                    return unknown_origin();
                };
                const auto call_return_origin = [&](const FunctionInstance* callee, const std::optional<CallArgument>& receiver,
                                                    const std::vector<CallArgument>& arguments) -> PointerOriginSet {
                    if (callee == nullptr || !callee->signature) return unknown_origin();
                    const Type* return_type = nullptr;
                    if (const auto* ordinary = std::get_if<OrdinaryResultContract>(&callee->signature->contract)) {
                        return_type = program.find_type(ordinary->type);
                    }
                    if (return_type == nullptr || !is_pointer_or_reference(*return_type)) return known_no_origin();
                    if (callee->signature->c_linkage) {
                        for (usize index = 0; index < callee->signature->parameters.size(); ++index) {
                            const CallArgument* argument = nullptr;
                            if (receiver) {
                                argument = index == 0 ? &*receiver : (index - 1 < arguments.size() ? &arguments[index - 1] : nullptr);
                            } else if (index < arguments.size()) {
                                argument = &arguments[index];
                            }
                            if (argument != nullptr && origin_may_designate_class(actual_origin(argument))) return unknown_origin();
                        }
                        return known_origin(PointerOrigin::Kind::foreign_storage);
                    }
                    const FunctionLifetimeEffects* callee_effects = find_callee(callee->id);
                    if (callee_effects == nullptr || !callee_effects->body_available) return unknown_origin();
                    PointerOriginSet result = callee_effects->pointer_result_origins;
                    if (!result.known) return result;
                    PointerOriginSet substituted;
                    substituted.known = true;
                    if (result.contains_unknown) substituted.contains_unknown = true;
                    for (PointerOrigin origin : result.origins) {
                        if (origin.kind != PointerOrigin::Kind::formal_pointer &&
                            !(origin.kind == PointerOrigin::Kind::class_object && origin.parameter_index)) {
                            merge_pointer_origins(substituted, PointerOriginSet{true, false, {std::move(origin)}});
                            continue;
                        }
                        const CallArgument* argument = nullptr;
                        if (receiver) {
                            argument = origin.parameter_index.value() == 0
                                           ? &*receiver
                                           : (origin.parameter_index.value() - 1 < arguments.size()
                                                  ? &arguments[origin.parameter_index.value() - 1]
                                                  : nullptr);
                        } else if (origin.parameter_index.value() < arguments.size()) {
                            argument = &arguments[origin.parameter_index.value()];
                        }
                        PointerOriginSet actual = actual_origin(argument);
                        if (!actual.known || actual.contains_unknown) {
                            substituted.contains_unknown = true;
                            substituted.origins.clear();
                            break;
                        }
                        for (PointerOrigin actual_item : actual.origins) {
                            if (origin.kind == PointerOrigin::Kind::class_object && actual_item.kind == PointerOrigin::Kind::class_object) {
                                actual_item.path.insert(actual_item.path.end(), origin.path.begin(), origin.path.end());
                            }
                            merge_pointer_origins(substituted, PointerOriginSet{true, false, {std::move(actual_item)}});
                        }
                    }
                    return substituted;
                };
                for (usize parameter_index = 0; parameter_index < body->parameter_bindings.size(); ++parameter_index) {
                    const auto* incoming = std::get_if<Value::ID>(&body->parameter_bindings[parameter_index]);
                    if (incoming == nullptr || !*incoming || incoming->index() >= summary->value_pointer_origins.size() ||
                        parameter_index >= instance.signature->parameters.size()) continue;
                    const Type* type = program.find_type(instance.signature->parameters[parameter_index].type);
                    if (type == nullptr || !is_pointer_or_reference(*type)) continue;
                    PointerOriginSet formal;
                    formal.known = true;
                    formal.origins.push_back(PointerOrigin{.kind = PointerOrigin::Kind::formal_pointer,
                                                           .parameter_index = parameter_index});
                    pointer_state_changed = merge_pointer_origins(summary->value_pointer_origins[incoming->index()], formal) ||
                                            pointer_state_changed;
                }
                for (usize place_index = 0; place_index < body->places.size(); ++place_index) {
                    const Place& owner = body->places[place_index];
                    const Type* owner_type = program.find_type(owner.type);
                    if (owner_type == nullptr || owner_type->kind != TypeKind::tagged_result ||
                        place_index >= summary->owner_payload_origins.size()) continue;
                    for (const BasicBlock& block : body->blocks) {
                        for (const BasicBlock::Instruction& instruction : block.instructions) {
                            const auto* call = std::get_if<BasicBlock::Instruction::Call>(&instruction.operation);
                            if (call == nullptr || !call->result_destination || !same_designation(*call->result_destination,
                                                                                                  Place::ID{static_cast<u32>(place_index + 1)})) continue;
                            const FunctionInstance* callee = program.find_function_instance(call->callee);
                            const FunctionLifetimeEffects* callee_effects = callee == nullptr ? nullptr : find_callee(callee->id);
                            if (callee_effects == nullptr || callee_effects->tagged_result_payload_origins.size() != owner_type->result_alternatives.size()) {
                                for (usize alternative = 0; alternative < owner_type->result_alternatives.size(); ++alternative) {
                                    const Type* payload = program.find_type(owner_type->result_alternatives[alternative]);
                                    if (payload != nullptr && is_pointer_or_reference(*payload)) {
                                        pointer_state_changed = merge_pointer_origins(summary->owner_payload_origins[place_index][alternative],
                                                                                      unknown_origin()) || pointer_state_changed;
                                    }
                                }
                            } else {
                                for (usize alternative = 0; alternative < owner_type->result_alternatives.size(); ++alternative) {
                                    pointer_state_changed = merge_pointer_origins(summary->owner_payload_origins[place_index][alternative],
                                                                                  callee_effects->tagged_result_payload_origins[alternative]) ||
                                                            pointer_state_changed;
                                }
                            }
                        }
                    }
                }
                for (const BasicBlock& block : body->blocks) {
                    for (const BasicBlock::Instruction& instruction : block.instructions) {
                        const auto add_result = [&](Value::ID result_id, PointerOriginSet origin) {
                            if (!result_id || result_id.index() >= summary->value_pointer_origins.size()) return;
                            pointer_state_changed = merge_pointer_origins(summary->value_pointer_origins[result_id.index()], origin) ||
                                                    pointer_state_changed;
                        };
                        std::visit(
                            [&](const auto& operation) {
                                using Op = std::decay_t<decltype(operation)>;
                                if constexpr (std::is_same_v<Op, BasicBlock::Instruction::NullPointerConstant>) {
                                    add_result(operation.result, known_no_origin());
                                } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::StringConstant>) {
                                    add_result(operation.result, known_origin(PointerOrigin::Kind::scalar_object));
                                } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::AddressOf>) {
                                    const Place* source = find_owned(body->places, operation.source);
                                    const Type* source_type = source == nullptr ? nullptr : program.find_type(source->type);
                                    if (source_type != nullptr && is_class_object(*source_type)) {
                                        PointerOrigin origin{.kind = PointerOrigin::Kind::class_object, .place = operation.source};
                                        const Storage* storage = find_owned(body->storages, source->storage);
                                        if (storage != nullptr && storage->parameter_index) {
                                            origin.parameter_index = *storage->parameter_index;
                                            if (origin.parameter_index.value() < body->parameter_bindings.size()) {
                                                if (const auto* root_id = std::get_if<Place::ID>(&body->parameter_bindings[*origin.parameter_index])) {
                                                    const Place* root = find_owned(body->places, *root_id);
                                                    if (root != nullptr && root->storage == source->storage &&
                                                        has_prefix(root->projections, source->projections)) {
                                                        origin.path.assign(source->projections.begin() +
                                                                               static_cast<std::ptrdiff_t>(root->projections.size()),
                                                                           source->projections.end());
                                                    }
                                                }
                                            }
                                        }
                                        PointerOriginSet set;
                                        set.known = true;
                                        set.origins.push_back(std::move(origin));
                                        add_result(operation.result, std::move(set));
                                    } else {
                                        add_result(operation.result, known_origin(PointerOrigin::Kind::scalar_object));
                                    }
                                } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::ReferenceFromPointer>) {
                                    add_result(operation.result, get_origin(operation.pointer));
                                } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Cast>) {
                                    const Type* result_type = operation.result.index() < body->values.size()
                                                                  ? program.find_type(body->values[operation.result.index()].type)
                                                                  : nullptr;
                                    const Type* operand_type = operation.operand.index() < body->values.size()
                                                                   ? program.find_type(body->values[operation.operand.index()].type)
                                                                   : nullptr;
                                    if (result_type != nullptr && is_pointer_or_reference(*result_type)) {
                                        add_result(operation.result, operand_type != nullptr && is_pointer_or_reference(*operand_type)
                                                                         ? get_origin(operation.operand)
                                                                         : unknown_origin());
                                    }
                                } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::PointerOffset>) {
                                    add_result(operation.result, get_origin(operation.pointer));
                                } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Load>) {
                                    const Type* result_type = operation.result.index() < body->values.size()
                                                                  ? program.find_type(body->values[operation.result.index()].type)
                                                                  : nullptr;
                                    if (result_type != nullptr && is_pointer_or_reference(*result_type)) {
                                        add_result(operation.result, find_place_origin(operation.source));
                                    }
                                } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::LoadIndirect>) {
                                    const Type* result_type = operation.result.index() < body->values.size()
                                                                  ? program.find_type(body->values[operation.result.index()].type)
                                                                  : nullptr;
                                    if (result_type != nullptr && is_pointer_or_reference(*result_type)) {
                                        add_result(operation.result, unknown_origin());
                                    }
                                } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::Call>) {
                                    const FunctionInstance* callee = program.find_function_instance(operation.callee);
                                    const Type* result_type = operation.result && operation.result->index() < body->values.size()
                                                                  ? program.find_type(body->values[operation.result->index()].type)
                                                                  : nullptr;
                                    if (operation.result && result_type != nullptr && is_pointer_or_reference(*result_type)) {
                                        add_result(*operation.result, call_return_origin(callee, operation.receiver, operation.arguments));
                                    }
                                } else if constexpr (std::is_same_v<Op, BasicBlock::Instruction::MakeResultAlternative>) {
                                    if (!operation.result || operation.result.index() >= body->values.size() || !operation.payload) return;
                                    const Type* result_type = program.find_type(body->values[operation.result.index()].type);
                                    const Type* payload_type = result_type != nullptr && result_type->kind == TypeKind::tagged_result &&
                                                                       operation.alternative_index < result_type->result_alternatives.size()
                                                                   ? program.find_type(result_type->result_alternatives[operation.alternative_index])
                                                                   : nullptr;
                                    if (payload_type != nullptr && is_pointer_or_reference(*payload_type) &&
                                        operation.result.index() < summary->value_pointer_origins.size()) {
                                        auto& payload_origins = summary->tagged_value_payload_origins[operation.result.index()];
                                        pointer_state_changed = merge_pointer_origins(payload_origins[operation.alternative_index],
                                                                                      get_origin(*operation.payload)) || pointer_state_changed;
                                    }
                                }
                            },
                            instruction.operation);
                        if (const auto* store = std::get_if<BasicBlock::Instruction::Store>(&instruction.operation)) {
                            const Place* destination = find_owned(body->places, store->destination);
                            const Type* type = destination == nullptr ? nullptr : program.find_type(destination->type);
                            if (type != nullptr && is_pointer_or_reference(*type)) {
                                const auto key = pointer_slot_key(program, *body, store->destination);
                                if (key) {
                                    PointerSlot& slot = key->function == body->function
                                                            ? [&]() -> PointerSlot& {
                                                                  auto found = std::find_if(function_local_slots.begin(), function_local_slots.end(),
                                                                                            [&](const PointerSlot& item) { return item.key == *key; });
                                                                  if (found == function_local_slots.end()) {
                                                                      function_local_slots.push_back(PointerSlot{*key, {}});
                                                                      return function_local_slots.back();
                                                                  }
                                                                  return *found;
                                                              }()
                                                            : [&]() -> PointerSlot& {
                                                                  auto found = std::find_if(class_field_slots.begin(), class_field_slots.end(),
                                                                                            [&](const PointerSlot& item) { return item.key == *key; });
                                                                  if (found == class_field_slots.end()) {
                                                                      class_field_slots.push_back(PointerSlot{*key, {}});
                                                                      pointer_state_changed = true;
                                                                      return class_field_slots.back();
                                                                  }
                                                                  return *found;
                                                              }();
                                    pointer_state_changed = merge_pointer_origins(slot.origins, get_origin(store->value)) ||
                                                            pointer_state_changed;
                                }
                            }
                        }
                    }
                }
                for (const BasicBlock& block : body->blocks) {
                    if (const auto* returned = block.terminator.control
                                                   ? std::get_if<BasicBlock::Terminator::Return>(&*block.terminator.control)
                                                   : nullptr;
                        returned != nullptr && returned->value) {
                        const Value::ID value = *returned->value;
                        if (value && value.index() < body->values.size()) {
                            const Type* type = program.find_type(body->values[value.index()].type);
                            if (type != nullptr && is_pointer_or_reference(*type)) {
                                pointer_state_changed = merge_pointer_origins(summary->pointer_result_origins, get_origin(value)) ||
                                                        pointer_state_changed;
                            } else if (type != nullptr && type->kind == TypeKind::tagged_result &&
                                       value.index() < summary->tagged_value_payload_origins.size()) {
                                const auto& returned_payloads = summary->tagged_value_payload_origins[value.index()];
                                if (summary->tagged_result_payload_origins.size() == returned_payloads.size()) {
                                    for (usize alternative = 0; alternative < returned_payloads.size(); ++alternative) {
                                        pointer_state_changed = merge_pointer_origins(summary->tagged_result_payload_origins[alternative],
                                                                                      returned_payloads[alternative]) || pointer_state_changed;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        const bool pointer_origins_converged = !pointer_state_changed;

        // Object-place effects form a greatest fixed point over known bodies.
        // Direct destruction/relocation and unresolved responsibility operations
        // downgrade the affected formal paths; call edges propagate that result.
        bool effect_state_changed = true;
        for (usize iteration = 0; effect_state_changed && iteration < 256; ++iteration) {
            effect_state_changed = false;
            for (const FunctionInstance& instance : program.function_instances) {
                const FunctionBody* body = instance.body();
                FunctionLifetimeEffects* summary = instance.id && instance.id.index() < table.summaries_.size()
                                                       ? &table.summaries_[instance.id.index()]
                                                       : nullptr;
                if (body == nullptr || summary == nullptr || !instance.signature) continue;
                const auto degrade_place = [&](Place::ID affected, LifetimeEffectState lifetime,
                                               LifetimeEffectState responsibility) {
                    const Place* target = find_owned(body->places, affected);
                    if (target == nullptr) return;
                    const Storage* storage = find_owned(body->storages, target->storage);
                    if (storage == nullptr || !storage->parameter_index || *storage->parameter_index >= summary->parameters.size()) return;
                    ParameterLifetimeEffects& parameter = summary->parameters[*storage->parameter_index];
                    for (ObjectSubobjectLifetimeEffect& subobject : parameter.subobjects) {
                        if (has_prefix(target->projections, subobject.path) || has_prefix(subobject.path, target->projections)) {
                            effect_state_changed = merge_effect_state(subobject.lifetime, lifetime) ||
                                                   merge_effect_state(subobject.responsibility, responsibility) ||
                                                   effect_state_changed;
                        }
                    }
                };
                const auto mark_unknown_lifetime_effects = [&] {
                    for (ParameterLifetimeEffects& parameter : summary->parameters) {
                        for (ObjectSubobjectLifetimeEffect& effect : parameter.subobjects) {
                            effect_state_changed = merge_effect_state(effect.lifetime, LifetimeEffectState::unknown) ||
                                                   effect_state_changed;
                            effect_state_changed = merge_effect_state(effect.responsibility, LifetimeEffectState::unknown) ||
                                                   effect_state_changed;
                        }
                    }
                    for (usize index = 0; index < summary->pointer_parameter_preserved.size(); ++index) {
                        if (summary->pointer_parameter_preserved[index]) {
                            summary->pointer_parameter_preserved[index] = false;
                            summary->pointer_parameter_complete[index] = false;
                            effect_state_changed = true;
                        }
                    }
                };
                const auto record_indirect_expiry = [&](Place::ID object_id) {
                    const Place* object = find_owned(body->places, object_id);
                    const Type* object_type = object == nullptr ? nullptr : program.find_type(object->type);
                    if (object_type == nullptr || object_type->kind != TypeKind::class_type) return;
                    const Place* pointer_base = nullptr;
                    for (const Place& candidate : body->places) {
                        const Type* candidate_type = program.find_type(candidate.type);
                        if (candidate.storage == object->storage && candidate.projections.size() < object->projections.size() &&
                            has_prefix(candidate.projections, object->projections) && candidate_type != nullptr &&
                            (candidate_type->pointer_depth != 0 || candidate_type->reference_kind != ReferenceKind::none) &&
                            (pointer_base == nullptr || candidate.projections.size() > pointer_base->projections.size())) {
                            pointer_base = &candidate;
                        }
                    }
                    const auto pointer_key = pointer_base == nullptr
                                                 ? std::nullopt
                                                 : pointer_slot_key(program, *body, pointer_base->id);
                    const PointerOriginSet origins = !pointer_key
                                                         ? unknown_origin()
                                                         : pointer_key->function == body->function
                                                               ? find_slot_origin(function_local_slots, *pointer_key)
                                                               : find_slot_origin(class_field_slots, *pointer_key);
                    if (!origins.known || origins.contains_unknown) {
                        mark_unknown_lifetime_effects();
                        return;
                    }
                    for (const PointerOrigin& origin : origins.origins) {
                        if (origin.kind == PointerOrigin::Kind::unknown) {
                            mark_unknown_lifetime_effects();
                        } else if (origin.kind == PointerOrigin::Kind::formal_pointer && origin.parameter_index &&
                                   *origin.parameter_index < summary->pointer_parameter_preserved.size()) {
                            if (summary->pointer_parameter_preserved[*origin.parameter_index]) {
                                summary->pointer_parameter_preserved[*origin.parameter_index] = false;
                                summary->pointer_parameter_complete[*origin.parameter_index] = false;
                                effect_state_changed = true;
                            }
                        } else if (origin.kind == PointerOrigin::Kind::class_object && origin.parameter_index &&
                                   *origin.parameter_index < summary->parameters.size()) {
                            for (ObjectSubobjectLifetimeEffect& effect : summary->parameters[*origin.parameter_index].subobjects) {
                                if (has_prefix(origin.path, effect.path) || has_prefix(effect.path, origin.path)) {
                                    effect_state_changed = merge_effect_state(effect.lifetime, LifetimeEffectState::ended) ||
                                                           effect_state_changed;
                                    effect_state_changed = merge_effect_state(effect.responsibility, LifetimeEffectState::ended) ||
                                                           effect_state_changed;
                                }
                            }
                        }
                    }
                };
                for (const BasicBlock& block : body->blocks) {
                    for (const BasicBlock::Instruction& instruction : block.instructions) {
                        if (const auto* destroy = std::get_if<BasicBlock::Instruction::Destroy>(&instruction.operation)) {
                            if (!destroy->relocation_source_kind) {
                                degrade_place(destroy->object, LifetimeEffectState::ended, LifetimeEffectState::ended);
                            }
                        } else if (const auto* abandon = std::get_if<BasicBlock::Instruction::Abandon>(&instruction.operation)) {
                            degrade_place(abandon->object, LifetimeEffectState::ended, LifetimeEffectState::ended);
                        } else if (const auto* relocation =
                                       std::get_if<BasicBlock::Instruction::RelocateTemporaryReference>(&instruction.operation)) {
                            if (const auto* source = std::get_if<Place::ID>(&relocation->source)) {
                                if (relocation->source_kind != RelocationSourceKind::ordinary_indirect_designation) {
                                    degrade_place(*source, LifetimeEffectState::transferred, LifetimeEffectState::transferred);
                                }
                            } else {
                                const Value::ID source_value = std::get<Value::ID>(relocation->source);
                                if (summary->value_pointer_origins.size() > source_value.index()) {
                                    const PointerOriginSet& origins = summary->value_pointer_origins[source_value.index()];
                                    if (!origins.known || origins.contains_unknown) {
                                        for (ParameterLifetimeEffects& parameter : summary->parameters) {
                                            for (ObjectSubobjectLifetimeEffect& effect : parameter.subobjects) {
                                                effect_state_changed = merge_effect_state(effect.lifetime, LifetimeEffectState::unknown) ||
                                                                       effect_state_changed;
                                                effect_state_changed = merge_effect_state(effect.responsibility, LifetimeEffectState::unknown) ||
                                                                       effect_state_changed;
                                            }
                                        }
                                    } else {
                                        for (const PointerOrigin& origin : origins.origins) {
                                            if (origin.kind == PointerOrigin::Kind::class_object && origin.parameter_index &&
                                                *origin.parameter_index < summary->parameters.size()) {
                                                for (ObjectSubobjectLifetimeEffect& effect :
                                                     summary->parameters[*origin.parameter_index].subobjects) {
                                                    if (has_prefix(origin.path, effect.path) || has_prefix(effect.path, origin.path)) {
                                                        effect_state_changed = merge_effect_state(effect.lifetime, LifetimeEffectState::transferred) ||
                                                                               effect_state_changed;
                                                        effect_state_changed = merge_effect_state(effect.responsibility,
                                                                                                   LifetimeEffectState::transferred) ||
                                                                               effect_state_changed;
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        } else if (const auto* expiry =
                                       std::get_if<BasicBlock::Instruction::ExpireTemporaryReference>(&instruction.operation)) {
                            if (expiry->source_kind == RelocationSourceKind::ordinary_indirect_designation) {
                                record_indirect_expiry(expiry->object);
                            }
                        } else if (std::holds_alternative<BasicBlock::Instruction::BorrowTemporaryReference>(instruction.operation) ||
                                   std::holds_alternative<BasicBlock::Instruction::TransferResponsibility>(instruction.operation) ||
                                   std::holds_alternative<BasicBlock::Instruction::MoveConstruct>(instruction.operation)) {
                            // Until temporary-reference bearer transitions are
                            // modeled, a formal object they may originate from
                            // cannot receive a preserving summary.
                            for (ParameterLifetimeEffects& parameter : summary->parameters) {
                                for (ObjectSubobjectLifetimeEffect& effect : parameter.subobjects) {
                                    if (effect.lifetime == LifetimeEffectState::preserved ||
                                        effect.responsibility == LifetimeEffectState::preserved) {
                                        effect.lifetime = LifetimeEffectState::unknown;
                                        effect.responsibility = LifetimeEffectState::unknown;
                                        effect_state_changed = true;
                                    }
                                }
                            }
                        }
                        if (const auto* call = std::get_if<BasicBlock::Instruction::Call>(&instruction.operation)) {
                            const FunctionInstance* callee = program.find_function_instance(call->callee);
                            const FunctionLifetimeEffects* callee_effects = callee == nullptr ? nullptr : table.find(callee->id);
                            if (callee == nullptr || !callee->signature || callee_effects == nullptr || !callee_effects->body_available) {
                                std::vector<const CallArgument*> actuals;
                                if (call->receiver) actuals.push_back(&*call->receiver);
                                for (const CallArgument& argument : call->arguments) actuals.push_back(&argument);
                                for (const CallArgument* actual : actuals) {
                                    if (const auto* place_argument = std::get_if<PlaceArgument>(actual)) {
                                        degrade_place(place_argument->place, LifetimeEffectState::unknown,
                                                      LifetimeEffectState::unknown);
                                    }
                                }
                            } else {
                                for (usize parameter_index = 0; parameter_index < callee->signature->parameters.size(); ++parameter_index) {
                                    const CallArgument* actual = actual_argument(*call, parameter_index);
                                    if (actual == nullptr) continue;
                                    if (const auto* place_argument = std::get_if<PlaceArgument>(actual)) {
                                        const Place* actual_place = find_owned(body->places, place_argument->place);
                                        const Type* actual_type = actual_place == nullptr ? nullptr : program.find_type(actual_place->type);
                                        if (actual_type == nullptr || !is_class_object(*actual_type)) continue;
                                        const ParameterLifetimeEffects& formal_effect = parameter_index < callee_effects->parameters.size()
                                                                                          ? callee_effects->parameters[parameter_index]
                                                                                          : ParameterLifetimeEffects{};
                                        if (!formal_effect.preserves_all()) {
                                            if (formal_effect.subobjects.empty()) {
                                                degrade_place(place_argument->place, LifetimeEffectState::unknown,
                                                              LifetimeEffectState::unknown);
                                            } else {
                                                for (const ObjectSubobjectLifetimeEffect& effect : formal_effect.subobjects) {
                                                    Place::ID matching_place{};
                                                    for (const Place& candidate : body->places) {
                                                        if (candidate.storage == actual_place->storage &&
                                                            candidate.projections.size() == actual_place->projections.size() + effect.path.size() &&
                                                            has_prefix(actual_place->projections, candidate.projections) &&
                                                            std::equal(effect.path.begin(), effect.path.end(),
                                                                       candidate.projections.begin() +
                                                                           static_cast<std::ptrdiff_t>(actual_place->projections.size()))) {
                                                            matching_place = candidate.id;
                                                            break;
                                                        }
                                                    }
                                                    if (matching_place) {
                                                        degrade_place(matching_place, effect.lifetime, effect.responsibility);
                                                    } else if (effect.lifetime != LifetimeEffectState::preserved ||
                                                               effect.responsibility != LifetimeEffectState::preserved) {
                                                        degrade_place(place_argument->place, LifetimeEffectState::unknown,
                                                                      LifetimeEffectState::unknown);
                                                    }
                                                }
                                            }
                                        }
                                    } else {
                                        const Value::ID value = std::get<Value::ID>(*actual);
                                        if (!value || value.index() >= summary->value_pointer_origins.size()) continue;
                                        const PointerOriginSet& origins = summary->value_pointer_origins[value.index()];
                                        if (parameter_index < callee_effects->pointer_parameter_preserved.size() &&
                                            !callee_effects->pointer_parameter_preserved[parameter_index] &&
                                            origin_may_designate_class(origins)) {
                                            if (origins.known && !origins.contains_unknown) {
                                                for (const PointerOrigin& origin : origins.origins) {
                                                    if (origin.kind == PointerOrigin::Kind::class_object && origin.parameter_index &&
                                                        *origin.parameter_index < summary->parameters.size()) {
                                                        for (ObjectSubobjectLifetimeEffect& effect :
                                                             summary->parameters[*origin.parameter_index].subobjects) {
                                                            if (has_prefix(origin.path, effect.path) || has_prefix(effect.path, origin.path)) {
                                                                effect_state_changed = merge_effect_state(effect.lifetime,
                                                                                                           LifetimeEffectState::unknown) ||
                                                                                       effect_state_changed;
                                                                effect_state_changed = merge_effect_state(effect.responsibility,
                                                                                                           LifetimeEffectState::unknown) ||
                                                                                       effect_state_changed;
                                                            }
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                    if (block.terminator.control) {
                        if (const auto* constructor = std::get_if<BasicBlock::Terminator::ConstructorInvoke>(&*block.terminator.control)) {
                            const FunctionInstance* callee = program.find_function_instance(constructor->constructor);
                            const FunctionLifetimeEffects* callee_effects = callee == nullptr ? nullptr : table.find(callee->id);
                            if (callee == nullptr || !callee->signature || callee_effects == nullptr || !callee_effects->body_available) {
                                for (const CallArgument& argument : constructor->arguments) {
                                    if (const auto* place_argument = std::get_if<PlaceArgument>(&argument)) {
                                        degrade_place(place_argument->place, LifetimeEffectState::unknown,
                                                      LifetimeEffectState::unknown);
                                    }
                                }
                            } else {
                                for (usize parameter_index = 1; parameter_index < callee->signature->parameters.size(); ++parameter_index) {
                                    const CallArgument* actual = actual_argument(*constructor, parameter_index);
                                    if (actual == nullptr) continue;
                                    if (const auto* place_argument = std::get_if<PlaceArgument>(actual)) {
                                        if (parameter_index < callee_effects->parameters.size() &&
                                            !callee_effects->parameters[parameter_index].preserves_all()) {
                                            degrade_place(place_argument->place, LifetimeEffectState::unknown,
                                                          LifetimeEffectState::unknown);
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        table.converged_ = pointer_origins_converged && !effect_state_changed;
        if (!table.converged_) {
            for (FunctionLifetimeEffects& summary : table.summaries_) {
                summary.pointer_result_origins = unknown_origin();
                for (PointerOriginSet& origins : summary.value_pointer_origins) origins = unknown_origin();
                for (PointerOriginSet& origins : summary.tagged_result_payload_origins) origins = unknown_origin();
                for (auto& alternatives : summary.owner_payload_origins) {
                    for (PointerOriginSet& origins : alternatives) origins = unknown_origin();
                }
                for (auto& alternatives : summary.tagged_value_payload_origins) {
                    for (PointerOriginSet& origins : alternatives) origins = unknown_origin();
                }
                std::fill(summary.pointer_parameter_preserved.begin(), summary.pointer_parameter_preserved.end(), false);
                std::fill(summary.pointer_parameter_complete.begin(), summary.pointer_parameter_complete.end(), false);
                for (ParameterLifetimeEffects& parameter : summary.parameters) {
                    parameter.complete = false;
                    for (ObjectSubobjectLifetimeEffect& effect : parameter.subobjects) {
                        effect.lifetime = LifetimeEffectState::unknown;
                        effect.responsibility = LifetimeEffectState::unknown;
                    }
                }
            }
        }
        return table;
    }
} // namespace intermediate::ir
