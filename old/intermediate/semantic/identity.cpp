#include "intermediate/semantic/identity.hpp"

namespace intermediate::detail {

FunctionEntityResolution resolve_function_entity(const CinnabarAST& ast, FunctionDecl::ID declaration) {
    std::vector<FunctionDecl::ID> active_declarations;
    const auto resolve = [&](const auto& self, FunctionDecl::ID current) -> FunctionEntityResolution {
        const auto& declarations = ast.pool<FunctionDecl>();
        if (!current || current.index() >= declarations.size()) {
            return {FunctionEntityResolutionState::invalid, std::nullopt};
        }
        if (std::find(active_declarations.begin(), active_declarations.end(), current) != active_declarations.end()) {
            return {FunctionEntityResolutionState::invalid, std::nullopt};
        }
        active_declarations.push_back(current);
        struct PopDeclaration {
            std::vector<FunctionDecl::ID>& declarations;
            ~PopDeclaration() { declarations.pop_back(); }
        } pop{active_declarations};

        const FunctionDecl& function = declarations[current.index()];
        std::optional<FunctionEntity::ID> entity;
        const auto include = [&](FunctionEntityResolution resolution) -> FunctionEntityResolutionState {
            if (resolution.state != FunctionEntityResolutionState::available || !resolution.entity) {
                return resolution.state;
            }
            if (entity && *entity != *resolution.entity) {
                return FunctionEntityResolutionState::invalid;
            }
            entity = resolution.entity;
            return FunctionEntityResolutionState::available;
        };

        if (function.class_method_origin) {
            const ClassMethodSpecializationOrigin& origin = *function.class_method_origin;
            if (!origin.primary_entity || !origin.source_function) {
                return {FunctionEntityResolutionState::invalid, std::nullopt};
            }
            entity = origin.primary_entity;
            const FunctionEntityResolution source_entity = self(self, origin.source_function);
            const FunctionEntityResolutionState source_state = include(source_entity);
            if (source_state != FunctionEntityResolutionState::available) {
                return {source_state, std::nullopt};
            }
        }

        if (!function.class_method_origin) {
            if (!function.declaration_entity) {
                return {FunctionEntityResolutionState::unavailable, std::nullopt};
            }
            if (!*function.declaration_entity) {
                return {FunctionEntityResolutionState::invalid, std::nullopt};
            }
            entity = function.declaration_entity;
        } else if (function.declaration_entity) {
            const FunctionEntityResolutionState declaration_state =
                include(FunctionEntityResolution{FunctionEntityResolutionState::available, function.declaration_entity});
            if (declaration_state != FunctionEntityResolutionState::available) {
                return {declaration_state, std::nullopt};
            }
        }

        return entity ? FunctionEntityResolution{FunctionEntityResolutionState::available, entity}
                      : FunctionEntityResolution{FunctionEntityResolutionState::unavailable, std::nullopt};
    };
    return resolve(resolve, declaration);
}

} // namespace intermediate::detail
