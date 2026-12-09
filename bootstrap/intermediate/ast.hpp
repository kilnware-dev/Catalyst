#pragma once

#include "core/identifier.hpp"
#include "expr/new.hpp"
#include "frontend/token.hpp"
#include "intermediate/intrinsic_type.hpp"

#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace intermediate {

    struct TypeSyntax {
        std::string name;
        usize pointer_depth = 0;
        bool is_const = false;
        bool is_mutable_qualified = false;
        std::vector<usize> array_extents;
        bool is_slice = false;
        bool is_binding_const = false;
        std::optional<IntrinsicTypeId> intrinsic_type;
        std::vector<TypeSyntax> type_arguments;
    };

    struct Expr {
        using Kind = identifier<struct KindTag>;
        using Index = identifier<struct IndexTag>;

        struct ID {
            Kind kind;
            Index index;

            explicit operator bool() const noexcept { return static_cast<bool>(kind) && static_cast<bool>(index); }
        };
    };

    template <typename... Exprs> 
    class AbstractSyntaxTree {
      public:
        using Types = std::tuple<Exprs...>;

        template <typename T> static consteval usize type_index() {
            static_assert((std::is_same_v<T, Exprs> || ...), "Unregistered expression type");

            usize index = 0;

            ((std::is_same_v<T, Exprs> || (++index, false)) || ...);

            return index;
        }

        template <typename T> static Expr::Kind kind() { return Expr::Kind{static_cast<u32>(type_index<T>() + 1)}; }

        template <typename T> std::vector<T>& pool() { return std::get<type_index<T>()>(pools); }

        template <typename T> const std::vector<T>& pool() const { return std::get<type_index<T>()>(pools); }

        template <typename T, typename... Args> Expr::ID emplace(Args&&... args) {
            auto& storage = pool<T>();

            if (storage.size() >= std::numeric_limits<u32>::max()) {
                throw std::overflow_error("Expression pool exhausted");
            }

            storage.emplace_back(std::forward<Args>(args)...);

            return {kind<T>(), Expr::Index{static_cast<u32>(storage.size())}};
        }

        template <typename T> bool is(Expr::ID id) const { return id && id.kind.index() == type_index<T>(); }

        template <typename T> T& get(Expr::ID id) {
            if (!is<T>(id)) {
                throw std::invalid_argument("Invalid expression kind: expected pool " +
                    std::to_string(type_index<T>()) + ", got pool " +
                    std::to_string(id.kind.index()));
            }

            return pool<T>().at(id.index.index());
        }

        template <typename T> const T& get(Expr::ID id) const {
            if (!is<T>(id)) {
                throw std::invalid_argument("Invalid expression kind: expected pool " +
                    std::to_string(type_index<T>()) + ", got pool " +
                    std::to_string(id.kind.index()));
            }

            return pool<T>().at(id.index.index());
        }

      private:
        static_assert(sizeof...(Exprs) <= std::numeric_limits<u32>::max(), "Too many expression types");

        std::tuple<std::vector<Exprs>...> pools;
    };

} // namespace intermediate
