#pragma once

#include "core/types.hpp"

#include <array>
#include <optional>
#include <string_view>

namespace intermediate {

    enum class IntrinsicTypeId {
        initializer_list
    };

    enum class IntrinsicTypeLowering {
        sequence_descriptor
    };

    struct IntrinsicTypeDescriptor {
        IntrinsicTypeId id;
        std::string_view name;
        usize argument_count;
        bool permits_qualifiers;
        bool permits_pointers;
        bool permits_intrinsic_arguments;
        bool accepts_braced_argument;
        bool elements_are_const;
        IntrinsicTypeLowering lowering;
    };

    inline constexpr std::array intrinsic_type_descriptors{
        IntrinsicTypeDescriptor{
            IntrinsicTypeId::initializer_list,
            "initializer_list",
            1,
            false,
            false,
            false,
            true,
            true,
            IntrinsicTypeLowering::sequence_descriptor
        }
    };

    inline constexpr const IntrinsicTypeDescriptor* find_intrinsic_type(std::string_view name) {
        for (const IntrinsicTypeDescriptor& descriptor : intrinsic_type_descriptors) {
            if (descriptor.name == name) return &descriptor;
        }
        return nullptr;
    }

    inline constexpr const IntrinsicTypeDescriptor* find_intrinsic_type(IntrinsicTypeId id) {
        for (const IntrinsicTypeDescriptor& descriptor : intrinsic_type_descriptors) {
            if (descriptor.id == id) return &descriptor;
        }
        return nullptr;
    }

} // namespace intermediate
