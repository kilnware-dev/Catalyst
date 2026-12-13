#pragma once

#include "intermediate/expr/function_decl.hpp"
#include "intermediate/parser.hpp"

#include <optional>
#include <tuple>
#include <utility>

namespace intermediate {

    struct BinaryExpr {
        Expr::ID left{};
        frontend::Token::Kind operation = frontend::Token::Kind::none;
        Expr::ID right{};
        std::optional<FunctionDecl::ID> selected_function;

        // Binary expressions are built by precedence parsing, not by the
        // single-token expression dispatcher.
        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

    namespace syntax_schema {

        struct OwnedField {
            template <typename Visitor, typename Value>
            static void visit(Visitor& visitor, Value&& value) {
                visitor.owned(std::forward<Value>(value));
            }
        };

        struct SyntaxField {
            template <typename Visitor, typename Value>
            static void visit(Visitor& visitor, Value&& value) {
                visitor.syntax(std::forward<Value>(value));
            }
        };

        struct DerivedField {
            template <typename Visitor, typename Value>
            static void visit(Visitor& visitor, Value&& value) {
                visitor.derived(std::forward<Value>(value));
            }
        };

        template <typename Role, auto Member>
        struct Field {
            template <typename Node, typename Visitor>
            static void visit(Node& node, Visitor& visitor) {
                Role::visit(visitor, node.*Member);
            }
        };

        // Audited manually for BinaryExpr's four instance fields. Tuple order
        // preserves the existing graph traversal order; it is not lexical order.
        // Future fields require another explicit audit and schema entry.
        using BinaryExprSchema = std::tuple<Field<OwnedField, &BinaryExpr::left>, Field<SyntaxField, &BinaryExpr::operation>,
                                            Field<OwnedField, &BinaryExpr::right>, Field<DerivedField, &BinaryExpr::selected_function>>;

        template <typename Node, typename Visitor>
        void visit_binary_expr(Node& node, Visitor& visitor) {
            std::apply([&](auto... field) { (decltype(field)::visit(node, visitor), ...); }, BinaryExprSchema{});
        }

    } // namespace syntax_schema

} // namespace intermediate
