#pragma once

#include "intermediate/cinnabar_ast.hpp"

#include <optional>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace intermediate::template_detail {

    using TypeSubstitution = std::unordered_map<TemplateParameterId, TypeSyntax, TemplateParameterId::Hash>;
    using TypePackSubstitution = std::unordered_map<TemplateParameterId, std::vector<TypeSyntax>, TemplateParameterId::Hash>;
    using TypeSymbolSubstitution =
        std::unordered_map<frontend::Token::Symbol, TypeSyntax, frontend::Token::Symbol::Hash>;

    inline bool substitute_type(TypeSyntax& type, const TypeSubstitution& substitution,
                                const TypePackSubstitution& pack_substitution = {},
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
            resolved.array_extents.insert(resolved.array_extents.end(), type.array_extents.begin(),
                                          type.array_extents.end());
            if (type.qualifiers != TypeQualifiers{}) {
                resolved.qualifiers = type.qualifiers;
            }
            resolved.binding_constness = type.binding_constness;
            if (!type.alias_spelling.empty()) {
                resolved.alias_spelling = type.alias_spelling;
                resolved.alias_arguments = type.alias_arguments;
                resolved.alias_provenance.insert(resolved.alias_provenance.end(), type.alias_provenance.begin(),
                                                 type.alias_provenance.end());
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
                            if (!substitute_type(value, substitution, pack_substitution,
                                                 preserve_unbound_parameters)) {
                                return false;
                            }
                            expanded.push_back(std::move(value));
                    }
                } else {
                        if (!substitute_type(argument, substitution, pack_substitution,
                                             preserve_unbound_parameters)) {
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

    inline bool substitute_type_and_symbols(TypeSyntax& type, const TypeSubstitution& substitution,
                                            const TypePackSubstitution& pack_substitution,
                                            const TypeSymbolSubstitution& symbol_substitution,
                                            bool preserve_unbound_parameters = false) {
        if (!substitute_type(type, substitution, pack_substitution, preserve_unbound_parameters)) return false;
        auto substitute_symbols = [&](auto&& self, TypeSyntax& current) -> void {
            for (TypeSyntax& argument : current.type_arguments) self(self, argument);
            for (TypeSyntax& argument : current.alias_arguments) self(self, argument);
            if (current.template_parameter || !current.type_arguments.empty() || current.has_template_argument_list) {
                return;
            }
            const auto replacement = symbol_substitution.find(current.symbol);
            if (replacement == symbol_substitution.end()) return;

            TypeSyntax resolved = replacement->second;
            resolved.pointer_depth += current.pointer_depth;
            if (current.reference_kind != ReferenceKind::none) resolved.reference_kind = current.reference_kind;
            resolved.array_extents.insert(resolved.array_extents.end(), current.array_extents.begin(),
                                          current.array_extents.end());
            if (current.qualifiers != TypeQualifiers{}) resolved.qualifiers = current.qualifiers;
            resolved.binding_constness = current.binding_constness;
            if (!current.alias_spelling.empty()) {
                resolved.alias_spelling = current.alias_spelling;
                resolved.alias_arguments = current.alias_arguments;
                resolved.alias_provenance.insert(resolved.alias_provenance.end(), current.alias_provenance.begin(),
                                                 current.alias_provenance.end());
            }
            current = std::move(resolved);
        };
        substitute_symbols(substitute_symbols, type);
        return true;
    }

    template <typename AST>
    class ExpressionCloner {
      public:
        ExpressionCloner(AST& ast, const TypeSubstitution& substitution,
                         const TypePackSubstitution& pack_substitution = {}, bool preserve_unbound_parameters = false,
                         TypeSymbolSubstitution symbol_substitution = {})
            : ast(ast), substitution(substitution), pack_substitution(pack_substitution),
              preserve_unbound_parameters(preserve_unbound_parameters),
              symbol_substitution(std::move(symbol_substitution)) {}

        Expr::ID clone(Expr::ID source) {
            const Key key{source.kind.index(), source.index.index()};
            if (const auto found = cloned.find(key); found != cloned.end()) {
                Expr::ID result = found->second;
                result.span = source.span;
                return result;
            }
            return clone_dispatch<0>(source);
        }

        bool valid() const { return valid_substitution; }
        bool substitute_type(TypeSyntax& type) { return substitute(type); }

      private:
        struct Key {
            usize kind;
            usize index;
            bool operator==(const Key&) const = default;
        };

        struct KeyHash {
            usize operator()(const Key& key) const noexcept { return (key.kind << 1) ^ key.index; }
        };

        template <usize Index>
        Expr::ID clone_dispatch(Expr::ID source) {
            if constexpr (Index == std::tuple_size_v<typename AST::Types>) {
                throw std::invalid_argument("Cannot clone an expression with an unregistered kind");
            } else {
                using Node = std::tuple_element_t<Index, typename AST::Types>;
                if (ast.template is<Node>(source)) {
                    return clone_node<Node>(source);
                }
                return clone_dispatch<Index + 1>(source);
            }
        }

        template <typename Node>
        Expr::ID clone_node(Expr::ID source) {
            Node copy = ast.template get<Node>(source);
            Expr::ID target = ast.template emplace<Node>(copy);
            target.span = source.span;
            cloned.emplace(Key{source.kind.index(), source.index.index()}, target);
            remap_children(copy);
            ast.template get<Node>(target) = std::move(copy);
            return target;
        }

        void remap_id(Expr::ID& expression) { expression = clone(expression); }

        void remap_optional(std::optional<Expr::ID>& expression) {
            if (expression) {
                remap_id(*expression);
            }
        }

        void remap_vector(std::vector<Expr::ID>& expressions) {
            for (Expr::ID& expression : expressions) {
                remap_id(expression);
            }
        }

        bool substitute(TypeSyntax& type) {
            return substitute_type_and_symbols(type, substitution, pack_substitution, symbol_substitution,
                                               preserve_unbound_parameters);
        }

        template <typename Node>
        void remap_children(Node& node) {
            if constexpr (std::is_same_v<Node, InitializerListExpr>) {
                remap_vector(node.elements);
            } else if constexpr (std::is_same_v<Node, NewExpr>) {
                valid_substitution = substitute(node.type) && valid_substitution;
                remap_vector(node.arguments);
                remap_id(node.storage);
            } else if constexpr (std::is_same_v<Node, CallExpr>) {
                remap_vector(node.arguments);
                node.selected_function.reset();
                node.selected_constructor_id.reset();
                node.resolved_return_type.reset();
            } else if constexpr (std::is_same_v<Node, OperatorCallExpr>) {
                remap_optional(node.receiver);
                remap_vector(node.arguments);
                node.selected_function.reset();
            } else if constexpr (std::is_same_v<Node, BinaryExpr>) {
                remap_id(node.left);
                remap_id(node.right);
                node.selected_function.reset();
            } else if constexpr (std::is_same_v<Node, CastExpr>) {
                valid_substitution = substitute(node.target_type) && valid_substitution;
                remap_id(node.operand);
            } else if constexpr (std::is_same_v<Node, UnaryExpr>) {
                remap_id(node.operand);
                node.selected_function.reset();
                node.member_relocation.reset();
            } else if constexpr (std::is_same_v<Node, AssignmentExpr>) {
                remap_id(node.target);
                remap_id(node.value);
                node.selected_function.reset();
            } else if constexpr (std::is_same_v<Node, VariableDecl>) {
                valid_substitution = substitute(node.type) && valid_substitution;
                remap_optional(node.initializer);
                remap_vector(node.direct_arguments);
                node.selected_constructor_id.reset();
                node.selected_array_element_constructor_id.reset();
                node.array_element_initialization_plan.clear();
            } else if constexpr (std::is_same_v<Node, VariableDeclGroup>) {
                remap_vector(node.declarations);
            } else if constexpr (std::is_same_v<Node, ReturnStmt>) {
                remap_optional(node.value);
            } else if constexpr (std::is_same_v<Node, ClassDecl>) {
                for (TemplateParameterDecl& parameter : node.template_parameters) {
                    if (parameter.default_type) {
                        valid_substitution = substitute(*parameter.default_type) && valid_substitution;
                    }
                }
                for (TypeSyntax& argument : node.specialization_arguments) {
                    valid_substitution = substitute(argument) && valid_substitution;
                }
                for (BaseClassDecl& base : node.base_classes) {
                    valid_substitution = substitute(base.type) && valid_substitution;
                }
                for (DataMemberDecl& member : node.data_members) {
                    valid_substitution = substitute(member.type) && valid_substitution;
                    remap_optional(member.initializer);
                }
                for (MemberFunctionDecl& method : node.member_functions) {
                    remap_id(method.function);
                }
            } else if constexpr (std::is_same_v<Node, SubscriptExpr>) {
                remap_id(node.object);
                remap_id(node.index);
            } else if constexpr (std::is_same_v<Node, MemberExpr>) {
                remap_id(node.object);
            } else if constexpr (std::is_same_v<Node, MemberCallExpr>) {
                remap_id(node.object);
                remap_vector(node.arguments);
                node.selected_function.reset();
                node.receiver_base_path.clear();
            } else if constexpr (std::is_same_v<Node, ConditionalExpr>) {
                remap_id(node.condition);
                remap_id(node.when_true);
                remap_id(node.when_false);
            } else if constexpr (std::is_same_v<Node, BlockStmt>) {
                remap_vector(node.statements);
            } else if constexpr (std::is_same_v<Node, IfStmt>) {
                remap_id(node.condition);
                remap_id(node.then_branch);
                remap_optional(node.else_branch);
            } else if constexpr (std::is_same_v<Node, WhileStmt>) {
                remap_id(node.condition);
                remap_id(node.body);
            } else if constexpr (std::is_same_v<Node, DoWhileStmt>) {
                remap_id(node.body);
                remap_id(node.condition);
            } else if constexpr (std::is_same_v<Node, ForStmt>) {
                remap_optional(node.initializer);
                remap_optional(node.condition);
                remap_optional(node.iteration);
                remap_id(node.body);
            } else if constexpr (std::is_same_v<Node, SwitchStmt>) {
                remap_id(node.condition);
                for (SwitchStmt::Clause& clause : node.clauses) {
                    remap_optional(clause.value);
                    remap_vector(clause.statements);
                }
            } else if constexpr (std::is_same_v<Node, DiscardStmt>) {
                remap_id(node.value);
                node.relocated_local.reset();
            } else if constexpr (std::is_same_v<Node, AbandonStmt>) {
                remap_id(node.value);
            } else if constexpr (std::is_same_v<Node, RaiseStmt>) {
                remap_id(node.value);
            } else if constexpr (std::is_same_v<Node, YieldStmt>) {
                remap_optional(node.value);
            } else if constexpr (std::is_same_v<Node, ResultDispatchExpr>) {
                remap_id(node.operand);
                if (node.abbreviated_type) {
                    valid_substitution = substitute(*node.abbreviated_type) && valid_substitution;
                }
                if (node.explicit_result_type) {
                    valid_substitution = substitute(*node.explicit_result_type) && valid_substitution;
                }
                for (ResultDispatchExpr::Branch& branch : node.branches) {
                    if (branch.alternative) {
                        valid_substitution = substitute(*branch.alternative) && valid_substitution;
                    }
                    remap_id(branch.statement);
                }
            } else if constexpr (std::is_same_v<Node, TypeTraitExpr>) {
                valid_substitution = substitute(node.type) && valid_substitution;
            } else if constexpr (std::is_same_v<Node, ConceptDecl>) {
                for (TemplateParameterDecl& parameter : node.template_parameters) {
                    if (parameter.default_type) {
                        valid_substitution = substitute(*parameter.default_type) && valid_substitution;
                    }
                }
                for (OperationRequirement& requirement : node.requirements) {
                    if (requirement.member_owner) {
                        valid_substitution = substitute(*requirement.member_owner) && valid_substitution;
                    }
                    for (TypeSyntax& parameter : requirement.parameter_types) {
                        valid_substitution = substitute(parameter) && valid_substitution;
                    }
                    if (requirement.return_type) {
                        valid_substitution = substitute(*requirement.return_type) && valid_substitution;
                    }
                }
            } else if constexpr (std::is_same_v<Node, TypeAliasDecl>) {
                for (TemplateParameterDecl& parameter : node.template_parameters) {
                    if (parameter.default_type) {
                        valid_substitution = substitute(*parameter.default_type) && valid_substitution;
                    }
                }
                valid_substitution = substitute(node.target) && valid_substitution;
            } else if constexpr (std::is_same_v<Node, ExportDecl>) {
                remap_id(node.declaration);
            } else if constexpr (std::is_same_v<Node, ModuleDecl>) {
                remap_vector(node.directives);
                remap_vector(node.nested_modules);
            } else if constexpr (std::is_same_v<Node, NamespaceDecl>) {
                remap_vector(node.declarations);
            } else if constexpr (std::is_same_v<Node, FunctionDecl>) {
                valid_substitution = substitute(node.return_type) && valid_substitution;
                for (TypeSyntax& alternative : node.return_alternatives) {
                    valid_substitution = substitute(alternative) && valid_substitution;
                }
                for (TypeSyntax& failure : node.constructor_failures) {
                    valid_substitution = substitute(failure) && valid_substitution;
                }
                for (TypeSyntax& argument : node.template_arguments) {
                    valid_substitution = substitute(argument) && valid_substitution;
                }
                for (FunctionParameter& parameter : node.parameters) {
                    valid_substitution = substitute(parameter.type) && valid_substitution;
                    remap_optional(parameter.default_value);
                }
                for (MemberInitializer& initializer : node.member_initializers) {
                    remap_id(initializer.value);
                }
                for (BaseInitializer& initializer : node.base_initializers) {
                    valid_substitution = substitute(initializer.type) && valid_substitution;
                    remap_vector(initializer.arguments);
                }
                if (node.constraint) {
                    auto substitute_constraint = [&](auto&& self, ConstraintExpression& constraint) -> void {
                        for (TypeSyntax& argument : constraint.type_arguments) {
                            valid_substitution = substitute(argument) && valid_substitution;
                        }
                        if (constraint.left) self(self, *constraint.left);
                        if (constraint.right) self(self, *constraint.right);
                    };
                    substitute_constraint(substitute_constraint, *node.constraint);
                }
                for (TemplateParameterDecl& parameter : node.template_parameters) {
                    if (parameter.default_type) {
                        valid_substitution = substitute(*parameter.default_type) && valid_substitution;
                    }
                }
                remap_vector(node.body);
                node.member_initialization_plan.clear();
                node.base_initialization_plan.clear();
            } else if constexpr (std::is_same_v<Node, NullptrExpr> || std::is_same_v<Node, BooleanExpr> ||
                                 std::is_same_v<Node, FalseExpr> || std::is_same_v<Node, IntegerExpr> ||
                                 std::is_same_v<Node, StringExpr> || std::is_same_v<Node, NameExpr> ||
                                 std::is_same_v<Node, JumpStmt> || std::is_same_v<Node, DeferredStatement> ||
                                 std::is_same_v<Node, IntegerMetaValueExpr> || std::is_same_v<Node, SourceDirective> ||
                                 std::is_same_v<Node, OperatorDecl> || std::is_same_v<Node, ExternalFunctionDecl>) {
                // Leaf nodes with no nested expressions or types need no remapping.
            } else {
                static_assert(!std::is_same_v<Node, Node>, "ExpressionCloner is missing an AST node handler");
            }
        }

        AST& ast;
        const TypeSubstitution& substitution;
        TypePackSubstitution pack_substitution;
        bool preserve_unbound_parameters;
        TypeSymbolSubstitution symbol_substitution;
        std::unordered_map<Key, Expr::ID, KeyHash> cloned;
        bool valid_substitution = true;
    };

    struct DeferredClassMethodBody {
        FunctionDeclId source_function;
        TypeSubstitution substitution;
        TypePackSubstitution pack_substitution;
        TypeSymbolSubstitution symbol_substitution;
    };

    using DeferredClassMethodBodies =
        std::unordered_map<FunctionDeclId, DeferredClassMethodBody, FunctionDeclId::Hash>;

    template <typename AST>
    bool materialize_class_method_body(AST& ast, FunctionDeclId specialized_id,
                                       const DeferredClassMethodBody& deferred) {
        const usize specialized_index = specialized_id.index();
        auto& functions = ast.template pool<FunctionDecl>();
        if (specialized_index >= functions.size()) return false;
        if (functions[specialized_index].body_state != FunctionBodyState::deferred) return true;

        const Expr::ID source_id{AST::template kind<FunctionDecl>(),
                                 Expr::Index{static_cast<u32>(deferred.source_function.index() + 1)}};
        const FunctionDecl source = ast.template get<FunctionDecl>(source_id);
        ExpressionCloner<AST> cloner(ast, deferred.substitution, deferred.pack_substitution, true,
                                     deferred.symbol_substitution);
        std::vector<Expr::ID> body;
        body.reserve(source.body.size());
        for (const Expr::ID statement : source.body) {
            body.push_back(cloner.clone(statement));
        }

        std::vector<MemberInitializer> member_initializers = source.member_initializers;
        for (MemberInitializer& initializer : member_initializers) {
            initializer.value = cloner.clone(initializer.value);
        }
        std::vector<BaseInitializer> base_initializers = source.base_initializers;
        for (BaseInitializer& initializer : base_initializers) {
            if (!cloner.substitute_type(initializer.type)) return false;
            for (Expr::ID& argument : initializer.arguments) argument = cloner.clone(argument);
        }
        if (!cloner.valid()) return false;

        FunctionDecl& specialized = functions[specialized_index];
        specialized.body = std::move(body);
        specialized.member_initializers = std::move(member_initializers);
        specialized.base_initializers = std::move(base_initializers);
        specialized.body_state = FunctionBodyState::materialized;
        return true;
    }

    template <typename AST>
    std::optional<Expr::ID> instantiate_function(AST& ast, Expr::ID source_id, FunctionDeclId origin,
                                                 const TypeSubstitution& substitution, std::vector<TypeSyntax> arguments,
                                                 std::string link_name) {
        const FunctionDecl source = ast.template get<FunctionDecl>(source_id);
        FunctionDecl instance = source;
        instance.is_template_instance = true;
        instance.template_origin = origin;
        instance.template_arguments = std::move(arguments);
        instance.template_instance_link_name = std::move(link_name);
        instance.template_parameters.clear();
        instance.constraint.reset();
        instance.member_initialization_plan.clear();
        instance.body.clear();
        if (!substitute_type(instance.return_type, substitution)) {
            return std::nullopt;
        }
        for (FunctionParameter& parameter : instance.parameters) {
            if (!substitute_type(parameter.type, substitution)) {
                return std::nullopt;
            }
        }

        ExpressionCloner<AST> cloner(ast, substitution);
        instance.body.reserve(source.body.size());
        for (const Expr::ID statement : source.body) {
            instance.body.push_back(cloner.clone(statement));
        }
        for (MemberInitializer& initializer : instance.member_initializers) {
            initializer.value = cloner.clone(initializer.value);
        }
        if (!cloner.valid()) {
            return std::nullopt;
        }
        return ast.template emplace<FunctionDecl>(std::move(instance));
    }

} // namespace intermediate::template_detail
