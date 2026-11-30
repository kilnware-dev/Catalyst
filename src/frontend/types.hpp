#pragma once

#include "frontend/identifier.hpp"
#include "core/types.hpp"

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace frontend {
	struct Type {
		using ID = identifier<Type, usize>;

		std::string name;
	};

	struct Types {
		Types();

		Type::ID declare(std::string_view name);
		std::optional<Type::ID> find(std::string_view name) const;
		const Type& get(Type::ID id) const;

		std::vector<Type> types;
		std::map<std::string, Type::ID, std::less<>> names;
	};
}
