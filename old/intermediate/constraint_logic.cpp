#include "intermediate/constraint_logic.hpp"

#include "core/integer_type.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace intermediate {

    namespace {

        enum class PartialTruth : std::uint8_t { false_value, true_value, unknown };

        bool collect_atoms(const ConstraintFormulaView& formula, const ConstraintAtomEquivalence& equivalent_atoms,
                           std::vector<ConstraintAtomView>& atoms) {
            switch (formula.kind) {
            case ConstraintFormulaView::Kind::always_true:
                return true;
            case ConstraintFormulaView::Kind::predicate:
                if (formula.atom.identity == nullptr || !equivalent_atoms) {
                    return false;
                }
                for (const ConstraintAtomView atom : atoms) {
                    const auto equivalent = equivalent_atoms(atom, formula.atom);
                    if (!equivalent) {
                        return false;
                    }
                    if (*equivalent) {
                        return true;
                    }
                }
                if (atoms.size() == 64) {
                    return false;
                }
                atoms.push_back(formula.atom);
                return true;
            case ConstraintFormulaView::Kind::conjunction:
            case ConstraintFormulaView::Kind::disjunction:
                return formula.left != nullptr && formula.right != nullptr && collect_atoms(*formula.left, equivalent_atoms, atoms) &&
                       collect_atoms(*formula.right, equivalent_atoms, atoms);
            case ConstraintFormulaView::Kind::invalid:
                return false;
            }
            return false;
        }

        std::optional<PartialTruth> evaluate(const ConstraintFormulaView& formula, const std::vector<ConstraintAtomView>& atoms,
                                             const std::vector<std::int8_t>& assignment, const ConstraintAtomEquivalence& equivalent_atoms) {
            switch (formula.kind) {
            case ConstraintFormulaView::Kind::always_true:
                return PartialTruth::true_value;
            case ConstraintFormulaView::Kind::predicate:
                for (usize index = 0; index < atoms.size(); ++index) {
                    const auto equivalent = equivalent_atoms(atoms[index], formula.atom);
                    if (!equivalent) {
                        return std::nullopt;
                    }
                    if (*equivalent) {
                        if (assignment[index] < 0) {
                            return PartialTruth::unknown;
                        }
                        return assignment[index] == 0 ? PartialTruth::false_value : PartialTruth::true_value;
                    }
                }
                return std::nullopt;
            case ConstraintFormulaView::Kind::conjunction:
            case ConstraintFormulaView::Kind::disjunction: {
                if (!formula.left || !formula.right) {
                    return std::nullopt;
                }
                const auto left = evaluate(*formula.left, atoms, assignment, equivalent_atoms);
                const auto right = evaluate(*formula.right, atoms, assignment, equivalent_atoms);
                if (!left || !right) {
                    return std::nullopt;
                }
                if (formula.kind == ConstraintFormulaView::Kind::conjunction) {
                    if (*left == PartialTruth::false_value || *right == PartialTruth::false_value) {
                        return PartialTruth::false_value;
                    }
                    return *left == PartialTruth::true_value && *right == PartialTruth::true_value ? PartialTruth::true_value : PartialTruth::unknown;
                }
                if (*left == PartialTruth::true_value || *right == PartialTruth::true_value) {
                    return PartialTruth::true_value;
                }
                return *left == PartialTruth::false_value && *right == PartialTruth::false_value ? PartialTruth::false_value : PartialTruth::unknown;
            }
            case ConstraintFormulaView::Kind::invalid:
                return std::nullopt;
            }
            return std::nullopt;
        }

        std::optional<bool> find_counterexample(const ConstraintFormulaView& antecedent, const ConstraintFormulaView& consequent,
                                                const std::vector<ConstraintAtomView>& atoms, std::vector<std::int8_t>& assignment,
                                                const ConstraintAtomEquivalence& equivalent_atoms, usize& visited_nodes) {
            if (++visited_nodes > 4096) {
                return std::nullopt;
            }
            const auto left = evaluate(antecedent, atoms, assignment, equivalent_atoms);
            const auto right = evaluate(consequent, atoms, assignment, equivalent_atoms);
            if (!left || !right) {
                return std::nullopt;
            }
            if (*left == PartialTruth::false_value || *right == PartialTruth::true_value) {
                return false;
            }
            if (*left == PartialTruth::true_value && *right == PartialTruth::false_value) {
                return true;
            }
            const auto unassigned = std::find(assignment.begin(), assignment.end(), std::int8_t{-1});
            if (unassigned == assignment.end()) {
                return std::nullopt;
            }
            const usize index = static_cast<usize>(std::distance(assignment.begin(), unassigned));
            assignment[index] = 0;
            const auto with_false = find_counterexample(antecedent, consequent, atoms, assignment, equivalent_atoms, visited_nodes);
            if (with_false && *with_false) {
                assignment[index] = -1;
                return true;
            }
            assignment[index] = 1;
            const auto with_true = find_counterexample(antecedent, consequent, atoms, assignment, equivalent_atoms, visited_nodes);
            assignment[index] = -1;
            if (with_true && *with_true) {
                return true;
            }
            if (!with_false || !with_true) {
                return std::nullopt;
            }
            return false;
        }

    } // namespace

    std::optional<bool> constraint_implies(const ConstraintFormulaView& antecedent, const ConstraintFormulaView& consequent,
                                           const ConstraintAtomEquivalence& equivalent_atoms) {
        std::vector<ConstraintAtomView> atoms;
        if (!collect_atoms(antecedent, equivalent_atoms, atoms) || !collect_atoms(consequent, equivalent_atoms, atoms)) {
            return std::nullopt;
        }

        std::vector<std::int8_t> assignment(atoms.size(), -1);
        usize visited_nodes = 0;
        const auto counterexample = find_counterexample(antecedent, consequent, atoms, assignment, equivalent_atoms, visited_nodes);
        return counterexample ? std::optional<bool>(!*counterexample) : std::nullopt;
    }

    std::optional<bool> constraints_equivalent(const ConstraintFormulaView& left, const ConstraintFormulaView& right,
                                               const ConstraintAtomEquivalence& equivalent_atoms) {
        const auto left_implies_right = constraint_implies(left, right, equivalent_atoms);
        const auto right_implies_left = constraint_implies(right, left, equivalent_atoms);
        if (!left_implies_right || !right_implies_left) {
            return std::nullopt;
        }
        return *left_implies_right && *right_implies_left;
    }

} // namespace intermediate
