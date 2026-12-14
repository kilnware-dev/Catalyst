#pragma once

#include "intermediate/ir/body.hpp"
#include "intermediate/ir/declarations.hpp"

namespace intermediate::ir {

    struct SemanticFactContext {
        // Facts belong to an instantiated function body. The remaining fields
        // describe the lookup/substitution environment and are retained so a
        // context remains self describing and independently checkable.
        FunctionInstance::ID instance;
        FunctionDecl::ID owner_declaration;
        FunctionEntity::ID function_entity;
        ClassEntity::ID primary_class;
        std::vector<Type::ID> class_arguments;
        std::vector<Type::ID> function_arguments;
        LookupPoint definition_lookup;

        bool operator==(const SemanticFactContext&) const = default;
    };

    struct SemanticFactContextHash {
        usize operator()(const SemanticFactContext& context) const noexcept {
            usize result = FunctionInstance::ID::Hash{}(context.instance);
            combine(result, FunctionDecl::ID::Hash{}(context.owner_declaration));
            combine(result, FunctionEntity::ID::Hash{}(context.function_entity));
            combine(result, ClassEntity::ID::Hash{}(context.primary_class));
            combine(result, identifier<frontend::SourceFile>::Hash{}(context.definition_lookup.file));
            combine(result, context.definition_lookup.offset);
            for (const Type::ID argument : context.class_arguments) {
                combine(result, Type::ID::Hash{}(argument));
            }
            for (const Type::ID argument : context.function_arguments) {
                combine(result, Type::ID::Hash{}(argument));
            }
            combine(result, context.class_arguments.size());
            combine(result, context.function_arguments.size());
            return result;
        }

      private:
        static void combine(usize& seed, usize value) noexcept {
            seed ^= value + static_cast<usize>(0x9e3779b9) + (seed << 6) + (seed >> 2);
        }
    };

    struct TypedExpression {
        Expr::ID syntax_expression;
        SemanticFactContext context;
        Type::ID type;
        ExpressionDiscardability discardability = ExpressionDiscardability::requires_explicit_discard;
    };

    struct RelocationFact {
        Expr::ID syntax_expression;
        FunctionInstance::ID instance;
        RelocationSourceKind source_kind = RelocationSourceKind::ordinary_indirect_designation;
    };

    struct SelectedFunctionFact {
        Expr::ID syntax_expression;
        FunctionInstance::ID instance;
        FunctionDecl::ID function;
        std::vector<usize> receiver_base_path;
        std::optional<CanonicalFunctionInstanceKey> target_key;
        std::optional<FunctionInstance::Signature> resolved_signature;
    };

    // The result of resolving a dispatch belongs to the function instance,
    // because both its operand signature and propagation target are subject
    // to substitution. Lowering consumes this mapping instead of resolving
    // branch types from source syntax again.
    struct ResultDispatchFact {
        enum class Form : unsigned char { abbreviated, compound };
        enum class Outcome : unsigned char { select, propagate, yield, transfer };
        struct Alternative {
            Type::ID payload_type;
            Outcome outcome = Outcome::select;
            std::optional<usize> target_alternative;
            std::optional<usize> source_branch;
        };

        Expr::ID syntax_expression;
        FunctionInstance::ID instance;
        Form form = Form::abbreviated;
        Type::ID source_result_type;
        std::optional<Type::ID> expression_result_type;
        usize selected_alternative = 0;
        std::vector<Alternative> alternatives;
    };

    struct ConstructionPlan {
        enum class Kind : unsigned char { implicit_default, selected_constructor, direct_scalar_initialization };

        // The syntax site is a variable declaration or an expression whose
        // type resolves to a construction target.
        Expr::ID syntax_site;
        FunctionInstance::ID instance;
        Type::ID object_type;
        std::optional<Expr::ID> storage_expression;
        std::optional<Type::ID> storage_pointer_type;
        Kind kind = Kind::implicit_default;
        std::optional<CanonicalFunctionInstanceKey> constructor_key;
        std::optional<FunctionDecl::ID> constructor_declaration;
        std::vector<Expr::ID> arguments;
        std::vector<Type::ID> parameter_types;
        std::vector<Type::ID> effective_failures;
        bool effective_failures_complete = false;
        bool requires_destruction = false;
        bool trivial_memberwise_default_init = false;
        std::vector<DefaultInitializationAction> default_initialization_actions;
    };

