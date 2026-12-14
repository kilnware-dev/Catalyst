#include "intermediate/ir/canonical_type.hpp"

#include <algorithm>
#include <unordered_set>

namespace intermediate::ir {
    namespace {

        void combine(usize& seed, usize value) noexcept { seed ^= value + static_cast<usize>(0x9e3779b9) + (seed << 6) + (seed >> 2); }

        void hash_children(usize& seed, const std::vector<CanonicalTypeKey>& children) noexcept {
            combine(seed, children.size());
            for (const CanonicalTypeKey& child : children) {
                combine(seed, CanonicalTypeKey::Hash{}(child));
            }
        }

        bool contains_template_parameter(const CanonicalTypeKey& key) {
            if (key.kind == TypeKind::template_parameter) {
                return true;
            }
            const auto any_parameter = [&](const std::vector<CanonicalTypeKey>& children) {
                for (const CanonicalTypeKey& child : children) {
                    if (contains_template_parameter(child)) {
                        return true;
                    }
                }
                return false;
            };
            return any_parameter(key.type_arguments) || any_parameter(key.class_arguments) || any_parameter(key.result_alternatives);
        }

    } // namespace

    usize CanonicalTypeKey::Hash::operator()(const CanonicalTypeKey& key) const noexcept {
        usize result = static_cast<usize>(key.kind);
        combine(result, static_cast<usize>(key.builtin));
        combine(result, key.class_entity ? ClassEntity::ID::Hash{}(*key.class_entity) : 0);
        combine(result, key.intrinsic_type ? std::hash<IntrinsicTypeId>{}(*key.intrinsic_type) : 0);
        combine(result, key.template_parameter ? TemplateParameterId::Hash{}(*key.template_parameter) : 0);
        combine(result, key.pointer_depth);
        combine(result, static_cast<usize>(key.reference_kind));
        combine(result, static_cast<usize>(key.qualifiers.object_constness));
        combine(result, static_cast<usize>(key.qualifiers.access));
        combine(result, static_cast<usize>(key.qualifiers.shape));
        combine(result, key.array_extents.size());
        for (const usize extent : key.array_extents) {
            combine(result, extent);
        }
        hash_children(result, key.type_arguments);
        hash_children(result, key.class_arguments);
        hash_children(result, key.result_alternatives);
        return result;
    }

    usize CanonicalFunctionInstanceKey::Hash::operator()(const CanonicalFunctionInstanceKey& key) const noexcept {
        usize result = FunctionEntity::ID::Hash{}(key.entity);
        combine(result, key.primary_class ? ClassEntity::ID::Hash{}(*key.primary_class) : 0);
        combine(result, key.type_associated_owner ? CanonicalTypeKey::Hash{}(*key.type_associated_owner) : 0);
        combine(result, identifier<frontend::SourceFile>::Hash{}(key.definition_lookup.file));
        combine(result, key.definition_lookup.offset);
        hash_children(result, key.class_arguments);
        hash_children(result, key.template_arguments);
        return result;
    }

    std::optional<CanonicalTypeKey> canonical_type_key(const Program& program, Type::ID type_id) {
        std::unordered_set<Type::ID, Type::ID::Hash> active;
        const auto encode = [&](auto&& self, Type::ID current) -> std::optional<CanonicalTypeKey> {
            const Type* type = program.find_type(current);
            if (type == nullptr || !active.insert(current).second) {
                return std::nullopt;
            }

            CanonicalTypeKey result;
            result.kind = type->kind;
            result.builtin = type->builtin;
            result.intrinsic_type = type->intrinsic_type;
            result.template_parameter = type->template_parameter;
            result.pointer_depth = type->pointer_depth;
            result.reference_kind = type->reference_kind;
            result.qualifiers = type->qualifiers;
            result.array_extents = type->array_extents;

            const auto encode_children = [&](const std::vector<Type::ID>& children, std::vector<CanonicalTypeKey>& destination) {
                destination.reserve(children.size());
                for (const Type::ID child : children) {
                    const auto nested = self(self, child);
                    if (!nested) {
                        return false;
                    }
                    destination.push_back(*nested);
                }
                return true;
            };

            switch (type->kind) {
            case TypeKind::builtin:
            case TypeKind::null_pointer:
                break;
            case TypeKind::class_type: {
                if (!type->class_type) {
                    active.erase(current);
                    return std::nullopt;
                }
                const Class* class_record = program.find_class(*type->class_type);
                const Class* primary = class_record;
                if (class_record != nullptr && class_record->primary_template) {
                    primary = program.find_class(*class_record->primary_template);
                }
                if (primary == nullptr || !primary->semantic_entity) {
                    active.erase(current);
                    return std::nullopt;
                }
                result.class_entity = primary->semantic_entity;
                if (class_record != nullptr && class_record->primary_template &&
                    !encode_children(class_record->template_arguments, result.class_arguments)) {
                    active.erase(current);
                    return std::nullopt;
                }
                break;
            }
            case TypeKind::intrinsic:
                if (!type->intrinsic_type || !encode_children(type->type_arguments, result.type_arguments)) {
                    active.erase(current);
                    return std::nullopt;
                }
                break;
            case TypeKind::tagged_result:
                if (!encode_children(type->result_alternatives, result.result_alternatives)) {
                    active.erase(current);
                    return std::nullopt;
                }
                break;
            case TypeKind::template_parameter:
                if (!type->template_parameter) {
                    active.erase(current);
                    return std::nullopt;
                }
                break;
            case TypeKind::unresolved:
                active.erase(current);
                return std::nullopt;
            }

            active.erase(current);
            return result;
        };
        return encode(encode, type_id);
    }

    std::optional<CanonicalFunctionInstanceKey> canonical_function_instance_key(const Program& program, FunctionEntity::ID entity,
                                                                                ClassEntity::ID primary_class,
                                                                                std::span<const Type::ID> class_arguments,
                                                                                std::span<const Type::ID> template_arguments,
                                                                                LookupPoint definition_lookup,
                                                                                std::optional<Type::ID> type_associated_owner) {
        if (!entity || !definition_lookup.file) {
            return std::nullopt;
        }
        const bool has_class_entity = !primary_class || std::any_of(program.classes.begin(), program.classes.end(),
                                                                   [&](const Class& class_type) {
                                                                       return class_type.semantic_entity == primary_class;
                                                                   });
        if (!has_class_entity) {
            return std::nullopt;
        }

        CanonicalFunctionInstanceKey result;
        result.entity = entity;
        if (primary_class) {
            result.primary_class = primary_class;
        }
        if (type_associated_owner) {
            auto canonical_owner = canonical_type_key(program, *type_associated_owner);
            if (!canonical_owner || contains_template_parameter(*canonical_owner)) {
                return std::nullopt;
            }
            result.type_associated_owner = std::move(*canonical_owner);
        }
        result.definition_lookup = definition_lookup;
        const auto append = [&](std::span<const Type::ID> source, std::vector<CanonicalTypeKey>& destination) {
            destination.reserve(source.size());
            for (const Type::ID argument : source) {
                auto canonical = canonical_type_key(program, argument);
                if (!canonical || contains_template_parameter(*canonical)) {
                    return false;
                }
                destination.push_back(std::move(*canonical));
            }
            return true;
        };
        if (!append(class_arguments, result.class_arguments) || !append(template_arguments, result.template_arguments)) {
            return std::nullopt;
        }
        return result;
    }

} // namespace intermediate::ir
