#pragma once

#include "core/types.hpp"

#include <array>
#include <limits>
#include <optional>
#include <string_view>

namespace core {

    struct IntegerType {
        std::string_view name;
        unsigned bit_width;
        bool is_signed;

        bool can_represent(u64 value) const noexcept {
            if (is_signed) {
                if (bit_width > 64) return true;
                const u64 maximum = bit_width == 64 ? static_cast<u64>(std::numeric_limits<i64>::max())
                                                     : (u64{1} << (bit_width - 1)) - 1;
                return value <= maximum;
            }
            if (bit_width >= 64) return true;
            return value <= (u64{1} << bit_width) - 1;
        }
    };

    inline bool can_represent_all_values(const IntegerType& source,
                                         const IntegerType& destination) noexcept {
        if (source.is_signed == destination.is_signed) {
            return destination.bit_width >= source.bit_width;
        }
        return !source.is_signed && destination.is_signed &&
               destination.bit_width > source.bit_width;
    }

    inline constexpr std::array integer_types{
        IntegerType{"i08", 8, true},
        IntegerType{"i16", 16, true},
        IntegerType{"i32", 32, true},
        IntegerType{"i64", 64, true},
        IntegerType{"i128", 128, true},
        IntegerType{"u08", 8, false},
        IntegerType{"u16", 16, false},
        IntegerType{"u32", 32, false},
        IntegerType{"u64", 64, false},
        IntegerType{"u128", 128, false},
        IntegerType{"usize", std::numeric_limits<usize>::digits, false},
        IntegerType{"ptrdiff", std::numeric_limits<ptrdiff>::digits + 1, true},
    };

    inline std::optional<IntegerType> find_integer_type(std::string_view name) noexcept {
        for (const auto& type : integer_types) {
            if (type.name == name) return type;
        }
        return std::nullopt;
    }

} // namespace core