    // Object-valued returns retain their source identity until lowering has
    // selected the result destination. The source expression is a temporary
    // reference, while designated_object is the local identity whose
    // destruction responsibility is transferred by move construction.
    struct ReturnFact {
        enum class Initialization : unsigned char { move_from_temporary_reference };

        Expr::ID syntax_statement;
        FunctionInstance::ID instance;
        Expr::ID source_expression;
        Expr::ID designated_object;
        Type::ID object_type;
        Type::ID destination_type;
        std::optional<usize> result_alternative;
        Initialization initialization = Initialization::move_from_temporary_reference;
    };

    // The program owns canonical declarations, instance-context semantic
    // facts, and the monomorphic bodies consumed by downstream backends.
    struct Program {
        // Type and expression IDs index these append-only vectors; do not erase or reorder entries.
        std::vector<Type> types;
        std::vector<Class> classes;
        std::vector<Concept> concepts;
        std::vector<Function> functions;
        std::vector<FunctionInstance> function_instances;
        std::vector<TypedExpression> typed_expressions;
        std::vector<RelocationFact> relocation_facts;
        std::vector<SelectedFunctionFact> selected_function_facts;
        std::vector<ResultDispatchFact> result_dispatch_facts;
        std::vector<ConstructionPlan> construction_plans;
        std::vector<ReturnFact> return_facts;
        std::unordered_map<FunctionDecl::ID, ConstraintFormula, FunctionDecl::ID::Hash> resolved_function_constraints;

        Type::ID intern_type(Type type) {
            if (const auto existing = _type_ids.find(type); existing != _type_ids.end()) {
                return existing->second;
            }
            type.id = Type::ID{static_cast<u32>(types.size() + 1)};
            types.push_back(std::move(type));
            _type_ids.emplace(types.back(), types.back().id);
            return types.back().id;
        }

        std::optional<TypePattern> make_type_pattern(Type::ID id) {
            const Type* source = find_type(id);
            if (source == nullptr) {
                return std::nullopt;
            }

            const Type type = *source;
            TypePattern pattern;
            if (type.kind == TypeKind::template_parameter && type.template_parameter) {
                pattern.base = *type.template_parameter;
            } else {
                Type base = type;
                base.id = {};
                base.type_arguments.clear();
                base.result_alternatives.clear();
                base.pointer_depth = 0;
                base.reference_kind = ReferenceKind::none;
                base.array_extents.clear();
                base.qualifiers = {};
                pattern.base = intern_type(std::move(base));
            }
            pattern.pointer_depth = type.pointer_depth;
            pattern.reference_kind = type.reference_kind;
            if (type.qualifiers != TypeQualifiers{}) {
                pattern.qualifiers = type.qualifiers;
            }
            pattern.array_extents = type.array_extents;
            pattern.type_arguments.reserve(type.type_arguments.size());
            for (const Type::ID argument : type.type_arguments) {
                auto argument_pattern = make_type_pattern(argument);
                if (!argument_pattern) {
                    return std::nullopt;
                }
                pattern.type_arguments.push_back(std::move(*argument_pattern));
            }
            pattern.result_alternatives.reserve(type.result_alternatives.size());
            for (const Type::ID alternative : type.result_alternatives) {
                auto alternative_pattern = make_type_pattern(alternative);
                if (!alternative_pattern) {
                    return std::nullopt;
                }
                pattern.result_alternatives.push_back(std::move(*alternative_pattern));
            }
            return pattern;
        }

        void set_expression_type(Expr::ID expression, SemanticFactContext context, Type::ID type, ExpressionDiscardability discardability) {
            const ExpressionKey key{expression.kind, expression.index, context.instance};
            if (const auto existing = _expression_indices.find(key); existing != _expression_indices.end()) {
                typed_expressions[existing->second].type = type;
                typed_expressions[existing->second].discardability = discardability;
                return;
            }
            _expression_indices.emplace(key, typed_expressions.size());
            typed_expressions.push_back(TypedExpression{expression, std::move(context), type, discardability});
        }

