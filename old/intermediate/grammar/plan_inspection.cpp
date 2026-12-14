#include "intermediate/grammar/plan_inspection.hpp"

#include <algorithm>
#include <functional>
#include <limits>
#include <unordered_map>
#include <utility>

namespace intermediate::grammar {
    namespace {

        struct DependencyNode {
            ProductionId id;
            const ProductionSchema* schema = nullptr;
            std::vector<usize> dependencies;
        };

        ProductionReadinessEntry resource_entry(ProductionId id) {
            return ProductionReadinessEntry{
                id, DependencyReadiness::resource_limit, false, {}, {id}, "Grammar dependency inspection exceeded its resource limit"};
        }

        bool matches_capture_kind(CaptureValueKind kind, const SyntaxPlanNode& node) noexcept {
            switch (kind) {
            case CaptureValueKind::token:
                return std::holds_alternative<SyntaxPlanNode::Token>(node.content);
            case CaptureValueKind::production:
                return std::holds_alternative<SyntaxPlanNode::Production>(node.content);
            case CaptureValueKind::plan_node:
                return true;
            }
            return false;
        }

    } // namespace

    ProductionReadinessReport inspect_production_readiness(const SyntaxPlanCatalog& catalog, ProductionId root, usize maximum_productions) {
        ProductionReadinessReport report{root};
        if (maximum_productions == 0) {
            report.resource_exhausted = true;
            report.productions.push_back(resource_entry(root));
            return report;
        }

        std::vector<DependencyNode> nodes;
        std::unordered_map<std::uint32_t, usize> indices;
        const auto add = [&](ProductionId id) -> std::optional<usize> {
            if (const auto found = indices.find(id.value); found != indices.end()) {
                return found->second;
            }
            if (nodes.size() >= maximum_productions) {
                return std::nullopt;
            }
            const usize index = nodes.size();
            indices.emplace(id.value, index);
            nodes.push_back(DependencyNode{id, catalog.find(id), {}});
            return index;
        };
        if (!add(root)) {
            report.resource_exhausted = true;
            report.productions.push_back(resource_entry(root));
            return report;
        }
        for (usize index = 0; index < nodes.size(); ++index) {
            if (nodes[index].schema == nullptr) {
                continue;
            }
            const std::vector<ProductionId> dependencies = nodes[index].schema->dependencies;
            for (const ProductionId dependency : dependencies) {
                const auto dependency_index = add(dependency);
                if (!dependency_index) {
                    report.resource_exhausted = true;
                    report.productions.push_back(resource_entry(root));
                    return report;
                }
                nodes[index].dependencies.push_back(*dependency_index);
            }
        }

        std::vector<std::ptrdiff_t> discovery(nodes.size(), -1);
        std::vector<usize> low_link(nodes.size());
        std::vector<usize> stack;
        std::vector<bool> on_stack(nodes.size(), false);
        std::vector<usize> component_of(nodes.size(), std::numeric_limits<usize>::max());
        std::vector<std::vector<usize>> components;
        std::ptrdiff_t next_discovery = 0;
        std::function<void(usize)> connect = [&](usize current) {
            discovery[current] = next_discovery;
            low_link[current] = static_cast<usize>(next_discovery++);
            stack.push_back(current);
            on_stack[current] = true;
            for (const usize dependency : nodes[current].dependencies) {
                if (discovery[dependency] < 0) {
                    connect(dependency);
                    low_link[current] = std::min(low_link[current], low_link[dependency]);
                } else if (on_stack[dependency]) {
                    low_link[current] = std::min(low_link[current], static_cast<usize>(discovery[dependency]));
                }
            }
            if (low_link[current] != static_cast<usize>(discovery[current])) {
                return;
            }
            const usize component = components.size();
            components.emplace_back();
            while (!stack.empty()) {
                const usize member = stack.back();
                stack.pop_back();
                on_stack[member] = false;
                component_of[member] = component;
                components.back().push_back(member);
                if (member == current) {
                    break;
                }
            }
        };
        for (usize index = 0; index < nodes.size(); ++index) {
            if (discovery[index] < 0) {
                connect(index);
            }
        }

        struct ComponentReadiness {
            DependencyReadiness local = DependencyReadiness::complete;
            bool ready = false;
            bool evaluated = false;
            bool evaluating = false;
            usize blocking_dependency = std::numeric_limits<usize>::max();
        };
        std::vector<ComponentReadiness> readiness(components.size());
        std::vector<std::vector<ProductionId>> cycle_paths(components.size());
        std::vector<bool> recursive(components.size(), false);
        for (usize component = 0; component < components.size(); ++component) {
            const std::vector<usize>& members = components[component];
            recursive[component] = members.size() > 1;
            for (const usize member : members) {
                if (nodes[member].schema == nullptr) {
                    readiness[component].local = DependencyReadiness::missing;
                    continue;
                }
                if (nodes[member].schema->completeness == ProductionCompleteness::incomplete) {
                    readiness[component].local = DependencyReadiness::incomplete;
                } else if (nodes[member].schema->completeness == ProductionCompleteness::unresolved &&
                           readiness[component].local == DependencyReadiness::complete) {
                    readiness[component].local = DependencyReadiness::unresolved;
                }
                for (const usize dependency : nodes[member].dependencies) {
                    if (dependency == member) {
                        recursive[component] = true;
                    }
                }
            }

            if (!recursive[component]) {
                continue;
            }
            const usize start = *std::min_element(members.begin(), members.end(),
                                                  [&](usize left, usize right) { return nodes[left].id.value < nodes[right].id.value; });
            bool path_found = false;
            for (const usize first : nodes[start].dependencies) {
                if (component_of[first] != component) {
                    continue;
                }
                std::vector<usize> path{start, first};
                std::vector<bool> visited(nodes.size(), false);
                visited[start] = true;
                std::function<bool(usize)> find_back = [&](usize current) {
                    if (current == start) {
                        return true;
                    }
                    if (visited[current]) {
                        return false;
                    }
                    visited[current] = true;
                    for (const usize next : nodes[current].dependencies) {
                        if (component_of[next] != component) {
                            continue;
                        }
                        path.push_back(next);
                        if (find_back(next)) {
                            return true;
                        }
                        path.pop_back();
                    }
                    return false;
                };
                if (find_back(first)) {
                    for (const usize item : path) {
                        cycle_paths[component].push_back(nodes[item].id);
                    }
                    path_found = true;
                    break;
                }
            }
            if (!path_found) {
                for (const usize member : members) {
                    cycle_paths[component].push_back(nodes[member].id);
                }
                cycle_paths[component].push_back(nodes[start].id);
            }
        }

        std::function<bool(usize)> evaluate = [&](usize component) {
            ComponentReadiness& current = readiness[component];
            if (current.evaluated) {
                return current.ready;
            }
            if (current.evaluating) {
                return false;
            }
            current.evaluating = true;
            bool ready = current.local == DependencyReadiness::complete;
            for (const usize member : components[component]) {
                for (const usize dependency : nodes[member].dependencies) {
                    const usize dependency_component = component_of[dependency];
                    if (dependency_component == component) {
                        continue;
                    }
                    if (!evaluate(dependency_component)) {
                        if (current.blocking_dependency == std::numeric_limits<usize>::max()) {
                            current.blocking_dependency = dependency;
                        }
                        ready = false;
                    }
                }
            }
            current.ready = ready;
            current.evaluating = false;
            current.evaluated = true;
            return ready;
        };
        for (usize component = 0; component < components.size(); ++component) {
            evaluate(component);
        }

        report.productions.reserve(nodes.size());
        for (usize index = 0; index < nodes.size(); ++index) {
            const usize component = component_of[index];
            const ComponentReadiness& component_state = readiness[component];
            ProductionReadinessEntry entry;
            entry.production = nodes[index].id;
            entry.readiness = component_state.ready ? DependencyReadiness::complete : component_state.local;
            entry.recursive = recursive[component];
            entry.cycle_path = cycle_paths[component];
            if (!component_state.ready && entry.readiness == DependencyReadiness::complete) {
                entry.readiness = DependencyReadiness::blocked;
                usize current = index;
                entry.dependency_path.push_back(nodes[current].id);
                std::vector<bool> visited(nodes.size(), false);
                while (component_of[current] == component && !visited[current]) {
                    visited[current] = true;
                    usize blocking = std::numeric_limits<usize>::max();
                    for (const usize dependency : nodes[current].dependencies) {
                        if (component_of[dependency] != component && !readiness[component_of[dependency]].ready) {
                            blocking = dependency;
                            break;
                        }
                    }
                    if (blocking == std::numeric_limits<usize>::max()) {
                        break;
                    }
                    current = blocking;
                    entry.dependency_path.push_back(nodes[current].id);
                }
            } else if (!component_state.ready) {
                entry.dependency_path.push_back(nodes[index].id);
            }
            if (nodes[index].schema == nullptr) {
                entry.note = "The grammar catalog has no schema for this dependency";
            } else if (!nodes[index].schema->completeness_note.empty()) {
                entry.note = nodes[index].schema->completeness_note;
            } else if (entry.readiness == DependencyReadiness::blocked) {
                entry.note = "A grammar dependency is not ready";
            }
            report.productions.push_back(std::move(entry));
        }
        const auto root_index = indices.find(root.value);
        if (root_index != indices.end()) {
            report.ready = readiness[component_of[root_index->second]].ready;
        }
        return report;
    }

