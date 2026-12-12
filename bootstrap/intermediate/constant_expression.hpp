#pragma once

#include "core/integer_type.hpp"
#include "intermediate/expr/binary.hpp"
#include "intermediate/expr/conditional.hpp"
#include "intermediate/expr/integer.hpp"
#include "intermediate/expr/unary.hpp"

#include <limits>
#include <optional>

namespace intermediate {

    template <typename AST>
    std::optional<i64> evaluate_integer_constant(const AST& ast, Expr::ID expression) {
        if (ast.template is<IntegerExpr>(expression)) {
            const u64 value = ast.template get<IntegerExpr>(expression).value;
            if (value > static_cast<u64>(std::numeric_limits<i64>::max())) {
                return std::nullopt;
            }
            return static_cast<i64>(value);
        }
        if (ast.template is<BooleanExpr>(expression)) {
            return ast.template get<BooleanExpr>(expression).value ? 1 : 0;
        }
        if (ast.template is<UnaryExpr>(expression)) {
            const UnaryExpr& unary = ast.template get<UnaryExpr>(expression);
            if (unary.operation == frontend::Token::Kind::punc_minus && ast.template is<IntegerExpr>(unary.operand) &&
                ast.template get<IntegerExpr>(unary.operand).value ==
                    static_cast<u64>(std::numeric_limits<i64>::max()) + 1) {
                return std::numeric_limits<i64>::min();
            }
            const auto operand = evaluate_integer_constant(ast, unary.operand);
            if (!operand) {
                return std::nullopt;
            }
            // @GPT : usings always go first
            using Kind = frontend::Token::Kind;
            // @GPT : what is this constexpr shit. just do it at runtime at this point like this is overcomplicated and hardcoded
            switch (unary.operation) {
            case Kind::punc_plus:
                return *operand;
            case Kind::punc_minus:
                if (*operand == std::numeric_limits<i64>::min()) {
                    return std::nullopt;
                }
                return -*operand;
            case Kind::punc_tilde:
                return ~*operand;
            case Kind::punc_exclamation:
                return *operand == 0 ? 1 : 0;
            default:
                return std::nullopt;
            }
        }
        // @GPT : is there a way to get rid of template here? its very unreadable
        if (ast.template is<BinaryExpr>(expression)) {
            const BinaryExpr& binary = ast.template get<BinaryExpr>(expression);
            const auto left = evaluate_integer_constant(ast, binary.left);
            using Kind = frontend::Token::Kind;
            if (!left) {
                return std::nullopt;
            }
            if (binary.operation == Kind::punc_ampersandampersand && *left == 0) {
                return 0;
            }
            if (binary.operation == Kind::punc_pipepipe && *left != 0) {
                return 1;
            }
            const auto right = evaluate_integer_constant(ast, binary.right);
            if (!left || !right) {
                return std::nullopt;
            }
            const i64 minimum = std::numeric_limits<i64>::min();
            const i64 maximum = std::numeric_limits<i64>::max();
            switch (binary.operation) {
            case Kind::punc_plus:
                if ((*right > 0 && *left > maximum - *right) || (*right < 0 && *left < minimum - *right)) {
                    return std::nullopt;
                }
                return *left + *right;
            case Kind::punc_minus:
                if ((*right < 0 && *left > maximum + *right) || (*right > 0 && *left < minimum + *right)) {
                    return std::nullopt;
                }
                return *left - *right;
            case Kind::punc_star:
                if (*left != 0 && *right != 0) {
                    if ((*left == -1 && *right == minimum) || (*right == -1 && *left == minimum)) {
                        return std::nullopt;
                    }
                    if (*left > 0) {
                        if ((*right > 0 && *left > maximum / *right) || (*right < 0 && *right < minimum / *left)) {
                            return std::nullopt;
                        }
                    } else if ((*right > 0 && *left < minimum / *right) || (*right < 0 && *left < maximum / *right)) {
                        return std::nullopt;
                    }
                }
                return *left * *right;
            case Kind::punc_slash:
                if (*right == 0 || (*left == minimum && *right == -1)) {
                    return std::nullopt;
                }
                return *left / *right;
            case Kind::punc_percent:
                if (*right == 0 || (*left == minimum && *right == -1)) {
                    return std::nullopt;
                }
                return *left % *right;
            case Kind::punc_ampersand:
                return *left & *right;
            case Kind::punc_pipe:
                return *left | *right;
            case Kind::punc_caret:
                return *left ^ *right;
            case Kind::punc_lchevron_lchevron: {
                if (*left < 0 || *right < 0 || *right >= 64) {
                    return std::nullopt;
                }
                const unsigned shift = static_cast<unsigned>(*right);
                if (*left > (maximum >> shift)) {
                    return std::nullopt;
                }
                return *left << shift;
            }
            case Kind::punc_rchevron_rchevron:
                if (*left < 0 || *right < 0 || *right >= 64) {
                    return std::nullopt;
                }
                return *left >> static_cast<unsigned>(*right);
            case Kind::punc_equalequal:
                return *left == *right ? 1 : 0;
            case Kind::punc_exclamationequal:
                return *left != *right ? 1 : 0;
            case Kind::punc_lchevron:
                return *left < *right ? 1 : 0;
            case Kind::punc_rchevron:
                return *left > *right ? 1 : 0;
            case Kind::punc_lchevron_equal:
                return *left <= *right ? 1 : 0;
            case Kind::punc_rchevron_equal:
                return *left >= *right ? 1 : 0;
            case Kind::punc_ampersandampersand:
                return *left != 0 && *right != 0 ? 1 : 0;
            case Kind::punc_pipepipe:
                return *left != 0 || *right != 0 ? 1 : 0;
            default:
                return std::nullopt;
            }
        }
        if (ast.template is<ConditionalExpr>(expression)) {
            const ConditionalExpr& conditional = ast.template get<ConditionalExpr>(expression);
            const auto condition = evaluate_integer_constant(ast, conditional.condition);
            if (!condition) {
                return std::nullopt;
            }
            return evaluate_integer_constant(ast, *condition != 0 ? conditional.when_true : conditional.when_false);
        }
        return std::nullopt;
    }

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