        const TypedExpression* find_typed_expression(Expr::ID expression, const SemanticFactContext& context) const {
            const ExpressionKey key{expression.kind, expression.index, context.instance};
            const auto found = _expression_indices.find(key);
            return found == _expression_indices.end() ? nullptr : &typed_expressions[found->second];
        }

        void set_relocation_fact(RelocationFact fact) {
            const ExpressionKey key{fact.syntax_expression.kind, fact.syntax_expression.index, fact.instance};
            if (const auto found = _relocation_fact_indices.find(key); found != _relocation_fact_indices.end()) {
                relocation_facts[found->second] = std::move(fact);
                return;
            }
            _relocation_fact_indices.emplace(key, relocation_facts.size());
            relocation_facts.push_back(std::move(fact));
        }

        const RelocationFact* find_relocation_fact(Expr::ID expression, FunctionInstance::ID instance) const {
            const ExpressionKey key{expression.kind, expression.index, instance};
            const auto found = _relocation_fact_indices.find(key);
            return found == _relocation_fact_indices.end() ? nullptr : &relocation_facts[found->second];
        }

        void set_selected_function(Expr::ID expression, FunctionInstance::ID instance, FunctionDecl::ID function,
                                   std::vector<usize> receiver_base_path = {},
                                   std::optional<CanonicalFunctionInstanceKey> target_key = std::nullopt,
                                   std::optional<FunctionInstance::Signature> resolved_signature = std::nullopt) {
            const ExpressionKey key{expression.kind, expression.index, instance};
            if (const auto found = _selected_functions.find(key); found != _selected_functions.end()) {
                selected_function_facts[found->second].function = function;
                selected_function_facts[found->second].receiver_base_path = std::move(receiver_base_path);
                selected_function_facts[found->second].target_key = std::move(target_key);
                selected_function_facts[found->second].resolved_signature = std::move(resolved_signature);
                return;
            }
            _selected_functions.emplace(key, selected_function_facts.size());
            selected_function_facts.push_back(
                SelectedFunctionFact{expression, instance, function, std::move(receiver_base_path), std::move(target_key),
                                     std::move(resolved_signature)});
        }

        std::optional<FunctionDecl::ID> find_selected_function(Expr::ID expression, FunctionInstance::ID instance) const {
            const auto found = _selected_functions.find(ExpressionKey{expression.kind, expression.index, instance});
            return found == _selected_functions.end() ? std::nullopt
                                                       : std::optional<FunctionDecl::ID>{selected_function_facts[found->second].function};
        }

        const SelectedFunctionFact* find_selected_function_fact(Expr::ID expression, FunctionInstance::ID instance) const {
            const auto found = _selected_functions.find(ExpressionKey{expression.kind, expression.index, instance});
            return found == _selected_functions.end() ? nullptr : &selected_function_facts[found->second];
        }

        void set_result_dispatch_fact(ResultDispatchFact fact) {
            const ExpressionKey key{fact.syntax_expression.kind, fact.syntax_expression.index, fact.instance};
            if (const auto found = _result_dispatch_indices.find(key); found != _result_dispatch_indices.end()) {
                result_dispatch_facts[found->second] = std::move(fact);
                return;
            }
            _result_dispatch_indices.emplace(key, result_dispatch_facts.size());
            result_dispatch_facts.push_back(std::move(fact));
        }

        const ResultDispatchFact* find_result_dispatch_fact(Expr::ID expression, FunctionInstance::ID instance) const {
            const auto found = _result_dispatch_indices.find(ExpressionKey{expression.kind, expression.index, instance});
            return found == _result_dispatch_indices.end() ? nullptr : &result_dispatch_facts[found->second];
        }

        void set_construction_plan(ConstructionPlan plan) {
            const ExpressionKey key{plan.syntax_site.kind, plan.syntax_site.index, plan.instance};
            if (const auto found = _construction_plan_indices.find(key); found != _construction_plan_indices.end()) {
                construction_plans[found->second] = std::move(plan);
                return;
            }
            _construction_plan_indices.emplace(key, construction_plans.size());
            construction_plans.push_back(std::move(plan));
        }

        const ConstructionPlan* find_construction_plan(Expr::ID expression, FunctionInstance::ID instance) const {
            const auto found = _construction_plan_indices.find(ExpressionKey{expression.kind, expression.index, instance});
            return found == _construction_plan_indices.end() ? nullptr : &construction_plans[found->second];
        }

