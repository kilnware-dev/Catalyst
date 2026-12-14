#pragma once

#include "frontend/ast/decl/declaration.hpp"
#include "frontend/ast/decl/function.hpp"
#include "frontend/ast/decl/variable.hpp"
#include "frontend/ast/expr/binary.hpp"
#include "frontend/ast/expr/call.hpp"
#include "frontend/ast/expr/conversion.hpp"
#include "frontend/ast/expr/integer.hpp"
#include "frontend/ast/expr/reference.hpp"
#include "frontend/ast/stmt/statement.hpp"
#include "frontend/ast/stmt/block.hpp"
#include "frontend/ast/stmt/declaration.hpp"
#include "frontend/ast/stmt/return.hpp"
#include "frontend/ast/stmt/expression.hpp"
#include "core/typed_pool.hpp"

namespace frontend::ast {

using ExpressionStorage = core::TypedPool<Expression, expr::Integer, expr::Reference, expr::Call,
                                    expr::Binary, expr::Conversion>;

using StatementStorage = core::TypedPool<Statement, stmt::Return, stmt::Block, stmt::Expression, stmt::Declaration>;

using DeclarationStorage = core::TypedPool<Declaration, decl::Function, decl::Variable>;

} // namespace frontend::ast
