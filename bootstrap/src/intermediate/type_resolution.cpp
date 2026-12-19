#include "intermediate/type_resolution.hpp"
#include "intermediate/ast_lowerer.hpp"
#include "intermediate/instantiation/instantiator.hpp"

#include "frontend/source_registration.hpp"
#include "frontend/source.hpp"
#include "frontend/ast/expr/nullptr.hpp"
#include "frontend/ast/expr/integer.hpp"

#include <algorithm>
#include <string>
#include <utility>

namespace intermediate {

std::pair<InstanceRequest::ID, bool> ast_lowerer::request_instance(InstanceKey key, SourceSpan span) {
    const auto lookup = usage_lookup(span);
    if (key.declaration.kind == context.declarations.kind<frontend::ast::decl::Function>() &&
        (!key.owner_arguments.empty() || !key.template_arguments.empty())) {
        key.usage_lookup = {lookup.file, lookup.offset};
    }
    return instantiator.request(std::move(key), lookup);
}

bool ast_lowerer::alias_is_visible(const frontend::ast::TypeAlias& alias, SourceSpan span) const {
    const auto visible_at = [&](SourceSpan point) {
        if (alias.span.file == point.file) return alias.span.offset <= point.offset;
        if (!alias.exported || !sources.contains(point.file)) return false;
        const auto files = frontend::visible_source_files_at(sources, point.file, point.offset);
        return std::find(files.begin(), files.end(), alias.span.file) != files.end();
    };
    return visible_at(span);
}

Type ast_lowerer::builtin_type(frontend::Token::Kind type, u32 pointer_depth) const {
    const ClassDefinition* definition = program.find_builtin(type);
    return definition == nullptr ? Type{} : Type{definition->id, pointer_depth};
}

frontend::Token::Kind ast_lowerer::builtin_kind(Type type) const {
    const ClassDefinition* definition = program.find(type.class_type);
    return definition == nullptr ? frontend::Token::Kind::none : definition->builtin_type;
}

bool ast_lowerer::is_integer_type(Type type) const {
    const auto* definition = program.find(type.class_type);
    if (type.pointer_depth || (definition && definition->scoped_enum)) return false;
    switch (builtin_kind(type)) {
    case frontend::Token::Kind::kw_i08:
    case frontend::Token::Kind::kw_i16:
    case frontend::Token::Kind::kw_i32:
    case frontend::Token::Kind::kw_i64:
    case frontend::Token::Kind::kw_i128:
    case frontend::Token::Kind::kw_u08:
    case frontend::Token::Kind::kw_u16:
    case frontend::Token::Kind::kw_u32:
    case frontend::Token::Kind::kw_u64:
    case frontend::Token::Kind::kw_u128:
    case frontend::Token::Kind::kw_ptrdiff:
    case frontend::Token::Kind::kw_usize:
    case frontend::Token::Kind::kw_char:
    case frontend::Token::Kind::kw_wchar:
    case frontend::Token::Kind::kw_wwchar:
        return true;
    default:
        return false;
    }
}

bool ast_lowerer::is_void_type(Type type) const {
    return type.pointer_depth == 0 && builtin_kind(type) == frontend::Token::Kind::kw_void;
}

bool ast_lowerer::converts_to_void_pointer(Type source, Type target) const {
    const auto* definition = program.find(source.class_type);
    return !(definition && definition->function_signature && source.pointer_depth == 1) &&
        source.pointer_depth > 0 && target.pointer_depth == 1 &&
        builtin_kind(target) == frontend::Token::Kind::kw_void && source != target;
}

const frontend::ast::decl::Function& ast_lowerer::function(frontend::ast::decl::Function::ID id) const {
    return context.declarations.pool<frontend::ast::decl::Function>().at(id.index());
}

frontend::ast::decl::Function& ast_lowerer::function(frontend::ast::decl::Function::ID id) {
    return context.declarations.pool<frontend::ast::decl::Function>().at(id.index());
}

frontend::Token::Kind ast_lowerer::reference_kind(frontend::ast::Type::ID type) const {
    if (!type || context.types.get(type).kind != frontend::ast::TypeKind::Dependent)
        return frontend::Token::Kind::none;
    return context.type_syntax.get(context.types.dependent(type).syntax).reference_kind;
}

bool ast_lowerer::dependent_class_visible(Class::ID id) const {
    if (!instantiation_lookup.file) return false;
    const auto* definition = program.find(id);
    if (!definition || !declaration_is_visible(definition->declaration,
            instantiation_lookup.file, instantiation_lookup.offset)) return false;
    // Only already-resolved dependent type identities may use instantiation-site visibility.
    std::vector<Class::ID> visited;
    const auto contains = [&](auto&& self, Class::ID candidate) -> bool {
        if (candidate == id) return true;
        if (std::find(visited.begin(), visited.end(), candidate) != visited.end()) return false;
        visited.push_back(candidate);
        const auto* cls = program.find(candidate);
        if (!cls) return false;
        for (const auto& arg : cls->template_arguments)
            if (arg.kind == TemplateArgument::Kind::Type && arg.type.class_type != candidate &&
                self(self, arg.type.class_type)) return true;
        return false;
    };
    for (const auto& arg : active_dependent_arguments)
        if (arg.kind == TemplateArgument::Kind::Type && contains(contains, arg.type.class_type)) return true;
    return false;
}

core::Result<void> ast_lowerer::complete_class(Type type, SourceSpan span) {
    const auto* definition = program.find(type.class_type);
    if (definition && !type.pointer_depth && definition->declaration.index &&
        definition->declaration.kind == context.declarations.kind<frontend::ast::decl::Class>() &&
        !declaration_is_visible(definition->declaration, span.file, span.offset) &&
        !dependent_class_visible(type.class_type))
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "class definition is not visible"});
    if (definition && definition->incomplete && !type.pointer_depth)
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "incomplete class has no object layout"});
    if (!definition || type.pointer_depth || definition->builtin_type != frontend::Token::Kind::none ||
        definition->result_type || definition->layout_complete) return {};
    for (usize index = 0; index < instance_to_class.ids.size(); ++index) {
        if (instance_to_class.ids[index] == type.class_type)
            return ClassInstance::lower(*this, InstanceRequest::ID{static_cast<u32>(index + 1)});
    }
    return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "class layout is unavailable"});
}

const frontend::ast::TypeSyntax* ast_lowerer::type_syntax(frontend::ast::Type::ID type) const {
    if (!type || context.types.get(type).kind != frontend::ast::TypeKind::Dependent) return nullptr;
    return &context.type_syntax.get(context.types.dependent(type).syntax);
}