    SyntaxPlanInspectionView::SyntaxPlanInspectionView(const SyntaxPlanArena& arena, const SyntaxPlanCatalog& catalog, SyntaxPlanNode::ID root,
                                                       usize maximum_nodes)
        : _arena(arena), _catalog(catalog), _root(root), _maximum_nodes(maximum_nodes) {
        if (_arena.find(_root) == nullptr) {
            _status = PlanInspectionStatus::invalid_id;
            return;
        }
        _status = PlanInspectionStatus::valid;
        if (!inspect_node(_root, 0) && _status == PlanInspectionStatus::valid) {
            _status = PlanInspectionStatus::malformed;
        }
    }

    ProductionReadinessReport SyntaxPlanInspectionView::readiness() const {
        return _production ? inspect_production_readiness(_catalog, *_production) : ProductionReadinessReport{};
    }

    bool SyntaxPlanInspectionView::inspect_node(SyntaxPlanNode::ID id, usize depth) {
        if (_active.contains(id)) {
            _status = PlanInspectionStatus::malformed;
            return false;
        }
        if (_visited.contains(id)) {
            return true;
        }
        if (depth > _maximum_nodes || _visited_count >= _maximum_nodes) {
            _status = PlanInspectionStatus::resource_limit;
            return false;
        }
        const SyntaxPlanNode* node = _arena.find(id);
        if (node == nullptr) {
            _status = PlanInspectionStatus::invalid_id;
            return false;
        }
        _visited.insert(id);
        _active.insert(id);
        ++_visited_count;
        bool valid = true;
        if (const auto* token = std::get_if<SyntaxPlanNode::Token>(&node->content)) {
            valid = _arena.retains(token->provenance);
        } else if (const auto* production = std::get_if<SyntaxPlanNode::Production>(&node->content)) {
            if (id == _root) {
                _production = production->production;
            }
            valid = inspect_production(id, *production, depth);
        } else if (const auto* structure = std::get_if<SyntaxPlanNode::Structure>(&node->content)) {
            valid = (structure->kind == SyntaxPlanNode::Structure::Kind::alternative) == structure->selected_alternative.has_value() &&
                    (structure->kind == SyntaxPlanNode::Structure::Kind::capture) == structure->capture.has_value() &&
                    (structure->kind != SyntaxPlanNode::Structure::Kind::capture || structure->children.size() == 1) &&
                    (structure->kind != SyntaxPlanNode::Structure::Kind::optional || structure->children.size() <= 1) &&
                    (structure->kind == SyntaxPlanNode::Structure::Kind::delimited_list
                         ? (structure->list_element_count == 0 ? structure->children.size() == 1
                                                               : structure->list_element_count <= std::numeric_limits<usize>::max() / 2 &&
                                                                     structure->children.size() == structure->list_element_count * 2)
                         : structure->list_element_count == 0);
            for (const SyntaxPlanNode::ID child : structure->children) {
                valid = inspect_node(child, depth + 1) && valid;
            }
        } else if (const auto* prefix = std::get_if<SyntaxPlanNode::SequencePrefix>(&node->content)) {
            valid = prefix->length != 0 && inspect_node(prefix->next, depth + 1) && (!prefix->prefix || inspect_node(*prefix->prefix, depth + 1));
        } else if (const auto* choice = std::get_if<SyntaxPlanNode::Choice>(&node->content)) {
            valid = !choice->alternatives.empty();
            for (usize index = 0; index < choice->alternatives.size(); ++index) {
                const auto& alternative = choice->alternatives[index];
                _choices.push_back(InspectedChoiceAlternative{id, index, alternative.plan, alternative.endpoint, alternative.grammar_context,
                                                              alternative.lookup_context, alternative.family, alternative.commit});
                valid = _arena.accepts(alternative.endpoint) && inspect_node(alternative.plan, depth + 1) && valid;
            }
            for (const ParseFailureTrace& failure : choice->failures) {
                valid = _arena.accepts(failure.cursor) && valid;
            }
        } else if (const auto* incomplete = std::get_if<SyntaxPlanNode::Incomplete>(&node->content)) {
            _incomplete.push_back(InspectedIncompletePlan{id, incomplete->failure, incomplete->recovery});
            valid = _arena.accepts(incomplete->failure.cursor);
        }
        _active.erase(id);
        if (!valid && _status == PlanInspectionStatus::valid) {
            _status = PlanInspectionStatus::malformed;
        }
        return valid;
    }

