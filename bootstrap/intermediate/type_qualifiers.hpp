#pragma once

namespace intermediate {

    enum class ObjectConstness { mutable_object, const_object };
    enum class AccessQualification { read_only, mutable_access };
    enum class BindingConstness { mutable_binding, const_binding };
    enum class ReferenceKind { none, ordinary, temporary };
    enum class TypeShape { scalar_or_array, slice };

    struct TypeQualifiers {
        ObjectConstness object_constness = ObjectConstness::mutable_object;
        AccessQualification access = AccessQualification::read_only;
        TypeShape shape = TypeShape::scalar_or_array;

        bool operator==(const TypeQualifiers&) const = default;

        constexpr bool object_is_const() const { return object_constness == ObjectConstness::const_object; }
        constexpr bool has_mutable_access() const { return access == AccessQualification::mutable_access; }
        constexpr bool is_slice() const { return shape == TypeShape::slice; }
    };

} // namespace intermediate
