#pragma once

#include "core/diagnostic.hpp"
#include "frontend/ast/context.hpp"
#include "frontend/ast/expr/call.hpp"
#include "frontend/ast/expr/new.hpp"
#include "frontend/ast/expr/result_dispatch.hpp"
#include "frontend/source_registration.hpp"
#include "intermediate/expression_lowering.hpp"
#include "intermediate/function_instance.hpp"
#include "intermediate/lvalue_lowering.hpp"
#include "intermediate/instantiation/instantiator.hpp"
#include "intermediate/program.hpp"
#include "intermediate/type_resolution.hpp"

#include <span>
#include <optional>
#include <vector>

namespace intermediate {

using instantiation::CanonicalType;
using instantiation::InstanceKey;
using instantiation::InstanceRequest;
using instantiation::Instantiator;
using instantiation::TemplateArgument;

class ast_lowerer {
public:
    ast_lowerer(frontend::ast::ast_context& context, frontend::SourceFileTable& sources,
                core::Diagnostics& diagnostics, intermediate::instantiation::Instantiator& instantiator,
                Program& program);

    core::Result<Program> lower();

private:
    friend struct ClassInstance;
    friend struct lifetime_lowering;

    frontend::ast::ast_context& context;
    frontend::SourceFileTable& sources;
    core::Diagnostics& diagnostics;
    intermediate::instantiation::Instantiator& instantiator;
    Program& program;
    SourceSpan instantiation_lookup{};
    std::span<const TemplateArgument> active_dependent_arguments{};
    struct DependentArgumentsGuard {
        std::span<const TemplateArgument>& slot;
        std::span<const TemplateArgument> previous;
        DependentArgumentsGuard(std::span<const TemplateArgument>& slot, std::span<const TemplateArgument> next)
            : slot(slot), previous(slot) { slot = next; }
        ~DependentArgumentsGuard() { slot = previous; }
    };
    bool dependent_class_visible(Class::ID id) const;
    struct LookupGuard {
        SourceSpan& slot;
        SourceSpan previous;
        LookupGuard(SourceSpan& slot, SourceSpan next) : slot(slot), previous(slot) { slot = next; }
        ~LookupGuard() { slot = previous; }
        LookupGuard(const LookupGuard&) = delete;
    };
    SourceSpan usage_lookup(SourceSpan span) const {
        return instantiation_lookup.file ? instantiation_lookup : span;
    }
    std::pair<InstanceRequest::ID, bool> request_instance(InstanceKey key, SourceSpan span = {});
    bool alias_is_visible(const frontend::ast::TypeAlias& alias, SourceSpan span) const;
    std::vector<Function::ID> instance_to_function;
    ClassInstanceSlots instance_to_class;