    bool SyntaxPlanInspectionView::inspect_production(SyntaxPlanNode::ID id, const SyntaxPlanNode::Production& production, usize depth) {
        const ProductionSchema* schema = _catalog.find(production.production);
        if (schema == nullptr || !inspect_capture_shape(*schema, production)) {
            if (_status == PlanInspectionStatus::valid) {
                _status = PlanInspectionStatus::malformed;
            }
            return false;
        }
        usize work = 0;
        std::unordered_set<SyntaxPlanNode::ID, SyntaxPlanNode::ID::Hash> active;
        std::function<bool(SyntaxPlanNode::ID)> collect_children = [&](SyntaxPlanNode::ID child_id) {
            if (++work > _maximum_nodes) {
                _status = PlanInspectionStatus::resource_limit;
                return false;
            }
            if (active.contains(child_id)) {
                _status = PlanInspectionStatus::malformed;
                return false;
            }
            const SyntaxPlanNode* child = _arena.find(child_id);
            if (child == nullptr) {
                _status = PlanInspectionStatus::invalid_id;
                return false;
            }
            if (const auto* nested = std::get_if<SyntaxPlanNode::Production>(&child->content)) {
                const ProductionSchema* child_schema = _catalog.find(nested->production);
                _children.push_back(InspectedChildProduction{
                    id, child_id, nested->production, child_schema == nullptr ? ProductionCompleteness::unresolved : child_schema->completeness});
                return true;
            }
            if (std::holds_alternative<SyntaxPlanNode::Token>(child->content) || std::holds_alternative<SyntaxPlanNode::Choice>(child->content) ||
                std::holds_alternative<SyntaxPlanNode::Incomplete>(child->content)) {
                return true;
            }
            active.insert(child_id);
            bool valid = true;
            if (const auto* structure = std::get_if<SyntaxPlanNode::Structure>(&child->content)) {
                for (const SyntaxPlanNode::ID nested : structure->children) {
                    valid = collect_children(nested) && valid;
                }
            } else if (const auto* prefix = std::get_if<SyntaxPlanNode::SequencePrefix>(&child->content)) {
                valid = collect_children(prefix->next) && (!prefix->prefix || collect_children(*prefix->prefix));
            } else {
                valid = false;
            }
            active.erase(child_id);
            return valid;
        };
        for (const SyntaxPlanNode::ID child_id : production.children) {
            if (!collect_children(child_id)) {
                return false;
            }
        }
        for (const SyntaxPlanNode::ID child_id : production.children) {
            if (!inspect_node(child_id, depth + 1)) {
                return false;
            }
        }
        return true;
    }

