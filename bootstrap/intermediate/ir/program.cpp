#include "intermediate/ir/program.hpp"

#include <limits>

namespace intermediate::ir {

    std::optional<FunctionInstance::ID> Program::get_or_create_function_instance(FunctionInstanceKey key, FunctionDecl::ID source_declaration) {
        if (!key.entity || !source_declaration) {
            return std::nullopt;
        }
        if (const auto found = _function_instance_ids.find(key); found != _function_instance_ids.end()) {
            return found->second;
        }
        if (function_instances.size() >= std::numeric_limits<u32>::max()) {
            return std::nullopt;
        }

        FunctionInstance instance;
        instance.id = FunctionInstance::ID{static_cast<u32>(function_instances.size() + 1)};
        instance.key = std::move(key);
        instance.source_declaration = source_declaration;
        const FunctionInstance::ID id = instance.id;
        function_instances.push_back(std::move(instance));
        _function_instance_ids.emplace(function_instances.back().key, id);
        return id;
    }

    bool Program::resolve_function_instance_signature(FunctionInstance::ID id, const Function& declaration,
                                                      const TypeSubstitution& bindings) {
        FunctionInstance* instance = find_function_instance(id);
        if (instance == nullptr || declaration.parameter_patterns.size() != declaration.parameters.size()) {
            return false;
        }
        FunctionInstance::Signature signature;
        signature.is_variadic = declaration.is_variadic;
        signature.parameters = declaration.parameters;
        for (usize index = 0; index < signature.parameters.size(); ++index) {
            const auto type = substitute_type(declaration.parameter_patterns[index], bindings);
            if (!type) {
                return false;
            }
            signature.parameters[index].type = *type;
        }
        if (const auto* ordinary = std::get_if<OrdinaryResultContract>(&declaration.contract)) {
            const auto type = substitute_type(ordinary->pattern, bindings);
            if (!type) {
                return false;
            }
            OrdinaryResultContract result = *ordinary;
            result.type = *type;
            signature.contract = std::move(result);
        } else {
            const auto& source = std::get<ConstructorContract>(declaration.contract);
            if (source.direct_failure_patterns.size() != source.direct_failures.size()) {
                return false;
            }
            ConstructorContract result = source;
            result.direct_failures.clear();
            for (const TypePattern& pattern : source.direct_failure_patterns) {
                const auto type = substitute_type(pattern, bindings);
                if (!type) {
                    return false;
                }
                result.direct_failures.push_back(*type);
            }
            signature.contract = std::move(result);
        }
        // Type interning can reallocate the type table but not the instance table.
        instance->signature = std::move(signature);
        return true;
    }

} // namespace intermediate::ir
