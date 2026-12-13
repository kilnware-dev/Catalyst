#include "intermediate/ir/program.hpp"
#include "intermediate/ir/canonical_type.hpp"

#include <limits>

namespace intermediate::ir {

    std::optional<FunctionInstance::ID> Program::get_or_create_function_instance(CanonicalFunctionInstanceKey key,
                                                                                FunctionDecl::ID source_declaration) {
        if (!key.entity || !key.definition_lookup.file || !source_declaration) {
            return std::nullopt;
        }
        if (const auto found = _function_instance_ids.find(key); found != _function_instance_ids.end()) {
            return found->second;
        }
        if (function_instances.size() >= std::numeric_limits<u32>::max()) {
            return std::nullopt;
        }

        const CanonicalFunctionInstanceKey canonical_key = key;
        FunctionInstance instance;
        instance.id = FunctionInstance::ID{static_cast<u32>(function_instances.size() + 1)};
        instance.key = std::move(key);
        instance.source_declaration = source_declaration;
        const FunctionInstance::ID id = instance.id;
        function_instances.push_back(std::move(instance));
        _function_instance_ids.emplace(canonical_key, id);
        return id;
    }

    bool Program::resolve_function_instance_signature(FunctionInstance::ID id, const Function& declaration,
                                                      const TypeSubstitution& bindings) {
        FunctionInstance* instance = find_function_instance(id);
        if (instance == nullptr) {
            return false;
        }
        auto signature = resolve_function_signature(declaration, bindings);
        if (!signature) {
            return false;
        }
        // Type interning can reallocate the type table but not the instance table.
        instance->signature = std::move(*signature);
        return true;
    }

} // namespace intermediate::ir
