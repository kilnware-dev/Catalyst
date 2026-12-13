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

} // namespace intermediate::ir