        void set_return_fact(ReturnFact fact) {
            const ExpressionKey key{fact.syntax_statement.kind, fact.syntax_statement.index, fact.instance};
            if (const auto found = _return_fact_indices.find(key); found != _return_fact_indices.end()) {
                return_facts[found->second] = std::move(fact);
                return;
            }
            _return_fact_indices.emplace(key, return_facts.size());
            return_facts.push_back(std::move(fact));
        }

        const ReturnFact* find_return_fact(Expr::ID statement, FunctionInstance::ID instance) const {
            const auto found = _return_fact_indices.find(ExpressionKey{statement.kind, statement.index, instance});
            return found == _return_fact_indices.end() ? nullptr : &return_facts[found->second];
        }

        const Type* find_type(Type::ID id) const {
            if (!id) {
                return nullptr;
            }
            const usize index = id.index();
            if (index >= types.size()) {
                return nullptr;
            }
            return &types[index];
        }

        Class* find_class(Class::ID id) {
            if (!id) {
                return nullptr;
            }
            const usize index = id.index();
            if (index >= classes.size()) {
                return nullptr;
            }
            return &classes[index];
        }

        const Class* find_class(Class::ID id) const {
            if (!id) {
                return nullptr;
            }
            const usize index = id.index();
            if (index >= classes.size()) {
                return nullptr;
            }
            return &classes[index];
        }

        const Concept* find_concept(Concept::ID id) const {
            if (!id) {
                return nullptr;
            }
            const usize index = id.index();
            if (index >= concepts.size()) {
                return nullptr;
            }
            return &concepts[index];
        }

        std::optional<Type::ID> substitute_type(const TypePattern& pattern, const TypeSubstitution& substitution) {
            Type::ID base_type;
            if (const auto* concrete = std::get_if<Type::ID>(&pattern.base)) {
                base_type = *concrete;
            } else {
                const auto binding = substitution.find(std::get<TemplateParameterId>(pattern.base));
                if (binding == substitution.end()) {
                    return std::nullopt;
                }
                base_type = binding->second;
            }

            const Type* base = find_type(base_type);
            if (base == nullptr) {
                return std::nullopt;
            }

            Type resolved = *base;
            if (!pattern.type_arguments.empty()) {
                resolved.type_arguments.clear();
                resolved.type_arguments.reserve(pattern.type_arguments.size());
                for (const TypePattern& argument : pattern.type_arguments) {
                    const auto substituted_argument = substitute_type(argument, substitution);
                    if (!substituted_argument) {
                        return std::nullopt;
                    }
                    resolved.type_arguments.push_back(*substituted_argument);
                }
            }
            if (!pattern.result_alternatives.empty()) {
                resolved.result_alternatives.clear();
                resolved.result_alternatives.reserve(pattern.result_alternatives.size());
                for (const TypePattern& alternative : pattern.result_alternatives) {
                    const auto substituted_alternative = substitute_type(alternative, substitution);
                    if (!substituted_alternative) {
                        return std::nullopt;
                    }
                    resolved.result_alternatives.push_back(*substituted_alternative);
                }
            }
            resolved.pointer_depth += pattern.pointer_depth;
            if (pattern.reference_kind != ReferenceKind::none) {
                resolved.reference_kind = pattern.reference_kind;
            }
            if (pattern.qualifiers) {
                resolved.qualifiers = *pattern.qualifiers;
            }
            resolved.array_extents.insert(resolved.array_extents.end(), pattern.array_extents.begin(), pattern.array_extents.end());
            return intern_type(std::move(resolved));
        }

