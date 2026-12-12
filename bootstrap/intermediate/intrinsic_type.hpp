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

    struct IntrinsicTypeDescriptor {
        IntrinsicTypeId id;
        std::string_view name;
        usize argument_count;
        // @GPT : bunch of bools ? a) dynamic bitset is a thing, b) probably bad design
        bool permits_qualifiers;
        bool permits_pointers;
        bool permits_arrays;
        bool permits_slices;
        bool permits_intrinsic_arguments;
        bool accepts_braced_argument;
        bool elements_are_const;
        IntrinsicTypeLowering lowering;
    };

    inline constexpr std::array intrinsic_type_descriptors{
        // // @GPT : unreadable code
        IntrinsicTypeDescriptor{IntrinsicTypeId::initializer_list, "initializer_list", 1, false, false, false, false, false,
                                true, true, IntrinsicTypeLowering::sequence_descriptor}};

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
               (intrinsic.permits_qualifiers || (!qualifiers.object_is_const() && !qualifiers.has_mutable_access())) &&
               (intrinsic.permits_pointers || pointer_depth == 0) && (intrinsic.permits_arrays || array_extents.empty()) &&
               (intrinsic.permits_slices || !qualifiers.is_slice());
    }

} // namespace intermediate
