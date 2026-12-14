#pragma once

#include <functional>
#include <memory>
#include <optional>

namespace intermediate {

    struct ConstraintAtomView {
        const void* identity = nullptr;
        const void* context = nullptr;
    };

    struct ConstraintFormulaView {
        enum class Kind { always_true, predicate, conjunction, disjunction, invalid };

        Kind kind = Kind::always_true;
        ConstraintAtomView atom;
        std::shared_ptr<const void> identity_owner;
        std::shared_ptr<const void> context_owner;
        std::shared_ptr<const ConstraintFormulaView> left;
        std::shared_ptr<const ConstraintFormulaView> right;
    };

    using ConstraintAtomEquivalence = std::function<std::optional<bool>(ConstraintAtomView, ConstraintAtomView)>;

    // Returns whether the antecedent logically implies the consequent. Unknown means
    // the relation could not be established within the supported identity/resource limits.
    std::optional<bool> constraint_implies(const ConstraintFormulaView& antecedent, const ConstraintFormulaView& consequent,
                                           const ConstraintAtomEquivalence& equivalent_atoms);

    std::optional<bool> constraints_equivalent(const ConstraintFormulaView& left, const ConstraintFormulaView& right,
                                               const ConstraintAtomEquivalence& equivalent_atoms);

} // namespace intermediate