        std::optional<FunctionInstance::Signature> resolve_function_signature(const Function& declaration,
                                                                               const TypeSubstitution& bindings) {
            if (declaration.parameter_patterns.size() != declaration.parameters.size()) {
                return std::nullopt;
            }
            FunctionInstance::Signature signature;
            signature.is_variadic = declaration.is_variadic;
            signature.c_linkage = declaration.c_linkage;
            signature.parameters = declaration.parameters;
            for (usize index = 0; index < signature.parameters.size(); ++index) {
                const auto type = substitute_type(declaration.parameter_patterns[index], bindings);
                if (!type) {
                    return std::nullopt;
                }
                signature.parameters[index].type = *type;
            }
            if (const auto* ordinary = std::get_if<OrdinaryResultContract>(&declaration.contract)) {
                const auto type = substitute_type(ordinary->pattern, bindings);
                if (!type) {
                    return std::nullopt;
                }
                OrdinaryResultContract result = *ordinary;
                result.type = *type;
                signature.contract = std::move(result);
            } else {
                const auto& source = std::get<ConstructorContract>(declaration.contract);
                if (source.direct_failure_patterns.size() != source.direct_failures.size()) {
                    return std::nullopt;
                }
                ConstructorContract result = source;
                result.direct_failures.clear();
                result.effective_failures.clear();
                for (const TypePattern& pattern : source.direct_failure_patterns) {
                    const auto type = substitute_type(pattern, bindings);
                    if (!type) {
                        return std::nullopt;
                    }
                    result.direct_failures.push_back(*type);
                }
                if (source.effective_failures_complete) {
                    if (source.effective_failure_patterns.size() != source.effective_failures.size()) {
                        return std::nullopt;
                    }
                    for (const TypePattern& pattern : source.effective_failure_patterns) {
                        const auto type = substitute_type(pattern, bindings);
                        if (!type) {
                            result.effective_failures.clear();
                            result.effective_failures_complete = false;
                            break;
                        }
                        result.effective_failures.push_back(*type);
                    }
                }
                signature.contract = std::move(result);
            }
            return signature;
        }

        // Deduction only updates the caller's bindings when the full pattern matches.
        bool deduce_type(const TypePattern& pattern, Type::ID argument, TypeSubstitution& substitution) {
            TypeSubstitution candidate = substitution;
            if (!deduce_type_into(pattern, argument, candidate)) {
                return false;
            }
            substitution = std::move(candidate);
            return true;
        }

        const Function* find_function(FunctionDecl::ID id) const {
            if (!id) {
                return nullptr;
            }
            const usize index = id.index();
            if (index >= functions.size()) {
                return nullptr;
            }
            return &functions[index];
        }

        std::optional<FunctionInstance::ID> get_or_create_function_instance(CanonicalFunctionInstanceKey key,
                                                                            FunctionDecl::ID source_declaration);

        // Resolve a specialization's signature without requesting its body.
        // Bindings contain both enclosing-class and function parameters.
        bool resolve_function_instance_signature(FunctionInstance::ID instance, const Function& declaration,
                                                 const TypeSubstitution& bindings);

        FunctionInstance* find_function_instance(FunctionInstance::ID id) {
            if (!id || id.index() >= function_instances.size()) {
                return nullptr;
            }
            return &function_instances[id.index()];
        }

        const FunctionInstance* find_function_instance(FunctionInstance::ID id) const {
            if (!id || id.index() >= function_instances.size()) {
                return nullptr;
            }
            return &function_instances[id.index()];
        }

        FunctionInstance* find_function_instance(const CanonicalFunctionInstanceKey& key) {
            const auto found = _function_instance_ids.find(key);
            return found == _function_instance_ids.end() ? nullptr : find_function_instance(found->second);
        }

        const FunctionInstance* find_function_instance(const CanonicalFunctionInstanceKey& key) const {
            const auto found = _function_instance_ids.find(key);
            return found == _function_instance_ids.end() ? nullptr : find_function_instance(found->second);
        }

