#pragma once

#include "frontend/ast/context.hpp"
#include "intermediate/function.hpp"
#include "intermediate/instantiation/instantiator.hpp"
#include "intermediate/statement_lowering.hpp"

#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace intermediate {

struct FunctionBuild {
    struct LoopTargets {
        Function::BasicBlock::ID break_target;
        Function::BasicBlock::ID continue_target;
        usize scope_depth{};
    };

    Function function;
    Type ordinary_return_type;
    std::vector<Type> failure_types;
    SourceSpan failure_capture{};
    struct ConstructedMember { Type type; Value::ID address; };
    std::vector<ConstructedMember> constructed_members;
    struct ConstructorOutcome { Type type; Value::ID address; bool placement; };
    std::unordered_map<Value::ID, ConstructorOutcome, Value::ID::Hash> constructor_outcomes;
    std::unordered_set<Value::ID, Value::ID::Hash> raised_outcomes;
    std::vector<std::vector<LocalBinding>> scopes;
    std::unordered_map<Value::ID, Type, Value::ID::Hash> value_types;
    std::vector<frontend::ast::TemplateParameterList::Parameter> template_parameters;
    std::vector<instantiation::TemplateArgument> template_arguments;
    frontend::ast::decl::Class::ID owner_class;
    std::vector<std::pair<IdentifierTable::Symbol, bool>> mutabilities;
    bool readonly_receiver{};
    std::unordered_set<Value::ID, Value::ID::Hash> discardable_calls;
    u32 next_value{1};
    Function::BasicBlock::ID current_block;
    std::vector<LoopTargets> loop_targets;
    bool root_block_pending{true};
};

} // namespace intermediate
