#pragma once

#include "frontend/ast/expr/expression.hpp"

namespace frontend::ast::expr {

enum class ConversionKind : u08 {
    Identity,
    NumericPromotion,
    Explicit
};

struct Conversion {
    Expression::ID operand;
    ConversionKind kind;
};

} // namespace frontend::ast::expr
