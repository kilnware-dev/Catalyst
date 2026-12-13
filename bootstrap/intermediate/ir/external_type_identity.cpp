#include "intermediate/ir/external_type_identity.hpp"

#include <algorithm>
#include <array>
#include <type_traits>

namespace intermediate::ir {
    namespace {

        constexpr std::array<u08, 4> magic{0x43, 0x42, 0x54, 0x59};
        constexpr usize encoded_size = magic.size() + 2 + 1 + 2;
        constexpr u08 builtin_kind = 1;

        struct BuiltinMapping {
            core::BuiltinType source;
            ExternalBuiltinType identity;
            u16 code;
        };

        constexpr std::array builtin_mappings{
            BuiltinMapping{core::BuiltinType::void_type, ExternalBuiltinType::void_type, 1},
            BuiltinMapping{core::BuiltinType::bool_type, ExternalBuiltinType::bool_type, 2},
            BuiltinMapping{core::BuiltinType::char_type, ExternalBuiltinType::char_type, 3},
            BuiltinMapping{core::BuiltinType::wchar_type, ExternalBuiltinType::wchar_type, 4},
            BuiltinMapping{core::BuiltinType::wwchar_type, ExternalBuiltinType::wwchar_type, 5},
            BuiltinMapping{core::BuiltinType::f32, ExternalBuiltinType::f32, 6},
            BuiltinMapping{core::BuiltinType::f64, ExternalBuiltinType::f64, 7},
            BuiltinMapping{core::BuiltinType::i08, ExternalBuiltinType::i08, 8},
            BuiltinMapping{core::BuiltinType::i16, ExternalBuiltinType::i16, 9},
            BuiltinMapping{core::BuiltinType::i32, ExternalBuiltinType::i32, 10},
            BuiltinMapping{core::BuiltinType::i64, ExternalBuiltinType::i64, 11},
            BuiltinMapping{core::BuiltinType::i128, ExternalBuiltinType::i128, 12},
            BuiltinMapping{core::BuiltinType::u08, ExternalBuiltinType::u08, 13},
            BuiltinMapping{core::BuiltinType::u16, ExternalBuiltinType::u16, 14},
            BuiltinMapping{core::BuiltinType::u32, ExternalBuiltinType::u32, 15},
            BuiltinMapping{core::BuiltinType::u64, ExternalBuiltinType::u64, 16},
            BuiltinMapping{core::BuiltinType::u128, ExternalBuiltinType::u128, 17},
        };

        std::optional<u16> wire_code(ExternalBuiltinType type) noexcept {
            for (const BuiltinMapping mapping : builtin_mappings) {
                if (mapping.identity == type) {
                    return mapping.code;
                }
            }
            return std::nullopt;
        }

        std::optional<ExternalBuiltinType> builtin_from_wire_code(u16 code) noexcept {
            for (const BuiltinMapping mapping : builtin_mappings) {
                if (mapping.code == code) {
                    return mapping.identity;
                }
            }
            return std::nullopt;
        }

        std::optional<ExternalBuiltinType> external_builtin_type(core::BuiltinType type) noexcept {
            for (const BuiltinMapping mapping : builtin_mappings) {
                if (mapping.source == type) {
                    return mapping.identity;
                }
            }
            return std::nullopt;
        }

        u16 read_u16(std::span<const u08> bytes, usize offset) noexcept {
            return static_cast<u16>(bytes[offset]) | static_cast<u16>(static_cast<u16>(bytes[offset + 1]) << 8);
        }

        void append_u16(std::vector<u08>& bytes, u16 value) {
            bytes.push_back(static_cast<u08>(value & 0x00ff));
            bytes.push_back(static_cast<u08>((value >> 8) & 0x00ff));
        }

    } // namespace

    usize ExternalTypeDescriptor::Hash::operator()(const ExternalTypeDescriptor& descriptor) const noexcept {
        return std::visit(
            [](const auto& value) {
                using Value = std::remove_cvref_t<decltype(value)>;
                if constexpr (std::is_same_v<Value, ExternalBuiltinTypeDescriptor>) {
                    return static_cast<usize>(wire_code(value.type).value_or(0));
                }
                return usize{};
            },
            descriptor.value);
    }