    bool SyntaxPlanInspectionView::inspect_capture_shape(const ProductionSchema& schema, const SyntaxPlanNode::Production& production) const {
        std::vector<std::pair<CaptureId, SyntaxPlanNode::ID>> captures;
        std::unordered_set<SyntaxPlanNode::ID, SyntaxPlanNode::ID::Hash> visited;
        usize work = 0;
        std::function<bool(SyntaxPlanNode::ID)> collect = [&](SyntaxPlanNode::ID id) {
            if (++work > _maximum_nodes) {
                return false;
            }
            const SyntaxPlanNode* node = _arena.find(id);
            if (node == nullptr) {
                return false;
            }
            if (!visited.insert(id).second || std::holds_alternative<SyntaxPlanNode::Production>(node->content) ||
                std::holds_alternative<SyntaxPlanNode::Choice>(node->content) || std::holds_alternative<SyntaxPlanNode::Incomplete>(node->content) ||
                std::holds_alternative<SyntaxPlanNode::Token>(node->content)) {
                return true;
            }
            if (const auto* prefix = std::get_if<SyntaxPlanNode::SequencePrefix>(&node->content)) {
                return (!prefix->prefix || collect(*prefix->prefix)) && collect(prefix->next);
            }
            const auto* structure = std::get_if<SyntaxPlanNode::Structure>(&node->content);
            if (structure == nullptr) {
                return false;
            }
            if (structure->kind == SyntaxPlanNode::Structure::Kind::capture) {
                captures.emplace_back(*structure->capture, id);
            }
            for (const SyntaxPlanNode::ID child : structure->children) {
                if (!collect(child)) {
                    return false;
                }
            }
            return true;
        };
        for (const SyntaxPlanNode::ID child : production.children) {
            if (!collect(child)) {
                return false;
            }
        }

        for (usize index = 0; index < captures.size(); ++index) {
            const auto schema_capture = std::find_if(schema.captures.begin(), schema.captures.end(),
                                                     [&](const CaptureSchema& capture) { return capture.id == captures[index].first; });
            if (schema_capture == schema.captures.end()) {
                return false;
            }
            for (usize other = index + 1; other < captures.size(); ++other) {
                if (captures[index].first == captures[other].first && schema_capture->cardinality != CaptureCardinality::repeated) {
                    return false;
                }
            }
            const SyntaxPlanNode* capture_node = _arena.find(captures[index].second);
            const auto* structure = capture_node == nullptr ? nullptr : std::get_if<SyntaxPlanNode::Structure>(&capture_node->content);
            if (structure == nullptr || structure->children.size() != 1) {
                return false;
            }
            const SyntaxPlanNode* value = _arena.find(structure->children.front());
            if (value == nullptr || !matches_capture_kind(schema_capture->kind, *value)) {
                if (value == nullptr || (!std::holds_alternative<SyntaxPlanNode::Choice>(value->content) &&
                                         !std::holds_alternative<SyntaxPlanNode::Incomplete>(value->content))) {
                    return false;
                }
            }
        }
        return true;
    }