core::Result<Type> ast_lowerer::resolve_type(frontend::ast::Type::ID type, TypeSubstitution substitution, SourceSpan span) {
    auto resolved = resolve_storage_type(type, substitution, span);
    if (!resolved) return resolved;
    const auto* syntax = type_syntax(type);
    if (!syntax) return resolved;
    using K = frontend::Token::Kind;
    if (syntax->reference_kind == K::punc_dollar) {
        resolved->reference_access = 3;
    } else if (syntax->reference_kind == K::punc_ampersand) {
        bool mut = syntax->qualifier == K::kw_mut;
        if (syntax->qualifier == K::kw_auto) {
            auto it = std::find_if(substitution.mutabilities.begin(), substitution.mutabilities.end(),
                [&](const auto& entry) { return entry.first == syntax->qualifier_source; });
            if (it == substitution.mutabilities.end())
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "auto mutability has no deduced source"});
            mut = it->second;
        }
        resolved->reference_access = mut ? 2 : 1;
    }
    return resolved;
}

Type ast_lowerer::intern_function_signature(std::string abi, std::vector<Type> signature, u32 pointers) {
    for (const auto& definition : program.classes) {
        if (definition.function_signature && definition.function_abi == abi && definition.signature_types == signature)
            return Type{definition.id, pointers};
    }
    ClassDefinition definition{};
    definition.id = Class::ID{static_cast<u32>(program.classes.size() + 1)};
    definition.name = sources.identifier_table().intern("$fn." + std::to_string(program.classes.size()));
    definition.function_signature = true;
    definition.incomplete = true;
    definition.function_abi = abi;
    definition.signature_types = std::move(signature);
    const auto id = definition.id;
    program.classes.push_back(std::move(definition));
    return Type{id, pointers};
}

core::Result<Type> ast_lowerer::resolve_storage_type(frontend::ast::Type::ID type, TypeSubstitution substitution,
                                              SourceSpan use_span) {
    const auto arguments = substitution.arguments;
    const auto parameters = substitution.parameters;
    if (!type) {
        return builtin_type(frontend::Token::Kind::kw_void);
    }

    const frontend::ast::TypeRecord& record = context.types.get(type);
    if (record.kind == frontend::ast::TypeKind::Builtin) {
        return builtin_type(context.types.builtin(type).kind);
    }

    if (record.kind == frontend::ast::TypeKind::Dependent) {
        const frontend::ast::TypeSyntax& syntax = context.type_syntax.get(context.types.dependent(type).syntax);
        if (syntax.kind == frontend::ast::TypeSyntax::Kind::Function) {
            std::vector<Type> signature;
            for (auto part : syntax.template_arguments) {
                auto resolved = resolve_type(part, substitution, use_span);
                if (!resolved) return resolved;
                const auto* def = program.find(resolved->class_type);
                if ((!resolved->pointer_depth && def && def->incomplete) ||
                    (!signature.empty() && is_void_type(*resolved)))
                    return std::unexpected(core::Error{core::ErrorCode::SemanticError, use_span, "invalid function signature component"});
                signature.push_back(*resolved);
            }
            return intern_function_signature(syntax.function_abi, std::move(signature), syntax.pointer_depth);
        }
        if (syntax.kind == frontend::ast::TypeSyntax::Kind::Named && syntax.name == IdentifierTable::Symbol{} &&
            syntax.builtin != frontend::Token::Kind::none) {
            return builtin_type(syntax.builtin, syntax.pointer_depth);
        }
        if (syntax.kind == frontend::ast::TypeSyntax::Kind::TemplateParameter) {
            for (usize index = 0; index < parameters.size(); ++index) {
                if (parameters[index].name != syntax.name) {
                    continue;
                }

                if (index >= arguments.size() || arguments[index].kind != TemplateArgument::Kind::Type) {
                    return std::unexpected(core::Error{core::ErrorCode::SemanticError, use_span, "template argument does not provide a type"});
                }

                auto substituted = materialize_type(arguments[index].type, use_span);
                if (!substituted) {
                    return std::unexpected(substituted.error());
                }
                sources.mark(syntax.span, syntax.name, core::SemanticKind::type_parameter, false,
                    sources.declaration_name(parameters[index].span, parameters[index].name, core::SemanticKind::type_parameter),
                    type_definition(*substituted));
                substituted->pointer_depth += syntax.pointer_depth;
                return *substituted;
            }
        }

        if (syntax.kind == frontend::ast::TypeSyntax::Kind::Named) {
            // Select the nearest lexical scope containing a visible type.
            auto name = syntax.name;
            if (!syntax.lookup_scope.empty()) {
                const std::string spelling(sources.identifier_table().find(name));
                std::string scope = syntax.lookup_scope;
                for (;;) {
                    const auto candidate = sources.identifier_table().intern(scope + spelling);
                    const bool alias_visible = std::any_of(context.type_aliases.begin(), context.type_aliases.end(),
                        [&](const auto& alias) { return alias.name == candidate && alias_is_visible(alias, use_span); });
                    if (alias_visible || lookup_class(candidate, use_span, false)) { name = candidate; break; }
                    if (scope.empty()) break;
                    scope.resize(scope.size() - 2);
                    const auto parent = scope.rfind("::");
                    scope.resize(parent == std::string::npos ? 0 : parent + 2);
                }
            }
            const frontend::ast::TypeAlias* alias_match = nullptr;
            for (const frontend::ast::TypeAlias& alias : context.type_aliases) {
                if (alias.name != name) {
                    continue;
                }

                if (!alias_is_visible(alias, use_span)) {
                    continue;
                }
                if (alias_match != nullptr) {
                    return std::unexpected(core::Error{core::ErrorCode::AmbiguousSyntax, use_span,
                                                       "type alias name is ambiguous in this lookup environment"});
                }
                alias_match = &alias;
            }
            if (alias_match != nullptr) {
                LookupGuard guard(instantiation_lookup, {});
                auto resolved = resolve_type(alias_match->target, substitution, alias_match->span);
                if (!resolved) {
                    return std::unexpected(resolved.error());
                }
                if (!alias_match->alternatives.empty()) {
                    std::vector<Type> parts{*resolved};
                    for (auto part : alias_match->alternatives) {
                        auto item = resolve_type(part, substitution, alias_match->span);
                        if (!item) return item;
                        parts.push_back(*item);
                    }
                    std::vector<Type> flat;
                    for (auto item : parts) {
                        const auto* def = program.find(item.class_type);
                        if (!item.pointer_depth && !item.reference_access && def && def->result_type)
                            flat.insert(flat.end(), def->result_alternatives.begin(), def->result_alternatives.end());
                        else flat.push_back(item);
                    }
                    parts = std::move(flat);
                    auto name = sources.identifier_table().intern("$result." + std::to_string(program.classes.size()));
                    return Type{program.register_result_type(std::move(parts), name), syntax.pointer_depth};
                }
                auto alias_name = sources.declaration_name(alias_match->span, alias_match->name, core::SemanticKind::type);
                sources.mark_declared_type(alias_name, type_definition(*resolved));
                sources.mark(syntax.span, syntax.name, core::SemanticKind::class_name, false,
                    alias_name, type_definition(*resolved));
                resolved->pointer_depth += syntax.pointer_depth;
                return *resolved;
            }

            const auto& classes = context.declarations.pool<frontend::ast::decl::Class>();
            const auto class_kind = context.declarations.kind<frontend::ast::decl::Class>();
            auto selected = lookup_class(name, use_span, !syntax.pointer_depth);
            if (!selected) return std::unexpected(selected.error());
            const auto declaration_id = *selected;
            const auto& declaration = classes[declaration_id.index()];
            const auto kind = declaration.enum_base == frontend::Token::Kind::none ? core::SemanticKind::class_name : core::SemanticKind::enum_name;
            auto target = sources.declaration_name(declaration.span, declaration.name, kind);
            if (!target.file) target = sources.declaration_name(declaration.span, declaration.name, core::SemanticKind::class_name);
            sources.mark(syntax.span, syntax.name, kind, false, target, target);
            const auto& class_parameters = context.template_parameter_lists.at(declaration.template_parameters.index()).parameters;
            std::vector<TemplateArgument> current_class_arguments;
            bool current_specialization = substitution.owner_class == declaration_id && syntax.template_arguments.empty();
            if (current_specialization) {
                for (const auto& class_parameter : class_parameters) {
                    usize parameter_index = 0;
                    while (parameter_index < substitution.parameters.size() &&
                           substitution.parameters[parameter_index].name != class_parameter.name) {
                        ++parameter_index;
                    }
                    if (parameter_index >= substitution.parameters.size() ||
                        parameter_index >= substitution.arguments.size() ||
                        substitution.arguments[parameter_index].kind != (class_parameter.pack ? TemplateArgument::Kind::Pack : TemplateArgument::Kind::Type)) {
                        current_specialization = false;
                        current_class_arguments.clear();
                        break;
                    }
                    current_class_arguments.push_back(substitution.arguments[parameter_index]);
                }
            }
            if (syntax.template_arguments.size() > class_parameters.size() &&
                (class_parameters.empty() || !class_parameters.back().pack)) {
                return std::unexpected(core::Error{core::ErrorCode::SemanticError, use_span,
                    "class template received " + std::to_string(syntax.template_arguments.size()) +
                    " argument(s) but declares " + std::to_string(class_parameters.size())});
            }

            InstanceKey key{};
            key.declaration = {class_kind, frontend::ast::Declaration::Index{static_cast<u32>(declaration_id.index() + 1)}};
            key.definition_lookup = {declaration.span.file, declaration.span.offset};
            for (usize index = 0; index < class_parameters.size(); ++index) {
                if (class_parameters[index].pack && !current_specialization) {
                    TemplateArgument pack{.kind = TemplateArgument::Kind::Pack};
                    for (usize element = index; element < syntax.template_arguments.size(); ++element) {
                        auto argument = resolve_type(syntax.template_arguments[element], substitution, use_span);
                        if (!argument) return std::unexpected(argument.error());
                        pack.elements.push_back(TemplateArgument{.kind = TemplateArgument::Kind::Type, .type = canonical_type(*argument)});
                    }
                    key.template_arguments.push_back(std::move(pack));
                } else if (index < syntax.template_arguments.size()) {
                    auto argument = resolve_type(syntax.template_arguments[index], substitution, use_span);
                    if (!argument) {
                        return std::unexpected(argument.error());
                    }
                    key.template_arguments.push_back(TemplateArgument{.kind = TemplateArgument::Kind::Type,
                                                                      .type = canonical_type(*argument)});
                } else if (current_specialization) {
                    key.template_arguments.push_back(current_class_arguments[index]);
                } else if (class_parameters[index].default_type) {
                    auto argument = resolve_type(class_parameters[index].default_type,
                        TypeSubstitution{key.template_arguments, class_parameters}, use_span);
                    if (!argument) {
                        return std::unexpected(argument.error());
                    }
                    key.template_arguments.push_back(TemplateArgument{.kind = TemplateArgument::Kind::Type,
                                                                      .type = canonical_type(*argument)});
                } else {
                    return std::unexpected(core::Error{core::ErrorCode::SemanticError, use_span,
                                                       "missing template argument for this class"});
                }
            }
            const auto [request, inserted] = request_instance(std::move(key), use_span);
            static_cast<void>(inserted);
            const Class::ID class_instance = ensure_class_slot(request);
            const frontend::ast::Declaration::ID class_declaration{
                class_kind, frontend::ast::Declaration::Index{static_cast<u32>(declaration_id.index() + 1)}, declaration.span};
            return Type{class_instance, syntax.pointer_depth};
        }

        return std::unexpected(core::Error{core::ErrorCode::SemanticError, use_span, "unresolved type name in function signature"});
    }

    return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, use_span, "function signature type is not supported by the IR"});
}

