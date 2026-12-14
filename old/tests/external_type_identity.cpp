#include "intermediate/ir/external_type_identity.hpp"

#include <array>
#include <iostream>
#include <string_view>

namespace {

    using namespace intermediate::ir;

    bool require(bool condition, std::string_view message) {
        if (!condition) {
            std::cerr << message << '\n';
            return false;
        }
        return true;
    }

    Type::ID add_builtin(Program& program, core::BuiltinType builtin, intermediate::TypeQualifiers qualifiers = {}) {
        Type type;
        type.kind = TypeKind::builtin;
        type.builtin = builtin;
        type.qualifiers = qualifiers;
        return program.intern_type(std::move(type));
    }

    std::optional<ExternalTypeDescriptor> descriptor_for(const Program& program, Type::ID type) {
        const ExternalTypeIdentity result = external_type_identity(program, type);
        const auto* descriptor = std::get_if<ExternalTypeDescriptor>(&result);
        return descriptor == nullptr ? std::nullopt : std::optional<ExternalTypeDescriptor>{*descriptor};
    }

} // namespace

int main() {
    Program first;
    const Type::ID first_i32 = add_builtin(first, core::BuiltinType::i32);

    Program reallocated;
    add_builtin(reallocated, core::BuiltinType::u08);
    add_builtin(reallocated, core::BuiltinType::f64);
    const Type::ID second_i32 = add_builtin(reallocated, core::BuiltinType::i32);
    const auto first_identity = descriptor_for(first, first_i32);
    const auto second_identity = descriptor_for(reallocated, second_i32);
    if (!require(first_identity.has_value() && second_identity.has_value() && *first_identity == *second_identity,
                 "builtin identity must not depend on Program-local type allocation order")) {
        return 1;
    }
    if (!require(ExternalTypeDescriptor::Hash{}(*first_identity) == ExternalTypeDescriptor::Hash{}(*second_identity),
                 "equal external type identities must hash equally")) {
        return 1;
    }

    const auto encoded = first_identity->encode();
    if (!require(encoded.has_value() && *encoded == std::vector<u08>{0x43, 0x42, 0x54, 0x59, 0x01, 0x00, 0x01, 0x0a, 0x00},
                 "a supported builtin identity must use the documented stable wire codes")) {
        return 1;
    }
    const auto decoded = ExternalTypeDescriptor::decode(*encoded);
    if (!require(decoded && decoded.descriptor == first_identity && decoded.descriptor->encode() == encoded,
                 "the versioned builtin encoding must round-trip deterministically")) {
        return 1;
    }

    constexpr std::array supported_builtins{core::BuiltinType::void_type,  core::BuiltinType::bool_type,   core::BuiltinType::char_type,
                                            core::BuiltinType::wchar_type, core::BuiltinType::wwchar_type, core::BuiltinType::f32,
                                            core::BuiltinType::f64,        core::BuiltinType::i08,         core::BuiltinType::i16,
                                            core::BuiltinType::i32,        core::BuiltinType::i64,         core::BuiltinType::i128,
                                            core::BuiltinType::u08,        core::BuiltinType::u16,         core::BuiltinType::u32,
                                            core::BuiltinType::u64,        core::BuiltinType::u128};
    for (const core::BuiltinType builtin : supported_builtins) {
        Program program;
        const auto identity = descriptor_for(program, add_builtin(program, builtin));
        if (!require(identity.has_value(), "each fixed-width builtin must have an external identity")) {
            return 1;
        }
        const auto bytes = identity->encode();
        if (!require(bytes.has_value() && ExternalTypeDescriptor::decode(*bytes), "each fixed-width builtin encoding must decode")) {
            return 1;
        }
    }

    Program unsupported;
    const Type::ID i64 = add_builtin(unsupported, core::BuiltinType::i64);
    const Type::ID usize = add_builtin(unsupported, core::BuiltinType::usize);
    const Type::ID ptrdiff = add_builtin(unsupported, core::BuiltinType::ptrdiff);
    const Type::ID qualified =
        add_builtin(unsupported, core::BuiltinType::i32,
                    intermediate::TypeQualifiers{intermediate::ObjectConstness::const_object, intermediate::AccessQualification::read_only,
                                                 intermediate::TypeShape::scalar_or_array});
    Type pointer_type;
    pointer_type.kind = TypeKind::builtin;
    pointer_type.builtin = core::BuiltinType::i32;
    pointer_type.pointer_depth = 1;
    const Type::ID pointer = unsupported.intern_type(std::move(pointer_type));
    Type class_type;
    class_type.kind = TypeKind::class_type;
    class_type.class_type = Class::ID{1};
    const Type::ID class_id = unsupported.intern_type(std::move(class_type));
    Type dependent_type;
    dependent_type.kind = TypeKind::template_parameter;
    dependent_type.template_parameter = intermediate::TemplateParameterId{1};
    const Type::ID dependent = unsupported.intern_type(std::move(dependent_type));
    Type intrinsic_type;
    intrinsic_type.kind = TypeKind::intrinsic;
    intrinsic_type.intrinsic_type = intermediate::IntrinsicTypeId::initializer_list;
    const Type::ID intrinsic = unsupported.intern_type(std::move(intrinsic_type));
    Type tagged_result;
    tagged_result.kind = TypeKind::tagged_result;
    tagged_result.result_alternatives.push_back(i64);
    const Type::ID tagged = unsupported.intern_type(std::move(tagged_result));
    const auto reason_is = [&](Type::ID type, ExternalTypeUnknownReason reason) {
        const ExternalTypeIdentity identity = external_type_identity(unsupported, type);
        const auto* unknown = std::get_if<UnknownExternalTypeIdentity>(&identity);
        return unknown != nullptr && unknown->reason == reason;
    };
    if (!require(reason_is(usize, ExternalTypeUnknownReason::target_sized_builtin) &&
                     reason_is(ptrdiff, ExternalTypeUnknownReason::target_sized_builtin) &&
                     reason_is(qualified, ExternalTypeUnknownReason::unsupported_type_form) &&
                     reason_is(pointer, ExternalTypeUnknownReason::unsupported_type_form) &&
                     reason_is(class_id, ExternalTypeUnknownReason::class_entity_requires_external_identity) &&
                     reason_is(dependent, ExternalTypeUnknownReason::dependent_type) &&
                     reason_is(intrinsic, ExternalTypeUnknownReason::unsupported_intrinsic) &&
                     reason_is(tagged, ExternalTypeUnknownReason::unsupported_tagged_result) &&
                     reason_is(Type::ID{}, ExternalTypeUnknownReason::invalid_type_id),
                 "unproven, target-sized, or lossy forms must remain explicitly Unknown")) {
        return 1;
    }
    const auto i64_identity = descriptor_for(unsupported, i64);
    if (!require(i64_identity.has_value() && *i64_identity != *first_identity && i64_identity->encode() != encoded,
                 "different fixed-width builtin types must have distinct full identities and encodings")) {
        return 1;
    }
    if (!require(ExternalTypeIdentity{*first_identity} != external_type_identity(unsupported, class_id),
                 "Unknown must never compare equal to a supported semantic type identity")) {
        return 1;
    }

    const auto decode_error = [](std::vector<u08> bytes) { return ExternalTypeDescriptor::decode(bytes).error; };
    std::vector<u08> malformed = *encoded;
    malformed[0] = 0;
    if (!require(decode_error(malformed) == ExternalTypeDecodeError::invalid_magic, "serialization must reject an invalid magic header")) {
        return 1;
    }
    malformed = *encoded;
    malformed[4] = 2;
    if (!require(decode_error(malformed) == ExternalTypeDecodeError::unsupported_version,
                 "serialization must reject an unknown descriptor version")) {
        return 1;
    }
    malformed = *encoded;
    malformed[6] = 9;
    if (!require(decode_error(malformed) == ExternalTypeDecodeError::unknown_kind, "serialization must reject an unknown type kind")) {
        return 1;
    }
    malformed = *encoded;
    malformed[7] = 0xff;
    malformed[8] = 0xff;
    if (!require(decode_error(malformed) == ExternalTypeDecodeError::unknown_builtin, "serialization must reject an unknown builtin discriminator")) {
        return 1;
    }
    malformed = *encoded;
    malformed.push_back(0);
    if (!require(decode_error(malformed) == ExternalTypeDecodeError::trailing_data, "serialization must reject trailing bytes")) {
        return 1;
    }
    malformed = *encoded;
    malformed.pop_back();
    if (!require(decode_error(malformed) == ExternalTypeDecodeError::truncated, "serialization must reject truncated descriptors")) {
        return 1;
    }

    ExternalTypeDescriptor invalid{ExternalBuiltinTypeDescriptor{static_cast<ExternalBuiltinType>(0xffff)}};
    return require(!invalid.encode(), "serialization must reject an invalid in-memory builtin discriminator") ? 0 : 1;
}
