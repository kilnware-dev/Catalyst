#include "intermediate/template_instantiation.hpp"

#include <concepts>
#include <limits>

namespace intermediate::template_detail {

    namespace {

        ConstraintExpression clone_constraint_tree(const ConstraintExpression& source) {
            ConstraintExpression clone = source;
            if (source.left) {
                clone.left = std::make_shared<ConstraintExpression>(clone_constraint_tree(*source.left));
            }
            if (source.right) {
                clone.right = std::make_shared<ConstraintExpression>(clone_constraint_tree(*source.right));
            }
            return clone;
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, InitializerListExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.elements);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, NewExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.type(node.type);
            visitor.owned(node.arguments);
            visitor.owned(node.storage);
            visitor.syntax(node.span);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, CallExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.syntax(node.callee);
            visitor.syntax(node.callee_span);
            visitor.syntax(node.explicitly_qualified);
            visitor.owned(node.arguments);
            visitor.derived(node.selected_function);
            visitor.derived(node.selected_constructor_id);
            visitor.derived(node.resolved_return_type);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, OperatorCallExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.syntax(node.operation);
            visitor.owned(node.receiver);
            visitor.syntax(node.receiver_through_pointer);
            visitor.syntax(node.receiver_access);
            visitor.syntax(node.receiver_access_marker);
            visitor.owned(node.arguments);
            visitor.derived(node.selected_function);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, BinaryExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            syntax_schema::visit_binary_expr(node, visitor);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, CastExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.type(node.target_type);
            visitor.owned(node.operand);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, UnaryExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.syntax(node.operation);
            visitor.owned(node.operand);
            visitor.syntax(node.is_postfix);
            visitor.derived(node.selected_function);
            visitor.derived(node.member_relocation);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, AssignmentExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.target);
            visitor.syntax(node.operation);
            visitor.owned(node.value);
            visitor.derived(node.selected_function);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, DirectInitExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.arguments);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, VariableDecl>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.type(node.type);
            visitor.syntax(node.name);
            visitor.syntax(node.name_span);
            visitor.owned(node.initializer);
            visitor.syntax(node.is_inferred);
            visitor.derived(node.selected_constructor_id);
            visitor.derived(node.selected_array_element_constructor_id);
            visitor.derived(node.array_element_initialization_plan);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, VariableDeclGroup>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.declarations);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, ReturnStmt>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.value);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, DataMemberDecl>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.type(node.type);
            visitor.syntax(node.name);
            visitor.syntax(node.span);
            visitor.syntax(node.access);
            visitor.syntax(node.is_static);
            visitor.owned(node.initializer);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, MemberFunctionDecl>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.function);
            visitor.syntax(node.access);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, BaseClassDecl>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.type(node.type);
            visitor.syntax(node.access);
            visitor.syntax(node.span);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, BaseUsingDecl>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.reference(node.base);
            visitor.reference(node.member);
            visitor.syntax(node.access);
            visitor.syntax(node.span);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, ClassDecl>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.syntax(node.name);
            visitor.reference(node.symbol);
            visitor.syntax(node.name_span);
            visitor.binders(node.template_parameters);
            visitor.reference(node.specialization_origin);
            visitor.types(node.specialization_arguments);
            visitor.fields(node.base_classes);
            visitor.fields(node.base_usings);
            visitor.fields(node.data_members);
            visitor.fields(node.member_functions);
            visitor.syntax(node.is_definition);
            visitor.syntax(node.is_exported);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, SubscriptExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.object);
            visitor.owned(node.index);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, MemberExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.object);
            visitor.syntax(node.member);
            visitor.syntax(node.through_pointer);
            visitor.syntax(node.span);
            visitor.derived(node.access);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, MemberCallExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.object);
            visitor.syntax(node.member);
            visitor.syntax(node.through_pointer);
            visitor.syntax(node.receiver_access);
            visitor.syntax(node.receiver_access_marker);
            visitor.syntax(node.span);
            visitor.owned(node.arguments);
            visitor.derived(node.selected_function);
            visitor.derived(node.receiver_base_path);
            visitor.derived(node.access);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, ConditionalExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.condition);
            visitor.owned(node.when_true);
            visitor.owned(node.when_false);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, BlockStmt>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.statements);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, IfStmt>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.condition);
            visitor.owned(node.then_branch);
            visitor.owned(node.else_branch);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, WhileStmt>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.condition);
            visitor.owned(node.body);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, DoWhileStmt>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.body);
            visitor.owned(node.condition);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, ForStmt>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.initializer);
            visitor.owned(node.condition);
            visitor.owned(node.iteration);
            visitor.owned(node.body);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, JumpStmt>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.syntax(node.is_continue);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, SwitchStmt::Clause>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.value);
            visitor.owned(node.statements);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, SwitchStmt>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.condition);
            visitor.fields(node.clauses);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, DiscardStmt>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.value);
            visitor.derived(node.relocated_local);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, AbandonStmt>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.value);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, RaiseStmt>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.value);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, YieldStmt>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.value);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, DeferredStatement>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.syntax(node.span);
            visitor.syntax(node.first_token);
            visitor.syntax(node.end_token);
            visitor.syntax(node.candidate_type_name);
            visitor.syntax(node.explicitly_qualified_type);
            visitor.syntax(node.terminator);
            visitor.syntax(node.context);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, ResultDispatchExpr::Branch>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.type(node.alternative);
            visitor.syntax(node.binding);
            visitor.owned(node.statement);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, ResultDispatchExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.operand);
            visitor.type(node.abbreviated_type);
            visitor.type(node.explicit_result_type);
            visitor.fields(node.branches);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, IntegerMetaValueExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.syntax(node.type);
            visitor.syntax(node.is_max);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, TypeTraitExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.type(node.type);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, OperationRequirement>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.syntax(node.kind);
            visitor.type(node.member_owner);
            visitor.syntax(node.name);
            visitor.syntax(node.operator_kind);
            visitor.types(node.parameter_types);
            visitor.type(node.return_type);
            visitor.syntax(node.span);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, ConceptDecl>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.syntax(node.name);
            visitor.syntax(node.name_span);
            visitor.binders(node.template_parameters);
            visitor.fields(node.requirements);
            visitor.syntax(node.is_inline);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, TypeAliasDecl>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.syntax(node.name);
            visitor.reference(node.symbol);
            visitor.syntax(node.name_span);
            visitor.binders(node.template_parameters);
            visitor.type(node.target);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, ExportDecl>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.owned(node.declaration);
            visitor.syntax(node.span);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, ModuleDecl>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.syntax(node.name);
            visitor.syntax(node.span);
            visitor.owned(node.directives);
            visitor.owned(node.nested_modules);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, NamespaceDecl>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.syntax(node.name);
            visitor.syntax(node.span);
            visitor.syntax(node.name_span);
            visitor.syntax(node.qualified_path);
            visitor.owned(node.declarations);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, FunctionParameter>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.type(node.type);
            visitor.syntax(node.name);
            visitor.syntax(node.span);
            visitor.owned(node.default_value);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, MemberInitializer>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.syntax(node.member);
            visitor.owned(node.value);
            visitor.syntax(node.span);
            visitor.syntax(node.access);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, BaseInitializer>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.type(node.type);
            visitor.owned(node.arguments);
            visitor.syntax(node.span);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, FunctionDecl>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.syntax(node.name);
            visitor.syntax(node.c_linkage_name);
            visitor.reference(node.owner_class);
            visitor.syntax(node.name_span);
            visitor.derived(node.is_template_instance);
            visitor.syntax(node.is_exported);
            visitor.reference(node.template_origin);
            visitor.reference(node.class_method_origin);
            visitor.reference(node.declaration_entity);
            visitor.derived(node.body_validation);
            visitor.types(node.template_arguments);
            visitor.derived(node.template_instance_link_name);
            visitor.binders(node.template_parameters);
            visitor.constraint(node.constraint);
            visitor.type(node.return_type);
            visitor.types(node.return_alternatives);
            visitor.types(node.constructor_failures);
            visitor.syntax(node.return_discardability);
            visitor.fields(node.parameters);
            visitor.fields(node.member_initializers);
            visitor.derived(node.member_initialization_plan);
            visitor.fields(node.base_initializers);
            visitor.derived(node.base_initialization_plan);
            visitor.owned(node.body);
            visitor.syntax(node.declaration_state);
            visitor.syntax(node.c_linkage);
            visitor.syntax(node.is_variadic);
            visitor.syntax(node.has_object_parameter);
            visitor.syntax(node.object_is_mutable);
            visitor.syntax(node.form);
            visitor.syntax(node.is_implicit);
            visitor.syntax(node.operator_link_name);
            visitor.syntax(node.constraint_link_suffix);
        }

        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, NullptrExpr>
        void visit_instantiation_fields(Node&, Visitor&) {}
        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, BooleanExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.syntax(node.value);
        }
        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, FalseExpr>
        void visit_instantiation_fields(Node&, Visitor&) {}
        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, IntegerExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.syntax(node.value);
        }
        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, StringExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.syntax(node.value);
        }
        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, NameExpr>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.syntax(node.name);
            visitor.syntax(node.span);
        }
        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, SourceDirective>
        void visit_instantiation_fields(Node& node, Visitor& visitor) {
            visitor.syntax(node.kind);
            visitor.syntax(node.operand);
            visitor.syntax(node.span);
        }
        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, OperatorDecl>
        void visit_instantiation_fields(Node&, Visitor&) {}
        template <typename Node, typename Visitor>
            requires std::same_as<std::remove_cvref_t<Node>, ExternalFunctionDecl>
        void visit_instantiation_fields(Node&, Visitor&) {}

        struct SchemaProbe {
            template <typename T>
            void syntax(T&) {}
            template <typename T>
            void reference(T&) {}
            template <typename T>
            void derived(T&) {}
            template <typename T>
            void owned(T&) {}
            template <typename T>
            void type(T&) {}
            template <typename T>
            void types(T&) {}
            template <typename T>
            void binders(T&) {}
            template <typename T>
            void constraint(T&) {}
            template <typename T>
            void fields(T&) {}
        };

        template <typename Node>
        concept HasInstantiationSchema = requires(Node& node, SchemaProbe& probe) { visit_instantiation_fields(node, probe); };

        template <typename... Nodes>
        consteval bool has_instantiation_schema(std::tuple<Nodes...>*) {
            return (HasInstantiationSchema<Nodes> && ...);
        }

        class SyntaxGraphWalker {
          public:
            SyntaxGraphWalker(const CinnabarAST& ast, Expr::ID root) : _ast(ast) { _snapshot.root = root; }

            std::optional<SyntaxGraphSnapshot> run() {
                static_assert(has_instantiation_schema(static_cast<CinnabarAST::Types*>(nullptr)),
                              "Every AST node must describe its owned, reference, syntax, and derived fields for instantiation");
                if (!visit(_snapshot.root) || _invalid) {
                    return std::nullopt;
                }
                return std::move(_snapshot);
            }

          private:
            struct IdKey {
                usize kind;
                usize index;
                bool operator==(const IdKey&) const = default;
            };

            struct IdHash {
                usize operator()(const IdKey& value) const noexcept { return (value.kind << 1) ^ value.index; }
            };

            static IdKey key(Expr::ID id) { return {id.kind.index(), id.index.index()}; }

            struct Fields {
                SyntaxGraphWalker& _walker;

                template <typename T>
                void syntax(const T& value) {
                    if constexpr (std::same_as<std::remove_cvref_t<T>, core::SourceSpan>) {
                        const usize order = _walker._snapshot.provenance.size();
                        _walker._snapshot.provenance.push_back(SyntaxGraphProvenance{_walker._current, value, order});
                    }
                }

                template <typename T>
                void reference(const T& value) {
                    using Value = std::remove_cvref_t<T>;
                    if constexpr (std::same_as<Value, Expr::ID>) {
                        _walker.add_edge(value, SyntaxGraphEdgeKind::referenced);
                    } else if constexpr (std::same_as<Value, frontend::Token::Symbol>) {
                        _walker.add_reference(SyntaxGraphReferenceKind::symbol);
                    } else if constexpr (std::same_as<Value, FunctionDecl::ID>) {
                        _walker.add_reference(SyntaxGraphReferenceKind::source_declaration);
                    } else if constexpr (std::same_as<Value, ClassMethodSpecializationOrigin>) {
                        _walker.add_reference(SyntaxGraphReferenceKind::specialization_origin);
                    } else if constexpr (std::same_as<Value, FunctionEntity::ID>) {
                        _walker.add_reference(SyntaxGraphReferenceKind::semantic_entity);
                    } else {
                        _walker.add_reference(SyntaxGraphReferenceKind::other);
                    }
                }

                template <typename T>
                void reference(const std::optional<T>& value) {
                    if (value) {
                        reference(*value);
                    }
                }

                template <typename T>
                void derived(const T&) {}

                void owned(const Expr::ID& value) { _walker.add_edge(value, SyntaxGraphEdgeKind::owned); }
                void owned(const std::optional<Expr::ID>& value) {
                    if (value) {
                        owned(*value);
                    }
                }
                void owned(const std::vector<Expr::ID>& values) {
                    for (const Expr::ID value : values) {
                        owned(value);
                    }
                }
                void owned(const ArgumentList& values) {
                    for (const Argument& value : values) {
                        owned(value.expression);
                    }
                }

                void type(const TypeSyntax& value) { _walker.visit_type(value); }
                void type(const std::optional<TypeSyntax>& value) {
                    if (value) {
                        type(*value);
                    }
                }
                void types(const std::vector<TypeSyntax>& values) {
                    for (const TypeSyntax& value : values) {
                        type(value);
                    }
                }
                void binders(const std::vector<TemplateParameterDecl>& values) {
                    for (const TemplateParameterDecl& value : values) {
                        _walker._snapshot.binders.push_back(SyntaxGraphBinder{_walker._current, value.id, value.name, value.span, value.is_pack});
                        if (value.default_type) {
                            type(*value.default_type);
                        }
                    }
                }
                void constraint(const std::optional<ConstraintExpression>& value) {
                    if (value) {
                        _walker.visit_constraint(*value);
                    }
                }
                template <typename T>
                void fields(const std::vector<T>& values) {
                    for (const T& value : values) {
                        visit_instantiation_fields(value, *this);
                    }
                }
            };

            bool visit(Expr::ID id) {
                if (!id) {
                    return true;
                }
                const IdKey node_key = key(id);
                if (!_visited.insert(node_key).second) {
                    return true;
                }
                return visit_dispatch<0>(id);
            }

            template <usize Index>
            bool visit_dispatch(Expr::ID id) {
                if constexpr (Index == std::tuple_size_v<CinnabarAST::Types>) {
                    _invalid = true;
                    return false;
                } else {
                    using Node = std::tuple_element_t<Index, CinnabarAST::Types>;
                    if (!_ast.is<Node>(id)) {
                        return visit_dispatch<Index + 1>(id);
                    }
                    const Expr::ID previous = _current;
                    _current = id;
                    _snapshot.nodes.push_back(SyntaxGraphNode{id, id.span});
                    const Node& node = _ast.get<Node>(id);
                    Fields fields{*this};
                    visit_instantiation_fields(node, fields);
                    _current = previous;
                    return !_invalid;
                }
            }

            void add_edge(Expr::ID target, SyntaxGraphEdgeKind kind) {
                if (!target) {
                    return;
                }
                const usize order = _snapshot.edges.size();
                _snapshot.edges.push_back(SyntaxGraphEdge{_current, target, kind, order});
                if (kind == SyntaxGraphEdgeKind::owned && !visit(target)) {
                    _invalid = true;
                }
            }

            void add_reference(SyntaxGraphReferenceKind kind) {
                const usize order = _snapshot.references.size();
                _snapshot.references.push_back(SyntaxGraphReference{_current, kind, order});
            }

            void visit_type(const TypeSyntax& type) {
                if (type.template_parameter) {
                    if (_snapshot.type_uses.size() >= std::numeric_limits<u32>::max()) {
                        _invalid = true;
                        return;
                    }
                    const SyntaxGraphTypeUse::ID id{static_cast<u32>(_snapshot.type_uses.size() + 1)};
                    _snapshot.type_uses.push_back(
                        SyntaxGraphTypeUse{id, _current, *type.template_parameter, _current.span, type.template_pack_expansion});
                }
                for (const TypeSyntax& argument : type.type_arguments) {
                    visit_type(argument);
                }
                for (const TypeSyntax& argument : type.alias_arguments) {
                    visit_type(argument);
                }
            }

            void visit_constraint(const ConstraintExpression& constraint) {
                if (!_visited_constraints.insert(&constraint).second) {
                    return;
                }
                SyntaxGraphConstraint captured;
                captured.owner = _current;
                captured.span = constraint.span;
                for (const auto& [name, binder] : constraint.definition_context.template_parameters) {
                    (void)name;
                    captured.definition_binders.push_back(binder);
                }
                _snapshot.constraints.push_back(std::move(captured));
                if (constraint.predicate) {
                    std::visit(
                        [&](const auto& predicate) {
                            using Predicate = std::remove_cvref_t<decltype(predicate)>;
                            if constexpr (std::same_as<Predicate, NamedConceptReference>) {
                                for (const TypeSyntax& argument : predicate.type_arguments) {
                                    visit_type(argument);
                                }
                            } else {
                                add_edge(predicate.definition, SyntaxGraphEdgeKind::referenced);
                                for (const TypeSyntax& argument : predicate.captured_arguments) {
                                    visit_type(argument);
                                }
                            }
                        },
                        *constraint.predicate);
                }
                if (constraint.left) {
                    visit_constraint(*constraint.left);
                }
                if (constraint.right) {
                    visit_constraint(*constraint.right);
                }
            }

            const CinnabarAST& _ast;
            SyntaxGraphSnapshot _snapshot;
            Expr::ID _current;
            std::unordered_set<IdKey, IdHash> _visited;
            std::unordered_set<const ConstraintExpression*> _visited_constraints;
            bool _invalid = false;
        };

        template <typename AST>
        class InstantiationGraph {
          public:
            InstantiationGraph(AST& ast, const InstantiationEnvironment& environment, const InstantiationUnit& unit)
                : _ast(ast), _environment(environment), _unit(unit) {}

            std::optional<InstantiationResult> run() {
                static_assert(has_instantiation_schema(static_cast<typename AST::Types*>(nullptr)),
                              "Every AST node must describe its owned, reference, syntax, and derived fields for instantiation");
                allocate(_unit.root);
                for (const Expr::ID root : _unit.associated_roots) {
                    allocate(root);
                }
                if (!_valid) {
                    return std::nullopt;
                }
                for (usize index = 0; index < _nodes.size(); ++index) {
                    transform_node(_nodes[index]);
                    if (!_valid) {
                        return std::nullopt;
                    }
                }
                InstantiationResult result;
                result.root = _mapped.at(key(_unit.root));
                result.nodes.reserve(_nodes.size());
                for (const NodePair& node : _nodes) {
                    result.nodes.push_back(InstantiatedNode{node.source, node.target});
                }
                return result;
            }

          private:
            struct Key {
                usize kind;
                usize index;
                bool operator==(const Key&) const = default;
            };

            struct KeyHash {
                usize operator()(const Key& value) const noexcept { return (value.kind << 1) ^ value.index; }
            };

            struct NodePair {
                Expr::ID source;
                Expr::ID target;
            };

            struct AllocateFields {
                InstantiationGraph& _graph;

                template <typename T>
                void syntax(T&) {}
                template <typename T>
                void reference(T&) {}
                template <typename T>
                void derived(T&) {}
                void owned(Expr::ID& value) { _graph.allocate(value); }
                void owned(std::optional<Expr::ID>& value) {
                    if (value) {
                        _graph.allocate(*value);
                    }
                }
                void owned(std::vector<Expr::ID>& values) {
                    for (Expr::ID& value : values) {
                        _graph.allocate(value);
                    }
                }
                void owned(ArgumentList& values) {
                    for (Argument& value : values) {
                        _graph.allocate(value.expression);
                    }
                }
                template <typename T>
                void type(T&) {}
                template <typename T>
                void types(T&) {}
                template <typename T>
                void binders(T&) {}
                template <typename T>
                void constraint(T&) {}
                template <typename T>
                void fields(std::vector<T>& values) {
                    for (T& value : values) {
                        visit_instantiation_fields(value, *this);
                    }
                }
            };

            struct TransformFields {
                InstantiationGraph& _graph;
                bool _is_root;

                template <typename T>
                void syntax(T&) {}
                template <typename T>
                void reference(T&) {}
                template <typename T>
                void derived(T& value) {
                    value = {};
                }

                void owned(Expr::ID& value) { _graph.remap(value); }
                void owned(std::optional<Expr::ID>& value) {
                    if (value) {
                        _graph.remap(*value);
                    }
                }
                void owned(std::vector<Expr::ID>& values) {
                    for (Expr::ID& value : values) {
                        _graph.remap(value);
                    }
                }
                void owned(ArgumentList& values) {
                    for (Argument& value : values) {
                        _graph.remap(value.expression);
                    }
                }

                void type(TypeSyntax& value) { _graph.substitute(value); }
                void type(std::optional<TypeSyntax>& value) {
                    if (value) {
                        _graph.substitute(*value);
                    }
                }
                void types(std::vector<TypeSyntax>& values) {
                    for (TypeSyntax& value : values) {
                        _graph.substitute(value);
                    }
                }
                void binders(std::vector<TemplateParameterDecl>& values) {
                    for (TemplateParameterDecl& value : values) {
                        if (value.default_type) {
                            _graph.substitute(*value.default_type);
                        }
                    }
                    if (!_is_root) {
                        return;
                    }
                    for (const TemplateParameterDecl& value : values) {
                        if (!_graph._environment.types.contains(value.id) && !_graph._environment.type_packs.contains(value.id)) {
                            _graph._valid = false;
                        }
                    }
                    std::erase_if(values, [&](const TemplateParameterDecl& value) {
                        return _graph._environment.types.contains(value.id) || _graph._environment.type_packs.contains(value.id);
                    });
                }
                void constraint(std::optional<ConstraintExpression>& value) {
                    if (!value) {
                        return;
                    }
                    value = clone_constraint_tree(*value);
                    _graph.substitute_constraint(*value);
                }
                template <typename T>
                void fields(std::vector<T>& values) {
                    for (T& value : values) {
                        visit_instantiation_fields(value, *this);
                    }
                }
            };

            static Key key(Expr::ID value) { return Key{value.kind.index(), value.index.index()}; }

            void allocate(Expr::ID source) {
                if (!source || _mapped.contains(key(source))) {
                    return;
                }
                allocate_dispatch<0>(source);
            }

            template <usize Index>
            void allocate_dispatch(Expr::ID source) {
                if constexpr (Index == std::tuple_size_v<typename AST::Types>) {
                    _valid = false;
                } else {
                    using Node = std::tuple_element_t<Index, typename AST::Types>;
                    if (_ast.template is<Node>(source)) {
                        Node copy = _ast.template get<Node>(source);
                        Expr::ID target = _ast.template emplace<Node>(std::move(copy));
                        target.span = source.span;
                        _mapped.emplace(key(source), target);
                        _nodes.push_back(NodePair{source, target});
                        Node graph_node = _ast.template get<Node>(target);
                        AllocateFields fields{*this};
                        visit_instantiation_fields(graph_node, fields);
                    } else {
                        allocate_dispatch<Index + 1>(source);
                    }
                }
            }

            void transform_node(const NodePair& node) { transform_dispatch<0>(node); }

            template <usize Index>
            void transform_dispatch(const NodePair& pair) {
                if constexpr (Index == std::tuple_size_v<typename AST::Types>) {
                    _valid = false;
                } else {
                    using Node = std::tuple_element_t<Index, typename AST::Types>;
                    if (_ast.template is<Node>(pair.source)) {
                        Node& target = _ast.template get<Node>(pair.target);
                        TransformFields fields{*this, key(pair.source) == key(_unit.root)};
                        visit_instantiation_fields(target, fields);
                    } else {
                        transform_dispatch<Index + 1>(pair);
                    }
                }
            }

            void remap(Expr::ID& value) {
                if (!value) {
                    return;
                }
                const auto found = _mapped.find(key(value));
                if (found == _mapped.end()) {
                    _valid = false;
                    return;
                }
                value = found->second;
            }

            void substitute(TypeSyntax& value) {
                if (!substitute_type_and_symbols(value, _environment.types, _environment.type_packs, _environment.symbols, true)) {
                    _valid = false;
                }
            }

            void substitute_constraint(ConstraintExpression& value) {
                if (value.kind == ConstraintExpression::Kind::predicate && value.predicate) {
                    std::visit(
                        [&](auto& predicate) {
                            using Predicate = std::decay_t<decltype(predicate)>;
                            auto& arguments = [&]() -> std::vector<TypeSyntax>& {
                                if constexpr (std::is_same_v<Predicate, NamedConceptReference>) {
                                    return predicate.type_arguments;
                                } else {
                                    return predicate.captured_arguments;
                                }
                            }();
                            for (TypeSyntax& argument : arguments) {
                                substitute(argument);
                            }
                        },
                        *value.predicate);
                }
                if (value.left) {
                    substitute_constraint(*value.left);
                }
                if (value.right) {
                    substitute_constraint(*value.right);
                }
            }

            AST& _ast;
            const InstantiationEnvironment& _environment;
            InstantiationUnit _unit;
            std::vector<NodePair> _nodes;
            std::unordered_map<Key, Expr::ID, KeyHash> _mapped;
            bool _valid = true;
        };

    } // namespace

    template <typename AST>
    std::optional<InstantiationResult> instantiate(AST& ast, const InstantiationUnit& unit, const InstantiationEnvironment& environment) {
        return InstantiationGraph<AST>{ast, environment, unit}.run();
    }

    std::optional<SyntaxGraphSnapshot> inspect_syntax_graph(const CinnabarAST& ast, Expr::ID root) { return SyntaxGraphWalker(ast, root).run(); }

    template std::optional<InstantiationResult> instantiate<CinnabarAST>(CinnabarAST& ast, const InstantiationUnit& unit,
                                                                         const InstantiationEnvironment& environment);

} // namespace intermediate::template_detail
