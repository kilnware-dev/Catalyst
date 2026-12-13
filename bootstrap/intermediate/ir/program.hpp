#pragma once

#include "intermediate/ir/body.hpp"
#include "intermediate/ir/declarations.hpp"

namespace intermediate::ir {

    struct SemanticFactContext {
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
            usize result = FunctionDecl::ID::Hash{}(context.owner_declaration);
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

    // This IR slice carries validated layouts and signatures plus resolved
    // expression result types. Bodies remain connected to parser declarations
    // until body lowering moves into the IR in a later slice.
    struct Program {
        // Type and expression IDs index these append-only vectors; do not erase or reorder entries.
        std::vector<Type> types;
        std::vector<Class> classes;
        std::vector<Concept> concepts;
        std::vector<Function> functions;
        std::vector<FunctionInstance> function_instances;
        std::vector<TypedExpression> typed_expressions;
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
            const ExpressionKey key{expression.kind, expression.index, std::move(context)};
            if (const auto existing = _expression_indices.find(key); existing != _expression_indices.end()) {
                typed_expressions[existing->second].type = type;
                typed_expressions[existing->second].discardability = discardability;
                return;
            }
            _expression_indices.emplace(key, typed_expressions.size());
            typed_expressions.push_back(TypedExpression{expression, key.context, type, discardability});
        }

        const TypedExpression* find_typed_expression(Expr::ID expression, const SemanticFactContext& context) const {
            const ExpressionKey key{expression.kind, expression.index, context};
            const auto found = _expression_indices.find(key);
            return found == _expression_indices.end() ? nullptr : &typed_expressions[found->second];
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

        std::optional<FunctionInstance::ID> get_or_create_function_instance(FunctionInstanceKey key, FunctionDecl::ID source_declaration);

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
            SemanticFactContext context;
            bool operator==(const ExpressionKey&) const = default;
        };

        struct ExpressionKeyHash {
            usize operator()(const ExpressionKey& key) const noexcept {
                usize result = (Expr::Kind::Hash{}(key.kind) << 1) ^ Expr::Index::Hash{}(key.index);
                const usize context_hash = SemanticFactContextHash{}(key.context);
                result ^= context_hash + static_cast<usize>(0x9e3779b9) + (result << 6) + (result >> 2);
                return result;
            }
        };

        std::unordered_map<Type, Type::ID, TypeHash, TypeEqual> _type_ids;
        std::unordered_map<ExpressionKey, usize, ExpressionKeyHash> _expression_indices;
        std::unordered_map<FunctionInstanceKey, FunctionInstance::ID, FunctionInstanceKeyHash> _function_instance_ids;
    };

} // namespace intermediate::ir
