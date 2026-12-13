#pragma once

#include "core/integer_type.hpp"
#include "intermediate/ast.hpp"

#include <limits>
#include <optional>

namespace intermediate {

    template <typename AST>
    std::optional<i64> evaluate_integer_constant(const AST& ast, Expr::ID expression);
    inline std::optional<u64> convert_case_constant(i64 value, const TypeSyntax& target) {
        if (target.builtin == core::BuiltinType::bool_type && target.pointer_depth == 0) {
            if (value == 0 || value == 1) {
                return static_cast<u64>(value);
            }
            return std::nullopt;
        }
        const auto integer_type = core::find_integer_type(target.builtin);
        if (!integer_type || target.pointer_depth != 0) {
            return std::nullopt;
        }
        const unsigned width = integer_type->bit_width;
        if (integer_type->is_signed) {
            const i64 minimum = width >= 64 ? std::numeric_limits<i64>::min() : -(i64{1} << (width - 1));
            const i64 maximum = width >= 64 ? std::numeric_limits<i64>::max() : (i64{1} << (width - 1)) - 1;
            if (value < minimum || value > maximum) {
                return std::nullopt;
            }
        } else {
            if (value < 0 || (width < 64 && static_cast<u64>(value) >= (u64{1} << width))) {
                return std::nullopt;
            }
        }
        return static_cast<u64>(value);
    }

} // namespace intermediate