core::Result<Type> ast_lowerer::resolve_function_result(const frontend::ast::decl::Function& declaration,
    TypeSubstitution substitution, SourceSpan use_span) {
    if (declaration.return_alternatives.empty()) {
        return builtin_type(frontend::Token::Kind::kw_void);
    }

    std::vector<Type> alternatives;
    alternatives.reserve(declaration.return_alternatives.size());
    for (frontend::ast::Type::ID result_type : declaration.return_alternatives) {
        auto resolved = resolve_type(result_type, substitution, use_span);
        if (!resolved) {
            return std::unexpected(resolved.error());
        }
        const auto* definition = program.find(resolved->class_type);
        if (!resolved->pointer_depth && definition && definition->result_type)
            alternatives.insert(alternatives.end(), definition->result_alternatives.begin(), definition->result_alternatives.end());
        else alternatives.push_back(*resolved);
    }

    if (alternatives.size() == 1) {
        return alternatives.front();
    }

    const IdentifierTable::Symbol result_name = sources.identifier_table().intern(
        "$result." + std::to_string(program.classes.size()));
    const Class::ID result_id = program.register_result_type(std::move(alternatives), result_name);
    return Type{result_id, 0};
}

core::Result<Type> ast_lowerer::resolve_transport(const frontend::ast::decl::Function& declaration,
    Type ordinary, TypeSubstitution substitution, SourceSpan span) {
    if (declaration.failure_types.empty()) return ordinary;
    if (!declaration.function_abi.empty())
        return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, span,
            "raised failures cannot be transported by a foreign ABI"});
    // Native external linkage (including a CBI declaration) uses the same
    // typed transport as a definition; external does not imply a foreign ABI.
    std::vector<Type> alternatives{ordinary};
    for (auto syntax : declaration.failure_types) {
        auto type = resolve_type(syntax, substitution, span);
        if (!type) return type;
        if (is_void_type(*type) || std::find(alternatives.begin() + 1, alternatives.end(), *type) != alternatives.end())
            return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "invalid or duplicate failure type"});
        if (declaration.kind == frontend::ast::decl::Function::Kind::Constructor && !type->pointer_depth &&
            builtin_kind(*type) == frontend::Token::Kind::none) {
            auto complete = complete_class(*type, span);
            if (!complete) return std::unexpected(complete.error());
            const auto* payload = program.find(type->class_type);
            // Empty marker types need no copy, move or destruction operation.
            // Nontrivial payloads require the specification's owning temporary
            // reference transport, not silent copying of their representation.
            if (!payload || payload->incomplete || payload->result_type ||
                payload->function_signature || !payload->fields.empty() || !payload->methods.empty())
                return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, span,
                    "constructor failure payload requires ownership-aware transport"});
        }
        alternatives.push_back(*type);
    }
    // The transport wraps the entire ordinary result in slot zero. Call-site
    // metadata distinguishes a raised outcome from an ordinary tagged union.
    auto name = sources.identifier_table().intern("$failure." + std::to_string(program.classes.size()));
    return Type{program.register_result_type(std::move(alternatives), name), 0};
}

