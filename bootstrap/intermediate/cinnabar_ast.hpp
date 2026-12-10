#pragma once

#include "expr/assignment.hpp"
#include "expr/binary.hpp"
#include "expr/call.hpp"
#include "expr/cast.hpp"
#include "expr/class.hpp"
#include "expr/concept.hpp"
#include "expr/conditional.hpp"
#include "expr/external_function.hpp"
#include "expr/function.hpp"
#include "expr/initializer_list.hpp"
#include "expr/integer.hpp"
#include "expr/member.hpp"
#include "expr/module.hpp"
#include "expr/name.hpp"
#include "expr/return.hpp"
#include "expr/source_directive.hpp"
#include "expr/statement.hpp"
#include "expr/string.hpp"
#include "expr/type_alias.hpp"
#include "expr/unary.hpp"
#include "expr/variable.hpp"

namespace intermediate {

    using CinnabarAST =
        AbstractSyntaxTree<IntegerExpr, BooleanExpr, FalseExpr, StringExpr, InitializerListExpr, NameExpr, CallExpr,
                           OperatorCallExpr, BinaryExpr, CastExpr, UnaryExpr, AssignmentExpr, VariableDecl,
                           VariableDeclGroup, ReturnStmt, ClassDecl, SubscriptExpr, MemberExpr, MemberCallExpr,
                           ConditionalExpr, BlockStmt, IfStmt, WhileStmt, DoWhileStmt, ForStmt, JumpStmt, SwitchStmt,
                           DiscardStmt, AbandonStmt, ConceptDecl, FunctionDecl, OperatorDecl, ExternalFunctionDecl,
                           TypeAliasDecl, SourceDirective, ExportDecl, ModuleDecl>;

    inline ParseResult<CinnabarAST> parse_cinnabar(const frontend::TokenBuffer& tokens,
                                                   core::SourceFileId source_file = {}) {
        return parse<IntegerExpr, BooleanExpr, FalseExpr, StringExpr, InitializerListExpr, NameExpr, CallExpr,
                     OperatorCallExpr, BinaryExpr, CastExpr, UnaryExpr, AssignmentExpr, VariableDecl, VariableDeclGroup,
                     ReturnStmt, ClassDecl, SubscriptExpr, MemberExpr, MemberCallExpr, ConditionalExpr, BlockStmt, IfStmt,
                     WhileStmt, DoWhileStmt, ForStmt, JumpStmt, SwitchStmt, DiscardStmt, AbandonStmt, ConceptDecl,
                     FunctionDecl, OperatorDecl, ExternalFunctionDecl, TypeAliasDecl, SourceDirective, ExportDecl,
                     ModuleDecl>(tokens, source_file);
    }

    inline void parse_cinnabar_into(const frontend::TokenBuffer& tokens, CinnabarAST& ast, core::Diagnostics& diagnostics,
                                    core::SourceFileId source_file) {
        parse_into<IntegerExpr, BooleanExpr, FalseExpr, StringExpr, InitializerListExpr, NameExpr, CallExpr,
                   OperatorCallExpr, BinaryExpr, CastExpr, UnaryExpr, AssignmentExpr, VariableDecl, VariableDeclGroup,
                   ReturnStmt, ClassDecl, SubscriptExpr, MemberExpr, MemberCallExpr, ConditionalExpr, BlockStmt, IfStmt,
                   WhileStmt, DoWhileStmt, ForStmt, JumpStmt, SwitchStmt, DiscardStmt, AbandonStmt, ConceptDecl,
                   FunctionDecl, OperatorDecl, ExternalFunctionDecl, TypeAliasDecl, SourceDirective, ExportDecl, ModuleDecl>(
            tokens, ast, diagnostics, source_file);
    }

} // namespace intermediate
