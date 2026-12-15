#pragma once

#include "core/diagnostic.hpp"
#include "intermediate/class.hpp"
#include "intermediate/function.hpp"
#include "intermediate/instantiation/instantiator.hpp"

#include <deque>
#include <vector>

namespace intermediate {

class ast_lowerer;

struct ClassInstanceSlots {
    std::vector<Class::ID> ids;
};

struct ClassInstance {
    static core::Result<void> lower(ast_lowerer& lowerer,
                                    instantiation::InstanceRequest::ID request);
};

struct Program {
    explicit Program(IdentifierTable& identifiers);

    std::deque<ClassDefinition> classes;
    std::vector<Function> functions;

    const Function* find(Function::ID id) const noexcept;
    const ClassDefinition* find(Class::ID id) const noexcept;
    const ClassDefinition* find_builtin(frontend::Token::Kind type) const noexcept;
    Class::ID register_builtin(frontend::Token::Kind type, IdentifierTable::Symbol name);
    Class::ID register_result_type(std::vector<Type> alternatives, IdentifierTable::Symbol name);

private:
    IdentifierTable& identifiers;

    void register_builtin_constants(ClassDefinition& definition, frontend::Token::Kind type);
};

} // namespace intermediate