core::Result<Type> ast_lowerer::materialize_type(const CanonicalType& type, SourceSpan use_span) {
    if (!type.class_type) {
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, use_span,
                                           "template type argument has no registered class identity"});
    }
    return Type{type.class_type, type.pointer_depth, type.reference_access};
}

core::Result<usize> ast_lowerer::size_of_type(Type type, SourceSpan use_span) const {
    if (type.pointer_depth > 0) {
        return sizeof(void*);
    }

    switch (builtin_kind(type)) {
    case frontend::Token::Kind::kw_bool:
    case frontend::Token::Kind::kw_i08:
    case frontend::Token::Kind::kw_u08:
    case frontend::Token::Kind::kw_char:
        return 1;
    case frontend::Token::Kind::kw_i16:
    case frontend::Token::Kind::kw_u16:
    case frontend::Token::Kind::kw_wchar:
        return 2;
    case frontend::Token::Kind::kw_i32:
    case frontend::Token::Kind::kw_u32:
    case frontend::Token::Kind::kw_f32:
    case frontend::Token::Kind::kw_wwchar:
        return 4;
    case frontend::Token::Kind::kw_i64:
    case frontend::Token::Kind::kw_u64:
    case frontend::Token::Kind::kw_f64:
        return 8;
    case frontend::Token::Kind::kw_i128:
    case frontend::Token::Kind::kw_u128:
        return 16;
    case frontend::Token::Kind::kw_ptrdiff:
    case frontend::Token::Kind::kw_usize:
        return sizeof(void*);
    default:
        return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, use_span,
                                           "sizeof is not implemented for this type"});
    }
}

core::Result<usize> ast_lowerer::alignment_of_type(Type type, SourceSpan use_span) const {
    if (type.pointer_depth > 0) {
        return alignof(void*);
    }

    switch (builtin_kind(type)) {
    case frontend::Token::Kind::kw_bool:
    case frontend::Token::Kind::kw_i08:
    case frontend::Token::Kind::kw_u08:
    case frontend::Token::Kind::kw_char:
        return alignof(u08);
    case frontend::Token::Kind::kw_i16:
    case frontend::Token::Kind::kw_u16:
    case frontend::Token::Kind::kw_wchar:
        return alignof(u16);
    case frontend::Token::Kind::kw_i32:
    case frontend::Token::Kind::kw_u32:
    case frontend::Token::Kind::kw_f32:
    case frontend::Token::Kind::kw_wwchar:
        return alignof(u32);
    case frontend::Token::Kind::kw_i64:
    case frontend::Token::Kind::kw_u64:
    case frontend::Token::Kind::kw_f64:
    case frontend::Token::Kind::kw_ptrdiff:
    case frontend::Token::Kind::kw_usize:
        return alignof(u64);
    case frontend::Token::Kind::kw_i128:
    case frontend::Token::Kind::kw_u128:
        return alignof(u64);
    default:
        return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, use_span,
                                           "alignof is not implemented for this type"});
    }
}

CanonicalType ast_lowerer::canonical_type(Type type) const {
    return CanonicalType{type.class_type, type.pointer_depth, type.reference_access};
}

Value::ID ast_lowerer::make_value(FunctionBuild& build, Type type, SourceSpan) {
    if (build.next_value == 0) {
        throw std::overflow_error("IR value storage exhausted");
    }

    const Value::ID value{build.next_value++};
    build.value_types.emplace(value, std::move(type));
    return value;
}

SourceSpan ast_lowerer::type_definition(Type type) const {
    const auto* cls = program.find(type.class_type);
    if (!cls || !cls->span.file || cls->result_type) return {};
    auto name = sources.declaration_name(cls->span, cls->name, core::SemanticKind::class_name);
    if (!name.file) name = sources.declaration_name(cls->span, cls->name, core::SemanticKind::enum_name);
    return name;
}
void ast_lowerer::describe_local(LocalBinding& binding, SourceSpan span, core::SemanticKind kind) {
    binding.declaration = sources.declaration_name(span, binding.name, kind);
    sources.mark_declared_type(binding.declaration, type_definition(binding.type));
}

core::Result<Value::ID> ast_lowerer::allocate_local(FunctionBuild& build, IdentifierTable::Symbol name, Type type,
                                                    Value::ID initial_value, SourceSpan span) {
    if (type.pointer_depth == std::numeric_limits<u32>::max()) {
        return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, span,
                                           "local pointer depth exceeds the representable range"});
    }

    Type address_type = type;
    ++address_type.pointer_depth;
    const Value::ID address = make_value(build, address_type, span);
    Function::Instruction allocation{};
    allocation.kind = Function::Instruction::Kind::Allocate;
    allocation.result = address;
    allocation.type = address_type;
    allocation.operand_type = type;
    allocation.span = span;
    append_instruction(build, std::move(allocation));

    Function::Instruction store{};
    store.kind = Function::Instruction::Kind::Store;
    store.type = type;
    store.arguments = {address, initial_value};
    store.span = span;
    append_instruction(build, std::move(store));

    build.scopes.back().push_back(LocalBinding{name, initial_value, address, type});
    describe_local(build.scopes.back().back(), span, core::SemanticKind::variable);
    return address;
}

