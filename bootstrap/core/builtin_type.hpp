#pragma once

#include "core/types.hpp"

#include <array>
#include <string_view>

namespace core {

    enum class BuiltinType {
        none,
        void_type,
        bool_type,
        char_type,
        wchar_type,
        wwchar_type,
        f32,
        f64,
        i08,
        i16,
        i32,
        i64,
        i128,
        u08,
        u16,
        u32,
        u64,
        u128,
        usize,
        ptrdiff
    };

    inline constexpr std::array<std::string_view, static_cast<usize>(BuiltinType::ptrdiff) + 1> builtin_type_names{
        "",    "void", "bool", "char", "wchar", "wwchar", "f32", "f64",  "i08",   "i16",
        "i32", "i64",  "i128", "u08",  "u16",   "u32",    "u64", "u128", "usize", "ptrdiff"};

    inline constexpr std::string_view builtin_type_name(BuiltinType type) noexcept {
        return builtin_type_names[static_cast<usize>(type)];
    }

    inline constexpr BuiltinType find_builtin_type(std::string_view name) noexcept {
        for (usize index = 1; index < builtin_type_names.size(); ++index) {
            if (builtin_type_names[index] == name) {
                return static_cast<BuiltinType>(index);
            }
        }
        return BuiltinType::none;
    }

} // namespace core
