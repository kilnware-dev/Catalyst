#pragma once

#include "intermediate/ir/program.hpp"

#include <expected>
#include <optional>
#include <span>
#include <variant>
#include <vector>

namespace intermediate::ir {

    enum class ExternalBuiltinType : u16 {
        void_type = 1,
        bool_type = 2,
        char_type = 3,
        wchar_type = 4,
        wwchar_type = 5,
        f32 = 6,
        f64 = 7,
        i08 = 8,
        i16 = 9,
        i32 = 10,
        i64 = 11,
        i128 = 12,
        u08 = 13,
        u16 = 14,
        u32 = 15,
        u64 = 16,
        u128 = 17,
    };

    struct ExternalBuiltinTypeDescriptor {
        ExternalBuiltinType type;
        bool operator==(const ExternalBuiltinTypeDescriptor&) const = default;
    };

    enum class ExternalTypeDecodeError : unsigned char {
        none,
        truncated,
        invalid_magic,
        unsupported_version,
        unknown_kind,
        unknown_builtin,
        trailing_data
    };

    struct ExternalTypeDecodeResult;

    // V1 deliberately describes only unqualified, non-derived builtins whose
    // semantic identity is independent of Program-local IDs and target layout.
    struct ExternalTypeDescriptor {
        static constexpr u16 format_version = 1;

        using Value = std::variant<ExternalBuiltinTypeDescriptor>;

        Value value;

        bool operator==(const ExternalTypeDescriptor&) const = default;

        struct Hash {
            usize operator()(const ExternalTypeDescriptor& descriptor) const noexcept;
        };

        enum class EncodeError : unsigned char { invalid_builtin };

        std::expected<std::vector<u08>, EncodeError> encode() const;
        static ExternalTypeDecodeResult decode(std::span<const u08> bytes);
    };

    struct ExternalTypeDecodeResult {
        std::optional<ExternalTypeDescriptor> descriptor;
        ExternalTypeDecodeError error = ExternalTypeDecodeError::none;

        explicit operator bool() const noexcept { return descriptor.has_value() && error == ExternalTypeDecodeError::none; }
    };

    enum class ExternalTypeUnknownReason : unsigned char {
        invalid_type_id,
        unresolved_type,
        class_entity_requires_external_identity,
        dependent_type,
        target_sized_builtin,
        unsupported_builtin,
        unsupported_type_form,
        unsupported_intrinsic,
        unsupported_tagged_result,
    };

    struct UnknownExternalTypeIdentity {
        ExternalTypeUnknownReason reason;
        bool operator==(const UnknownExternalTypeIdentity&) const = default;
    };

    using ExternalTypeIdentity = std::variant<ExternalTypeDescriptor, UnknownExternalTypeIdentity>;

    // This producer never substitutes a Program-local or source-spelling ID for
    // a stable external entity identity. Unsupported and incomplete forms stay Unknown.
    ExternalTypeIdentity external_type_identity(const Program& program, Type::ID type);

} // namespace intermediate::ir
