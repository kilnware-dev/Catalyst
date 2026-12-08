#pragma once

#include "core/diagnostic.hpp"
#include "frontend/token.hpp"
#include "intermediate/expr/assignment.hpp"
#include "intermediate/expr/binary.hpp"
#include "intermediate/expr/call.hpp"
#include "intermediate/expr/external_function.hpp"
#include "intermediate/expr/function.hpp"
#include "intermediate/expr/integer.hpp"
#include "intermediate/expr/name.hpp"
#include "intermediate/expr/return.hpp"
#include "intermediate/expr/string.hpp"
#include "intermediate/expr/unary.hpp"
#include "intermediate/expr/variable.hpp"

namespace llvm {
    class Module;
}

namespace backend {

    using CinnabarAST = intermediate::AbstractSyntaxTree<
        intermediate::IntegerExpr,
        intermediate::StringExpr,
        intermediate::NameExpr,
        intermediate::CallExpr,
        intermediate::BinaryExpr,
        intermediate::UnaryExpr,
        intermediate::AssignmentExpr,
        intermediate::VariableDecl,
        intermediate::ReturnStmt,
        intermediate::FunctionDecl,
        intermediate::ExternalFunctionDecl
    >;

    core::Result<void> lower_to_llvm(const CinnabarAST& ast, const frontend::TokenBuffer& tokens, llvm::Module& module);

} // namespace backend
