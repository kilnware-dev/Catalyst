#pragma once

#include "intermediate/ir/program.hpp"

#include <optional>
#include <vector>

namespace intermediate::ir {

    enum class LifetimeEffectState : unsigned char { preserved, ended, transferred, unknown };

    struct ObjectSubobjectLifetimeEffect {
        std::vector<Place::Projection> path;
        LifetimeEffectState lifetime = LifetimeEffectState::unknown;
        LifetimeEffectState responsibility = LifetimeEffectState::unknown;
    };

    struct ParameterLifetimeEffects {
        std::vector<ObjectSubobjectLifetimeEffect> subobjects;
        bool complete = false;

        bool preserves_all() const noexcept;
    };

    struct PointerOrigin {
        enum class Kind : unsigned char { no_object, scalar_object, foreign_storage, class_object, formal_pointer, unknown };

        Kind kind = Kind::unknown;
        std::optional<Place::ID> place;
        std::optional<usize> parameter_index;
        std::vector<Place::Projection> path;

        bool operator==(const PointerOrigin&) const = default;
    };

    struct PointerOriginSet {
        // `known` distinguishes an analyzed empty set (null/no object identity)
        // from a value whose producers have not converged yet.
        bool known = false;
        bool contains_unknown = false;
        std::vector<PointerOrigin> origins;

        bool operator==(const PointerOriginSet&) const = default;
    };

    struct FunctionLifetimeEffects {
        FunctionInstance::ID function;
        std::vector<ParameterLifetimeEffects> parameters;
        std::vector<bool> pointer_parameter_preserved;
        std::vector<bool> pointer_parameter_complete;
        std::vector<PointerOriginSet> value_pointer_origins;
        std::vector<std::vector<PointerOriginSet>> owner_payload_origins;
        std::vector<std::vector<PointerOriginSet>> tagged_value_payload_origins;
        std::vector<PointerOriginSet> tagged_result_payload_origins;
        PointerOriginSet pointer_result_origins;
        bool body_available = false;
    };

    class LifetimeEffectTable {
      public:
        const FunctionLifetimeEffects* find(FunctionInstance::ID function) const noexcept;
        const std::vector<FunctionLifetimeEffects>& all() const noexcept { return summaries_; }
        bool converged() const noexcept { return converged_; }

      private:
        friend LifetimeEffectTable derive_lifetime_effects(const Program& program);
        std::vector<FunctionLifetimeEffects> summaries_;
        bool converged_ = true;
    };

    // Derives finite, conservative lifetime and pointer-origin summaries after
    // all verified candidates have been lowered. Unknown aliases remain unknown.
    LifetimeEffectTable derive_lifetime_effects(const Program& program);

} // namespace intermediate::ir
