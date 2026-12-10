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

    inline bool substitute_type(TypeSyntax& type, const TypeSubstitution& substitution,
                                const TypePackSubstitution& pack_substitution = {}) {
        if (type.template_parameter) {
            if (pack_substitution.contains(*type.template_parameter)) {
                return false;
            }
            const auto binding = substitution.find(*type.template_parameter);
            if (binding == substitution.end()) {
                return false;
            }
            TypeSyntax resolved = binding->second;
            resolved.pointer_depth += type.pointer_depth;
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
                if (!substitute_type(argument, substitution, pack_substitution)) {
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
                        return false;
                    }
                    for (TypeSyntax value : pack->second) {
                        if (!substitute_type(value, substitution, pack_substitution)) {
                            return false;
                        }
                        expanded.push_back(std::move(value));
                    }
                } else {
                    if (!substitute_type(argument, substitution, pack_substitution)) {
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
            return false;
        }
        for (TypeSyntax& argument : type.type_arguments) {
            if (argument.template_pack_expansion) {
                return false;
            }
        }
        return true;
    }

    template <typename AST>
    class ExpressionCloner {
      public:
        ExpressionCloner(AST& ast, const TypeSubstitution& substitution) : ast(ast), substitution(substitution) {}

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

        template <typename Node>
        void remap_children(Node& node) {
            if constexpr (std::is_same_v<Node, InitializerListExpr>) {
                remap_vector(node.elements);
            } else if constexpr (std::is_same_v<Node, CallExpr>) {
                remap_vector(node.arguments);
                node.selected_function.reset();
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
                valid_substitution = substitute_type(node.target_type, substitution) && valid_substitution;
                remap_id(node.operand);
            } else if constexpr (std::is_same_v<Node, UnaryExpr>) {
                remap_id(node.operand);
                node.selected_function.reset();
                node.member_relocation.reset();
            } else if constexpr (std::is_same_v<Node, AssignmentExpr>) {
                remap_id(node.target);
                remap_id(node.value);
            } else if constexpr (std::is_same_v<Node, VariableDecl>) {
                valid_substitution = substitute_type(node.type, substitution) && valid_substitution;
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
                for (DataMemberDecl& member : node.data_members) {
                    valid_substitution = substitute_type(member.type, substitution) && valid_substitution;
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
            } else if constexpr (std::is_same_v<Node, FunctionDecl>) {
                valid_substitution = substitute_type(node.return_type, substitution) && valid_substitution;
                for (FunctionParameter& parameter : node.parameters) {
                    valid_substitution = substitute_type(parameter.type, substitution) && valid_substitution;
                }
                for (MemberInitializer& initializer : node.member_initializers) {
                    remap_id(initializer.value);
                }
                remap_vector(node.body);
                node.member_initialization_plan.clear();
            }
        }

        AST& ast;
        const TypeSubstitution& substitution;
        std::unordered_map<Key, Expr::ID, KeyHash> cloned;
        bool valid_substitution = true;
    };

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