    CaptureInspectionResult SyntaxPlanInspectionView::capture(CaptureId id, CaptureValueKind expected_kind) const {
        if (_status == PlanInspectionStatus::resource_limit) {
            return {CaptureInspectionStatus::resource_limit, {}, false};
        }
        if (_status != PlanInspectionStatus::valid || !_production) {
            return {CaptureInspectionStatus::malformed, {}, false};
        }
        const SyntaxPlanNode* root_node = _arena.find(_root);
        const auto* production = root_node == nullptr ? nullptr : std::get_if<SyntaxPlanNode::Production>(&root_node->content);
        const ProductionSchema* schema = _production ? _catalog.find(*_production) : nullptr;
        if (production == nullptr || schema == nullptr) {
            return {CaptureInspectionStatus::malformed, {}, false};
        }
        const auto descriptor =
            std::find_if(schema->captures.begin(), schema->captures.end(), [&](const CaptureSchema& value) { return value.id == id; });
        if (descriptor == schema->captures.end()) {
            return {CaptureInspectionStatus::unknown_capture, {}, false};
        }
        if (descriptor->kind != expected_kind) {
            return {CaptureInspectionStatus::wrong_kind, {}, false};
        }

        std::vector<SyntaxPlanNode::ID> occurrences;
        std::unordered_set<SyntaxPlanNode::ID, SyntaxPlanNode::ID::Hash> visited;
        usize work = 0;
        std::function<bool(SyntaxPlanNode::ID)> collect = [&](SyntaxPlanNode::ID node_id) {
            if (++work > _maximum_nodes) {
                return false;
            }
            const SyntaxPlanNode* node = _arena.find(node_id);
            if (node == nullptr) {
                return false;
            }
            if (!visited.insert(node_id).second || std::holds_alternative<SyntaxPlanNode::Production>(node->content) ||
                std::holds_alternative<SyntaxPlanNode::Choice>(node->content) || std::holds_alternative<SyntaxPlanNode::Incomplete>(node->content) ||
                std::holds_alternative<SyntaxPlanNode::Token>(node->content)) {
                return true;
            }
            if (const auto* prefix = std::get_if<SyntaxPlanNode::SequencePrefix>(&node->content)) {
                return (!prefix->prefix || collect(*prefix->prefix)) && collect(prefix->next);
            }
            const auto* structure = std::get_if<SyntaxPlanNode::Structure>(&node->content);
            if (structure == nullptr) {
                return false;
            }
            if (structure->kind == SyntaxPlanNode::Structure::Kind::capture && structure->capture == id) {
                occurrences.push_back(node_id);
            }
            for (const SyntaxPlanNode::ID child : structure->children) {
                if (!collect(child)) {
                    return false;
                }
            }
            return true;
        };
        for (const SyntaxPlanNode::ID child : production->children) {
            if (!collect(child)) {
                return {CaptureInspectionStatus::malformed, {}, false};
            }
        }
        if (occurrences.empty()) {
            return {descriptor->cardinality == CaptureCardinality::exactly_one ? CaptureInspectionStatus::malformed : CaptureInspectionStatus::absent,
                    {},
                    false};
        }
        if ((descriptor->cardinality == CaptureCardinality::exactly_one && occurrences.size() != 1) ||
            (descriptor->cardinality == CaptureCardinality::optional && occurrences.size() > 1)) {
            return {CaptureInspectionStatus::malformed, {}, false};
        }

        CaptureInspectionResult result{CaptureInspectionStatus::present, {}, false};
        usize token_work = 0;
        const auto collect_tokens = [&](auto&& self, SyntaxPlanNode::ID node_id) -> bool {
            if (++token_work > _maximum_nodes) {
                result.status = CaptureInspectionStatus::resource_limit;
                return false;
            }
            const SyntaxPlanNode* node = _arena.find(node_id);
            if (node == nullptr) {
                return false;
            }
            if (const auto* token = std::get_if<SyntaxPlanNode::Token>(&node->content)) {
                if (!_arena.retains(token->provenance)) {
                    return false;
                }
                result.values.push_back(InspectedTokenCapture{&token->provenance});
                return true;
            }
            if (std::holds_alternative<SyntaxPlanNode::Choice>(node->content)) {
                result.status = CaptureInspectionStatus::choice;
                return false;
            }
            if (std::holds_alternative<SyntaxPlanNode::Incomplete>(node->content)) {
                result.status = CaptureInspectionStatus::incomplete;
                return false;
            }
            if (std::holds_alternative<SyntaxPlanNode::Production>(node->content)) {
                return false;
            }
            if (const auto* prefix = std::get_if<SyntaxPlanNode::SequencePrefix>(&node->content)) {
                return (!prefix->prefix || self(self, *prefix->prefix)) && self(self, prefix->next);
            }
            const auto* structure = std::get_if<SyntaxPlanNode::Structure>(&node->content);
            if (structure == nullptr) {
                return false;
            }
            if (structure->kind == SyntaxPlanNode::Structure::Kind::delimited_list && structure->list_element_count == 0) {
                result.present_empty_list = true;
            }
            for (const SyntaxPlanNode::ID child : structure->children) {
                if (!self(self, child)) {
                    return false;
                }
            }
            return true;
        };

        for (const SyntaxPlanNode::ID occurrence : occurrences) {
            const SyntaxPlanNode* occurrence_node = _arena.find(occurrence);
            const auto* capture_node = occurrence_node == nullptr ? nullptr : std::get_if<SyntaxPlanNode::Structure>(&occurrence_node->content);
            if (capture_node == nullptr || capture_node->children.size() != 1) {
                return {CaptureInspectionStatus::malformed, {}, false};
            }
            const SyntaxPlanNode::ID value_id = capture_node->children.front();
            const SyntaxPlanNode* value = _arena.find(value_id);
            if (value == nullptr) {
                return {CaptureInspectionStatus::malformed, {}, false};
            }
            std::unordered_set<SyntaxPlanNode::ID, SyntaxPlanNode::ID::Hash> list_nodes;
            usize list_work = 0;
            std::function<bool(SyntaxPlanNode::ID)> inspect_lists = [&](SyntaxPlanNode::ID current_id) {
                if (++list_work > _maximum_nodes) {
                    result.status = CaptureInspectionStatus::resource_limit;
                    return false;
                }
                const SyntaxPlanNode* current = _arena.find(current_id);
                if (current == nullptr) {
                    return false;
                }
                if (!list_nodes.insert(current_id).second || std::holds_alternative<SyntaxPlanNode::Production>(current->content) ||
                    std::holds_alternative<SyntaxPlanNode::Choice>(current->content) ||
                    std::holds_alternative<SyntaxPlanNode::Incomplete>(current->content) ||
                    std::holds_alternative<SyntaxPlanNode::Token>(current->content)) {
                    return true;
                }
                if (const auto* prefix = std::get_if<SyntaxPlanNode::SequencePrefix>(&current->content)) {
                    return (!prefix->prefix || inspect_lists(*prefix->prefix)) && inspect_lists(prefix->next);
                }
                const auto* structure = std::get_if<SyntaxPlanNode::Structure>(&current->content);
                if (structure == nullptr) {
                    return false;
                }
                if (structure->kind == SyntaxPlanNode::Structure::Kind::delimited_list && structure->list_element_count == 0) {
                    result.present_empty_list = true;
                }
                for (const SyntaxPlanNode::ID child : structure->children) {
                    if (!inspect_lists(child)) {
                        return false;
                    }
                }
                return true;
            };
            if (!inspect_lists(value_id)) {
                if (result.status != CaptureInspectionStatus::resource_limit) {
                    result.status = CaptureInspectionStatus::malformed;
                }
                return result;
            }
            if (expected_kind == CaptureValueKind::token) {
                if (!collect_tokens(collect_tokens, value_id)) {
                    if (result.status != CaptureInspectionStatus::choice && result.status != CaptureInspectionStatus::incomplete) {
                        result.status = CaptureInspectionStatus::malformed;
                    }
                    return result;
                }
            } else if (expected_kind == CaptureValueKind::production) {
                if (const auto* child = std::get_if<SyntaxPlanNode::Production>(&value->content)) {
                    const ProductionSchema* child_schema = _catalog.find(child->production);
                    result.values.push_back(InspectedPlanCapture{
                        value_id, child->production, child_schema == nullptr ? ProductionCompleteness::unresolved : child_schema->completeness});
                } else if (std::holds_alternative<SyntaxPlanNode::Choice>(value->content)) {
                    result.status = CaptureInspectionStatus::choice;
                    return result;
                } else if (std::holds_alternative<SyntaxPlanNode::Incomplete>(value->content)) {
                    result.status = CaptureInspectionStatus::incomplete;
                    return result;
                } else {
                    return {CaptureInspectionStatus::malformed, {}, false};
                }
            } else {
                result.values.push_back(InspectedOpaqueCapture{value_id});
            }
        }
        return result;
    }

} // namespace intermediate::grammar