core::Result<frontend::ast::decl::Class::ID> ast_lowerer::lookup_class(
    IdentifierTable::Symbol name, SourceSpan span, bool require_definition) const {
    const auto& classes = context.declarations.pool<frontend::ast::decl::Class>();
    const auto kind = context.declarations.kind<frontend::ast::decl::Class>();
    frontend::ast::decl::Class::ID result{};
    bool definition_visible = false;
    for (usize i = 0; i < classes.size(); ++i) {
        const auto& cls = classes[i];
        if (cls.name != name || !declaration_is_visible({kind,
            frontend::ast::Declaration::Index{static_cast<u32>(i + 1)}, cls.span}, span.file, span.offset)) continue;
        result = canonical_classes.at(i);
        definition_visible |= !cls.incomplete;
    }
    if (!result) return std::unexpected(core::Error{core::ErrorCode::SemanticError, span,
        "no visible class named '" + std::string(sources.identifier_table().find(name)) + "' exists"});
    if (require_definition && !definition_visible)
        return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "class definition is not visible"});
    return result;
}

bool ast_lowerer::declaration_is_visible(frontend::ast::Declaration::ID declaration, frontend::SourceFile::ID use_file,
                                         usize use_offset) const {
    const auto visible_at = [&](frontend::SourceFile::ID use_file, usize use_offset) {
        if (!sources.contains(declaration.span.file) || !sources.contains(use_file)) {
            return false;
        }

        if (declaration.span.file == use_file) {
            if (declaration.kind == context.declarations.kind<frontend::ast::decl::Function>() ||
                declaration.kind == context.declarations.kind<frontend::ast::decl::Class>()) {
                return true;
            }
            return declaration.span.offset <= use_offset;
        }

        const auto visible = frontend::visible_source_files_at(sources, use_file, use_offset);
        if (std::find(visible.begin(), visible.end(), declaration.span.file) == visible.end()) {
            return false;
        }

        if (declaration.kind == context.declarations.kind<frontend::ast::decl::Function>()) {
            const usize index = declaration.index.index();
            const auto& functions = context.declarations.pool<frontend::ast::decl::Function>();
            return index < functions.size() && functions[index].exported;
        }

        if (declaration.kind == context.declarations.kind<frontend::ast::decl::Class>()) {
            const usize index = declaration.index.index();
            const auto& classes = context.declarations.pool<frontend::ast::decl::Class>();
            return index < classes.size() && classes[index].exported;
        }

        return false;
    };
    return visible_at(use_file, use_offset);
}

core::Result<const frontend::ast::NamedConcept*> ast_lowerer::lookup_concept(IdentifierTable::Symbol name, SourceSpan span) const {
    const frontend::ast::NamedConcept* result = nullptr;
    auto files = frontend::visible_source_files_at(sources, span.file, span.offset);
    for (const auto& entry : context.concepts) {
        if (entry.name != name) continue;
        if (entry.span.file == span.file ? entry.span.offset > span.offset :
            !entry.exported || std::find(files.begin(), files.end(), entry.span.file) == files.end()) continue;
        if (result) return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "ambiguous concept"});
        result = &entry;
    }
    if (!result) return std::unexpected(core::Error{core::ErrorCode::SemanticError, span, "unknown concept: " + std::string(sources.identifier_table().find(name))});
    return result;
}

