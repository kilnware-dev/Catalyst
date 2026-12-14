#pragma once

#include "intermediate/ast.hpp"

#include <optional>
#include <span>
#include <vector>

namespace intermediate {

    enum class AccessRequest : unsigned char { ordinary, mutable_access };

    struct Argument {
        Expr::ID expression;
        AccessRequest access = AccessRequest::ordinary;
        std::optional<core::SourceSpan> access_marker;
    };

    using ArgumentList = std::vector<Argument>;

    inline ArgumentList ordinary_arguments(std::span<const Expr::ID> expressions) {
        ArgumentList arguments;
        arguments.reserve(expressions.size());
        for (const Expr::ID expression : expressions) {
            arguments.push_back(Argument{expression, AccessRequest::ordinary, std::nullopt});
        }
        return arguments;
    }

} // namespace intermediate
