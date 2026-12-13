#pragma once

#include "core/types.hpp"
#include "intermediate/type_qualifiers.hpp"

#include <array>
#include <optional>
#include <span>
#include <string_view>

namespace intermediate {

    enum class IntrinsicTypeId { initializer_list };

    enum class IntrinsicTypeLowering { sequence_descriptor };

    struct IntrinsicTypeFormPolicy {
        bool permits_qualifiers;
        bool permits_pointers;
        bool permits_arrays;
        bool permits_slices;
        bool permits_intrinsic_arguments;
    };

    struct IntrinsicTypeDescriptor {
        IntrinsicTypeId id;
        std::string_view name;
        usize argument_count;
        IntrinsicTypeFormPolicy type_form;
        bool accepts_braced_argument;
        bool sequence_elements_are_const;
        IntrinsicTypeLowering lowering;
    };

    inline constexpr std::array intrinsic_type_descriptors{IntrinsicTypeDescriptor{
        .id = IntrinsicTypeId::initializer_list,
        .name = "initializer_list",
        .argument_count = 1,
        .type_form = {.permits_qualifiers = false,
                      .permits_pointers = false,
                      .permits_arrays = false,
                      .permits_slices = false,
                      .permits_intrinsic_arguments = false},
        .accepts_braced_argument = true,
        .sequence_elements_are_const = true,
        .lowering = IntrinsicTypeLowering::sequence_descriptor,
    }};

    inline constexpr const IntrinsicTypeDescriptor* find_intrinsic_type(std::string_view name) {
        for (const IntrinsicTypeDescriptor& descriptor : intrinsic_type_descriptors) {
            if (descriptor.name == name) {
                return &descriptor;
            }
        }
        return nullptr;
    }

    inline constexpr const IntrinsicTypeDescriptor* find_intrinsic_type(IntrinsicTypeId id) {
        for (const IntrinsicTypeDescriptor& descriptor : intrinsic_type_descriptors) {
            if (descriptor.id == id) {
                return &descriptor;
            }
        }
        return nullptr;
    }

    inline constexpr bool valid_intrinsic_type_application(const IntrinsicTypeDescriptor& intrinsic, usize argument_count,
                                                           const TypeQualifiers& qualifiers, usize pointer_depth,
                                                           std::span<const usize> array_extents) {
        return argument_count == intrinsic.argument_count &&
               (intrinsic.type_form.permits_qualifiers || (!qualifiers.object_is_const() && !qualifiers.has_mutable_access())) &&
               (intrinsic.type_form.permits_pointers || pointer_depth == 0) && (intrinsic.type_form.permits_arrays || array_extents.empty()) &&
               (intrinsic.type_form.permits_slices || !qualifiers.is_slice());
    }

} // namespace intermediate
