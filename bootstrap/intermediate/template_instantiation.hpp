#pragma once

#include "intermediate/cinnabar_ast.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace intermediate::template_detail {

    using TypeSubstitution = std::unordered_map<TemplateParameterId, TypeSyntax, TemplateParameterId::Hash>;
    using TypePackSubstitution = std::unordered_map<TemplateParameterId, std::vector<TypeSyntax>, TemplateParameterId::Hash>;
    using TypeSymbolSubstitution = std::unordered_map<frontend::Token::Symbol, TypeSyntax, frontend::Token::Symbol::Hash>;

    struct InstantiationEnvironment {
        TypeSubstitution types;
        TypePackSubstitution type_packs;
        TypeSymbolSubstitution symbols;
    };

    struct InstantiatedNode {
        Expr::ID source;
        Expr::ID instance;
    };

    struct InstantiationResult {
        Expr::ID root;
        std::vector<InstantiatedNode> nodes;

        std::optional<Expr::ID> instance_of(Expr::ID source) const {
            const auto found = std::find_if(nodes.begin(), nodes.end(), [&](const InstantiatedNode& value) {
                return value.source.kind == source.kind && value.source.index == source.index;
            });
            return found == nodes.end() ? std::nullopt : std::optional<Expr::ID>{found->instance};
        }
    };

    struct InstantiationUnit {
        Expr::ID root;
        std::vector<Expr::ID> associated_roots;
    };

    enum class SyntaxGraphEdgeKind : unsigned char { owned, referenced };
    enum class SyntaxGraphReferenceKind : unsigned char { symbol, source_declaration, specialization_origin, semantic_entity, other };

    inline bool same_syntax_id(Expr::ID left, Expr::ID right) noexcept { return left.kind == right.kind && left.index == right.index; }

    inline bool same_source_span(core::SourceSpan left, core::SourceSpan right) noexcept {
        return left.offset == right.offset && left.length == right.length && left.file == right.file;
    }

    struct SyntaxGraphNode {
        Expr::ID id;
        core::SourceSpan span;
        bool operator==(const SyntaxGraphNode& other) const noexcept { return same_syntax_id(id, other.id) && same_source_span(span, other.span); }
    };

    struct SyntaxGraphEdge {
        Expr::ID owner;
        Expr::ID target;
        SyntaxGraphEdgeKind kind = SyntaxGraphEdgeKind::owned;
        usize source_order = 0;
        bool operator==(const SyntaxGraphEdge& other) const noexcept {
            return same_syntax_id(owner, other.owner) && same_syntax_id(target, other.target) && kind == other.kind &&
                   source_order == other.source_order;
        }
    };

    struct SyntaxGraphBinder {
        Expr::ID owner;
        TemplateParameterId id;
        frontend::Token::Symbol name;
        core::SourceSpan span;
        bool is_pack = false;
        bool operator==(const SyntaxGraphBinder& other) const noexcept {
            return same_syntax_id(owner, other.owner) && id == other.id && name == other.name && same_source_span(span, other.span) &&
                   is_pack == other.is_pack;
        }
    };

    struct SyntaxGraphTypeUse {
        using ID = identifier<SyntaxGraphTypeUse>;

        // IDs are one-based and valid only inside the snapshot that contains them.
        ID id;
        Expr::ID owner;
        TemplateParameterId binder;
        // The walker does not currently carry type-token spans, so this is the owner node's span.
        core::SourceSpan owner_span;
        bool pack_expansion = false;
        bool operator==(const SyntaxGraphTypeUse& other) const noexcept {
            return id == other.id && same_syntax_id(owner, other.owner) && binder == other.binder && same_source_span(owner_span, other.owner_span) &&
                   pack_expansion == other.pack_expansion;
        }
    };

    struct SyntaxGraphReference {
        Expr::ID owner;
        SyntaxGraphReferenceKind kind = SyntaxGraphReferenceKind::other;
        usize source_order = 0;
        bool operator==(const SyntaxGraphReference& other) const noexcept {
            return same_syntax_id(owner, other.owner) && kind == other.kind && source_order == other.source_order;
        }
    };

    struct SyntaxGraphProvenance {
        Expr::ID owner;
        core::SourceSpan span;
        usize source_order = 0;
        bool operator==(const SyntaxGraphProvenance& other) const noexcept {
            return same_syntax_id(owner, other.owner) && same_source_span(span, other.span) && source_order == other.source_order;
        }
    };

    struct SyntaxGraphConstraint {
        Expr::ID owner;
        core::SourceSpan span;
        std::vector<TemplateParameterId> definition_binders;
        bool operator==(const SyntaxGraphConstraint& other) const noexcept {
            return same_syntax_id(owner, other.owner) && same_source_span(span, other.span) && definition_binders == other.definition_binders;
        }
    };

    struct SyntaxGraphSnapshot {
        Expr::ID root;
        std::vector<SyntaxGraphNode> nodes;
        std::vector<SyntaxGraphEdge> edges;
        std::vector<SyntaxGraphBinder> binders;
        std::vector<SyntaxGraphTypeUse> type_uses;
        std::vector<SyntaxGraphReference> references;
        std::vector<SyntaxGraphProvenance> provenance;
        std::vector<SyntaxGraphConstraint> constraints;

        const SyntaxGraphTypeUse* find_type_use(SyntaxGraphTypeUse::ID id) const noexcept {
            if (!id || id.index() >= type_uses.size()) {
                return nullptr;
            }
            const SyntaxGraphTypeUse& use = type_uses[id.index()];
            return use.id == id ? &use : nullptr;
        }

        bool operator==(const SyntaxGraphSnapshot& other) const noexcept {
            return same_syntax_id(root, other.root) && nodes == other.nodes && edges == other.edges && binders == other.binders &&
                   type_uses == other.type_uses && references == other.references && provenance == other.provenance &&
                   constraints == other.constraints;
        }
    };

    // Read-only structural inspection over the same field schema used by graph
    // instantiation. It records ownership and binder structure without applying
    // substitutions, validating dependent constructs, or creating AST nodes.
    std::optional<SyntaxGraphSnapshot> inspect_syntax_graph(const CinnabarAST& ast, Expr::ID root);

    inline bool substitute_type(TypeSyntax& type, const TypeSubstitution& substitution, const TypePackSubstitution& pack_substitution = {},
                                bool preserve_unbound_parameters = false) {
        if (type.template_parameter) {
            if (pack_substitution.contains(*type.template_parameter)) {
                return false;
            }
            const auto binding = substitution.find(*type.template_parameter);
            if (binding == substitution.end()) {
                return preserve_unbound_parameters;
            }
            TypeSyntax resolved = binding->second;
            resolved.pointer_depth += type.pointer_depth;
            if (type.reference_kind != ReferenceKind::none) {
                resolved.reference_kind = type.reference_kind;
            }
            resolved.array_extents.insert(resolved.array_extents.end(), type.array_extents.begin(), type.array_extents.end());
            if (type.qualifiers != TypeQualifiers{}) {
                resolved.qualifiers = type.qualifiers;
            }
            resolved.binding_constness = type.binding_constness;
            if (!type.alias_spelling.empty()) {
                resolved.alias_spelling = type.alias_spelling;
                resolved.alias_arguments = type.alias_arguments;
                resolved.alias_provenance.insert(resolved.alias_provenance.end(), type.alias_provenance.begin(), type.alias_provenance.end());
            }
            for (TypeSyntax& argument : resolved.alias_arguments) {
                if (!substitute_type(argument, substitution, pack_substitution, preserve_unbound_parameters)) {
                    return false;
                }
            }
            type = std::move(resolved);
            return true;
        }

        const auto substitute_argument_list = [&](std::vector<TypeSyntax>& arguments) {
            std::vector<TypeSyntax> expanded;
            expanded.reserve(arguments.size());
            for (TypeSyntax& argument : arguments) {
                if (argument.template_pack_expansion) {
                    if (!argument.template_parameter) {
                        return false;
                    }
                    const auto pack = pack_substitution.find(*argument.template_parameter);
                    if (pack == pack_substitution.end()) {
                        if (preserve_unbound_parameters) {
                            expanded.push_back(std::move(argument));
                            continue;
                        }
                        return false;
                    }
                    for (TypeSyntax value : pack->second) {
                        if (!substitute_type(value, substitution, pack_substitution, preserve_unbound_parameters)) {
                            return false;
                        }
                        expanded.push_back(std::move(value));
                    }
                } else {
                    if (!substitute_type(argument, substitution, pack_substitution, preserve_unbound_parameters)) {
                        return false;
                    }
                    expanded.push_back(std::move(argument));
                }
            }
            arguments = std::move(expanded);
            return true;
        };
        if (!substitute_argument_list(type.type_arguments) || !substitute_argument_list(type.alias_arguments)) {
            return false;
        }
        if (type.template_pack_expansion) {
            return preserve_unbound_parameters && type.template_parameter.has_value();
        }
        for (TypeSyntax& argument : type.type_arguments) {
            if (argument.template_pack_expansion && !preserve_unbound_parameters) {
                return false;
            }
        }
        return true;
    }

    inline bool substitute_type_and_symbols(TypeSyntax& type, const TypeSubstitution& substitution, const TypePackSubstitution& pack_substitution,
                                            const TypeSymbolSubstitution& symbol_substitution, bool preserve_unbound_parameters = false) {
        if (!substitute_type(type, substitution, pack_substitution, preserve_unbound_parameters)) {
            return false;
        }
        auto substitute_symbols = [&](auto&& self, TypeSyntax& current) -> void {
            for (TypeSyntax& argument : current.type_arguments) {
                self(self, argument);
            }
            for (TypeSyntax& argument : current.alias_arguments) {
                self(self, argument);
            }
            if (current.template_parameter || !current.type_arguments.empty() || current.has_template_argument_list) {
                return;
            }
            const auto replacement = symbol_substitution.find(current.symbol);
            if (replacement == symbol_substitution.end()) {
                return;
            }

            TypeSyntax resolved = replacement->second;
            resolved.pointer_depth += current.pointer_depth;
            if (current.reference_kind != ReferenceKind::none) {
                resolved.reference_kind = current.reference_kind;
            }
            resolved.array_extents.insert(resolved.array_extents.end(), current.array_extents.begin(), current.array_extents.end());
            if (current.qualifiers != TypeQualifiers{}) {
                resolved.qualifiers = current.qualifiers;
            }
            resolved.binding_constness = current.binding_constness;
            if (!current.alias_spelling.empty()) {
                resolved.alias_spelling = current.alias_spelling;
                resolved.alias_arguments = current.alias_arguments;
                resolved.alias_provenance.insert(resolved.alias_provenance.end(), current.alias_provenance.begin(), current.alias_provenance.end());
            }
            current = std::move(resolved);
        };
        substitute_symbols(substitute_symbols, type);
        return true;
    }

    // Instantiate one root and its complete owned syntax graph. References to
    // declarations outside that graph retain their source identity. Associated
    // roots share the environment while keeping their own template binders.
    template <typename AST>
    std::optional<InstantiationResult> instantiate(AST& ast, const InstantiationUnit& unit, const InstantiationEnvironment& environment);

    extern template std::optional<InstantiationResult> instantiate<CinnabarAST>(CinnabarAST& ast, const InstantiationUnit& unit,
                                                                                const InstantiationEnvironment& environment);

} // namespace intermediate::template_detail