core::Result<std::vector<core::SourceLabel>> ast_lowerer::unsatisfied_requirements(
    const frontend::ast::decl::Function& declaration, TypeSubstitution substitution) {
    std::vector<core::SourceLabel> failures;
    const auto& interner = sources.identifier_table();
    const auto type_list = [&](const std::vector<frontend::ast::Type::ID>& types, TypeSubstitution subst,
                               SourceSpan span) -> core::Result<std::vector<Type>> {
        std::vector<Type> result;
        for (auto type : types) {
            auto resolved = resolve_type(type, subst, span);
            if (!resolved) return std::unexpected(resolved.error());
            result.push_back(*resolved);
        }
        return result;
    };
    for (const auto& reference : declaration.concept_references) {
        auto concept_decl = lookup_concept(reference.name, reference.span);
        if (!concept_decl) return std::unexpected(concept_decl.error());
        const auto& params = context.template_parameter_lists.at((*concept_decl)->parameters.index()).parameters;
        std::vector<TemplateArgument> args;
        for (auto syntax : reference.arguments) {
            auto type = resolve_type(syntax, substitution, reference.span);
            if (!type) return std::unexpected(type.error());
            args.push_back(TemplateArgument{.type = canonical_type(*type)});
        }
        if (args.size() != params.size()) return std::unexpected(core::Error{core::ErrorCode::SemanticError, reference.span, "incorrect concept template argument count"});
        auto expanded = declaration;
        expanded.concept_references.clear();
        expanded.requirements = (*concept_decl)->requirements;
        auto rejected = unsatisfied_requirements(expanded, TypeSubstitution{args, params, {}, {}});
        if (!rejected) return rejected;
        failures.insert(failures.end(), rejected->begin(), rejected->end());
    }
    for (const auto& requirement : declaration.requirements) {
        auto target = resolve_type(requirement.owner_type, substitution, requirement.span);
        if (!target) return std::unexpected(target.error());
        auto parameters = type_list(requirement.parameters, substitution, requirement.span);
        if (!parameters) return std::unexpected(parameters.error());
        auto results = type_list(requirement.results, substitution, requirement.span);
        if (!results) return std::unexpected(results.error());
        auto raised = type_list(requirement.failures, substitution, requirement.span);
        if (!raised) return std::unexpected(raised.error());
        const auto flatten = [&](std::vector<Type>& types) {
            std::vector<Type> flat;
            for (auto type : types) {
                const auto* def = program.find(type.class_type);
                if (!type.pointer_depth && !type.reference_access && def && def->result_type)
                    flat.insert(flat.end(), def->result_alternatives.begin(), def->result_alternatives.end());
                else flat.push_back(type);
            }
            types = std::move(flat);
        };
        flatten(*results);
        if (results->empty()) results->push_back(builtin_type(frontend::Token::Kind::kw_void));

        const auto* definition = program.find(target->class_type);
        const std::string name{interner.find(requirement.name)};
        const std::string target_name = definition ? std::string{interner.find(definition->name)} : "<unknown>";
        std::vector<std::string> rejections;
        const auto reject = [&](std::string reason) {
            if (std::find(rejections.begin(), rejections.end(), reason) == rejections.end())
                rejections.push_back(std::move(reason));
        };
        usize witnesses = 0;
        bool deleted = false;
        if (!requirement.owner_type) {
            const auto& functions = context.declarations.pool<frontend::ast::decl::Function>();
            const auto kind = context.declarations.kind<frontend::ast::decl::Function>();
            for (usize index = 0; index < functions.size(); ++index) {
                const auto& operation = functions[index];
                if (operation.name != requirement.name || operation.owner_class || operation.has_receiver ||
                    !context.template_parameter_lists.at(operation.template_parameters.index()).parameters.empty()) continue;
                if (!declaration_is_visible({kind, frontend::ast::Declaration::Index{static_cast<u32>(index + 1)}, operation.span}, declaration.span.file, declaration.span.offset)) continue;
                const auto& params = context.parameter_lists.at(operation.parameters.index());
                auto actual = type_list(params.types, {}, operation.span);
                if (!actual || *actual != *parameters) { reject("ordinary parameter types do not match"); continue; }
                bool qualifiers_match = true;
                for (usize i = 0; i < params.types.size(); ++i) {
                    const auto* lhs = type_syntax(params.types[i]);
                    const auto* rhs = type_syntax(requirement.parameters[i]);
                    qualifiers_match &= (lhs && lhs->qualifier == frontend::Token::Kind::kw_mut) == (rhs && rhs->qualifier == frontend::Token::Kind::kw_mut);
                }
                if (!qualifiers_match) { reject("parameter mutability does not match"); continue; }
                auto actual_results = type_list(operation.return_alternatives, {}, operation.span);
                auto actual_raised = type_list(operation.failure_types, {}, operation.span);
                if (actual_results) flatten(*actual_results);
                if (actual_results && actual_results->empty()) actual_results->push_back(builtin_type(frontend::Token::Kind::kw_void));
                if (!actual_results || !actual_raised || *actual_results != *results || *actual_raised != *raised) { reject("return form does not match"); continue; }
                ++witnesses;
                deleted |= !operation.body.kind && !operation.external;
            }
        } else if (definition && !target->pointer_depth && !target->reference_access && !definition->result_type) {
            const auto qualified = target_name + "::" + name;
            auto operations = definition->methods;
            // The bootstrap represents type-associated static functions as qualified
            // namespace-scope functions (e.g. usize::to_string). They are visible
            // only in the constrained declaration's definition environment.
            if (!requirement.has_receiver) {
                const auto& functions = context.declarations.pool<frontend::ast::decl::Function>();
                const auto kind = context.declarations.kind<frontend::ast::decl::Function>();
                for (usize index = 0; index < functions.size(); ++index) {
                    const auto& operation = functions[index];
                    if (operation.owner_class || operation.has_receiver || interner.find(operation.name) != qualified)
                        continue;
                    const frontend::ast::Declaration::ID id{kind,
                        frontend::ast::Declaration::Index{static_cast<u32>(index + 1)}, operation.span};
                    if (declaration_is_visible(id, declaration.span.file, declaration.span.offset))
                        operations.push_back(operation.id);
                }
            }
            for (auto id : operations) {
                const auto& method = function(id);
                if (interner.find(method.name) != qualified ||
                    method.kind != frontend::ast::decl::Function::Kind::Ordinary ||
                    (method.private_member && declaration.owner_class != method.owner_class)) continue;
                if (method.has_receiver != requirement.has_receiver) {
                    reject("static/instance receiver does not match");
                    continue;
                }
                if (method.has_receiver && !method.receiver_deduced &&
                    method.receiver_mutable != requirement.receiver_mutable) {
                    reject("receiver mutability does not match");
                    continue;
                }
                // This bootstrap does not yet instantiate member-function templates.
                if (!context.template_parameter_lists.at(method.template_parameters.index()).parameters.empty()) {
                    reject("generic member witnesses are not supported");
                    continue;
                }
                const auto& method_params = context.parameter_lists.at(method.parameters.index());
                if (method_params.types.size() != parameters->size()) {
                    reject("ordinary parameter count does not match");
                    continue;
                }
                std::vector<std::pair<IdentifierTable::Symbol, bool>> mutabilities;
                if (method.receiver_deduced)
                    mutabilities.emplace_back(sources.identifier_table().intern("this"), requirement.receiver_mutable);
                for (usize i = 0; i < method_params.types.size(); ++i) {
                    const auto* syntax = type_syntax(method_params.types[i]);
                    if (syntax && syntax->qualifier == frontend::Token::Kind::kw_auto &&
                        syntax->qualifier_source == method_params.names[i])
                        mutabilities.emplace_back(method_params.names[i], (*parameters)[i].reference_access == 2);
                }
                TypeSubstitution witness{{}, {}, {}, mutabilities};
                if (method.owner_class) {
                    const auto& owner = context.declarations.pool<frontend::ast::decl::Class>().at(method.owner_class.index());
                    const auto& owner_params = context.template_parameter_lists.at(owner.template_parameters.index()).parameters;
                    witness = TypeSubstitution{definition->template_arguments, owner_params, owner.id, mutabilities};
                }
                LookupGuard witness_lookup(instantiation_lookup, witness.parameters.empty() ? SourceSpan{} : usage_lookup(declaration.span));
                auto actual_parameters = type_list(method_params.types, witness, method.span);
                if (!actual_parameters || *actual_parameters != *parameters) {
                    reject("ordinary parameter types do not match");
                    continue;
                }
                bool qualifiers_match = true;
                for (usize i = 0; i < method_params.types.size(); ++i) {
                    const auto* lhs = type_syntax(method_params.types[i]);
                    const auto* rhs = type_syntax(requirement.parameters[i]);
                    if (lhs && lhs->qualifier == frontend::Token::Kind::kw_auto) continue;
                    qualifiers_match &= (lhs && lhs->qualifier == frontend::Token::Kind::kw_mut) == (rhs && rhs->qualifier == frontend::Token::Kind::kw_mut);
                }
                if (!qualifiers_match) { reject("parameter mutability does not match"); continue; }
                auto actual_results = type_list(method.return_alternatives, witness, method.span);
                auto actual_raised = type_list(method.failure_types, witness, method.span);
                if (!actual_results || !actual_raised) {
                    reject("operation return form could not be resolved");
                    continue;
                }
                flatten(*actual_results);
                if (actual_results->empty()) actual_results->push_back(builtin_type(frontend::Token::Kind::kw_void));
                if (*actual_results != *results || *actual_raised != *raised) {
                    reject("return form does not match");
                    continue;
                }
                // Do not request or lower the operation body during constraint checking.
                if (!method.requirements.empty() || !method.concept_references.empty() || method.explicit_constraint) {
                    reject("constrained member witnesses are not supported");
                    continue;
                }
                ++witnesses;
                deleted |= !method.body.kind && !method.external;
            }
        }
        if (witnesses == 1 && !deleted) continue;
        std::string cause;
        if (witnesses > 1) cause = "matching operations are ambiguous";
        else if (deleted) cause = "matching operation is deleted";
        else if (rejections.empty()) cause = "no accessible operation with that name";
        else {
            for (const auto& rejection : rejections) {
                if (!cause.empty()) cause += "; ";
                cause += rejection;
            }
        }
        std::string signature = (requirement.owner_type ? target_name + "::" : "") + name + "(";
        if (requirement.has_receiver) signature += requirement.receiver_mutable ? "mut this" : "this";
        const auto append_types = [&](const std::vector<Type>& types,
                                      const std::vector<frontend::ast::Type::ID>& syntax_types,
                                      std::string_view separator) {
            for (usize index = 0; index < types.size(); ++index) {
                if (index) signature += separator;
                const auto type = types[index];
                if (type.reference_access == 2) signature += "mut ";
                const auto* cls = program.find(type.class_type);
                const auto* syntax = index < syntax_types.size() ? type_syntax(syntax_types[index]) : nullptr;
                // Prefer the required declaration's spelling (e.g. std::string) to an expanded alias.
                if (syntax && syntax->kind == frontend::ast::TypeSyntax::Kind::Named &&
                    syntax->name && syntax->template_arguments.empty())
                    signature += interner.find(syntax->name);
                else
                    signature += cls ? interner.find(cls->name) : std::string_view{"<unknown>"};
                for (u32 depth = type.reference_access ? 1 : 0; depth < type.pointer_depth; ++depth)
                    signature += "*";
                if (type.reference_access) signature += "&";
            }
        };
        if (!parameters->empty()) {
            if (requirement.has_receiver) signature += ", ";
            append_types(*parameters, requirement.parameters, ", ");
        }
        signature += ") -> ";
        append_types(*results, requirement.results, " | ");
        if (!raised->empty()) {
            signature += " ! ";
            append_types(*raised, requirement.failures, " | ");
        }
        const auto* owner_syntax = type_syntax(requirement.owner_type);
        failures.push_back({requirement.span, std::string{interner.find(declaration.name)} + " [" +
            (owner_syntax ? std::string{interner.find(owner_syntax->name)} + " = " + target_name : "free operation") + "]: required " + signature + ": " + cause});
    }
    return failures;
}

