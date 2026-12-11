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
#include <utility>
#include <vector>

namespace intermediate {

    enum class MemberAccess : unsigned char {
        none,
        public_access,
        protected_access,
        private_access,
    };

    enum class ExpressionDiscardability { requires_explicit_discard, may_be_discarded };

    using FunctionDeclId = identifier<struct FunctionDeclIdTag>;
    using TemplateParameterId = identifier<struct TemplateParameterIdTag>;
    using TypeAliasDeclId = identifier<struct TypeAliasDeclIdTag>;

    struct TypeSyntax {
        TypeSyntax() = default;
        explicit TypeSyntax(core::BuiltinType type) : name(core::builtin_type_name(type)), builtin(type) {}
        TypeSyntax(std::string_view spelling, frontend::Token::Symbol symbol) : name(spelling), symbol(symbol) {}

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
        bool has_template_argument_list = false;
        std::optional<TemplateParameterId> template_parameter;
        std::vector<TypeAliasDeclId> alias_provenance;
        std::string alias_spelling;
        std::vector<TypeSyntax> alias_arguments;

        bool same_base_type(const TypeSyntax& other) const {
            return builtin == other.builtin && symbol == other.symbol && intrinsic_type == other.intrinsic_type &&
                   template_parameter == other.template_parameter;
        }

        bool is_void() const {
            return builtin == core::BuiltinType::void_type && pointer_depth == 0 && array_extents.empty() &&
                   reference_kind == ReferenceKind::none && !qualifiers.is_slice();
        }
    };

    struct TemplateParameterDecl {
        TemplateParameterId id;
        frontend::Token::Symbol name;
        core::SourceSpan span{};
        std::optional<TypeSyntax> default_type;
        bool is_pack = false;
    };

    struct ConstraintExpression {
        enum class Kind { predicate, conjunction, disjunction };

        Kind kind = Kind::predicate;
        std::vector<frontend::Token::Symbol> concept_name;
        std::vector<TypeSyntax> type_arguments;
        std::shared_ptr<ConstraintExpression> left;
        std::shared_ptr<ConstraintExpression> right;
        core::SourceSpan span{};
    };

    struct OperationRequirement {
        enum class Kind { function, operator_overload };

        Kind kind = Kind::function;
        std::optional<TypeSyntax> member_owner;
        frontend::Token::Symbol name{};
        std::optional<frontend::Token::Kind> operator_kind;
        std::vector<TypeSyntax> parameter_types;
        std::optional<TypeSyntax> return_type;
        core::SourceSpan span{};
    };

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

    struct ResultDispatchExpr {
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
            return id && id.kind.index() == type_index<T>();
        }

        template <typename T>
        T& get(Expr::ID id) {
            if (!is<T>(id)) {
                throw std::invalid_argument(
                    std::format("Invalid expression pool: expected {}, got {}", type_index<T>(), id.kind.index()));
            }

            return pool<T>().at(id.index.index());
        }

        template <typename T>
        const T& get(Expr::ID id) const {
            if (!is<T>(id)) {
                throw std::invalid_argument(
                    std::format("Invalid expression pool: expected {}, got {}", type_index<T>(), id.kind.index()));
            }

            return pool<T>().at(id.index.index());
        }

      private:
        static_assert(sizeof...(Exprs) <= std::numeric_limits<u32>::max(), "Too many expression types");

        std::tuple<std::vector<Exprs>...> pools;
    };

} // namespace intermediate