    std::expected<std::vector<u08>, ExternalTypeDescriptor::EncodeError> ExternalTypeDescriptor::encode() const {
        const auto* builtin = std::get_if<ExternalBuiltinTypeDescriptor>(&value);
        if (builtin == nullptr) {
            return std::unexpected(EncodeError::invalid_builtin);
        }
        const auto code = wire_code(builtin->type);
        if (!code) {
            return std::unexpected(EncodeError::invalid_builtin);
        }

        std::vector<u08> bytes;
        bytes.reserve(encoded_size);
        bytes.insert(bytes.end(), magic.begin(), magic.end());
        append_u16(bytes, format_version);
        bytes.push_back(builtin_kind);
        append_u16(bytes, *code);
        return bytes;
    }

    ExternalTypeDecodeResult ExternalTypeDescriptor::decode(std::span<const u08> bytes) {
        if (bytes.size() < encoded_size) {
            return {{}, ExternalTypeDecodeError::truncated};
        }
        if (!std::equal(magic.begin(), magic.end(), bytes.begin())) {
            return {{}, ExternalTypeDecodeError::invalid_magic};
        }
        if (read_u16(bytes, magic.size()) != format_version) {
            return {{}, ExternalTypeDecodeError::unsupported_version};
        }
        if (bytes[magic.size() + 2] != builtin_kind) {
            return {{}, ExternalTypeDecodeError::unknown_kind};
        }
        const auto builtin = builtin_from_wire_code(read_u16(bytes, magic.size() + 3));
        if (!builtin) {
            return {{}, ExternalTypeDecodeError::unknown_builtin};
        }
        if (bytes.size() != encoded_size) {
            return {{}, ExternalTypeDecodeError::trailing_data};
        }
        return {ExternalTypeDescriptor{ExternalBuiltinTypeDescriptor{*builtin}}, ExternalTypeDecodeError::none};
    }

    ExternalTypeIdentity external_type_identity(const Program& program, Type::ID type_id) {
        const Type* type = program.find_type(type_id);
        if (type == nullptr) {
            return UnknownExternalTypeIdentity{ExternalTypeUnknownReason::invalid_type_id};
        }
        switch (type->kind) {
        case TypeKind::unresolved:
            return UnknownExternalTypeIdentity{ExternalTypeUnknownReason::unresolved_type};
        case TypeKind::null_pointer:
            return UnknownExternalTypeIdentity{ExternalTypeUnknownReason::unsupported_type_form};
        case TypeKind::template_parameter:
            return UnknownExternalTypeIdentity{ExternalTypeUnknownReason::dependent_type};
        case TypeKind::class_type:
            return UnknownExternalTypeIdentity{ExternalTypeUnknownReason::class_entity_requires_external_identity};
        case TypeKind::intrinsic:
            return UnknownExternalTypeIdentity{ExternalTypeUnknownReason::unsupported_intrinsic};
        case TypeKind::tagged_result:
            return UnknownExternalTypeIdentity{ExternalTypeUnknownReason::unsupported_tagged_result};
        case TypeKind::builtin:
            break;
        }

        if (type->builtin == core::BuiltinType::usize || type->builtin == core::BuiltinType::ptrdiff) {
            return UnknownExternalTypeIdentity{ExternalTypeUnknownReason::target_sized_builtin};
        }
        if (type->pointer_depth != 0 || type->reference_kind != ReferenceKind::none || !type->array_extents.empty() ||
            type->qualifiers != TypeQualifiers{} || !type->type_arguments.empty() || !type->result_alternatives.empty() || type->class_type ||
            type->intrinsic_type || type->template_parameter) {
            return UnknownExternalTypeIdentity{ExternalTypeUnknownReason::unsupported_type_form};
        }
        const auto builtin = external_builtin_type(type->builtin);
        if (!builtin) {
            return UnknownExternalTypeIdentity{ExternalTypeUnknownReason::unsupported_builtin};
        }
        return ExternalTypeDescriptor{ExternalBuiltinTypeDescriptor{*builtin}};
    }

} // namespace intermediate::ir
