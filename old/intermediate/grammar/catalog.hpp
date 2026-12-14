#pragma once

#include "intermediate/grammar/syntax_schema.hpp"

namespace intermediate::grammar {

    enum class SelectionRole : unsigned char { file_declaration, member_declaration, source_directive, statement, for_initializer, expression };
    enum class ContainmentContext : unsigned char { file_scope, module_body, namespace_body, class_body, function_body };

    struct ProductionDescriptor {
        ProductionId id;
        std::string_view name;
        std::vector<SelectionRole> roles;
        std::vector<ContainmentContext> permitted_containment;
    };

    struct ProductionBuildResult {
        ProductionDescriptor descriptor;
        ProductionSchema schema;
        std::string error;

        explicit operator bool() const noexcept { return error.empty(); }
    };

    struct ProductionSelectionEligibility {
        bool selectable = false;
        const ProductionDescriptor* production = nullptr;
        std::vector<ProductionId> unresolved;
        std::string message;
    };

    class GrammarCatalog {
      public:
        GrammarCatalog(std::vector<ProductionDescriptor> productions, SyntaxPlanCatalog schemas)
            : _productions(std::move(productions)), _schemas(std::move(schemas)) {}

        const SyntaxPlanCatalog& schemas() const noexcept { return _schemas; }

        const ProductionDescriptor* find(ProductionId id) const noexcept {
            for (const ProductionDescriptor& production : _productions) {
                if (production.id == id) {
                    return &production;
                }
            }
            return nullptr;
        }

        bool valid() const noexcept {
            if (!_schemas.valid()) {
                return false;
            }
            for (usize index = 0; index < _productions.size(); ++index) {
                const ProductionDescriptor& production = _productions[index];
                if (production.id.value == 0 || production.name.empty() || _schemas.find(production.id) == nullptr) {
                    return false;
                }
                for (usize other = index + 1; other < _productions.size(); ++other) {
                    if (_productions[other].id == production.id) {
                        return false;
                    }
                }
                for (usize role = 0; role < production.roles.size(); ++role) {
                    for (usize other = role + 1; other < production.roles.size(); ++other) {
                        if (production.roles[role] == production.roles[other]) {
                            return false;
                        }
                    }
                }
                for (usize context = 0; context < production.permitted_containment.size(); ++context) {
                    for (usize other = context + 1; other < production.permitted_containment.size(); ++other) {
                        if (production.permitted_containment[context] == production.permitted_containment[other]) {
                            return false;
                        }
                    }
                }
            }
            return true;
        }

        ProductionSelectionEligibility selection_eligibility(ProductionId id, SelectionRole role, ContainmentContext containment) const {
            ProductionSelectionEligibility result;
            if (!valid()) {
                result.message = "The grammar catalog is structurally invalid";
                return result;
            }
            result.production = find(id);
            if (result.production == nullptr) {
                result.message = "The grammar catalog has no descriptor for this production";
                return result;
            }
            if (std::find(result.production->roles.begin(), result.production->roles.end(), role) == result.production->roles.end()) {
                result.message = "The production does not have the requested selection role";
                return result;
            }
            if (std::find(result.production->permitted_containment.begin(), result.production->permitted_containment.end(), containment) ==
                result.production->permitted_containment.end()) {
                result.message = "The production is not permitted in the requested containment context";
                return result;
            }
            SyntaxPlanCatalog::SelectionEligibility schema = _schemas.selection_eligibility(id);
            result.selectable = schema.selectable;
            result.unresolved = std::move(schema.unresolved);
            result.message = std::move(schema.message);
            return result;
        }

      private:
        std::vector<ProductionDescriptor> _productions;
        SyntaxPlanCatalog _schemas;
    };

} // namespace intermediate::grammar
