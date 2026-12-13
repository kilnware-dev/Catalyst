#pragma once

#include "intermediate/ir/program.hpp"

#include <span>

namespace intermediate::ir {

    struct CanonicalTypeKey {
        TypeKind kind = TypeKind::unresolved;
        core::BuiltinType builtin = core::BuiltinType::none;
        std::optional<ClassEntity::ID> class_entity;
        std::optional<IntrinsicTypeId> intrinsic_type;
        std::optional<TemplateParameterId> template_parameter;
        usize pointer_depth = 0;
        ReferenceKind reference_kind = ReferenceKind::none;
        TypeQualifiers qualifiers;
        std::vector<usize> array_extents;
        std::vector<CanonicalTypeKey> type_arguments;
        std::vector<CanonicalTypeKey> class_arguments;
        std::vector<CanonicalTypeKey> result_alternatives;

        bool operator==(const CanonicalTypeKey&) const = default;

        struct Hash {
            usize operator()(const CanonicalTypeKey& key) const noexcept;
        };
    };

    struct CanonicalFunctionInstanceKey {
        // This identity is scoped to one fixed source/entity session and definition lookup context.
        FunctionEntity::ID entity;
        ClassEntity::ID primary_class;
        std::vector<CanonicalTypeKey> class_arguments;
        std::vector<CanonicalTypeKey> template_arguments;
        LookupPoint definition_lookup;

        bool operator==(const CanonicalFunctionInstanceKey&) const = default;

        struct Hash {
            usize operator()(const CanonicalFunctionInstanceKey& key) const noexcept;
        };
    };

    // Returns no key for unresolved, recursive, or incomplete semantic types.
    std::optional<CanonicalTypeKey> canonical_type_key(const Program& program, Type::ID type);

    std::optional<CanonicalFunctionInstanceKey> canonical_function_instance_key(const Program& program, FunctionEntity::ID entity,
                                                                                ClassEntity::ID primary_class,
                                                                                std::span<const Type::ID> class_arguments,
                                                                                std::span<const Type::ID> template_arguments,
                                                                                LookupPoint definition_lookup);

} // namespace intermediate::ir
