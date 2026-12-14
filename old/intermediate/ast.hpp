#pragma once

#include "core/builtin_type.hpp"
#include "core/diagnostic.hpp"
#include "core/identifier.hpp"
#include "frontend/token.hpp"
#include "intermediate/grammar/grammar.hpp"
#include "intermediate/intrinsic_type.hpp"
#include "intermediate/type_qualifiers.hpp"

#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace intermediate {

    struct FunctionDecl;

    enum class MemberAccess : unsigned char {
        none,
        public_access,
        protected_access,
        private_access,
    };

    enum class ExpressionDiscardability { requires_explicit_discard, may_be_discarded };

    using TemplateParameterId = identifier<struct TemplateParameterIdTag>;
    using TypeAliasDeclId = identifier<struct TypeAliasDeclIdTag>;

    struct Expr {
        using Kind = identifier<struct KindTag>;
        using Index = identifier<struct IndexTag>;

        struct ID {
            Kind kind;
            Index index;
            core::SourceSpan span{};

            explicit operator bool() const noexcept { return static_cast<bool>(kind) && static_cast<bool>(index); }
        };
    };

    struct TypeSyntax {
        enum class BaseKind : unsigned char { unresolved, builtin, named, null_pointer, intrinsic, template_parameter };

        TypeSyntax() = default;
        explicit TypeSyntax(core::BuiltinType type) : base_kind(BaseKind::builtin), name(core::builtin_type_name(type)), builtin(type) {}
        TypeSyntax(std::string_view spelling, frontend::Token::Symbol symbol)
            : base_kind(BaseKind::named), name(spelling), symbol(symbol) {}

        BaseKind base_kind = BaseKind::unresolved;
        std::string name;
        core::BuiltinType builtin = core::BuiltinType::none;
        frontend::Token::Symbol symbol;
        usize pointer_depth = 0;
        ReferenceKind reference_kind = ReferenceKind::none;
        TypeQualifiers qualifiers;
        BindingConstness binding_constness = BindingConstness::mutable_binding;
        std::vector<usize> array_extents;
        bool template_pack_expansion = false;
        std::optional<IntrinsicTypeId> intrinsic_type;
        std::vector<TypeSyntax> type_arguments;
        std::optional<TemplateParameterId> template_parameter;
        std::vector<TypeAliasDeclId> alias_provenance;
        std::string alias_spelling;
        std::vector<TypeSyntax> alias_arguments;
        core::SourceSpan span{};
        core::SourceSpan name_span{};

        void set_null_pointer_base() {
            base_kind = BaseKind::null_pointer;
            builtin = core::BuiltinType::none;
            symbol = {};
            intrinsic_type.reset();
            template_parameter.reset();
            type_arguments.clear();
        }

        void set_template_parameter_base(TemplateParameterId parameter) {
            base_kind = BaseKind::template_parameter;
            builtin = core::BuiltinType::none;
            intrinsic_type.reset();
            template_parameter = parameter;
        }

        void set_intrinsic_base(IntrinsicTypeId intrinsic) {
            base_kind = BaseKind::intrinsic;
            builtin = core::BuiltinType::none;
            template_parameter.reset();
            intrinsic_type = intrinsic;
        }

        bool has_valid_base() const noexcept {
            switch (base_kind) {
                case BaseKind::unresolved:
                    return builtin == core::BuiltinType::none && !symbol && !intrinsic_type && !template_parameter;
                case BaseKind::builtin:
                    return builtin != core::BuiltinType::none && !symbol && !intrinsic_type && !template_parameter;
                case BaseKind::named:
                    return builtin == core::BuiltinType::none && static_cast<bool>(symbol) && !intrinsic_type && !template_parameter;
                case BaseKind::null_pointer:
                    return builtin == core::BuiltinType::none && !symbol && !intrinsic_type && !template_parameter &&
                           pointer_depth == 0 && reference_kind == ReferenceKind::none && qualifiers == TypeQualifiers{} &&
                           array_extents.empty() && type_arguments.empty() ;
                case BaseKind::intrinsic:
                    return builtin == core::BuiltinType::none && intrinsic_type.has_value() && !template_parameter;
                case BaseKind::template_parameter:
                    return builtin == core::BuiltinType::none && template_parameter.has_value() && !intrinsic_type;
            }
            return false;
        }

        bool same_base_type(const TypeSyntax& other) const {
            if (base_kind != other.base_kind) return false;
            switch (base_kind) {
                case BaseKind::unresolved:
                    return symbol == other.symbol;
                case BaseKind::builtin:
                    return builtin == other.builtin;
                case BaseKind::named:
                    return symbol == other.symbol;
                case BaseKind::null_pointer:
                    return true;
                case BaseKind::intrinsic:
                    return intrinsic_type == other.intrinsic_type;
                case BaseKind::template_parameter:
                    return template_parameter == other.template_parameter;
            }
            return false;
        }

        bool is_void() const {
            return builtin == core::BuiltinType::void_type && pointer_depth == 0 && array_extents.empty() && reference_kind == ReferenceKind::none &&
                   !qualifiers.is_slice();
        }
    };

    struct TemplateParameterDecl {
        TemplateParameterId id;
        frontend::Token::Symbol name;
        core::SourceSpan span{};
        std::optional<TypeSyntax> default_type;
        bool is_pack = false;
    };

    struct SyntaxContextSnapshot {
        std::vector<std::pair<frontend::Token::Symbol, TemplateParameterId>> template_parameters;
        std::unordered_set<TemplateParameterId, TemplateParameterId::Hash> template_parameter_packs;
        std::vector<frontend::Token::Symbol> namespace_path;
        std::vector<frontend::Token::Symbol> module_path;
        u32 next_template_parameter_id = 1;
        bool source_directives_allowed = false;
    };

    struct NamedConceptReference {
        std::vector<frontend::Token::Symbol> qualified_name;
        std::vector<TypeSyntax> type_arguments;
    };

    struct InlineConceptReference {
        Expr::ID definition;
        std::vector<TypeSyntax> captured_arguments;
    };

    using ConceptPredicateReference = std::variant<NamedConceptReference, InlineConceptReference>;

    struct ConstraintExpression {
        enum class Kind { predicate, conjunction, disjunction };

        Kind kind = Kind::predicate;
        std::optional<ConceptPredicateReference> predicate;
        std::shared_ptr<ConstraintExpression> left;
        std::shared_ptr<ConstraintExpression> right;
        core::SourceSpan span{};
        SyntaxContextSnapshot definition_context;
    };

    struct OperationRequirement {
        enum class Kind { function, operator_overload };

        Kind kind = Kind::function;
        std::optional<TypeSyntax> member_owner;
        std::optional<frontend::Token::Symbol> namespace_owner;
        frontend::Token::Symbol name{};
        std::optional<frontend::Token::Kind> operator_kind;
        std::vector<TypeSyntax> parameter_types;
        std::optional<TypeSyntax> return_type;
        std::vector<TypeSyntax> return_alternatives;
        core::SourceSpan span{};
    };

    struct ResultDispatchExpr {
        static constexpr bool is_expression_node = true;
        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();

        struct Branch {
            std::optional<TypeSyntax> alternative;
            std::optional<frontend::Token::Symbol> binding;
            Expr::ID statement{};
        };

        Expr::ID operand{};
        std::optional<TypeSyntax> abbreviated_type;
        std::optional<TypeSyntax> explicit_result_type;
        std::vector<Branch> branches;
    };

    struct IntegerMetaValueExpr {
        core::BuiltinType type = core::BuiltinType::none;
        bool is_max = false;
        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

    struct TypeTraitExpr {
        enum class Kind : unsigned char { size, alignment };
        Kind kind = Kind::size;
        TypeSyntax type;
        static constexpr auto grammar = grammar::token<frontend::Token::Kind::none>();
    };

    template <typename... Exprs>
    class AbstractSyntaxTree {
      public:
        using Types = std::tuple<Exprs...>;

        std::vector<Expr::ID> top_level_declarations;

        template <typename T>
        static consteval usize type_index() {
            static_assert((std::is_same_v<T, Exprs> || ...), "Unregistered expression type");

            usize index = 0;

            ((std::is_same_v<T, Exprs> || (++index, false)) || ...);

            return index;
        }

        template <typename T>
        static Expr::Kind kind() {
            return Expr::Kind{static_cast<u32>(type_index<T>() + 1)};
        }

        template <typename T>
        std::vector<T>& pool() {
            return std::get<type_index<T>()>(pools);
        }

        template <typename T>
        const std::vector<T>& pool() const {
            return std::get<type_index<T>()>(pools);
        }

        template <typename T, typename... Args>
        Expr::ID emplace(Args&&... args) {
            auto& storage = pool<T>();

            if (storage.size() >= std::numeric_limits<u32>::max()) {
                throw std::overflow_error("Expression pool exhausted");
            }

            storage.emplace_back(std::forward<Args>(args)...);

            return {kind<T>(), Expr::Index{static_cast<u32>(storage.size())}};
        }

        template <typename T>
        bool is(Expr::ID id) const {
            id = resolved_id(id);
            return id && id.kind.index() == type_index<T>();
        }

        bool is_expression(Expr::ID id) const {
            id = resolved_id(id);
            return ((id && id.kind == kind<Exprs>() && [] {
                        if constexpr (requires { Exprs::is_expression_node; }) {
                            return Exprs::is_expression_node;
                        }
                        return false;
                    }()) || ...);
        }

        // Keep syntax-node IDs stable when a deferred parse is resolved after the
        // source graph has been built. All existing parent links then observe the
        // selected node through the same AST accessors.
        void resolve(Expr::ID source, Expr::ID target) {
            if (!source || !target || (source.kind == target.kind && source.index == target.index)) {
                throw std::invalid_argument("Invalid AST node resolution");
            }
            target = resolved_id(target);
            target.span = source.span;
            resolved_nodes[key(source)] = target;
        }

        template <typename T>
        T& get(Expr::ID id) {
            id = resolved_id(id);
            if (!is<T>(id)) {
                throw std::invalid_argument(std::format("Invalid expression pool: expected {}, got {}", type_index<T>(), id.kind.index()));
            }

            return pool<T>().at(id.index.index());
        }

        template <typename T>
        const T& get(Expr::ID id) const {
            id = resolved_id(id);
            if (!is<T>(id)) {
                throw std::invalid_argument(std::format("Invalid expression pool: expected {}, got {}", type_index<T>(), id.kind.index()));
            }

            return pool<T>().at(id.index.index());
        }

      private:
        static u64 key(Expr::ID id) noexcept { return (static_cast<u64>(id.kind.index()) << 32) | static_cast<u64>(id.index.index()); }

        Expr::ID resolved_id(Expr::ID id) const {
            usize traversed = 0;
            while (id) {
                const auto found = resolved_nodes.find(key(id));
                if (found == resolved_nodes.end()) {
                    return id;
                }
                id = found->second;
                if (++traversed > resolved_nodes.size()) {
                    throw std::logic_error("AST node resolution cycle");
                }
            }
            return id;
        }

        static_assert(sizeof...(Exprs) <= std::numeric_limits<u32>::max(), "Too many expression types");

        std::tuple<std::vector<Exprs>...> pools;
        std::unordered_map<u64, Expr::ID> resolved_nodes;
    };

    template <typename T, typename AST>
    decltype(auto) get(AST& ast, Expr::ID id) {
        return ast.template get<T>(id);
    }

    template <typename T, typename AST>
    decltype(auto) get(const AST& ast, Expr::ID id) {
        return ast.template get<T>(id);
    }

} // namespace intermediate
