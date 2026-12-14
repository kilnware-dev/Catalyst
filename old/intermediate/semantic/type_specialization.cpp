#include "intermediate/semantic/type_specialization.hpp"
#include "intermediate/semantic/diagnostics.hpp"

#include "core/integer_type.hpp"
#include "intermediate/expr/concept.hpp"
#include "intermediate/expr/function.hpp"
#include "intermediate/expr/variable.hpp"

#include <algorithm>
#include <functional>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace intermediate::detail {

using core::BuiltinType;
using ir::CanonicalTypeKey;

core::Diagnostics specialize_source_types(CinnabarAST& ast, frontend::TokenBuffer& tokens, ir::Program& program, ClassIds& class_ids,
                                                  usize& specialization_count, const DeclarationVisibilityIndex* declaration_visibility,
                                                  const DeclarationCatalog& source_declarations,
                                                  const DeclarationScopeIndex& declaration_scopes) {
    using ClassKey = CanonicalClassSpecializationKey;
    core::Diagnostics diagnostics;
    StringInterner& interner = tokens.string_interner();
    using AliasMap = std::unordered_map<frontend::Token::Symbol, std::vector<usize>, frontend::Token::Symbol::Hash>;
    AliasMap aliases;
    const auto& alias_declarations = ast.pool<TypeAliasDecl>();
    for (usize index = 0; index < alias_declarations.size(); ++index) {
        const TypeAliasDecl& declaration = alias_declarations[index];
        if (!aliases[declaration.symbol].empty()) {
            add_semantic_error(diagnostics, declaration.name_span, "Duplicate type alias: " + std::string(interner.find(declaration.name)));
        }
        aliases[declaration.symbol].push_back(index);
    }
    for (const ClassDecl& declaration : ast.pool<ClassDecl>()) {
        if (aliases.contains(declaration.symbol)) {
            add_semantic_error(diagnostics, declaration.name_span,
                               "A type alias and class cannot have the same name: " + std::string(interner.find(declaration.name)));
        }
    }

    std::unordered_set<TemplateParameterId, TemplateParameterId::Hash> pack_parameters;
    const auto collect_pack_parameters = [&](const auto& declarations) {
        for (const auto& declaration : declarations) {
            for (const TemplateParameterDecl& parameter : declaration.template_parameters) {
                if (parameter.is_pack) {
                    pack_parameters.insert(parameter.id);
                }
            }
        }
    };
    collect_pack_parameters(ast.pool<ClassDecl>());
    collect_pack_parameters(ast.pool<TypeAliasDecl>());
    collect_pack_parameters(ast.pool<FunctionDecl>());
    collect_pack_parameters(ast.pool<ConceptDecl>());
    if (!diagnostics.errors.empty()) {
        return diagnostics;
    }

    std::unordered_map<usize, TypeSyntax> resolved_aliases;
    std::unordered_set<usize> active_aliases;
    std::function<bool(TypeSyntax&, core::SourceSpan, usize)> canonicalize_type;
    std::function<std::optional<TypeSyntax>(usize, usize)> resolve_alias;
    resolve_alias = [&](usize index, usize depth) -> std::optional<TypeSyntax> {
        if (const auto found = resolved_aliases.find(index); found != resolved_aliases.end()) {
            return found->second;
        }
        if (!active_aliases.insert(index).second) {
            const TypeAliasDecl& declaration = alias_declarations[index];
            add_semantic_error(diagnostics, declaration.name_span,
                               "Cyclic type alias involving '" + std::string(interner.find(declaration.name)) + "'");
            return std::nullopt;
        }
        const TypeAliasDecl& declaration = alias_declarations[index];
        TypeSyntax target = declaration.target;
        if (!canonicalize_type(target, declaration.name_span, depth + 1)) {
            active_aliases.erase(index);
            return std::nullopt;
        }
        target.alias_provenance.push_back(TypeAliasDeclId{static_cast<u32>(index + 1)});
        active_aliases.erase(index);
        resolved_aliases.emplace(index, target);
        return target;
    };
    canonicalize_type = [&](TypeSyntax& type, core::SourceSpan span, usize depth) {
        if (depth > 64) {
            diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, span, "Type alias expansion depth exceeded");
            return false;
        }
        for (TypeSyntax& argument : type.type_arguments) {
            if (!canonicalize_type(argument, span, depth + 1)) {
                return false;
            }
        }
        if (type.template_parameter) {
            if (pack_parameters.contains(*type.template_parameter) && !type.template_pack_expansion) {
                diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span,
                                                "A type parameter pack must be expanded in a type argument list");
                return false;
            }
            return true;
        }
        if (type.template_pack_expansion) {
            diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span, "Only a type parameter pack can be expanded");
            return false;
        }
        std::optional<usize> alias_index;
        if (declaration_visibility != nullptr && span.file) {
            const auto visible_aliases = declaration_visibility->visible_candidates(
                DeclarationKey::named(type.symbol), DeclarationKind::type_alias, LookupPoint{span.file, span.offset});
            if (!visible_aliases.empty()) {
                alias_index = visible_aliases.front()->syntax.index.index();
            }
        } else if (declaration_visibility == nullptr) {
            const auto alias = aliases.find(type.symbol);
            if (alias != aliases.end() && !alias->second.empty()) {
                alias_index = alias->second.front();
            }
        }
        if (!alias_index) {
            return true;
        }
        const std::string alias_name = type.name;
        const TypeSyntax usage = type;
        const usize selected_alias_index = *alias_index;
        const TypeAliasDecl& declaration = alias_declarations[selected_alias_index];
        TypeSyntax canonical;
        std::vector<TypeSyntax> resolved_arguments;
        if (declaration.template_parameters.empty()) {
            if (!usage.type_arguments.empty()) {
                add_semantic_error(diagnostics, span, "A non-template type alias cannot have type arguments");
                return false;
            }
            auto resolved = resolve_alias(selected_alias_index, depth);
            if (!resolved) {
                return false;
            }
            canonical = std::move(*resolved);
        } else {
            const auto pack_parameter = std::find_if(declaration.template_parameters.begin(), declaration.template_parameters.end(),
                                                     [](const TemplateParameterDecl& parameter) { return parameter.is_pack; });
            const usize fixed_parameter_count = static_cast<usize>(std::distance(declaration.template_parameters.begin(), pack_parameter));
            if (pack_parameter == declaration.template_parameters.end() &&
                usage.type_arguments.size() > declaration.template_parameters.size()) {
                add_semantic_error(diagnostics, span,
                                   std::format("Alias template '{}' accepts at most {} type argument(s)", alias_name,
                                               declaration.template_parameters.size()));
                return false;
            }
            if (!active_aliases.insert(selected_alias_index).second) {
                add_semantic_error(diagnostics, span, "Recursive type alias template involving '" + alias_name + "'");
                return false;
            }
            template_detail::TypeSubstitution substitution;
            template_detail::TypePackSubstitution pack_substitution;
            const usize explicit_fixed_count = std::min(usage.type_arguments.size(), fixed_parameter_count);
            resolved_arguments.assign(usage.type_arguments.begin(), usage.type_arguments.begin() + explicit_fixed_count);
            for (usize index = 0; index < explicit_fixed_count; ++index) {
                substitution.emplace(declaration.template_parameters[index].id, resolved_arguments[index]);
            }
            bool valid = true;
            for (usize index = resolved_arguments.size(); index < fixed_parameter_count; ++index) {
                const auto& default_type = declaration.template_parameters[index].default_type;
                if (!default_type) {
                    add_semantic_error(diagnostics, span,
                                       std::format("Alias template '{}' is missing type argument {}", alias_name, index + 1));
                    valid = false;
                    break;
                }
                TypeSyntax argument = *default_type;
                if (!template_detail::substitute_type(argument, substitution, pack_substitution) ||
                    !canonicalize_type(argument, declaration.name_span, depth + 1)) {
                    valid = false;
                    break;
                }
                substitution.emplace(declaration.template_parameters[index].id, argument);
                resolved_arguments.push_back(std::move(argument));
            }
            if (valid && pack_parameter != declaration.template_parameters.end()) {
                std::vector<TypeSyntax> pack_arguments;
                pack_arguments.assign(usage.type_arguments.begin() + explicit_fixed_count, usage.type_arguments.end());
                const TemplateParameterId pack_id = pack_parameter->id;
                pack_substitution.emplace(pack_id, std::move(pack_arguments));
                resolved_arguments.insert(resolved_arguments.end(), usage.type_arguments.begin() + explicit_fixed_count,
                                          usage.type_arguments.end());
            }
            if (valid) {
                canonical = declaration.target;
                valid = template_detail::substitute_type(canonical, substitution, pack_substitution) &&
                        canonicalize_type(canonical, declaration.name_span, depth + 1);
            }
            active_aliases.erase(selected_alias_index);
            if (!valid) {
                return false;
            }
            canonical.alias_provenance.push_back(TypeAliasDeclId{static_cast<u32>(selected_alias_index + 1)});
        }
        canonical.pointer_depth += usage.pointer_depth;
        canonical.array_extents.insert(canonical.array_extents.end(), usage.array_extents.begin(), usage.array_extents.end());
        if (usage.qualifiers.object_is_const()) {
            canonical.qualifiers.object_constness = ObjectConstness::const_object;
        }
        if (usage.qualifiers.has_mutable_access()) {
            canonical.qualifiers.access = AccessQualification::mutable_access;
        }
        if (usage.qualifiers.is_slice()) {
            canonical.qualifiers.shape = TypeShape::slice;
        }
        if (usage.binding_constness == BindingConstness::const_binding) {
            canonical.binding_constness = BindingConstness::const_binding;
        }
        canonical.alias_spelling = alias_name;
        canonical.alias_arguments = std::move(resolved_arguments);
        type = std::move(canonical);
        return true;
    };

    for (TypeAliasDecl& declaration : ast.pool<TypeAliasDecl>()) {
        if (!declaration.template_parameters.empty()) {
            continue;
        }
        for (TemplateParameterDecl& parameter : declaration.template_parameters) {
            if (parameter.default_type && !canonicalize_type(*parameter.default_type, parameter.span, 0)) {
                return diagnostics;
            }
        }
        if (!canonicalize_type(declaration.target, declaration.name_span, 0)) {
            return diagnostics;
        }
    }
    const auto type_has_template_parameter = [](auto&& self, const TypeSyntax& type) -> bool {
        return type.template_parameter.has_value() || std::any_of(type.type_arguments.begin(), type.type_arguments.end(),
                                                                  [&](const TypeSyntax& argument) { return self(self, argument); });
    };
    for (ClassDecl& declaration : ast.pool<ClassDecl>()) {
        for (TemplateParameterDecl& parameter : declaration.template_parameters) {
            if (parameter.default_type && !canonicalize_type(*parameter.default_type, parameter.span, 0)) {
                return diagnostics;
            }
        }
        for (TypeSyntax& argument : declaration.specialization_arguments) {
            if (!canonicalize_type(argument, declaration.name_span, 0)) {
                return diagnostics;
            }
        }
        for (DataMemberDecl& member : declaration.data_members) {
            if (!declaration.template_parameters.empty() && type_has_template_parameter(type_has_template_parameter, member.type)) {
                continue;
            }
            if (!canonicalize_type(member.type, member.span, 0)) {
                return diagnostics;
            }
        }
    }
    const auto canonicalize_constraint = [&](auto&& self, ConstraintExpression& constraint, core::SourceSpan span) -> bool {
        if (constraint.kind == ConstraintExpression::Kind::predicate) {
            if (!constraint.predicate) {
                return false;
            }
            const auto canonicalize_arguments = [&](std::vector<TypeSyntax>& arguments) {
                return std::all_of(arguments.begin(), arguments.end(),
                                   [&](TypeSyntax& argument) { return canonicalize_type(argument, span, 0); });
            };
            if (auto* named = std::get_if<NamedConceptReference>(&*constraint.predicate)) {
                return canonicalize_arguments(named->type_arguments);
            }
            return canonicalize_arguments(std::get<InlineConceptReference>(*constraint.predicate).captured_arguments);
        }
        return (!constraint.left || self(self, *constraint.left, span)) && (!constraint.right || self(self, *constraint.right, span));
    };
    for (FunctionDecl& declaration : ast.pool<FunctionDecl>()) {
        for (TemplateParameterDecl& parameter : declaration.template_parameters) {
            if (parameter.default_type && !canonicalize_type(*parameter.default_type, parameter.span, 0)) {
                return diagnostics;
            }
        }
        if (declaration.constraint && !canonicalize_constraint(canonicalize_constraint, *declaration.constraint, declaration.name_span)) {
            return diagnostics;
        }
        for (TypeSyntax& argument : declaration.template_arguments) {
            if (!canonicalize_type(argument, declaration.name_span, 0)) {
                return diagnostics;
            }
        }
        if (!canonicalize_type(declaration.return_type, declaration.name_span, 0)) {
            return diagnostics;
        }
        for (TypeSyntax& alternative : declaration.return_alternatives) {
            if (!canonicalize_type(alternative, declaration.name_span, 0)) {
                return diagnostics;
            }
        }
        for (TypeSyntax& failure : declaration.constructor_failures) {
            if (!canonicalize_type(failure, declaration.name_span, 0)) {
                return diagnostics;
            }
        }
        for (FunctionParameter& parameter : declaration.parameters) {
            if (!canonicalize_type(parameter.type, parameter.span, 0)) {
                return diagnostics;
            }
        }
    }
    for (VariableDecl& declaration : ast.pool<VariableDecl>()) {
        if (!canonicalize_type(declaration.type, declaration.name_span, 0)) {
            return diagnostics;
        }
    }
    for (usize cast_index = 0; cast_index < ast.pool<CastExpr>().size(); ++cast_index) {
        CastExpr& expression = ast.pool<CastExpr>()[cast_index];
        if (!canonicalize_type(expression.target_type, expression.target_type_span, 0)) {
            return diagnostics;
        }
    }
    for (ResultDispatchExpr& expression : ast.pool<ResultDispatchExpr>()) {
        const core::SourceSpan span = expression.operand.span;
        if (expression.abbreviated_type && !canonicalize_type(*expression.abbreviated_type, span, 0)) {
            return diagnostics;
        }
        if (expression.explicit_result_type && !canonicalize_type(*expression.explicit_result_type, span, 0)) {
            return diagnostics;
        }
        for (ResultDispatchExpr::Branch& branch : expression.branches) {
            if (branch.alternative && !canonicalize_type(*branch.alternative, span, 0)) {
                return diagnostics;
            }
        }
    }
    for (ConceptDecl& declaration : ast.pool<ConceptDecl>()) {
        for (TemplateParameterDecl& parameter : declaration.template_parameters) {
            if (parameter.default_type && !canonicalize_type(*parameter.default_type, parameter.span, 0)) {
                return diagnostics;
            }
        }
        for (OperationRequirement& requirement : declaration.requirements) {
            if (requirement.member_owner && !canonicalize_type(*requirement.member_owner, requirement.span, 0)) {
                return diagnostics;
            }
            for (TypeSyntax& parameter : requirement.parameter_types) {
                if (!canonicalize_type(parameter, requirement.span, 0)) {
                    return diagnostics;
                }
            }
            if (requirement.return_type && !canonicalize_type(*requirement.return_type, requirement.span, 0)) {
                return diagnostics;
            }
            for (TypeSyntax& alternative : requirement.return_alternatives) {
                if (!canonicalize_type(alternative, requirement.span, 0)) {
                    return diagnostics;
                }
            }
        }
    }

    std::unordered_map<frontend::Token::Symbol, Expr::ID, frontend::Token::Symbol::Hash> class_templates;
    std::unordered_map<frontend::Token::Symbol, Expr::ID, frontend::Token::Symbol::Hash> class_declarations;
    const auto template_parameter_index = [](const std::vector<TemplateParameterDecl>& parameters,
                                             TemplateParameterId id) -> std::optional<usize> {
        for (usize index = 0; index < parameters.size(); ++index) {
            if (parameters[index].id == id) {
                return index;
            }
        }
        return std::nullopt;
    };
    const auto same_default_type = [&](auto&& self, const TypeSyntax& left, const std::vector<TemplateParameterDecl>& left_parameters,
                                       const TypeSyntax& right, const std::vector<TemplateParameterDecl>& right_parameters) -> bool {
        const auto left_parameter =
            left.template_parameter ? template_parameter_index(left_parameters, *left.template_parameter) : std::nullopt;
        const auto right_parameter =
            right.template_parameter ? template_parameter_index(right_parameters, *right.template_parameter) : std::nullopt;
        if (left_parameter != right_parameter || left.template_parameter.has_value() != right.template_parameter.has_value()) {
            return false;
        }
        if (left.base_kind != right.base_kind) return false;
        if (left.base_kind != TypeSyntax::BaseKind::template_parameter &&
            (left.builtin != right.builtin || left.symbol != right.symbol || left.intrinsic_type != right.intrinsic_type)) {
            return false;
        }
        if (left.pointer_depth != right.pointer_depth || left.qualifiers != right.qualifiers ||
            left.binding_constness != right.binding_constness || left.array_extents != right.array_extents ||
            left.type_arguments.size() != right.type_arguments.size()) {
            return false;
        }
        for (usize index = 0; index < left.type_arguments.size(); ++index) {
            if (!self(self, left.type_arguments[index], left_parameters, right.type_arguments[index], right_parameters)) {
                return false;
            }
        }
        return true;
    };
    for (usize index = 0; index < ast.pool<ClassDecl>().size(); ++index) {
        const ClassDecl& declaration = ast.pool<ClassDecl>()[index];
        if (declaration.specialization_origin) {
            continue;
        }
        const Expr::ID id{CinnabarAST::kind<ClassDecl>(), Expr::Index{static_cast<u32>(index + 1)}};
        const auto existing = class_declarations.find(declaration.symbol);
        if (existing != class_declarations.end()) {
            const ClassDecl& previous = get<ClassDecl>(ast, existing->second);
            if (previous.template_parameters.size() != declaration.template_parameters.size()) {
                add_semantic_error(diagnostics, declaration.name_span, "Conflicting class template parameter lists");
            } else {
                for (usize parameter_index = 0; parameter_index < declaration.template_parameters.size(); ++parameter_index) {
                    if (previous.template_parameters[parameter_index].is_pack != declaration.template_parameters[parameter_index].is_pack) {
                        add_semantic_error(diagnostics, declaration.name_span, "Conflicting class template parameter lists");
                        break;
                    }
                    const auto& previous_default = previous.template_parameters[parameter_index].default_type;
                    const auto& current_default = declaration.template_parameters[parameter_index].default_type;
                    if (previous_default.has_value() != current_default.has_value() ||
                        (previous_default && !same_default_type(same_default_type, *previous_default, previous.template_parameters,
                                                                *current_default, declaration.template_parameters))) {
                        add_semantic_error(diagnostics, declaration.name_span, "Conflicting default type arguments for class template");
                    }
                }
            }
        }
        if (existing == class_declarations.end() || (!get<ClassDecl>(ast, existing->second).is_definition && declaration.is_definition)) {
            class_declarations[declaration.symbol] = id;
        }
        if (!declaration.template_parameters.empty()) {
            const auto template_existing = class_templates.find(declaration.symbol);
            if (template_existing == class_templates.end() ||
                (!get<ClassDecl>(ast, template_existing->second).is_definition && declaration.is_definition)) {
                class_templates[declaration.symbol] = id;
            }
        }
    }

    TypeIdentity type_identity(program, class_ids, interner);
    FunctionDeclarationIdentityService declaration_identity(ast, declaration_visibility, class_ids, program);
    FunctionEntityIndex function_entities(ast, source_declarations, declaration_scopes, class_ids, program, declaration_visibility);
    std::unordered_map<ClassKey, ir::Class::ID, ClassKey::Hash> specializations;
    std::unordered_set<ClassKey, ClassKey::Hash> active_default_resolutions;
    for (usize index = 0; index < ast.pool<ClassDecl>().size(); ++index) {
        const ClassDecl& declaration = ast.pool<ClassDecl>()[index];
        if (!declaration.specialization_origin) {
            continue;
        }
        const auto primary = class_ids.find(declaration.specialization_origin);
        const auto instance = class_ids.find(declaration.symbol);
        if (primary == class_ids.end() || instance == class_ids.end()) {
            add_semantic_error(diagnostics, declaration.name_span, "Could not resolve the primary class template for this specialization");
            continue;
        }
        const ir::Class* primary_record = program.find_class(primary->second);
        if (primary_record == nullptr || !primary_record->semantic_entity) {
            add_semantic_error(diagnostics, declaration.name_span, "Could not establish the primary class template identity");
            continue;
        }
        ClassKey key;
        key.primary_class = *primary_record->semantic_entity;
        for (const TypeSyntax& argument : declaration.specialization_arguments) {
            const auto canonical_argument = type_identity.canonical_key(type_identity.intern(argument));
            if (!canonical_argument) {
                diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, declaration.name_span,
                                                "Could not establish a canonical class template argument identity");
                break;
            }
            key.arguments.push_back(*canonical_argument);
        }
        if (key.arguments.size() != declaration.specialization_arguments.size()) {
            continue;
        }
        specializations.emplace(key, instance->second);
        ir::Class& instance_record = program.classes[instance->second.index()];
        instance_record.primary_template = primary->second;
        instance_record.template_arguments.clear();
        for (const TypeSyntax& argument : declaration.specialization_arguments) {
            instance_record.template_arguments.push_back(type_identity.intern(argument));
        }
    }

    usize next_synthetic_symbol = 1;
    struct TemplateDefinitionContext {
        std::vector<TemplateParameterId> parameters;
        std::optional<frontend::Token::Symbol> injected_class;
        bool operator==(const TemplateDefinitionContext&) const = default;
    };
    const auto context_for_function = [&](const FunctionDecl& function) {
        TemplateDefinitionContext context;
        for (const TemplateParameterDecl& parameter : function.template_parameters) {
            context.parameters.push_back(parameter.id);
        }
        if (function.owner_class) {
            const auto owner_template = class_templates.find(*function.owner_class);
            if (owner_template != class_templates.end()) {
                const ClassDecl& owner = get<ClassDecl>(ast, owner_template->second);
                context.injected_class = owner.symbol;
                for (const TemplateParameterDecl& parameter : owner.template_parameters) {
                    context.parameters.push_back(parameter.id);
                }
            }
        }
        std::sort(context.parameters.begin(), context.parameters.end(),
                  [](TemplateParameterId left, TemplateParameterId right) { return left.index() < right.index(); });
        context.parameters.erase(std::unique(context.parameters.begin(), context.parameters.end()), context.parameters.end());
        return context;
    };
    const auto is_dependent_type = [&](auto&& self, const TypeSyntax& type, const TemplateDefinitionContext* context) -> bool {
        if (type.template_parameter) {
            return context == nullptr ||
                   std::find(context->parameters.begin(), context->parameters.end(), *type.template_parameter) != context->parameters.end();
        }
        if (context != nullptr && context->injected_class && type.symbol == *context->injected_class && type.type_arguments.empty() &&
            ) {
            return true;
        }
        return std::any_of(type.type_arguments.begin(), type.type_arguments.end(),
                           [&](const TypeSyntax& argument) { return self(self, argument, context); }) ||
               std::any_of(type.alias_arguments.begin(), type.alias_arguments.end(),
                           [&](const TypeSyntax& argument) { return self(self, argument, context); });
    };
    std::function<bool(TypeSyntax&, core::SourceSpan, usize, const TemplateDefinitionContext*)> specialize_type;
    specialize_type = [&](TypeSyntax& type, core::SourceSpan span, usize depth, const TemplateDefinitionContext* context) {
        if (depth > 64) {
            diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, span, "Class template instantiation depth exceeded");
            return false;
        }
        if (is_dependent_type(is_dependent_type, type, context) || type.template_parameter) {
            return true;
        }
        for (TypeSyntax& argument : type.type_arguments) {
            if (!specialize_type(argument, span, depth + 1, context)) {
                return false;
            }
        }
        const auto template_declaration = class_templates.find(type.symbol);
        std::optional<Expr::ID> visible_template_id;
        if (declaration_visibility != nullptr && span.file) {
            const ClassLookup lookup = declaration_visibility->class_lookup(ast, type.symbol, LookupPoint{span.file, span.offset});
            if (lookup.definition != nullptr) {
                const Expr::ID visible_definition_id = lookup.definition->syntax;
                const ClassDecl& visible_definition = get<ClassDecl>(ast, visible_definition_id);
                if (visible_definition.specialization_origin) {
                    return true;
                }
                if (visible_definition.template_parameters.empty()) {
                    if (!type.type_arguments.empty()) {
                        add_semantic_error(diagnostics, span, "Type is not a class template: " + type.name);
                        return false;
                    }
                    return true;
                }
                visible_template_id = visible_definition_id;
            } else if (template_declaration != class_templates.end()) {
                diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span,
                                                "Class template use requires a visible definition");
                return false;
            }
        }
        if (template_declaration == class_templates.end() && !visible_template_id) {
            if ((!type.type_arguments.empty()) && class_declarations.contains(type.symbol)) {
                add_semantic_error(diagnostics, span, "Type is not a class template: " + type.name);
                return false;
            }
            return true;
        }

        const Expr::ID source_declaration_id = visible_template_id ? *visible_template_id : template_declaration->second;
        const ClassDecl source = get<ClassDecl>(ast, source_declaration_id);
        const auto pack_parameter = std::find_if(source.template_parameters.begin(), source.template_parameters.end(),
                                                 [](const TemplateParameterDecl& parameter) { return parameter.is_pack; });
        const usize fixed_parameter_count = static_cast<usize>(std::distance(source.template_parameters.begin(), pack_parameter));
        if (pack_parameter == source.template_parameters.end() && type.type_arguments.size() > source.template_parameters.size()) {
            add_semantic_error(
                diagnostics, span,
                std::format("Class template '{}' accepts at most {} type argument(s)", type.name, source.template_parameters.size()));
            return false;
        }
        if (!source.is_definition) {
            diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span, "Class template use requires a visible definition");
            return false;
        }
        const auto primary = class_ids.find(type.symbol);
        if (primary == class_ids.end()) {
            add_semantic_error(diagnostics, span, "Could not resolve the primary class template: " + type.name);
            return false;
        }
        const ir::Class* primary_record = program.find_class(primary->second);
        if (primary_record == nullptr || !primary_record->semantic_entity) {
            add_semantic_error(diagnostics, span, "Could not establish the primary class template identity");
            return false;
        }
        ClassKey key;
        key.primary_class = *primary_record->semantic_entity;
        template_detail::TypeSubstitution substitution;
        template_detail::TypePackSubstitution pack_substitution;
        std::vector<TypeSyntax> resolved_arguments;
        const usize explicit_fixed_count = std::min(type.type_arguments.size(), fixed_parameter_count);
        resolved_arguments.assign(type.type_arguments.begin(), type.type_arguments.begin() + explicit_fixed_count);
        for (usize index = 0; index < explicit_fixed_count; ++index) {
            substitution.emplace(source.template_parameters[index].id, resolved_arguments[index]);
        }
        if (pack_parameter != source.template_parameters.end()) {
            std::vector<TypeSyntax> pack_arguments;
            pack_arguments.assign(type.type_arguments.begin() + explicit_fixed_count, type.type_arguments.end());
            pack_substitution.emplace(pack_parameter->id, pack_arguments);
            resolved_arguments.insert(resolved_arguments.end(), pack_arguments.begin(), pack_arguments.end());
        }
        const usize supplied_fixed_count =
            resolved_arguments.size() -
            (pack_parameter != source.template_parameters.end() ? pack_substitution.at(pack_parameter->id).size() : 0);
        if (supplied_fixed_count < fixed_parameter_count) {
            ClassKey default_resolution_key;
            default_resolution_key.primary_class = *primary_record->semantic_entity;
            for (const TypeSyntax& argument : type.type_arguments) {
                const auto canonical_argument = type_identity.canonical_key(type_identity.intern(argument));
                if (!canonical_argument) {
                    diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span,
                                                    "Could not establish a canonical class template default argument identity");
                    return false;
                }
                default_resolution_key.arguments.push_back(*canonical_argument);
            }
            if (!active_default_resolutions.insert(default_resolution_key).second) {
                diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, span, "Recursive class template default arguments");
                return false;
            }
            bool defaults_valid = true;
            for (usize index = supplied_fixed_count; index < fixed_parameter_count; ++index) {
                const auto& default_type = source.template_parameters[index].default_type;
                if (!default_type) {
                    add_semantic_error(diagnostics, span,
                                       std::format("Class template '{}' is missing type argument {}", type.name, index + 1));
                    defaults_valid = false;
                    break;
                }
                TypeSyntax argument = *default_type;
                if (!template_detail::substitute_type(argument, substitution, pack_substitution) ||
                    !specialize_type(argument, span, depth + 1, context)) {
                    defaults_valid = false;
                    break;
                }
                const ir::Type::ID argument_id = type_identity.intern(argument);
                const ir::Type* argument_record = program.find_type(argument_id);
                if (argument_record == nullptr || argument_record->kind == ir::TypeKind::unresolved ||
                    argument_record->kind == ir::TypeKind::template_parameter) {
                    diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span,
                                                    "Class template defaults must resolve to fully resolved types");
                    defaults_valid = false;
                    break;
                }
                substitution.emplace(source.template_parameters[index].id, argument);
                resolved_arguments.insert(resolved_arguments.begin() + index, std::move(argument));
            }
            active_default_resolutions.erase(default_resolution_key);
            if (!defaults_valid) {
                return false;
            }
        }
        std::vector<ir::Type::ID> resolved_argument_ids;
        resolved_argument_ids.reserve(resolved_arguments.size());
        for (const TypeSyntax& argument : resolved_arguments) {
            const ir::Type::ID argument_id = type_identity.intern(argument);
            const ir::Type* argument_record = program.find_type(argument_id);
            if (argument_record == nullptr || argument_record->kind == ir::TypeKind::unresolved ||
                argument_record->kind == ir::TypeKind::template_parameter) {
                diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span,
                                                "Class template arguments must be fully resolved types in this compiler slice");
                return false;
            }
            const auto canonical_argument = type_identity.canonical_key(argument_id);
            if (!canonical_argument) {
                diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, span,
                                                "Could not establish a canonical class template argument identity");
                return false;
            }
            key.arguments.push_back(*canonical_argument);
            resolved_argument_ids.push_back(argument_id);
        }

        ir::Class::ID instance_id;
        if (const auto found = specializations.find(key); found != specializations.end()) {
            instance_id = found->second;
        } else {
            if (specialization_count >= 256) {
                diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, span, "Class template instantiation limit exceeded");
                return false;
            }
            ++specialization_count;
            frontend::Token::Symbol specialization_symbol;
            while (true) {
                const std::string internal_name = std::format("__cinnabar_class_specialization_{}", next_synthetic_symbol++);
                const usize previous_size = interner.size();
                const frontend::Token::Symbol synthetic = interner.intern(internal_name);
                if (interner.size() != previous_size && !class_ids.contains(synthetic)) {
                    specialization_symbol = synthetic;
                    break;
                }
            }
            TypeSyntax specialized_class_type(interner.find(specialization_symbol), specialization_symbol);
            specialized_class_type.type_arguments = resolved_arguments;
            template_detail::InstantiationEnvironment environment{substitution, pack_substitution, {{source.symbol, specialized_class_type}}};
            std::vector<Expr::ID> associated_roots;
            for (const MemberFunctionDecl& method : source.member_functions) {
                const FunctionDecl::ID source_function{static_cast<u32>(method.function.index.index() + 1)};
                const auto entity_id = function_entities.entity_for(source_function);
                const FunctionEntityRecord* entity_record = entity_id ? function_entities.find(*entity_id) : nullptr;
                if (entity_record == nullptr) {
                    continue;
                }
                for (const FunctionDecl::ID declaration : entity_record->declarations) {
                    associated_roots.emplace_back(CinnabarAST::kind<FunctionDecl>(), Expr::Index{static_cast<u32>(declaration.index() + 1)});
                }
            }
            const template_detail::InstantiationUnit unit{source_declaration_id, std::move(associated_roots)};
            const auto instantiated = template_detail::instantiate(ast, unit, environment);
            if (!instantiated) {
                diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, source.name_span,
                                                "Could not instantiate the complete class template syntax graph");
                return false;
            }
            const Expr::ID declaration_id = instantiated->root;
            ClassDecl& specialization = get<ClassDecl>(ast, declaration_id);
            specialization.symbol = specialization_symbol;
            specialization.specialization_origin = type.symbol;
            specialization.specialization_arguments = resolved_arguments;
            for (DataMemberDecl& member : specialization.data_members) {
                if (!canonicalize_type(member.type, member.span, depth + 1)) {
                    return false;
                }
            }
            instance_id = ir::Class::ID{static_cast<u32>(program.classes.size() + 1)};
            const ClassDecl& instance = get<ClassDecl>(ast, declaration_id);
            ir::Class instance_record{instance_id, instance.symbol, std::string(interner.find(instance.name)), declaration_id, true, {}};
            instance_record.primary_template = primary->second;
            instance_record.template_arguments = resolved_argument_ids;
            instance_record.semantic_entity = program.classes.at(primary->second.index()).semantic_entity;
            program.classes.push_back(std::move(instance_record));
            class_ids.emplace(instance.symbol, instance_id);
            specializations.emplace(key, instance_id);

            const usize specialized_member_count = get<ClassDecl>(ast, declaration_id).data_members.size();
            for (usize member_index = 0; member_index < specialized_member_count; ++member_index) {
                DataMemberDecl member = get<ClassDecl>(ast, declaration_id).data_members[member_index];
                if (!specialize_type(member.type, member.span, depth + 1, nullptr)) {
                    return false;
                }
                get<ClassDecl>(ast, declaration_id).data_members[member_index].type = std::move(member.type);
            }
            const usize specialized_base_count = get<ClassDecl>(ast, declaration_id).base_classes.size();
            for (usize base_index = 0; base_index < specialized_base_count; ++base_index) {
                BaseClassDecl base = get<ClassDecl>(ast, declaration_id).base_classes[base_index];
                if (!specialize_type(base.type, base.span, depth + 1, nullptr)) {
                    return false;
                }
                get<ClassDecl>(ast, declaration_id).base_classes[base_index].type = std::move(base.type);
            }
            ClassDecl& specialized_declaration = get<ClassDecl>(ast, declaration_id);
            for (BaseUsingDecl& using_declaration : specialized_declaration.base_usings) {
                for (usize base_index = 0; base_index < source.base_classes.size(); ++base_index) {
                    if (using_declaration.base == source.base_classes[base_index].type.symbol) {
                        using_declaration.base = specialized_declaration.base_classes[base_index].type.symbol;
                        break;
                    }
                }
            }

            struct MethodEntity {
                MemberAccess access = MemberAccess::none;
                FunctionEntity::ID primary_entity;
                FunctionDecl::ID selected_source;
                std::vector<FunctionDecl::ID> source_declarations;
            };
            std::vector<MethodEntity> method_entities;
            std::unordered_set<FunctionEntity::ID, FunctionEntity::ID::Hash> emitted_entities;
            for (const MemberFunctionDecl& method : source.member_functions) {
                const FunctionDecl::ID source_function{static_cast<u32>(method.function.index.index() + 1)};
                const FunctionDecl& function = ast.pool<FunctionDecl>().at(source_function.index());
                const auto entity_id = function_entities.entity_for(source_function);
                if (!entity_id) {
                    const std::string message = function_entities.unresolved(source_function)
                                                    ? "Could not establish the semantic identity of this class-template member"
                                                    : "This class-template member has no declaration entity";
                    diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, function.name_span, message);
                    return false;
                }
                if (!emitted_entities.insert(*entity_id).second) {
                    continue;
                }
                const FunctionEntityRecord* entity_record = function_entities.find(*entity_id);
                if (entity_record == nullptr || !entity_record->resolved || entity_record->declarations.empty()) {
                    diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, function.name_span,
                                                    "Could not resolve this class-template member declaration entity");
                    return false;
                }

                MethodEntity entity;
                entity.access = method.access;
                entity.primary_entity = entity_record->id;
                entity.selected_source = entity_record->declarations.front();
                entity.source_declarations = entity_record->declarations;
                bool definition_found = false;
                for (const FunctionDecl::ID declaration_id : entity.source_declarations) {
                    const FunctionDecl& declaration = ast.pool<FunctionDecl>().at(declaration_id.index());
                    if (!declaration.is_definition()) {
                        continue;
                    }
                    if (definition_found) {
                        diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, declaration.name_span,
                                                        "Duplicate member function definition in class template");
                        return false;
                    }
                    definition_found = true;
                    entity.selected_source = declaration_id;
                }
                method_entities.push_back(std::move(entity));
            }

            std::vector<MemberFunctionDecl> specialized_methods;
            specialized_methods.reserve(method_entities.size());
            for (const MethodEntity& entity : method_entities) {
                const Expr::ID source_method_id{CinnabarAST::kind<FunctionDecl>(),
                                                Expr::Index{static_cast<u32>(entity.selected_source.index() + 1)}};
                const FunctionDecl source_method = ast.get<FunctionDecl>(source_method_id);
                for (const FunctionDecl::ID occurrence_id : entity.source_declarations) {
                    if (occurrence_id == entity.selected_source) {
                        continue;
                    }
                    const FunctionDecl& occurrence = ast.pool<FunctionDecl>().at(occurrence_id.index());
                    const auto compatible = declaration_identity.compatible_function_redeclarations(source_method, entity.selected_source,
                                                                                                    occurrence, occurrence_id);
                    if (!compatible) {
                        diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, occurrence.name_span,
                                                        "Could not compare class-template member redeclarations");
                        return false;
                    }
                    if (!*compatible) {
                        diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, occurrence.name_span,
                                                        "Incompatible redeclaration of a class-template member");
                        return false;
                    }
                }

                const std::optional<Expr::ID> specialized_method = instantiated->instance_of(source_method_id);
                if (!specialized_method || !ast.is<FunctionDecl>(*specialized_method)) {
                    diagnostics.errors.emplace_back(core::ErrorCode::SemanticError, source_method.name_span,
                                                    "A class member was missing from its instantiated syntax graph");
                    return false;
                }
                FunctionDecl method = ast.get<FunctionDecl>(*specialized_method);
                method.owner_class = specialization_symbol;
                method.class_method_origin = ClassMethodSpecializationOrigin{
                    source.symbol, entity.selected_source, entity.source_declarations, resolved_arguments, entity.primary_entity};

                const auto specialize_method_type = [&](TypeSyntax& method_type) {
                    return !method.template_parameters.empty() || specialize_type(method_type, method.name_span, depth + 1, nullptr);
                };
                bool valid_method = specialize_method_type(method.return_type);
                for (TypeSyntax& alternative : method.return_alternatives) {
                    valid_method = specialize_method_type(alternative) && valid_method;
                }
                for (TypeSyntax& failure : method.constructor_failures) {
                    valid_method = specialize_method_type(failure) && valid_method;
                }
                for (FunctionParameter& parameter : method.parameters) {
                    valid_method = specialize_method_type(parameter.type) && valid_method;
                }
                for (TemplateParameterDecl& parameter : method.template_parameters) {
                    if (parameter.default_type) {
                        valid_method = specialize_method_type(*parameter.default_type) && valid_method;
                    }
                }
                if (method.constraint) {
                    const auto specialize_constraint = [&](auto&& self, ConstraintExpression& constraint) -> void {
                        if (constraint.kind == ConstraintExpression::Kind::predicate && constraint.predicate) {
                            auto& arguments = std::visit(
                                [](auto& predicate) -> std::vector<TypeSyntax>& {
                                    if constexpr (std::is_same_v<std::decay_t<decltype(predicate)>, NamedConceptReference>) {
                                        return predicate.type_arguments;
                                    } else {
                                        return predicate.captured_arguments;
                                    }
                                },
                                *constraint.predicate);
                            for (TypeSyntax& argument : arguments) {
                                valid_method = specialize_method_type(argument) && valid_method;
                            }
                        }
                        if (constraint.left) {
                            self(self, *constraint.left);
                        }
                        if (constraint.right) {
                            self(self, *constraint.right);
                        }
                    };
                    specialize_constraint(specialize_constraint, *method.constraint);
                }
                if (!valid_method) {
                    diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, method.name_span,
                                                    "Could not specialize a class-template member signature");
                    return false;
                }

                if (method.is_definition()) {
                    method.body_validation = FunctionBodyValidation::deferred;
                }
                ast.get<FunctionDecl>(*specialized_method) = std::move(method);
                specialized_methods.push_back(MemberFunctionDecl{*specialized_method, entity.access});
            }
            get<ClassDecl>(ast, declaration_id).member_functions = std::move(specialized_methods);
        }

        const ir::Class* class_record = program.find_class(instance_id);
        if (class_record == nullptr) {
            add_semantic_error(diagnostics, span, "Could not materialize this class template specialization");
            return false;
        }
        type.symbol = class_record->symbol;
        type.name = class_record->name;
        type.type_arguments = std::move(resolved_arguments);
        return true;
    };

    const auto contains_template_parameter = [](auto&& self, const TypeSyntax& type) -> bool {
        return type.template_parameter.has_value() || std::any_of(type.type_arguments.begin(), type.type_arguments.end(),
                                                                  [&](const TypeSyntax& argument) { return self(self, argument); });
    };
    for (TypeAliasDecl& declaration : ast.pool<TypeAliasDecl>()) {
        if (!contains_template_parameter(contains_template_parameter, declaration.target)) {
            specialize_type(declaration.target, declaration.name_span, 0, nullptr);
        }
    }
    for (usize index = 0; index < ast.pool<ClassDecl>().size(); ++index) {
        const Expr::ID declaration_id{CinnabarAST::kind<ClassDecl>(), Expr::Index{static_cast<u32>(index + 1)}};
        const ClassDecl declaration = get<ClassDecl>(ast, declaration_id);
        if (!declaration.template_parameters.empty() && !declaration.specialization_origin) {
            continue;
        }
        for (usize member_index = 0; member_index < declaration.data_members.size(); ++member_index) {
            DataMemberDecl member = get<ClassDecl>(ast, declaration_id).data_members[member_index];
            if (!specialize_type(member.type, member.span, 0, nullptr)) {
                continue;
            }
            get<ClassDecl>(ast, declaration_id).data_members[member_index].type = std::move(member.type);
        }
    }

    const auto expression_key = [](Expr::ID expression) {
        return (static_cast<u64>(expression.kind.index()) << 32) | static_cast<u64>(expression.index.index());
    };
    std::unordered_map<u64, TemplateDefinitionContext> expression_contexts;
    std::unordered_map<u64, core::SourceSpan> expression_spans;
    std::unordered_set<u64> indexed_expressions;
    const auto index_expression_context = [&](auto&& self, Expr::ID expression, const TemplateDefinitionContext& context) -> void {
        if (!expression) {
            return;
        }
        const u64 key = expression_key(expression);
        expression_spans.try_emplace(key, expression.span);
        const auto [context_entry, inserted] = expression_contexts.emplace(key, context);
        if (!inserted && context_entry->second != context) {
            diagnostics.errors.emplace_back(core::ErrorCode::UnsupportedFeature, expression.span,
                                            "An AST type use has more than one template definition context");
            return;
        }
        if (!indexed_expressions.insert(key).second) {
            return;
        }

        const auto visit = [&](Expr::ID child) { self(self, child, context); };
        const auto visit_optional = [&](const std::optional<Expr::ID>& child) {
            if (child) {
                visit(*child);
            }
        };
        if (ast.is<NewExpr>(expression)) {
            const NewExpr& node = ast.get<NewExpr>(expression);
            for (const Argument& argument : node.arguments) {
                visit(argument.expression);
            }
            visit(node.storage);
        } else if (ast.is<CastExpr>(expression)) {
            visit(ast.get<CastExpr>(expression).operand);
        } else if (ast.is<VariableDecl>(expression)) {
            const VariableDecl& node = ast.get<VariableDecl>(expression);
            visit_optional(node.initializer);
        } else if (ast.is<DirectInitExpr>(expression)) {
            for (const Argument& argument : ast.get<DirectInitExpr>(expression).arguments) {
                visit(argument.expression);
            }
        } else if (ast.is<VariableDeclGroup>(expression)) {
            for (const Expr::ID declaration : ast.get<VariableDeclGroup>(expression).declarations) {
                visit(declaration);
            }
        } else if (ast.is<CallExpr>(expression)) {
            for (const Argument& argument : ast.get<CallExpr>(expression).arguments) {
                visit(argument.expression);
            }
        } else if (ast.is<MemberCallExpr>(expression)) {
            const MemberCallExpr& node = ast.get<MemberCallExpr>(expression);
            visit(node.object);
            for (const Argument& argument : node.arguments) {
                visit(argument.expression);
            }
        } else if (ast.is<OperatorCallExpr>(expression)) {
            const OperatorCallExpr& node = ast.get<OperatorCallExpr>(expression);
            visit_optional(node.receiver);
            for (const Argument& argument : node.arguments) {
                visit(argument.expression);
            }
        } else if (ast.is<BinaryExpr>(expression)) {
            const BinaryExpr& node = ast.get<BinaryExpr>(expression);
            visit(node.left);
            visit(node.right);
        } else if (ast.is<UnaryExpr>(expression)) {
            visit(ast.get<UnaryExpr>(expression).operand);
        } else if (ast.is<AssignmentExpr>(expression)) {
            const AssignmentExpr& node = ast.get<AssignmentExpr>(expression);
            visit(node.target);
            visit(node.value);
        } else if (ast.is<SubscriptExpr>(expression)) {
            const SubscriptExpr& node = ast.get<SubscriptExpr>(expression);
            visit(node.object);
            visit(node.index);
        } else if (ast.is<MemberExpr>(expression)) {
            visit(ast.get<MemberExpr>(expression).object);
        } else if (ast.is<ConditionalExpr>(expression)) {
            const ConditionalExpr& node = ast.get<ConditionalExpr>(expression);
            visit(node.condition);
            visit(node.when_true);
            visit(node.when_false);
        } else if (ast.is<InitializerListExpr>(expression)) {
            for (const Expr::ID element : ast.get<InitializerListExpr>(expression).elements) {
                visit(element);
            }
        } else if (ast.is<ReturnStmt>(expression)) {
            visit_optional(ast.get<ReturnStmt>(expression).value);
        } else if (ast.is<BlockStmt>(expression)) {
            for (const Expr::ID statement : ast.get<BlockStmt>(expression).statements) {
                visit(statement);
            }
        } else if (ast.is<IfStmt>(expression)) {
            const IfStmt& node = ast.get<IfStmt>(expression);
            visit(node.condition);
            visit(node.then_branch);
            visit_optional(node.else_branch);
        } else if (ast.is<WhileStmt>(expression)) {
            const WhileStmt& node = ast.get<WhileStmt>(expression);
            visit(node.condition);
            visit(node.body);
        } else if (ast.is<DoWhileStmt>(expression)) {
            const DoWhileStmt& node = ast.get<DoWhileStmt>(expression);
            visit(node.body);
            visit(node.condition);
        } else if (ast.is<ForStmt>(expression)) {
            const ForStmt& node = ast.get<ForStmt>(expression);
            visit_optional(node.initializer);
            visit_optional(node.condition);
            visit_optional(node.iteration);
            visit(node.body);
        } else if (ast.is<SwitchStmt>(expression)) {
            const SwitchStmt& node = ast.get<SwitchStmt>(expression);
            visit(node.condition);
            for (const SwitchStmt::Clause& clause : node.clauses) {
                visit_optional(clause.value);
                for (const Expr::ID statement : clause.statements) {
                    visit(statement);
                }
            }
        } else if (ast.is<DiscardStmt>(expression)) {
            visit(ast.get<DiscardStmt>(expression).value);
        } else if (ast.is<AbandonStmt>(expression)) {
            visit(ast.get<AbandonStmt>(expression).value);
        } else if (ast.is<RaiseStmt>(expression)) {
            visit(ast.get<RaiseStmt>(expression).value);
        } else if (ast.is<YieldStmt>(expression)) {
            visit_optional(ast.get<YieldStmt>(expression).value);
        } else if (ast.is<ResultDispatchExpr>(expression)) {
            const ResultDispatchExpr& node = ast.get<ResultDispatchExpr>(expression);
            visit(node.operand);
            for (const ResultDispatchExpr::Branch& branch : node.branches) {
                visit(branch.statement);
            }
        }
    };
    for (usize function_index = 0; function_index < ast.pool<FunctionDecl>().size(); ++function_index) {
        const FunctionDecl function = ast.pool<FunctionDecl>().at(function_index);
        const TemplateDefinitionContext context = context_for_function(function);
        for (const FunctionParameter& parameter : function.parameters) {
            if (parameter.default_value) {
                index_expression_context(index_expression_context, *parameter.default_value, context);
            }
        }
        for (const MemberInitializer& initializer : function.member_initializers) {
            index_expression_context(index_expression_context, initializer.value, context);
        }
        for (const BaseInitializer& initializer : function.base_initializers) {
            for (const Argument& argument : initializer.arguments) {
                index_expression_context(index_expression_context, argument.expression, context);
            }
        }
        for (const Expr::ID statement : function.body) {
            index_expression_context(index_expression_context, statement, context);
        }
    }
    for (const ClassDecl& declaration : ast.pool<ClassDecl>()) {
        if (declaration.template_parameters.empty() || declaration.specialization_origin) {
            continue;
        }
        TemplateDefinitionContext context;
        context.injected_class = declaration.symbol;
        for (const TemplateParameterDecl& parameter : declaration.template_parameters) {
            context.parameters.push_back(parameter.id);
        }
        std::sort(context.parameters.begin(), context.parameters.end(),
                  [](TemplateParameterId left, TemplateParameterId right) { return left.index() < right.index(); });
        for (const DataMemberDecl& member : declaration.data_members) {
            if (member.initializer) {
                index_expression_context(index_expression_context, *member.initializer, context);
            }
        }
    }

    for (usize dispatch_index = 0; dispatch_index < ast.pool<ResultDispatchExpr>().size(); ++dispatch_index) {
        ResultDispatchExpr& dispatch = ast.pool<ResultDispatchExpr>().at(dispatch_index);
        const Expr::ID dispatch_id{CinnabarAST::kind<ResultDispatchExpr>(), Expr::Index{static_cast<u32>(dispatch_index + 1)}};
        const auto span = expression_spans.find(expression_key(dispatch_id));
        const core::SourceSpan use_span = span == expression_spans.end() ? dispatch.operand.span : span->second;
        if (dispatch.abbreviated_type && !canonicalize_type(*dispatch.abbreviated_type, use_span, 0)) {
            return diagnostics;
        }
        if (dispatch.explicit_result_type && !canonicalize_type(*dispatch.explicit_result_type, use_span, 0)) {
            return diagnostics;
        }
        for (ResultDispatchExpr::Branch& branch : dispatch.branches) {
            if (branch.alternative && !canonicalize_type(*branch.alternative, use_span, 0)) {
                return diagnostics;
            }
        }
    }

    for (usize function_index = 0; function_index < ast.pool<FunctionDecl>().size(); ++function_index) {
        const FunctionDecl function = ast.pool<FunctionDecl>().at(function_index);
        const TemplateDefinitionContext context = context_for_function(function);
        TypeSyntax return_type = function.return_type;
        specialize_type(return_type, function.name_span, 0, &context);
        ast.pool<FunctionDecl>().at(function_index).return_type = std::move(return_type);
        for (usize alternative_index = 0; alternative_index < function.return_alternatives.size(); ++alternative_index) {
            TypeSyntax alternative = function.return_alternatives[alternative_index];
            specialize_type(alternative, function.name_span, 0, &context);
            ast.pool<FunctionDecl>().at(function_index).return_alternatives[alternative_index] = std::move(alternative);
        }
        for (usize failure_index = 0; failure_index < function.constructor_failures.size(); ++failure_index) {
            TypeSyntax failure = function.constructor_failures[failure_index];
            specialize_type(failure, function.name_span, 0, &context);
            ast.pool<FunctionDecl>().at(function_index).constructor_failures[failure_index] = std::move(failure);
        }
        for (usize parameter_index = 0; parameter_index < function.parameters.size(); ++parameter_index) {
            TypeSyntax parameter_type = function.parameters[parameter_index].type;
            specialize_type(parameter_type, function.parameters[parameter_index].span, 0, &context);
            ast.pool<FunctionDecl>().at(function_index).parameters[parameter_index].type = std::move(parameter_type);
        }
        for (usize template_parameter_index = 0; template_parameter_index < function.template_parameters.size(); ++template_parameter_index) {
            const auto& default_type = function.template_parameters[template_parameter_index].default_type;
            if (!default_type) {
                continue;
            }
            TypeSyntax specialized_default = *default_type;
            specialize_type(specialized_default, function.template_parameters[template_parameter_index].span, 0, &context);
            ast.pool<FunctionDecl>().at(function_index).template_parameters[template_parameter_index].default_type =
                std::move(specialized_default);
        }
    }
    for (usize variable_index = 0; variable_index < ast.pool<VariableDecl>().size(); ++variable_index) {
        const Expr::ID variable_id{CinnabarAST::kind<VariableDecl>(), Expr::Index{static_cast<u32>(variable_index + 1)}};
        VariableDecl& declaration = ast.pool<VariableDecl>().at(variable_index);
        TypeSyntax type = declaration.type;
        const auto context = expression_contexts.find(expression_key(variable_id));
        specialize_type(type, declaration.name_span, 0, context == expression_contexts.end() ? nullptr : &context->second);
        ast.pool<VariableDecl>().at(variable_index).type = std::move(type);
    }
    for (usize cast_index = 0; cast_index < ast.pool<CastExpr>().size(); ++cast_index) {
        const Expr::ID cast_id{CinnabarAST::kind<CastExpr>(), Expr::Index{static_cast<u32>(cast_index + 1)}};
        const CastExpr& expression = ast.pool<CastExpr>().at(cast_index);
        TypeSyntax target = expression.target_type;
        const auto context = expression_contexts.find(expression_key(cast_id));
        specialize_type(target, expression.target_type_span, 0, context == expression_contexts.end() ? nullptr : &context->second);
        ast.pool<CastExpr>().at(cast_index).target_type = std::move(target);
    }
    for (usize new_index = 0; new_index < ast.pool<NewExpr>().size(); ++new_index) {
        const Expr::ID new_id{CinnabarAST::kind<NewExpr>(), Expr::Index{static_cast<u32>(new_index + 1)}};
        TypeSyntax type = ast.pool<NewExpr>().at(new_index).type;
        const auto context = expression_contexts.find(expression_key(new_id));
        specialize_type(type, new_id.span, 0, context == expression_contexts.end() ? nullptr : &context->second);
        ast.pool<NewExpr>().at(new_index).type = std::move(type);
    }
    for (usize trait_index = 0; trait_index < ast.pool<TypeTraitExpr>().size(); ++trait_index) {
        const Expr::ID trait_id{CinnabarAST::kind<TypeTraitExpr>(), Expr::Index{static_cast<u32>(trait_index + 1)}};
        TypeSyntax type = ast.pool<TypeTraitExpr>().at(trait_index).type;
        const auto context = expression_contexts.find(expression_key(trait_id));
        specialize_type(type, trait_id.span, 0, context == expression_contexts.end() ? nullptr : &context->second);
        ast.pool<TypeTraitExpr>().at(trait_index).type = std::move(type);
    }
    for (usize dispatch_index = 0; dispatch_index < ast.pool<ResultDispatchExpr>().size(); ++dispatch_index) {
        const Expr::ID dispatch_id{CinnabarAST::kind<ResultDispatchExpr>(), Expr::Index{static_cast<u32>(dispatch_index + 1)}};
        const auto context = expression_contexts.find(expression_key(dispatch_id));
        const TemplateDefinitionContext* template_context = context == expression_contexts.end() ? nullptr : &context->second;
        ResultDispatchExpr& dispatch = ast.pool<ResultDispatchExpr>().at(dispatch_index);
        const auto span = expression_spans.find(expression_key(dispatch_id));
        const core::SourceSpan use_span = span == expression_spans.end() ? dispatch.operand.span : span->second;
        if (dispatch.abbreviated_type) {
            TypeSyntax type = *dispatch.abbreviated_type;
            specialize_type(type, use_span, 0, template_context);
            ast.pool<ResultDispatchExpr>().at(dispatch_index).abbreviated_type = std::move(type);
        }
        if (dispatch.explicit_result_type) {
            TypeSyntax type = *dispatch.explicit_result_type;
            specialize_type(type, use_span, 0, template_context);
            ast.pool<ResultDispatchExpr>().at(dispatch_index).explicit_result_type = std::move(type);
        }
        const usize branch_count = ast.pool<ResultDispatchExpr>().at(dispatch_index).branches.size();
        for (usize branch_index = 0; branch_index < branch_count; ++branch_index) {
            const auto alternative = ast.pool<ResultDispatchExpr>().at(dispatch_index).branches[branch_index].alternative;
            if (!alternative) {
                continue;
            }
            TypeSyntax type = *alternative;
            specialize_type(type, use_span, 0, template_context);
            ast.pool<ResultDispatchExpr>().at(dispatch_index).branches[branch_index].alternative = std::move(type);
        }
    }
    for (ConceptDecl& declaration : ast.pool<ConceptDecl>()) {
        TemplateDefinitionContext context;
        for (const TemplateParameterDecl& parameter : declaration.template_parameters) {
            context.parameters.push_back(parameter.id);
        }
        for (OperationRequirement& requirement : declaration.requirements) {
            if (requirement.member_owner) {
                specialize_type(*requirement.member_owner, requirement.span, 0, &context);
            }
            for (TypeSyntax& parameter : requirement.parameter_types) {
                specialize_type(parameter, requirement.span, 0, &context);
            }
            if (requirement.return_type) {
                specialize_type(*requirement.return_type, requirement.span, 0, &context);
            }
            for (TypeSyntax& alternative : requirement.return_alternatives) {
                specialize_type(alternative, requirement.span, 0, &context);
            }
        }
    }
    return diagnostics;
}

} // namespace intermediate::detail