    // Canonical declaration per target-wide class identity; visibility remains file-local.
    std::vector<frontend::ast::decl::Class::ID> canonical_classes;
    core::Result<void> index_class_identities();
    core::Result<frontend::ast::decl::Class::ID> lookup_class(IdentifierTable::Symbol name,
        SourceSpan span, bool require_definition) const;
    std::string diagnostic_type(Type type) const;
    Function::ID ensure_function_slot(intermediate::instantiation::InstanceRequest::ID request);
    core::Result<void> lower_instance(intermediate::instantiation::InstanceRequest::ID request);
    core::Result<void> lower_unused_expression(FunctionBuild& build, frontend::ast::Expression::ID expression);
    core::Result<void> emit_return(FunctionBuild& build, Value::ID value, SourceSpan span, usize failure_index = 0);
    core::Result<void> lower_raise(FunctionBuild& build, frontend::ast::Expression::ID expression, SourceSpan span);
    core::Result<Type> resolve_transport(const frontend::ast::decl::Function& declaration, Type ordinary,
        TypeSubstitution substitution, SourceSpan span);
    core::Result<Value::ID> finish_call(FunctionBuild& build, Value::ID value, Type transport, Type ordinary, SourceSpan span);
    core::Result<void> lower_return(FunctionBuild& build, frontend::ast::Expression::ID expression, SourceSpan span);
    core::Result<void> lower_statement(FunctionBuild& build, frontend::ast::Statement::ID statement);
    core::Result<void> lower_for_statement(FunctionBuild& build, frontend::ast::Statement::ID statement);
    core::Result<void> lower_while_statement(FunctionBuild& build, frontend::ast::Statement::ID statement);
    core::Result<void> lower_object_construction(FunctionBuild& build,
        const frontend::ast::decl::Variable& variable, Type type, SourceSpan span);
    core::Result<Value::ID> emit_constructor_call(FunctionBuild& build,
        const frontend::ast::decl::Function& constructor, TypeSubstitution substitution,
        Function::ID callee, std::vector<Value::ID> arguments, Type result_type, bool placement, SourceSpan span);
    core::Result<Value::ID> lower_class_constructor_call(FunctionBuild& build,
        const frontend::ast::expr::Call& call, SourceSpan span);
    core::Result<Value::ID> lower_member_call(FunctionBuild& build,
        const frontend::ast::expr::Call& call, SourceSpan span);
    core::Result<Value::ID> lower_value_initialization(FunctionBuild& build, Type type, SourceSpan span);
    core::Result<Value::ID> lower_placement_construction(FunctionBuild& build,
        const frontend::ast::expr::New& construction, SourceSpan span);
    core::Result<Value::ID> lower_result_dispatch(FunctionBuild& build,
        const frontend::ast::expr::ResultDispatch& dispatch, SourceSpan span);
    core::Result<Value::ID> lower_result_payload(FunctionBuild& build, Value::ID result,
        Type result_type, usize alternative_index, SourceSpan span);
    frontend::Token::Kind reference_kind(frontend::ast::Type::ID type) const;
    core::Result<void> destroy_unused_value(FunctionBuild& build, Value::ID value, SourceSpan span);
    core::Result<void> destroy_object(FunctionBuild& build, Type type, Value::ID address, SourceSpan span);
    core::Result<void> move_object(FunctionBuild& build, Type type, Value::ID destination, Value::ID source, SourceSpan span);
    core::Result<LValue> relocate_location(FunctionBuild& build, frontend::ast::Expression::ID operand);
    core::Result<void> complete_class(Type type, SourceSpan span);
    core::Result<void> lower_scope_destruction(FunctionBuild& build, usize first_scope, SourceSpan span);
    core::Result<void> propagate_result_alternative(FunctionBuild& build, Value::ID result,
        Type result_type, usize alternative_index, SourceSpan span);
    core::Result<Value::ID> lower_expression_raw(FunctionBuild& build, frontend::ast::Expression::ID expression, Type expected);
    core::Result<Value::ID> lower_expression(FunctionBuild& build, frontend::ast::Expression::ID expression,
                                             Type expected = Type{});
    core::Result<std::optional<Value::ID>> lower_class_subscript(FunctionBuild& build, frontend::ast::Expression::ID expression);
    core::Result<LValue> lower_lvalue(FunctionBuild& build, frontend::ast::Expression::ID expression);
    SourceSpan type_definition(Type type) const;
    void describe_local(LocalBinding& binding, SourceSpan span, core::SemanticKind kind);
    core::Result<Value::ID> allocate_local(FunctionBuild& build, IdentifierTable::Symbol name, Type type,
                                           Value::ID initial_value, SourceSpan span);
    struct CallArgument {
        frontend::ast::Expression::ID expression;
        LValue location;
        bool marked{};
        bool consuming{};
        IdentifierTable::Symbol function_name;
    };
    core::Result<CallArgument> inspect_argument(FunctionBuild& build, frontend::ast::Expression::ID expression);
    core::Result<std::vector<std::pair<IdentifierTable::Symbol, bool>>> deduce_mutabilities(
        const frontend::ast::decl::Function& declaration, std::span<const CallArgument> arguments, bool mutable_receiver);
    core::Result<std::vector<CandidateMatch>> visible_candidates(frontend::ast::Expression::ID expression,
                                                                  const frontend::ast::expr::Call& call,
                                                                  std::span<const Type> argument_types, std::span<const CallArgument> designations);
    core::Result<const frontend::ast::NamedConcept*> lookup_concept(IdentifierTable::Symbol, SourceSpan) const;
    core::Result<std::vector<core::SourceLabel>> unsatisfied_requirements(
        const frontend::ast::decl::Function& declaration, TypeSubstitution substitution);
    const frontend::ast::TypeSyntax* type_syntax(frontend::ast::Type::ID type) const;
    Type intern_function_signature(std::string abi, std::vector<Type> signature, u32 pointers);
    core::Result<std::pair<frontend::ast::Declaration::ID, Type>> select_function_address(IdentifierTable::Symbol name, Type expected, SourceSpan span);
    core::Result<Value::ID> lower_indirect_call(FunctionBuild& build, Value::ID callee,
        std::span<const frontend::ast::Expression::ID> arguments, SourceSpan span);
    core::Result<Value::ID> lower_function_address(FunctionBuild& build, IdentifierTable::Symbol name, Type expected, SourceSpan span);
    core::Result<Type> resolve_storage_type(frontend::ast::Type::ID type, TypeSubstitution substitution, SourceSpan use_span);
    core::Result<Value::ID> bind_reference(FunctionBuild& build, frontend::ast::Expression::ID expression, Type target);
    core::Result<Value::ID> qualify_reference(FunctionBuild& build, Value::ID value, Type target, SourceSpan span);
    core::Result<Type> resolve_type(frontend::ast::Type::ID type, TypeSubstitution substitution, SourceSpan use_span);
    core::Result<Type> resolve_function_result(const frontend::ast::decl::Function& declaration,
        TypeSubstitution substitution, SourceSpan use_span);
    core::Result<Type> materialize_type(const intermediate::instantiation::CanonicalType& type, SourceSpan use_span);
    core::Result<usize> size_of_type(Type type, SourceSpan use_span) const;
    core::Result<usize> alignment_of_type(Type type, SourceSpan use_span) const;
    Type builtin_type(frontend::Token::Kind type, u32 pointer_depth = 0) const;
    frontend::Token::Kind builtin_kind(Type type) const;
    bool is_integer_type(Type type) const;
    bool is_void_type(Type type) const;
    bool converts_to_void_pointer(Type source, Type target) const;
    Class::ID ensure_class_slot(intermediate::instantiation::InstanceRequest::ID request);
    intermediate::instantiation::CanonicalType canonical_type(Type type) const;
    Value::ID make_value(FunctionBuild& build, Type type, SourceSpan span);
    void append_instruction(FunctionBuild& build, Function::Instruction instruction);
    Function::BasicBlock::ID add_block(FunctionBuild& build);
    bool declaration_is_visible(frontend::ast::Declaration::ID declaration, frontend::SourceFile::ID use_file,
                                usize use_offset) const;
    const frontend::ast::decl::Function& function(frontend::ast::decl::Function::ID id) const;
    frontend::ast::decl::Function& function(frontend::ast::decl::Function::ID id);
};

} // namespace intermediate