      private:
        bool deduce_type_into(const TypePattern& pattern, Type::ID argument, TypeSubstitution& substitution) {
            const Type* actual_pointer = find_type(argument);
            if (actual_pointer == nullptr) {
                return false;
            }
            const Type actual = *actual_pointer;

            if (const auto* parameter = std::get_if<TemplateParameterId>(&pattern.base)) {
                if (!pattern.type_arguments.empty() || !pattern.result_alternatives.empty()) {
                    return false;
                }
                if (pattern.pointer_depth == 0 && pattern.reference_kind == ReferenceKind::none && pattern.array_extents.empty() &&
                    !pattern.qualifiers) {
                    const auto existing = substitution.find(*parameter);
                    if (existing != substitution.end()) {
                        return existing->second == argument;
                    }
                    substitution.emplace(*parameter, argument);
                    return true;
                }
                if (actual.pointer_depth < pattern.pointer_depth || (actual.pointer_depth > pattern.pointer_depth && pattern.pointer_depth == 0) ||
                    actual.array_extents != pattern.array_extents || actual.reference_kind != pattern.reference_kind ||
                    (pattern.qualifiers && actual.qualifiers != *pattern.qualifiers)) {
                    return false;
                }
                Type deduced = actual;
                deduced.id = {};
                deduced.pointer_depth -= pattern.pointer_depth;
                deduced.array_extents.clear();
                if (pattern.qualifiers && deduced.pointer_depth == 0) {
                    deduced.qualifiers = {};
                }
                const Type::ID deduced_id = intern_type(std::move(deduced));
                const auto existing = substitution.find(*parameter);
                if (existing != substitution.end()) {
                    return existing->second == deduced_id;
                }
                substitution.emplace(*parameter, deduced_id);
                return true;
            }

            if (actual.pointer_depth != pattern.pointer_depth || actual.array_extents != pattern.array_extents ||
                actual.reference_kind != pattern.reference_kind || (pattern.qualifiers && actual.qualifiers != *pattern.qualifiers)) {
                return false;
            }

            const Type* expected = find_type(std::get<Type::ID>(pattern.base));
            if (expected == nullptr || expected->kind != actual.kind || expected->builtin != actual.builtin ||
                expected->unresolved_name != actual.unresolved_name || expected->class_type != actual.class_type ||
                expected->intrinsic_type != actual.intrinsic_type || expected->template_parameter != actual.template_parameter ||
                actual.type_arguments.size() != pattern.type_arguments.size() ||
                actual.result_alternatives.size() != pattern.result_alternatives.size()) {
                return false;
            }

            Type base = actual;
            base.pointer_depth = 0;
            base.reference_kind = ReferenceKind::none;
            base.array_extents.clear();
            base.qualifiers = {};
            base.type_arguments.clear();
            base.result_alternatives.clear();
            const Type::ID base_id = find_canonical_type(base);
            if (base_id != std::get<Type::ID>(pattern.base)) {
                return false;
            }

            for (usize index = 0; index < pattern.type_arguments.size(); ++index) {
                if (!deduce_type_into(pattern.type_arguments[index], actual.type_arguments[index], substitution)) {
                    return false;
                }
            }
            for (usize index = 0; index < pattern.result_alternatives.size(); ++index) {
                if (!deduce_type_into(pattern.result_alternatives[index], actual.result_alternatives[index], substitution)) {
                    return false;
                }
            }
            return true;
        }

        Type::ID find_canonical_type(const Type& type) const {
            const auto found = _type_ids.find(type);
            return found == _type_ids.end() ? Type::ID{} : found->second;
        }

        struct ExpressionKey {
            Expr::Kind kind;
            Expr::Index index;
            FunctionInstance::ID instance;
            bool operator==(const ExpressionKey&) const = default;
        };

        struct ExpressionKeyHash {
            usize operator()(const ExpressionKey& key) const noexcept {
                usize result = (Expr::Kind::Hash{}(key.kind) << 1) ^ Expr::Index::Hash{}(key.index);
                const usize instance_hash = FunctionInstance::ID::Hash{}(key.instance);
                result ^= instance_hash + static_cast<usize>(0x9e3779b9) + (result << 6) + (result >> 2);
                return result;
            }
        };

        std::unordered_map<Type, Type::ID, TypeHash, TypeEqual> _type_ids;
        std::unordered_map<ExpressionKey, usize, ExpressionKeyHash> _expression_indices;
        std::unordered_map<ExpressionKey, usize, ExpressionKeyHash> _relocation_fact_indices;
        std::unordered_map<ExpressionKey, usize, ExpressionKeyHash> _selected_functions;
        std::unordered_map<ExpressionKey, usize, ExpressionKeyHash> _result_dispatch_indices;
        std::unordered_map<ExpressionKey, usize, ExpressionKeyHash> _construction_plan_indices;
        std::unordered_map<ExpressionKey, usize, ExpressionKeyHash> _return_fact_indices;
        std::unordered_map<CanonicalFunctionInstanceKey, FunctionInstance::ID, CanonicalFunctionInstanceKey::Hash> _function_instance_ids;
    };

} // namespace intermediate::ir