core::Result<std::vector<CandidateMatch>> ast_lowerer::visible_candidates(
    frontend::ast::Expression::ID expression, const frontend::ast::expr::Call& call,
    std::span<const Type> argument_types, std::span<const CallArgument> designations) {
    const auto& interner = sources.identifier_table();
    const frontend::SourceFile::ID use_file = expression.span.file;
    const usize use_offset = expression.span.offset;
    std::vector<CandidateMatch> matches;
    std::vector<core::SourceLabel> constraint_failures;
    const auto& declarations = context.declarations.pool<frontend::ast::decl::Function>();
    const frontend::ast::Declaration::Kind declaration_kind = context.declarations.kind<frontend::ast::decl::Function>();

    // Resolve the lexical name before overload viability is considered. A visible
    // declaration in an inner scope hides the entire outer overload set.
    auto lookup_name = call.source_name;
    if (call.unqualified_name && call.unqualified_name != call.source_name &&
        interner.find(call.unqualified_name).find("::") == std::string_view::npos) {
        const std::string leaf{interner.find(call.unqualified_name)};
        std::string qualified{interner.find(call.source_name)};
        const auto has_visible_name = [&](IdentifierTable::Symbol name) {
            for (usize index = 0; index < declarations.size(); ++index) {
                const auto& candidate = declarations[index];
                if (candidate.name == name && declaration_is_visible({declaration_kind,
                    frontend::ast::Declaration::Index{static_cast<u32>(index + 1)}, candidate.span},
                    use_file, use_offset)) return true;
            }
            return false;
        };
        while (!has_visible_name(lookup_name)) {
            const auto separator = qualified.rfind("::");
            if (separator == std::string::npos) break;
            qualified.resize(separator);
            const auto parent = qualified.rfind("::");
            qualified = parent == std::string::npos ? leaf : qualified.substr(0, parent + 2) + leaf;
            lookup_name = sources.identifier_table().intern(qualified);
        }
    }

    for (usize index = 0; index < declarations.size(); ++index) {
        const auto& candidate = declarations[index];
        if (candidate.name != lookup_name) {
            continue;
        }

        const frontend::ast::Declaration::ID candidate_id{
            declaration_kind, frontend::ast::Declaration::Index{static_cast<u32>(index + 1)}, candidate.span};
        if (!declaration_is_visible(candidate_id, use_file, use_offset)) {
            continue;
        }

        if (candidate.external && candidate.native_extern) {
            bool defined = false;
            for (usize other = 0; other < declarations.size(); ++other) {
                const auto& definition = declarations[other];
                if (definition.external || !definition.native_extern || definition.name != candidate.name) continue;
                const frontend::ast::Declaration::ID definition_id{declaration_kind,
                    frontend::ast::Declaration::Index{static_cast<u32>(other + 1)}, definition.span};
                if (declaration_is_visible(definition_id, use_file, use_offset)) { defined = true; break; }
            }
            if (defined) continue;
        }

        const auto& template_parameters = context.template_parameter_lists.at(candidate.template_parameters.index()).parameters;
        const auto& parameter_list = context.parameter_lists.at(candidate.parameters.index());
        if (parameter_list.types.size() != argument_types.size()) {
            continue;
        }

        if (candidate.explicit_constraint) {
            return std::unexpected(core::Error{core::ErrorCode::UnsupportedFeature, candidate.span,
                                               "constrained overload selection is not implemented yet"});
        }

        auto mutabilities = deduce_mutabilities(candidate, designations, false);
        if (!mutabilities) continue;
        std::vector<TemplateArgument> arguments;
        arguments.reserve(template_parameters.size());
        bool viable = true;
        usize conversion_rank = 0;
        for (const auto& parameter : template_parameters) {
            if (parameter.kind != frontend::ast::TemplateParameterList::Parameter::Kind::Type) {
                viable = false;
                break;
            }
            arguments.push_back(TemplateArgument{.kind = TemplateArgument::Kind::Type});
        }

        for (usize parameter_index = 0; viable && parameter_index < parameter_list.types.size(); ++parameter_index) {
            const frontend::ast::Type::ID parameter_type = parameter_list.types[parameter_index];
            const auto& type_record = context.types.get(parameter_type);
            if (type_record.kind == frontend::ast::TypeKind::Builtin) {
                auto resolved_parameter = resolve_type(parameter_type, TypeSubstitution{}, expression.span);
                if (!resolved_parameter) {
                    viable = false;
                } else if (argument_types[parameter_index] == Type{}) {
                    if (!is_integer_type(*resolved_parameter)) {
                        viable = false;
                    }
                } else if (*resolved_parameter != argument_types[parameter_index]) {
                    if (converts_to_void_pointer(argument_types[parameter_index], *resolved_parameter)) {
                        ++conversion_rank;
                    } else {
                        viable = false;
                    }
                }

                continue;
            }
            if (type_record.kind != frontend::ast::TypeKind::Dependent) {
                viable = false;
                continue;
            }
            const auto& syntax = context.type_syntax.get(context.types.dependent(parameter_type).syntax);
            if (syntax.kind == frontend::ast::TypeSyntax::Kind::Named || syntax.kind == frontend::ast::TypeSyntax::Kind::Function) {
                LookupGuard guard(instantiation_lookup, template_parameters.empty() ? SourceSpan{} : usage_lookup(expression.span));
                auto resolved_alias = resolve_type(parameter_type, TypeSubstitution{{}, {}, {}, *mutabilities}, candidate.span);
                if (!resolved_alias) {
                    viable = false;
                    continue;
                }
                if (resolved_alias->reference_access) {
                    Type designated = *resolved_alias;
                    --designated.pointer_depth;
                    designated.reference_access = 0;
                    if (designations[parameter_index].location.type != designated ||
                        ((resolved_alias->reference_access == 3) != designations[parameter_index].consuming)) viable = false;
                } else if (argument_types[parameter_index] == Type{}) {
                    if (designations[parameter_index].function_name) {
                        const auto* def = program.find(resolved_alias->class_type);
                        if (!def || !def->function_signature || resolved_alias->pointer_depth != 1 ||
                            !select_function_address(designations[parameter_index].function_name, *resolved_alias, expression.span))
                            viable = false;
                    } else if (designations[parameter_index].expression.kind == context.expressions.kind<frontend::ast::expr::Nullptr>()
                        ? !resolved_alias->pointer_depth : !is_integer_type(*resolved_alias)) {
                        viable = false;
                    }
                } else if (*resolved_alias != argument_types[parameter_index]) {
                    if (converts_to_void_pointer(argument_types[parameter_index], *resolved_alias)) {
                        ++conversion_rank;
                    } else {
                        viable = false;
                    }
                }
                continue;
            }
            if (syntax.kind != frontend::ast::TypeSyntax::Kind::TemplateParameter) {
                viable = false;
                continue;
            }
            usize template_index = 0;
            while (template_index < template_parameters.size() && template_parameters[template_index].name != syntax.name) ++template_index;
            if (template_index >= template_parameters.size()) {
                viable = false;
                continue;
            }
            TemplateArgument& deduced = arguments[template_index];
            Type actual = argument_types[parameter_index];
            if (syntax.reference_kind == frontend::Token::Kind::punc_ampersand) actual = designations[parameter_index].location.type;
            if (actual == Type{} && syntax.reference_kind != frontend::Token::Kind::punc_ampersand &&
                designations[parameter_index].expression.kind == context.expressions.kind<frontend::ast::expr::Integer>()) {
                actual = builtin_type(frontend::Token::Kind::kw_i32);
            }
            const CanonicalType actual_type = canonical_type(actual);
            const bool already_deduced = static_cast<bool>(deduced.type.class_type);
            if (already_deduced && deduced.type != actual_type) {
                viable = false;
                continue;
            }
            deduced.type = actual_type;
        }
        if (!viable) {
            continue;
        }

        for (usize index = 0; viable && index < arguments.size(); ++index) {
            if (arguments[index].type.class_type) continue;
            const auto& parameter = template_parameters[index];
            if (!parameter.default_type) {
                viable = false;
                break;
            }
            LookupGuard guard(instantiation_lookup, usage_lookup(expression.span));
            auto argument = resolve_type(parameter.default_type,
                TypeSubstitution{arguments, template_parameters}, parameter.span);
            if (!argument) return std::unexpected(argument.error());
            arguments[index].type = canonical_type(*argument);
        }

        if (viable && (!candidate.requirements.empty() || !candidate.concept_references.empty())) {
            LookupGuard guard(instantiation_lookup, template_parameters.empty() ? SourceSpan{} : usage_lookup(expression.span));
            auto failures = unsatisfied_requirements(candidate, TypeSubstitution{arguments, template_parameters, {}, *mutabilities});
            if (!failures) return std::unexpected(failures.error());
            if (!failures->empty()) {
                constraint_failures.insert(constraint_failures.end(), failures->begin(), failures->end());
                viable = false;
            }
        }
        if (viable) {
            matches.push_back({frontend::ast::decl::Function::ID{static_cast<u32>(index + 1)}, std::move(arguments),
                               conversion_rank * 2 + (template_parameters.empty() ? 0u : 1u), std::move(*mutabilities)});
        }
    }

    if (matches.empty()) {
        std::string name{interner.find(lookup_name)};
        if (!constraint_failures.empty()) {
            core::Error error{core::ErrorCode::ConceptNotSatisfied, expression.span,
                "concept constraints not satisfied for '" + name + "'"};
            for (const auto& failure : constraint_failures) error.add_label(failure.span, failure.message);
            error.add_help("Provide an accessible operation matching each required signature, or select a different overload.");
            return std::unexpected(std::move(error));
        }
        core::Error error{core::ErrorCode::SemanticError, expression.span,
            "no visible overload of '" + name + "' matches these arguments"};
        std::string actual = "argument types: (";
        for (usize i = 0; i < argument_types.size(); ++i) {
            if (i) actual += ", ";
            const auto type = argument_types[i];
            const auto* cls = program.find(type.class_type);
            actual += cls ? interner.find(cls->name) : std::string_view{"untyped literal"};
            for (u32 depth = 0; depth < type.pointer_depth; ++depth) actual += "*";
        }
        error.add_note(actual + ")");
        // A registered declaration is not necessarily imported. Distinguish
        // missing visibility from an incompatible visible overload.
        for (usize index = 0; index < declarations.size(); ++index) {
            const auto& candidate = declarations[index];
            if (candidate.name != lookup_name || !candidate.exported) continue;
            const frontend::ast::Declaration::ID id{declaration_kind,
                frontend::ast::Declaration::Index{static_cast<u32>(index + 1)}, candidate.span};
            if (!declaration_is_visible(id, use_file, use_offset)) {
                error.add_label(candidate.span, "exported declaration is not visible here; import its source or module");
            }
        }
        error.add_help("Check the argument types, parameter count and imports for the intended overload.");
        return std::unexpected(std::move(error));
    }
    const usize best_rank = std::min_element(matches.begin(), matches.end(), [](const CandidateMatch& left, const CandidateMatch& right) {
        return left.rank < right.rank;
    })->rank;
    matches.erase(std::remove_if(matches.begin(), matches.end(), [best_rank](const CandidateMatch& match) { return match.rank != best_rank; }), matches.end());
    if (matches.size() != 1) {
        return std::unexpected(core::Error{core::ErrorCode::AmbiguousSyntax, expression.span, "call is ambiguous between visible overloads"});
    }

    return matches;
}

} // namespace intermediate

