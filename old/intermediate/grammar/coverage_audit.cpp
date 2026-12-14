#include "intermediate/grammar/coverage_audit.hpp"
#include "intermediate/grammar/plan_lowerer.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace intermediate::grammar {
    namespace {

        GrammarAuditState grammar_state(const ProductionReadinessEntry* entry) {
            if (entry == nullptr) {
                return GrammarAuditState::invalid;
            }
            switch (entry->readiness) {
            case DependencyReadiness::complete:
                return GrammarAuditState::ready;
            case DependencyReadiness::incomplete:
                return GrammarAuditState::incomplete;
            case DependencyReadiness::unresolved:
            case DependencyReadiness::blocked:
                return GrammarAuditState::unresolved;
            case DependencyReadiness::resource_limit:
                return GrammarAuditState::resource_limit;
            case DependencyReadiness::missing:
                return GrammarAuditState::missing;
            }
            return GrammarAuditState::invalid;
        }

        std::string readiness_detail(const ProductionReadinessEntry* entry) {
            if (entry == nullptr) {
                return "The readiness traversal did not return this production";
            }
            if (!entry->note.empty()) {
                return entry->note;
            }
            switch (entry->readiness) {
            case DependencyReadiness::complete:
                return "Grammar and transitive dependencies are complete";
            case DependencyReadiness::incomplete:
                return "The production or a dependency is explicitly incomplete";
            case DependencyReadiness::unresolved:
                return "The production or a dependency has unresolved completeness";
            case DependencyReadiness::missing:
                return "A required grammar dependency is missing";
            case DependencyReadiness::blocked:
                return "A dependency blocks readiness";
            case DependencyReadiness::resource_limit:
                return "Readiness traversal reached its resource limit";
            }
            return "Unknown grammar readiness state";
        }

    } // namespace

    ParserCoverageAuditReport audit_parser_coverage(const GrammarCatalog& catalog, const ParserCoverageAuditInput& input, usize maximum_productions) {
        ParserCoverageAuditReport report;
        report.inventory_version = std::string(input.inventory_version);
        report.grammar_complete = !input.source_routes.empty();
        report.lowerers_complete = !input.ast_nodes.empty();

        if (input.inventory_version.empty()) {
            report.errors.emplace_back("The audited source-route inventory has no version or evidence identifier");
        }
        if (input.source_routes.empty()) {
            report.errors.emplace_back("The audited source-route inventory is empty");
        }
        if (input.source_routes.size() > maximum_productions || maximum_productions == 0) {
            report.errors.emplace_back("The source-route inventory exceeds the audit resource limit");
            report.grammar_complete = false;
            return report;
        }
        const bool lowerer_registry_available = input.plan_lowerers != nullptr && input.plan_lowerers->sealed();
        if (input.ast_nodes.size() > maximum_productions || input.ast_outputs.size() > maximum_productions ||
            (lowerer_registry_available && input.plan_lowerers->registrations().size() > maximum_productions)) {
            report.errors.emplace_back("An audit inventory exceeds the audit resource limit");
            report.lowerers_complete = false;
            return report;
        }
        if (!catalog.valid()) {
            report.errors.emplace_back("The language grammar catalog is structurally invalid");
            report.grammar_complete = false;
            report.lowerers_complete = false;
        }
        if (!lowerer_registry_available) {
            report.lowerers_complete = false;
        }

        std::set<ProductionId> route_ids;
        std::map<ProductionId, std::vector<const PlanLowererRegistration*>> lowerers_by_production;
        std::map<PlanLowererActionId, std::vector<const PlanLowererRegistration*>> lowerers_by_action;
        std::map<std::uint32_t, const AstOutputNode*> nodes_by_kind;
        std::map<std::uint32_t, const AstOutputAuditEntry*> outputs_by_kind;

        for (const AuditedSourceRoute& route : input.source_routes) {
            if (route.production.value == 0 || route.name.empty() || route.evidence.empty() || !route_ids.insert(route.production).second) {
                report.errors.emplace_back("The source-route inventory contains an invalid or duplicate entry");
                report.grammar_complete = false;
            }
        }
        if (input.inventory_version.empty() || input.source_routes.empty()) {
            report.grammar_complete = false;
        }

        const std::span<const PlanLowererRegistration> lowerer_table =
            lowerer_registry_available ? input.plan_lowerers->registrations() : std::span<const PlanLowererRegistration>{};
        for (const PlanLowererRegistration& lowerer : lowerer_table) {
            const ProductionSchema* schema = catalog.schemas().find(lowerer.production);
            if (lowerer.action.value == 0 || lowerer.production.value == 0 || schema == nullptr || lowerer.handler == nullptr ||
                !route_ids.contains(lowerer.production) || lowerers_by_production.contains(lowerer.production)) {
                report.errors.emplace_back("The typed lowerer table contains an unknown or duplicate production registration");
                report.lowerers_complete = false;
                continue;
            }
            lowerers_by_action[lowerer.action].push_back(&lowerer);
            lowerers_by_production[lowerer.production].push_back(&lowerer);
        }

        for (const AstOutputNode& node : input.ast_nodes) {
            if (node.node_kind == 0 || node.node_name.empty() || !nodes_by_kind.emplace(node.node_kind, &node).second) {
                report.errors.emplace_back("The AST output inventory contains an invalid or duplicate node kind");
                report.lowerers_complete = false;
            }
        }

        for (const AstOutputAuditEntry& output : input.ast_outputs) {
            if (output.node_kind == 0 || output.node_name.empty() || !outputs_by_kind.emplace(output.node_kind, &output).second) {
                report.errors.emplace_back("The AST output mapping contains an invalid or duplicate node kind");
                report.lowerers_complete = false;
            } else if (const auto node = nodes_by_kind.find(output.node_kind);
                       node == nodes_by_kind.end() || node->second->node_name != output.node_name) {
                report.errors.emplace_back("The AST output mapping does not match the independent AST node inventory");
                report.lowerers_complete = false;
            }
        }

        for (const PlanLowererRegistration& lowerer : lowerer_table) {
            for (const std::uint32_t node_kind : lowerer.output_node_kinds) {
                const auto output = outputs_by_kind.find(node_kind);
                if (output == outputs_by_kind.end() || output->second->disposition != AstOutputDisposition::mapped ||
                    std::find(output->second->actions.begin(), output->second->actions.end(), lowerer.action) == output->second->actions.end()) {
                    report.errors.emplace_back("A typed lowerer output is absent from the matching AST action map");
                    report.lowerers_complete = false;
                }
            }
        }

        for (const AstOutputAuditEntry& output : input.ast_outputs) {
            AstOutputCoverageEntry audited{output.node_kind, output.node_name};
            audited.actions.assign(output.actions.begin(), output.actions.end());
            if (output.node_kind == 0 || output.node_name.empty() || outputs_by_kind[output.node_kind] != &output) {
                audited.state = AstOutputAuditState::invalid_mapping;
                audited.detail = "AST output identity is invalid or duplicated";
                report.lowerers_complete = false;
            } else if (output.disposition == AstOutputDisposition::mapped) {
                audited.state = lowerer_registry_available ? AstOutputAuditState::covered : AstOutputAuditState::unverified;
                if (!lowerer_registry_available) {
                    audited.detail = "Typed lowerer registry is unavailable; AST output coverage is unverified";
                } else if (output.actions.empty()) {
                    audited.state = AstOutputAuditState::missing_mapping;
                    audited.detail = "Mapped AST output has no typed lowerer actions";
                }
                for (const PlanLowererActionId action : output.actions) {
                    if (!lowerer_registry_available) {
                        break;
                    }
                    const auto registered = lowerers_by_action.find(action);
                    if (registered == lowerers_by_action.end() ||
                        std::none_of(registered->second.begin(), registered->second.end(), [&](const PlanLowererRegistration* registration) {
                            return std::find(registration->output_node_kinds.begin(), registration->output_node_kinds.end(), output.node_kind) !=
                                   registration->output_node_kinds.end();
                        })) {
                        audited.state = AstOutputAuditState::invalid_mapping;
                        audited.detail = "AST output mapping references an absent or inconsistent typed lowerer action";
                        break;
                    }
                }
                if (audited.state == AstOutputAuditState::covered) {
                    audited.detail = "AST output is produced by registered typed lowering actions";
                }
            } else {
                audited.state =
                    output.rationale.empty() || !output.actions.empty() ? AstOutputAuditState::invalid_mapping : AstOutputAuditState::explained;
                switch (output.disposition) {
                case AstOutputDisposition::parent_produced:
                    audited.detail = "Produced as part of a parent lowering action";
                    break;
                case AstOutputDisposition::eliminated:
                    audited.detail = "Eliminated before typed lowering";
                    break;
                case AstOutputDisposition::helper:
                    audited.detail = "Helper node with no independent source production";
                    break;
                case AstOutputDisposition::unsupported:
                    audited.detail = "Explicitly unsupported output node";
                    report.lowerers_complete = false;
                    break;
                case AstOutputDisposition::not_applicable:
                    audited.detail = "Not applicable to this compiler route";
                    break;
                case AstOutputDisposition::mapped:
                    break;
                }
                if (!output.rationale.empty()) {
                    audited.detail += ": ";
                    audited.detail += output.rationale;
                } else {
                    audited.detail = "A non-mapped AST output requires an explanation";
                }
            }
            if (audited.state != AstOutputAuditState::covered && audited.state != AstOutputAuditState::explained) {
                report.lowerers_complete = false;
                if (audited.state == AstOutputAuditState::invalid_mapping || audited.state == AstOutputAuditState::missing_mapping) {
                    report.errors.emplace_back("An AST output has an invalid or missing typed-lowerer mapping");
                }
            }
            report.ast_outputs.push_back(std::move(audited));
        }

        for (const AstOutputNode& node : input.ast_nodes) {
            if (!outputs_by_kind.contains(node.node_kind)) {
                report.ast_outputs.push_back(AstOutputCoverageEntry{node.node_kind,
                                                                    node.node_name,
                                                                    AstOutputAuditState::missing_mapping,
                                                                    {},
                                                                    "AST output is absent from the audited production/action mapping"});
                report.lowerers_complete = false;
            }
        }

        for (const AuditedSourceRoute& route : input.source_routes) {
            const ProductionSchema* schema = catalog.schemas().find(route.production);
            const ProductionDescriptor* descriptor = catalog.find(route.production);
            ProductionCoverageEntry audited{route.production, schema ? schema->name : route.name, route.evidence};
            if (schema == nullptr || descriptor == nullptr) {
                audited.grammar = GrammarAuditState::missing;
                audited.detail = "Required source route is absent from the language grammar catalog";
                report.grammar_complete = false;
            } else {
                if (schema->name != route.name ||
                    std::find(descriptor->roles.begin(), descriptor->roles.end(), route.role) == descriptor->roles.end() ||
                    std::find(descriptor->permitted_containment.begin(), descriptor->permitted_containment.end(), route.containment) ==
                        descriptor->permitted_containment.end()) {
                    report.errors.emplace_back("A source route does not match the catalog role, context, or production name");
                    report.grammar_complete = false;
                }
                const ProductionReadinessReport readiness = inspect_production_readiness(catalog.schemas(), route.production, maximum_productions);
                audited.dependency_readiness = readiness.productions;
                std::sort(
                    audited.dependency_readiness.begin(), audited.dependency_readiness.end(),
                    [](const ProductionReadinessEntry& left, const ProductionReadinessEntry& right) { return left.production < right.production; });
                const auto entry = std::find_if(readiness.productions.begin(), readiness.productions.end(),
                                                [&](const ProductionReadinessEntry& candidate) { return candidate.production == route.production; });
                audited.grammar = grammar_state(entry == readiness.productions.end() ? nullptr : &*entry);
                audited.detail = readiness_detail(entry == readiness.productions.end() ? nullptr : &*entry);
                if (!readiness.ready || audited.grammar != GrammarAuditState::ready) {
                    report.grammar_complete = false;
                }
            }

            const auto registrations = lowerers_by_production.find(route.production);
            if (!lowerer_registry_available) {
                audited.lowerer = LowererAuditState::registry_unavailable;
                report.lowerers_complete = false;
            } else if (registrations == lowerers_by_production.end()) {
                audited.lowerer = LowererAuditState::no_registered_handler;
                report.lowerers_complete = false;
            } else {
                audited.lowerer = LowererAuditState::registered;
            }
            report.productions.push_back(std::move(audited));
        }

        std::sort(report.productions.begin(), report.productions.end(),
                  [](const ProductionCoverageEntry& left, const ProductionCoverageEntry& right) { return left.production < right.production; });
        std::sort(report.ast_outputs.begin(), report.ast_outputs.end(),
                  [](const AstOutputCoverageEntry& left, const AstOutputCoverageEntry& right) { return left.node_kind < right.node_kind; });
        report.valid = catalog.valid() && report.errors.empty();
        return report;
    }

} // namespace intermediate::grammar
