#pragma once

#include "core/builtin_type.hpp"

#include <array>
#include <limits>
#include <optional>

namespace core {

    struct IntegerType {
        BuiltinType id;
        unsigned bit_width;
        bool is_signed;

        bool can_represent(u64 value) const noexcept {
            if (is_signed) {
                if (bit_width > 64) {
                    return true;
                }
                const u64 maximum = bit_width == 64 ? static_cast<u64>(std::numeric_limits<i64>::max()) : (u64{1} << (bit_width - 1)) - 1;
                return value <= maximum;
            }
            if (bit_width >= 64) {
                return true;
            }
            return value <= (u64{1} << bit_width) - 1;
        }
    };

    inline bool can_represent_all_values(const IntegerType& source, const IntegerType& destination) noexcept {
        if (source.is_signed == destination.is_signed) {
            return destination.bit_width >= source.bit_width;
        }
        return !source.is_signed && destination.is_signed && destination.bit_width > source.bit_width;
    }

    inline constexpr std::array integer_types{
        IntegerType{BuiltinType::i08, 8, true},
        IntegerType{BuiltinType::i16, 16, true},
        IntegerType{BuiltinType::i32, 32, true},
        IntegerType{BuiltinType::i64, 64, true},
        IntegerType{BuiltinType::i128, 128, true},
        IntegerType{BuiltinType::u08, 8, false},
        IntegerType{BuiltinType::u16, 16, false},
        IntegerType{BuiltinType::u32, 32, false},
        IntegerType{BuiltinType::u64, 64, false},
        IntegerType{BuiltinType::u128, 128, false},
        IntegerType{BuiltinType::usize, std::numeric_limits<usize>::digits, false},
        IntegerType{BuiltinType::ptrdiff, std::numeric_limits<ptrdiff>::digits + 1, true},
    };

    inline std::optional<IntegerType> find_integer_type(BuiltinType id) noexcept {
        for (const auto& type : integer_types) {
            if (type.id == id) {
                return type;
            }
        }
        return std::nullopt;
    }

    inline bool is_zero_constructible_scalar(BuiltinType id) noexcept {
        return id == BuiltinType::bool_type || id == BuiltinType::char_type || id == BuiltinType::wchar_type ||
               id == BuiltinType::wwchar_type || id == BuiltinType::f32 || id == BuiltinType::f64 ||
               find_integer_type(id).has_value();
    }

} // namespace core
